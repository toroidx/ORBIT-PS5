// Unit & integration tests for ORBIT Phase 2.4B controlled visual input.
// Tests strictly against portable orbit_core (compatible with `make -C orbit-ps5 test`).
//
// SPDX-License-Identifier: GPL-3.0-or-later
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/inference_scheduler.hpp"
#include "core/json_min.hpp"
#include "core/lan_frame_ingest.hpp"
#include "core/resource_manager.hpp"
#include "core/visual_input.hpp"
#include "providers/http_transport.hpp"
#include "providers/openai_http_provider.hpp"

namespace {

int g_passed = 0;

void pass(const char* name) {
  ++g_passed;
  std::cout << "  [PASS] " << name << "\n";
}

// Constructs a structurally valid minimal JPEG (SOI + SOF0 + SOS + entropy + EOI).
std::vector<std::uint8_t> make_test_jpeg(std::uint16_t w, std::uint16_t h) {
  return {
      0xFF, 0xD8,                                      // SOI
      0xFF, 0xC0, 0x00, 0x0B, 0x08,                    // SOF0, len=11, precision=8
      static_cast<std::uint8_t>((h >> 8) & 0xFF),      // height hi
      static_cast<std::uint8_t>(h & 0xFF),             // height lo
      static_cast<std::uint8_t>((w >> 8) & 0xFF),      // width hi
      static_cast<std::uint8_t>(w & 0xFF),             // width lo
      0x01, 0x01, 0x11, 0x00,                          // 1 component
      0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00,  // SOS
      0x3F, 0x00,                                      // Ss/Se/AhAl
      0xAA, 0xBB,                                      // minimal scan payload
      0xFF, 0xD9                                       // EOI
  };
}

// Constructs a structurally valid minimal PNG (signature + IHDR + IEND).
std::vector<std::uint8_t> make_test_png(std::uint32_t w, std::uint32_t h) {
  return {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,  // Signature
      0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R',      // IHDR len=13
      static_cast<std::uint8_t>((w >> 24) & 0xFF),
      static_cast<std::uint8_t>((w >> 16) & 0xFF),
      static_cast<std::uint8_t>((w >> 8) & 0xFF),
      static_cast<std::uint8_t>(w & 0xFF),
      static_cast<std::uint8_t>((h >> 24) & 0xFF),
      static_cast<std::uint8_t>((h >> 16) & 0xFF),
      static_cast<std::uint8_t>((h >> 8) & 0xFF),
      static_cast<std::uint8_t>(h & 0xFF),
      0x08, 0x02, 0x00, 0x00, 0x00,                    // 8-bit RGB
      0x00, 0x00, 0x00, 0x00,                          // CRC placeholder
      0x00, 0x00, 0x00, 0x00, 'I', 'E', 'N', 'D',      // IEND len=0
      0xAE, 0x42, 0x60, 0x82                           // IEND CRC
  };
}

std::string make_temp_dir(const char* prefix) {
  std::string tmpl = std::string("/tmp/") + prefix + "_XXXXXX";
  std::vector<char> buf(tmpl.begin(), tmpl.end());
  buf.push_back('\0');
  char* res = mkdtemp(buf.data());
  assert(res != nullptr);
  return std::string(res);
}

void write_bytes(const std::string& path, const std::vector<std::uint8_t>& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  assert(static_cast<bool>(out));
  if (!data.empty()) {
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
  }
}

void cleanup_dir(const std::string& dir) {
  const std::string cmd = "rm -rf '" + dir + "'";
  (void)std::system(cmd.c_str());
}

std::string raw_http_request(std::uint16_t port,
                             const std::string& request_bytes,
                             bool half_close_after_send = false) {
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  assert(fd >= 0);

  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  const int cr = connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
  assert(cr == 0);

  std::size_t sent = 0;
  while (sent < request_bytes.size()) {
    const ssize_t n = send(fd, request_bytes.data() + sent, request_bytes.size() - sent, 0);
    if (n <= 0) break;
    sent += static_cast<std::size_t>(n);
  }
  if (half_close_after_send) {
    shutdown(fd, SHUT_WR);
  }

  std::string resp;
  char buf[4096];
  while (true) {
    const ssize_t n = recv(fd, buf, sizeof(buf), 0);
    if (n <= 0) break;
    resp.append(buf, static_cast<std::size_t>(n));
  }
  close(fd);
  return resp;
}

int parse_status_code(const std::string& resp) {
  const std::size_t sp = resp.find(' ');
  if (sp == std::string::npos) return 0;
  return std::atoi(resp.c_str() + sp + 1);
}

class CaptureHttpTransport : public orbit::IHttpTransport {
 public:
  orbit::HttpRequest last_request;
  int call_count = 0;
  std::string reply_body =
      R"({"model":"qwen-vl-test","choices":[{"message":{"content":"Observed frame"}}]})";

  orbit::HttpResponse execute(const orbit::HttpRequest& request) override {
    last_request = request;
    ++call_count;
    orbit::HttpResponse r;
    r.transport_ok = true;
    r.status_code = 200;
    r.headers.emplace_back("content-type", "application/json");
    r.body = reply_body;
    return r;
  }
};

void test_image_validation_and_basenames() {
  const auto jpg = make_test_jpeg(640, 360);
  const auto jr = orbit::validate_image_bytes(jpg);
  assert(jr.ok);
  assert(jr.metadata.format == orbit::ImageFormat::Jpeg);
  assert(jr.metadata.width == 640 && jr.metadata.height == 360);
  assert(jr.metadata.mime_type == "image/jpeg");

  const auto png = make_test_png(320, 180);
  const auto pr = orbit::validate_image_bytes(png);
  assert(pr.ok);
  assert(pr.metadata.format == orbit::ImageFormat::Png);
  assert(pr.metadata.width == 320 && pr.metadata.height == 180);
  assert(pr.metadata.mime_type == "image/png");

  // Reject empty, unsupported, truncated JPEG, truncated PNG.
  assert(!orbit::validate_image_bytes(nullptr, 0).ok);
  const std::vector<std::uint8_t> text_bytes = {'H', 'e', 'l', 'l', 'o'};
  assert(!orbit::validate_image_bytes(text_bytes).ok);

  auto trunc_jpg = jpg;
  trunc_jpg.pop_back();
  assert(!orbit::validate_image_bytes(trunc_jpg).ok);

  auto trunc_png = png;
  trunc_png.resize(trunc_png.size() - 4);
  assert(!orbit::validate_image_bytes(trunc_png).ok);

  // Reject oversized file bytes and oversized dimensions.
  orbit::VisualValidationConfig tight;
  tight.max_file_bytes = 10;
  assert(!orbit::validate_image_bytes(jpg, tight).ok);

  orbit::VisualValidationConfig dim_cfg;
  dim_cfg.max_width = 512;
  assert(!orbit::validate_image_bytes(jpg, dim_cfg).ok);

  // Basename safety checks.
  assert(orbit::is_safe_basename("shot_01.jpg"));
  assert(!orbit::is_safe_basename(""));
  assert(!orbit::is_safe_basename("."));
  assert(!orbit::is_safe_basename(".."));
  assert(!orbit::is_safe_basename(".hidden.jpg"));
  assert(!orbit::is_safe_basename("../escape.jpg"));
  assert(!orbit::is_safe_basename("sub/frame.jpg"));
  assert(!orbit::is_safe_basename("sub\\frame.jpg"));

  // Base64 sanity check.
  const std::vector<std::uint8_t> raw = {'M', 'a', 'n'};
  assert(orbit::base64_encode(raw) == "TWFu");

  pass("test_image_validation_and_basenames");
}

void test_directory_adapter_and_photo_probe() {
  const std::string dir = make_temp_dir("orbit_cap_test");
  orbit::ResourceManager rm;
  orbit::DirectoryVisualCaptureAdapter adapter(dir);

  // Write one corrupt .jpg, one valid JPEG, and one symlink.
  write_bytes(dir + "/bad.jpg", {0x01, 0x02, 0x03, 0x04});
  write_bytes(dir + "/good.jpg", make_test_jpeg(512, 288));
  const int sl = symlink((dir + "/good.jpg").c_str(), (dir + "/link.jpg").c_str());
  assert(sl == 0);

  auto poll1 = adapter.poll_next_frame(&rm);
  assert(poll1.source_available);
  assert(poll1.has_frame);
  assert(poll1.frame.label == "good.jpg");
  assert(poll1.frame.metadata.width == 512);
  assert(poll1.frame.vision_buffer_handle != 0);
  assert(adapter.accepted_count() == 1);
  assert(adapter.rejected_count() >= 2);  // bad.jpg + link.jpg

  // Second poll ignores already-seen files.
  auto poll2 = adapter.poll_next_frame(&rm);
  assert(!poll2.has_frame);

  // Release buffer accounting cleanly.
  rm.release_vision_buffer(poll1.frame.vision_buffer_handle);
  poll1.frame.release_payload();
  assert(rm.snapshot().vision_buffers.in_use_bytes == 0);

  // Opt-in read-only photo probe must stay disabled by default.
  orbit::PhotoLibraryProbe probe(dir);
  assert(!probe.opt_in_enabled());
  const auto p_off = probe.probe_read_only();
  assert(!p_off.checked && !p_off.accessible);

  probe.set_opt_in_enabled(true);
  const auto p_on = probe.probe_read_only();
  assert(p_on.checked && p_on.accessible);

  cleanup_dir(dir);
  pass("test_directory_adapter_and_photo_probe");
}

void test_visual_context_buffer_and_pressure() {
  orbit::ResourceManager rm;
  orbit::VisualContextConfig cfg;
  cfg.max_frames = 3;
  cfg.max_total_bytes = 200;
  cfg.elevated_max_frames = 2;
  cfg.elevated_max_bytes = 120;

  orbit::VisualContextBuffer buf(&rm, cfg);

  auto make_frame = [&](std::size_t bytes, const char* label) {
    orbit::VisualFrame f;
    f.source = orbit::VisualSource::LocalCaptureDir;
    f.label = label;
    f.metadata.format = orbit::ImageFormat::Jpeg;
    f.metadata.mime_type = "image/jpeg";
    f.metadata.size_bytes = bytes;
    bool reused = false;
    f.vision_buffer_handle = rm.acquire_vision_buffer(bytes, reused);
    f.encoded_bytes = std::make_shared<std::vector<std::uint8_t>>(bytes, 0xAB);
    return f;
  };

  // Disabled rejects frames and releases buffer handles immediately.
  std::string reason;
  assert(!buf.push(make_frame(40, "off.jpg"), &reason));
  assert(rm.snapshot().vision_buffers.in_use_bytes == 0);

  // Enable and push 4 frames; max_frames=3 evicts oldest.
  buf.enable();
  assert(buf.push(make_frame(40, "f1.jpg")));
  assert(buf.push(make_frame(40, "f2.jpg")));
  assert(buf.push(make_frame(40, "f3.jpg")));
  assert(buf.push(make_frame(40, "f4.jpg")));
  auto st = buf.stats();
  assert(st.frame_count == 3);
  assert(st.total_bytes == 120);
  assert(st.evicted_count == 1);
  assert(rm.snapshot().vision_buffers.in_use_bytes == 120);

  auto latest = buf.snapshot_latest(2);
  assert(latest.size() == 2);
  assert(latest[0].label == "f3.jpg" && latest[1].label == "f4.jpg");

  // Pause drops new frames while keeping existing context.
  buf.pause();
  assert(!buf.push(make_frame(40, "paused.jpg")));
  assert(buf.stats().frame_count == 3);

  // Resume + Elevated trims to 2 frames / 120 bytes.
  buf.resume();
  buf.on_pressure_level(orbit::PressureLevel::Elevated);
  assert(buf.stats().frame_count == 2);
  assert(buf.stats().total_bytes == 80);

  // Critical suspends and releases all buffers immediately.
  buf.on_pressure_level(orbit::PressureLevel::Critical);
  assert(buf.is_pressure_suspended());
  assert(buf.stats().frame_count == 0);
  assert(buf.stats().total_bytes == 0);
  assert(rm.snapshot().vision_buffers.in_use_bytes == 0);
  assert(!buf.push(make_frame(40, "crit.jpg")));

  // Recovery + disable clears and remains zero-footprint.
  buf.on_pressure_level(orbit::PressureLevel::Normal);
  assert(buf.push(make_frame(40, "back.jpg")));
  buf.disable();
  assert(buf.stats().frame_count == 0);
  assert(rm.snapshot().vision_buffers.in_use_bytes == 0);

  pass("test_visual_context_buffer_and_pressure");
}

void test_lan_frame_ingest_security_and_limits() {
  const std::string dir = make_temp_dir("orbit_lan_test");
  const std::string token = "test_runtime_bearer_token_987654";

  assert(orbit::LanFrameIngestServer::constant_time_equals("abcdef", "abcdef"));
  assert(!orbit::LanFrameIngestServer::constant_time_equals("abcdef", "abcdeg"));
  assert(!orbit::LanFrameIngestServer::constant_time_equals("short", "longer"));

  // Fail closed when token is missing or too short.
  orbit::LanFrameIngestServer server;
  orbit::LanFrameIngestConfig bad_cfg;
  bad_cfg.bind_host = "127.0.0.1";
  bad_cfg.port = 0;
  bad_cfg.capture_dir = dir;
  bad_cfg.auth_token = "short";
  std::string err;
  assert(!server.start(bad_cfg, nullptr, err));

  orbit::LanFrameIngestConfig cfg;
  cfg.bind_host = "127.0.0.1";
  cfg.port = 0;
  cfg.capture_dir = dir;
  cfg.auth_token = token;
  cfg.max_upload_bytes = 512;
  cfg.max_concurrent_uploads = 2;
  cfg.max_stored_files = 2;
  cfg.read_timeout_ms = 2000;

  std::atomic<int> accepted_cb{0};
  std::string last_label;
  assert(server.start(
      cfg,
      [&](orbit::VisualFrame&& frame) {
        ++accepted_cb;
        last_label = frame.label;
      },
      err));
  const std::uint16_t port = server.bound_port();
  assert(port > 0);

  // 1) Missing auth -> 401
  const std::string unauth =
      "GET /v1/frames/status HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
  const std::string r_unauth = raw_http_request(port, unauth);
  assert(parse_status_code(r_unauth) == 401);
  assert(r_unauth.find("Access-Control-Allow-Origin: *") == std::string::npos);

  // 2) Wrong auth -> 401
  const std::string bad_auth =
      "GET /v1/frames/status HTTP/1.1\r\nHost: 127.0.0.1\r\n"
      "Authorization: Bearer wrong_token_value_123456\r\n\r\n";
  assert(parse_status_code(raw_http_request(port, bad_auth)) == 401);

  // 3) Authenticated status -> 200, ps5_only, no path leakage
  const std::string ok_status =
      "GET /v1/frames/status HTTP/1.1\r\nHost: 127.0.0.1\r\n"
      "Authorization: Bearer " + token + "\r\n\r\n";
  const std::string r_status = raw_http_request(port, ok_status);
  assert(parse_status_code(r_status) == 200);
  assert(r_status.find("\"inference_host\":\"ps5_only\"") != std::string::npos);
  assert(r_status.find(dir) == std::string::npos);

  // 4) Arbitrary file read route -> 404
  const std::string traversal =
      "GET /v1/../../etc/passwd HTTP/1.1\r\nHost: 127.0.0.1\r\n"
      "Authorization: Bearer " + token + "\r\n\r\n";
  assert(parse_status_code(raw_http_request(port, traversal)) == 404);

  // 5) Missing Content-Length -> 411
  const std::string no_cl =
      "POST /v1/frames HTTP/1.1\r\nHost: 127.0.0.1\r\n"
      "Authorization: Bearer " + token + "\r\n"
      "Content-Type: image/jpeg\r\n\r\n";
  assert(parse_status_code(raw_http_request(port, no_cl)) == 411);

  // 6) Oversized Content-Length -> 413
  const std::string too_big =
      "POST /v1/frames HTTP/1.1\r\nHost: 127.0.0.1\r\n"
      "Authorization: Bearer " + token + "\r\n"
      "Content-Type: image/jpeg\r\nContent-Length: 99999\r\n\r\n";
  assert(parse_status_code(raw_http_request(port, too_big)) == 413);

  // 7) Chunked transfer rejected -> 400
  const std::string chunked =
      "POST /v1/frames HTTP/1.1\r\nHost: 127.0.0.1\r\n"
      "Authorization: Bearer " + token + "\r\n"
      "Content-Type: image/jpeg\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n";
  assert(parse_status_code(raw_http_request(port, chunked)) == 400);

  // 8) Unsupported Content-Type -> 415
  const std::string bad_ct =
      "POST /v1/frames HTTP/1.1\r\nHost: 127.0.0.1\r\n"
      "Authorization: Bearer " + token + "\r\n"
      "Content-Type: text/plain\r\nContent-Length: 4\r\n\r\ntest";
  assert(parse_status_code(raw_http_request(port, bad_ct)) == 415);

  // 9) Spoofed MIME (declared PNG, JPEG bytes) -> 415
  const auto jpg = make_test_jpeg(320, 180);
  std::string spoof =
      "POST /v1/frames HTTP/1.1\r\nHost: 127.0.0.1\r\n"
      "Authorization: Bearer " + token + "\r\n"
      "Content-Type: image/png\r\nContent-Length: " + std::to_string(jpg.size()) + "\r\n\r\n";
  spoof.append(reinterpret_cast<const char*>(jpg.data()), jpg.size());
  assert(parse_status_code(raw_http_request(port, spoof)) == 415);

  // 10) Malformed JPEG -> 422
  std::vector<std::uint8_t> bad_jpg = jpg;
  bad_jpg.pop_back();
  std::string bad_req =
      "POST /v1/frames HTTP/1.1\r\nHost: 127.0.0.1\r\n"
      "Authorization: Bearer " + token + "\r\n"
      "Content-Type: image/jpeg\r\nContent-Length: " + std::to_string(bad_jpg.size()) + "\r\n\r\n";
  bad_req.append(reinterpret_cast<const char*>(bad_jpg.data()), bad_jpg.size());
  assert(parse_status_code(raw_http_request(port, bad_req)) == 422);

  // 11) Incomplete body (client sends EOF before Content-Length) -> 400
  std::string short_body =
      "POST /v1/frames HTTP/1.1\r\nHost: 127.0.0.1\r\n"
      "Authorization: Bearer " + token + "\r\n"
      "Content-Type: image/jpeg\r\nContent-Length: 50\r\n\r\n1234";
  assert(parse_status_code(raw_http_request(port, short_body, true)) == 400);

  // 12) Valid JPEG & PNG uploads (3 total with max_stored_files=2 -> triggers pruning).
  const auto png = make_test_png(160, 90);
  auto post_valid = [&](const std::vector<std::uint8_t>& bytes, const char* ct) {
    std::string req =
        "POST /v1/frames?filename=../../evil.jpg HTTP/1.1\r\nHost: 127.0.0.1\r\n"
        "Authorization: Bearer " + token + "\r\n"
        "Content-Type: " + std::string(ct) + "\r\n"
        "Content-Length: " + std::to_string(bytes.size()) + "\r\n\r\n";
    req.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return raw_http_request(port, req);
  };
  assert(parse_status_code(post_valid(jpg, "image/jpeg")) == 201);
  assert(parse_status_code(post_valid(png, "image/png")) == 201);
  assert(parse_status_code(post_valid(jpg, "image/jpeg")) == 201);
  assert(accepted_cb.load() == 3);
  assert(last_label.compare(0, 4, "lan_") == 0);
  assert(server.stats().pruned_files_count >= 1);

  server.stop();
  cleanup_dir(dir);
  pass("test_lan_frame_ingest_security_and_limits");
}

void test_multimodal_prompt_ordering_and_gate() {
  CaptureHttpTransport transport;
  orbit::ProviderConfig cfg;
  cfg.host = "127.0.0.1";
  cfg.port = 8081;
  cfg.stream = false;
  cfg.max_retries = 0;

  orbit::OpenAiHttpProvider provider(transport, cfg);
  auto jpg = std::make_shared<std::vector<std::uint8_t>>(make_test_jpeg(320, 180));

  orbit::InferenceRequest req;
  req.system_prompt = "ORBIT system prompt";
  orbit::ChatMessage h1;
  h1.role = orbit::MessageRole::User;
  h1.content = "Earlier question";
  orbit::ChatMessage h2;
  h2.role = orbit::MessageRole::Assistant;
  h2.content = "Earlier answer";
  orbit::ChatMessage u_now;
  u_now.role = orbit::MessageRole::User;
  u_now.content = "What is on screen?";
  req.messages = {h1, h2, u_now};
  orbit::ImageAttachment att;
  att.mime_type = "image/jpeg";
  att.label = "shot.jpg";
  att.encoded_bytes = jpg;
  req.images.push_back(att);

  // Must fail explicitly when vision_supported == false.
  const auto blocked = provider.complete(req);
  assert(!blocked.ok);
  assert(blocked.status.state == orbit::EndpointState::ModelUnavailable);
  assert(transport.call_count == 0);

  // Enable vision capability and verify prompt ordering:
  // [0] system (string), [1] user history (string), [2] assistant (string), [3] user (multimodal array).
  provider.set_vision_supported(true);
  const auto ok_resp = provider.complete(req);
  assert(ok_resp.ok);
  assert(transport.call_count == 1);

  const auto parsed = orbit::json::parse(transport.last_request.body);
  assert(parsed.ok && parsed.value.is_object());
  const auto* msgs = parsed.value.get("messages");
  assert(msgs && msgs->is_array() && msgs->arr_val.size() == 4);
  assert(msgs->arr_val[0].get_string("role") == "system");
  assert(msgs->arr_val[0].get("content")->is_string());
  assert(msgs->arr_val[1].get_string("role") == "user");
  assert(msgs->arr_val[1].get("content")->is_string());
  assert(msgs->arr_val[2].get_string("role") == "assistant");
  assert(msgs->arr_val[2].get("content")->is_string());
  assert(msgs->arr_val[3].get_string("role") == "user");
  const auto* parts = msgs->arr_val[3].get("content");
  assert(parts && parts->is_array() && parts->arr_val.size() == 2);
  assert(parts->arr_val[0].get_string("type") == "text");
  assert(parts->arr_val[1].get_string("type") == "image_url");
  const std::string url = parts->arr_val[1].get("image_url")->get_string("url");
  assert(url.compare(0, 23, "data:image/jpeg;base64,") == 0);

  // Cooperative cancel_flag skips execution cleanly.
  req.cancel_flag = std::make_shared<std::atomic<bool>>(true);
  const auto cancelled = provider.complete(req);
  assert(!cancelled.ok);
  assert(transport.call_count == 1);

  pass("test_multimodal_prompt_ordering_and_gate");
}

void test_priority_scheduler_preemption_and_critical_pressure() {
  orbit::ResourceManager rm;
  orbit::InferenceScheduler sched(rm);

  // Background acquires the single slot.
  auto bg = sched.try_acquire_background("bg_obs", true);
  assert(bg.allowed());
  assert(bg.cancel_flag && !bg.cancel_flag->load());

  // Second background job is rejected while slot is busy.
  auto bg2 = sched.try_acquire_background("bg_obs_2", true);
  assert(!bg2.allowed());

  // Interactive request arrives on another thread, preempts bg, and acquires slot once bg releases.
  std::atomic<bool> interactive_ok{false};
  std::thread user_thread([&]() {
    auto it = sched.acquire_interactive("user_chat", true, 1500);
    interactive_ok.store(it.allowed());
    sched.release(it);
  });

  // Wait briefly until bg cancel_flag is raised by interactive preemption.
  for (int i = 0; i < 50 && !bg.cancel_flag->load(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  assert(bg.cancel_flag->load());
  sched.release(bg);
  user_thread.join();
  assert(interactive_ok.load());
  assert(sched.stats().interactive_preemptions >= 1);

  // Critical memory pressure rejects background visual processing.
  orbit::MemorySnapshot crit;
  crit.direct_pool_total = orbit::MeasuredBytes::from_measured(12ull << 30);
  crit.direct_pool_free = orbit::MeasuredBytes::from_measured(256ull << 20);  // < 512 MiB
  assert(rm.update_memory_snapshot(crit) == orbit::PressureLevel::Critical);
  auto bg_crit = sched.try_acquire_background("bg_crit", true);
  assert(!bg_crit.allowed());

  pass("test_priority_scheduler_preemption_and_critical_pressure");
}

}  // namespace

int main() {
  std::cout << "Running ORBIT Phase 2.4B visual-input tests...\n";
  test_image_validation_and_basenames();
  test_directory_adapter_and_photo_probe();
  test_visual_context_buffer_and_pressure();
  test_lan_frame_ingest_security_and_limits();
  test_multimodal_prompt_ordering_and_gate();
  test_priority_scheduler_preemption_and_critical_pressure();
  std::cout << "All " << g_passed << " Phase 2.4B visual-input tests passed.\n";
  return 0;
}
