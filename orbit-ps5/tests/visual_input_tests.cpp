// Comprehensive host unit & integration tests for ORBIT Phase 2.4B.1
// visual-input hardening. Exercises real PNG CRC-32 + RFC 1950/1951 DEFLATE
// decompression, strict JPEG marker/DHT/SOF/scan/EOI validation, CSPRNG token
// lifecycle (persistence/rotation/invalidation), rate limits, timeouts,
// concurrency caps, temp-file cleanup, stop/start lifecycle, and pressure purges.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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

std::uint32_t test_crc32(const std::uint8_t* data, std::size_t len) {
  static const auto tbl = []() {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      t[i] = c;
    }
    return t;
  }();
  std::uint32_t c = 0xFFFFFFFFu;
  for (std::size_t i = 0; i < len; ++i) c = tbl[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}

std::uint32_t test_adler32(const std::vector<std::uint8_t>& data) {
  std::uint32_t s1 = 1, s2 = 0;
  for (std::uint8_t b : data) {
    s1 = (s1 + b) % 65521u;
    s2 = (s2 + s1) % 65521u;
  }
  return (s2 << 16) | s1;
}

void push_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void push_png_chunk(std::vector<std::uint8_t>& out,
                    const char type[4],
                    const std::vector<std::uint8_t>& payload) {
  push_be32(out, static_cast<std::uint32_t>(payload.size()));
  const std::size_t type_off = out.size();
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), payload.begin(), payload.end());
  const std::uint32_t crc = test_crc32(out.data() + type_off, 4u + payload.size());
  push_be32(out, crc);
}

// Builds a genuinely valid, fully decodable RGB8 PNG with real IEEE CRC-32,
// valid RFC 1950 zlib header, RFC 1951 stored DEFLATE block, and Adler-32.
std::vector<std::uint8_t> make_valid_png(std::uint32_t w, std::uint32_t h, std::uint8_t color_type = 2) {
  std::vector<std::uint8_t> out = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  std::vector<std::uint8_t> ihdr;
  push_be32(ihdr, w);
  push_be32(ihdr, h);
  ihdr.push_back(8);           // bit depth
  ihdr.push_back(color_type);  // 2=RGB, 6=RGBA
  ihdr.push_back(0);           // compression
  ihdr.push_back(0);           // filter
  ihdr.push_back(0);           // interlace
  push_png_chunk(out, "IHDR", ihdr);

  const std::size_t ch = (color_type == 6) ? 4u : 3u;
  std::vector<std::uint8_t> raw_scan;
  raw_scan.reserve(h * (1u + w * ch));
  for (std::uint32_t y = 0; y < h; ++y) {
    raw_scan.push_back(0);  // filter type None
    for (std::uint32_t x = 0; x < w * ch; ++x) {
      raw_scan.push_back(static_cast<std::uint8_t>((x + y) & 0xFFu));
    }
  }
  assert(raw_scan.size() <= 65535u);
  const std::uint16_t len = static_cast<std::uint16_t>(raw_scan.size());
  const std::uint16_t nlen = static_cast<std::uint16_t>(~len);

  std::vector<std::uint8_t> zstream;
  zstream.push_back(0x78);  // CMF (deflate, 32K window)
  zstream.push_back(0x01);  // FLG (checksum valid: 0x7801 % 31 == 0)
  zstream.push_back(0x01);  // BFINAL=1, BTYPE=00 (stored)
  zstream.push_back(static_cast<std::uint8_t>(len & 0xFFu));
  zstream.push_back(static_cast<std::uint8_t>((len >> 8) & 0xFFu));
  zstream.push_back(static_cast<std::uint8_t>(nlen & 0xFFu));
  zstream.push_back(static_cast<std::uint8_t>((nlen >> 8) & 0xFFu));
  zstream.insert(zstream.end(), raw_scan.begin(), raw_scan.end());
  push_be32(zstream, test_adler32(raw_scan));

  push_png_chunk(out, "IDAT", zstream);
  push_png_chunk(out, "IEND", {});
  return out;
}

std::vector<std::uint8_t> make_test_jpeg(std::uint16_t w,
                                         std::uint16_t h,
                                         std::uint8_t components = 3,
                                         std::uint8_t precision = 8) {
  std::vector<std::uint8_t> jpg = {
      0xFF, 0xD8,                                           // SOI
      0xFF, 0xC0,                                           // SOF0
      0x00, static_cast<std::uint8_t>(8 + components * 3),  // segment length
      precision,
      static_cast<std::uint8_t>((h >> 8) & 0xFF),
      static_cast<std::uint8_t>(h & 0xFF),
      static_cast<std::uint8_t>((w >> 8) & 0xFF),
      static_cast<std::uint8_t>(w & 0xFF),
      components,
  };
  for (std::uint8_t c = 0; c < components; ++c) {
    jpg.push_back(static_cast<std::uint8_t>(c + 1));  // component ID
    jpg.push_back(0x11);                              // sampling 1x1
    jpg.push_back(0x00);                              // quant table 0
  }
  jpg.insert(jpg.end(), {
      0xFF, 0xDA,
      0x00, static_cast<std::uint8_t>(6 + components * 2),
      components,
  });
  for (std::uint8_t c = 0; c < components; ++c) {
    jpg.push_back(static_cast<std::uint8_t>(c + 1));
    jpg.push_back(0x00);
  }
  jpg.insert(jpg.end(), {0x00, 0x3F, 0x00, 0xAA, 0xFF, 0x00, 0xBB, 0xFF, 0xD9});
  return jpg;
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
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

bool has_temp_upload_files(const std::string& dir) {
  DIR* dp = opendir(dir.c_str());
  if (!dp) return false;
  bool found = false;
  while (struct dirent* ent = readdir(dp)) {
    const std::string name = ent->d_name;
    if (name.find(".upload_") == 0 && name.find(".tmp") != std::string::npos) {
      found = true;
      break;
    }
  }
  closedir(dp);
  return found;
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
  if (half_close_after_send) shutdown(fd, SHUT_WR);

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

void test_full_png_crc_zlib_and_bomb_protection() {
  const auto png = make_valid_png(16, 12, 2);
  const auto ok = orbit::validate_image_bytes(png);
  assert(ok.ok);
  assert(ok.full_stream_verified);
  assert(ok.metadata.format == orbit::ImageFormat::Png);
  assert(ok.metadata.width == 16 && ok.metadata.height == 12);

  // Corrupt chunk CRC-32 (flip a bit in IHDR CRC) -> rejected.
  auto bad_crc = png;
  bad_crc[8 + 4 + 4 + 13] ^= 0x01;
  assert(!orbit::validate_image_bytes(bad_crc).ok);

  // Corrupt DEFLATE payload AND fix IDAT CRC so only zlib/Adler-32 catches it!
  auto bad_zlib = make_valid_png(8, 8, 2);
  const std::size_t idat_off = 8 + (12 + 13);
  const std::uint32_t idat_len =
      (static_cast<std::uint32_t>(bad_zlib[idat_off]) << 24) |
      (static_cast<std::uint32_t>(bad_zlib[idat_off + 1]) << 16) |
      (static_cast<std::uint32_t>(bad_zlib[idat_off + 2]) << 8) |
      bad_zlib[idat_off + 3];
  bad_zlib[idat_off + 8 + idat_len - 1] ^= 0xFF;  // corrupt Adler-32 last byte
  const std::uint32_t fixed_crc =
      test_crc32(bad_zlib.data() + idat_off + 4, 4u + idat_len);
  bad_zlib[idat_off + 8 + idat_len + 0] = static_cast<std::uint8_t>((fixed_crc >> 24) & 0xFFu);
  bad_zlib[idat_off + 8 + idat_len + 1] = static_cast<std::uint8_t>((fixed_crc >> 16) & 0xFFu);
  bad_zlib[idat_off + 8 + idat_len + 2] = static_cast<std::uint8_t>((fixed_crc >> 8) & 0xFFu);
  bad_zlib[idat_off + 8 + idat_len + 3] = static_cast<std::uint8_t>(fixed_crc & 0xFFu);
  assert(!orbit::validate_image_bytes(bad_zlib).ok);

  // Truncated PNG -> rejected.
  auto trunc_png = png;
  trunc_png.resize(trunc_png.size() - 6);
  assert(!orbit::validate_image_bytes(trunc_png).ok);

  // Trailing garbage after IEND -> rejected.
  auto trailing = png;
  trailing.push_back(0x00);
  assert(!orbit::validate_image_bytes(trailing).ok);

  // Decompression bomb protection (decoded_byte_estimate > max_decoded_bytes).
  orbit::VisualValidationConfig bomb_cfg;
  bomb_cfg.max_decoded_bytes = 128;
  assert(!orbit::validate_image_bytes(png, bomb_cfg).ok);

  // Excessive dimensions / pixel count.
  orbit::VisualValidationConfig dim_cfg;
  dim_cfg.max_pixels = 100;
  assert(!orbit::validate_image_bytes(png, dim_cfg).ok);

  pass("test_full_png_crc_zlib_and_bomb_protection");
}

void test_strict_jpeg_validation_and_huffman_checks() {
  const auto jpg = make_test_jpeg(320, 180, 3, 8);
  const auto jr = orbit::validate_image_bytes(jpg);
  assert(jr.ok);
  assert(jr.metadata.width == 320 && jr.metadata.height == 180);

  // Reject truncated JPEG missing EOI.
  auto trunc = jpg;
  trunc.pop_back();
  assert(!orbit::validate_image_bytes(trunc).ok);

  // Reject trailing bytes after EOI.
  auto trailing = jpg;
  trailing.push_back(0x42);
  assert(!orbit::validate_image_bytes(trailing).ok);

  // Reject unsupported 4-component (CMYK) JPEG.
  const auto cmyk = make_test_jpeg(64, 64, 4, 8);
  assert(!orbit::validate_image_bytes(cmyk).ok);

  // Reject unsupported 12-bit JPEG.
  const auto p12 = make_test_jpeg(64, 64, 3, 12);
  assert(!orbit::validate_image_bytes(p12).ok);

  // Reject over-subscribed DHT Huffman table.
  std::vector<std::uint8_t> bad_dht = {0xFF, 0xD8, 0xFF, 0xC4, 0x00, 0x16, 0x00};
  // 3 codes of length 1 (impossible: max 2!)
  bad_dht.insert(bad_dht.end(), {3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
  bad_dht.insert(bad_dht.end(), {0, 1, 2, 0xFF, 0xD9});
  assert(!orbit::validate_image_bytes(bad_dht).ok);

  // Reject invalid marker inside entropy-coded scan data (0xFF 0xE1).
  auto bad_scan = jpg;
  bad_scan.insert(bad_scan.end() - 2, {0xFF, 0xE1});
  assert(!orbit::validate_image_bytes(bad_scan).ok);

  // Reject excessive dimensions.
  orbit::VisualValidationConfig dim_cfg;
  dim_cfg.max_width = 128;
  assert(!orbit::validate_image_bytes(jpg, dim_cfg).ok);

  pass("test_strict_jpeg_validation_and_huffman_checks");
}

void test_directory_adapter_extension_mismatch_and_symlinks() {
  const std::string dir = make_temp_dir("orbit_cap_hard");
  orbit::ResourceManager rm;
  orbit::DirectoryVisualCaptureAdapter adapter(dir);

  // Valid PNG saved with wrong ".jpg" extension -> MUST be rejected!
  write_bytes(dir + "/disguised.jpg", make_valid_png(8, 8, 2));
  // Valid PNG saved with proper ".png" extension -> accepted!
  write_bytes(dir + "/real.png", make_valid_png(8, 8, 2));
  // Symlink -> rejected!
  assert(symlink((dir + "/real.png").c_str(), (dir + "/sym.png").c_str()) == 0);

  auto p1 = adapter.poll_next_frame(&rm);
  assert(p1.has_frame && p1.frame.label == "real.png");
  assert(adapter.accepted_count() == 1);
  assert(adapter.rejected_count() >= 2);
  rm.release_vision_buffer(p1.frame.vision_buffer_handle);
  p1.frame.release_payload();

  // Symlinked capture dir itself must be refused.
  const std::string symdir = dir + "_symlink";
  assert(symlink(dir.c_str(), symdir.c_str()) == 0);
  orbit::DirectoryVisualCaptureAdapter bad_adapter(symdir);
  assert(!bad_adapter.is_available());
  auto p_sym = bad_adapter.poll_next_frame(&rm);
  assert(!p_sym.has_frame);
  unlink(symdir.c_str());

  // Opt-in photo probe remains disabled by default.
  orbit::PhotoLibraryProbe probe(dir);
  assert(!probe.opt_in_enabled());
  assert(!probe.probe_read_only().checked);
  probe.set_opt_in_enabled(true);
  assert(probe.probe_read_only().accessible);

  cleanup_dir(dir);
  pass("test_directory_adapter_extension_mismatch_and_symlinks");
}

void test_token_generation_persistence_rotation_and_invalidation() {
  const std::string dir = make_temp_dir("orbit_tok_test");
  const std::string tok_path = dir + "/orbit_ingest_token";

  std::string t1, t2, err;
  assert(orbit::LanFrameIngestServer::generate_secure_auth_token(t1, err));
  assert(orbit::LanFrameIngestServer::generate_secure_auth_token(t2, err));
  assert(t1.size() == 48 && t2.size() == 48 && t1 != t2);

  assert(orbit::LanFrameIngestServer::save_auth_token_file(tok_path, t1, err));
  struct stat st {};
  assert(stat(tok_path.c_str(), &st) == 0);
  assert((st.st_mode & 077) == 0);  // Strictly owner-only (0600)

  std::string loaded;
  assert(orbit::LanFrameIngestServer::load_auth_token_file(tok_path, loaded, err));
  assert(loaded == t1);

  // Refuse to bind to public IP or wildcard 0.0.0.0 by default.
  orbit::LanFrameIngestServer srv;
  orbit::LanFrameIngestConfig pub_cfg;
  pub_cfg.bind_host = "8.8.8.8";
  pub_cfg.capture_dir = dir;
  pub_cfg.auth_token = t1;
  assert(!srv.start(pub_cfg, nullptr, err));

  pub_cfg.bind_host = "0.0.0.0";
  assert(!srv.start(pub_cfg, nullptr, err));

  assert(orbit::LanFrameIngestServer::is_private_or_loopback_ipv4("127.0.0.1"));
  assert(orbit::LanFrameIngestServer::is_private_or_loopback_ipv4("192.168.1.25"));
  assert(orbit::LanFrameIngestServer::is_private_or_loopback_ipv4("10.0.0.5"));
  assert(orbit::LanFrameIngestServer::is_private_or_loopback_ipv4("172.16.5.4"));
  assert(!orbit::LanFrameIngestServer::is_private_or_loopback_ipv4("8.8.8.8"));

  // Start on loopback, verify rotation & invalidation live.
  orbit::LanFrameIngestConfig cfg;
  cfg.bind_host = "127.0.0.1";
  cfg.port = 0;
  cfg.capture_dir = dir;
  cfg.auth_token = t1;
  assert(srv.start(cfg, nullptr, err));
  const std::uint16_t port = srv.bound_port();

  auto get_status = [&](const std::string& tok) {
    return parse_status_code(raw_http_request(
        port, "GET /v1/frames/status HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " +
                  tok + "\r\n\r\n"));
  };
  assert(get_status(t1) == 200);
  assert(srv.rotate_auth_token(t2, err));
  assert(get_status(t1) == 401);  // old token rejected immediately
  assert(get_status(t2) == 200);  // new token accepted immediately
  assert(srv.stats().token_rotations == 1);

  srv.invalidate_auth_token();
  assert(!srv.has_valid_token());
  assert(get_status(t2) == 503);  // fail closed after invalidation
  assert(srv.stats().token_invalidations == 1);

  srv.stop();
  // Restart lifecycle check.
  cfg.auth_token = t2;
  assert(srv.start(cfg, nullptr, err));
  assert(srv.is_running());
  srv.stop();
  assert(!srv.is_running());

  cleanup_dir(dir);
  pass("test_token_generation_persistence_rotation_and_invalidation");
}

void test_lan_hardening_limits_rate_limit_concurrency_and_cleanup() {
  const std::string dir = make_temp_dir("orbit_lan_hard");
  std::string token, err;
  assert(orbit::LanFrameIngestServer::generate_secure_auth_token(token, err));

  orbit::LanFrameIngestConfig cfg;
  cfg.bind_host = "127.0.0.1";
  cfg.port = 0;
  cfg.capture_dir = dir;
  cfg.auth_token = token;
  cfg.max_upload_bytes = 512;
  cfg.max_concurrent_uploads = 1;
  cfg.max_stored_files = 2;
  cfg.header_timeout_ms = 1000;
  cfg.read_timeout_ms = 1000;
  cfg.upload_deadline_ms = 1500;
  cfg.rate_limit_max_requests = 20;
  cfg.rate_limit_window_ms = 10000;

  orbit::ResourceManager rm;
  orbit::VisualContextBuffer buf(&rm);
  buf.enable();

  orbit::LanFrameIngestServer srv;
  assert(srv.start(
      cfg,
      [&](orbit::VisualFrame&& f) {
        bool reused = false;
        f.vision_buffer_handle = rm.acquire_vision_buffer(f.byte_size(), reused);
        buf.push(std::move(f));
      },
      err));
  const std::uint16_t port = srv.bound_port();

  // Auth / path traversal / framing / MIME / partial disconnect.
  assert(parse_status_code(raw_http_request(
             port, "GET /v1/frames/status HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")) == 401);
  assert(parse_status_code(raw_http_request(
             port, "GET /v1/../../etc/passwd HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                   "Authorization: Bearer " + token + "\r\n\r\n")) == 404);
  assert(parse_status_code(raw_http_request(
             port, "POST /v1/frames HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                   "Authorization: Bearer " + token + "\r\n"
                   "Content-Type: image/jpeg\r\nContent-Length: 9999\r\n\r\n")) == 413);
  assert(parse_status_code(raw_http_request(
             port, "POST /v1/frames HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                   "Authorization: Bearer " + token + "\r\n"
                   "Content-Type: text/plain\r\nContent-Length: 3\r\n\r\nabc")) == 415);
  assert(parse_status_code(raw_http_request(
             port, "POST /v1/frames HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                   "Authorization: Bearer " + token + "\r\n"
                   "Content-Type: image/png\r\nContent-Length: 80\r\n\r\n1234", true)) == 400);
  assert(!has_temp_upload_files(dir));

  // Verify transport disclosure & no token leakage in status JSON.
  const std::string st_resp = raw_http_request(
      port, "GET /v1/frames/status HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " +
                token + "\r\n\r\n");
  assert(parse_status_code(st_resp) == 200);
  assert(st_resp.find("\"transport\":\"http_trusted_lan_only\"") != std::string::npos);
  assert(st_resp.find(token) == std::string::npos);
  assert(st_resp.find(dir) == std::string::npos);

  // Real concurrent upload saturation check (max_concurrent_uploads=1 -> 2nd gets 503).
  const int slow_fd = socket(AF_INET, SOCK_STREAM, 0);
  assert(slow_fd >= 0);
  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  assert(connect(slow_fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0);
  const std::string slow_hdr =
      "POST /v1/frames HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " + token +
      "\r\nContent-Type: image/jpeg\r\nContent-Length: 100\r\n\r\n";
  assert(send(slow_fd, slow_hdr.data(), slow_hdr.size(), 0) == static_cast<ssize_t>(slow_hdr.size()));
  std::this_thread::sleep_for(std::chrono::milliseconds(80));
  const int busy_code = parse_status_code(raw_http_request(
      port, "GET /v1/frames/status HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " +
                token + "\r\n\r\n"));
  assert(busy_code == 503);
  close(slow_fd);
  std::this_thread::sleep_for(std::chrono::milliseconds(120));

  // Valid upload + repeated clear cycles leak zero bytes.
  const auto png = make_valid_png(8, 8, 2);
  for (int i = 0; i < 6; ++i) {
    std::string req =
        "POST /v1/frames?filename=../../pwn.png HTTP/1.1\r\nHost: 127.0.0.1\r\n"
        "Authorization: Bearer " + token + "\r\n"
        "Content-Type: image/png\r\nContent-Length: " + std::to_string(png.size()) + "\r\n\r\n";
    req.append(reinterpret_cast<const char*>(png.data()), png.size());
    assert(parse_status_code(raw_http_request(port, req)) == 201);
    buf.clear();
    assert(buf.stats().frame_count == 0);
    assert(rm.snapshot().vision_buffers.in_use_bytes == 0);
  }
  assert(!has_temp_upload_files(dir));
  assert(srv.stats().pruned_files_count >= 1);

  // Trigger rate limit (429 Too Many Requests).
  int got_429 = 0;
  for (int i = 0; i < 15; ++i) {
    const int code = parse_status_code(raw_http_request(
        port, "GET /v1/frames/status HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " +
                  token + "\r\n\r\n"));
    if (code == 429) ++got_429;
  }
  assert(got_429 >= 1);

  srv.stop();
  cleanup_dir(dir);
  pass("test_lan_hardening_limits_rate_limit_concurrency_and_cleanup");
}

void test_buffer_pressure_multimodal_gate_and_scheduler() {
  orbit::ResourceManager rm;
  orbit::VisualContextConfig vcfg;
  vcfg.max_frames = 3;
  vcfg.max_total_bytes = 200;
  vcfg.elevated_max_frames = 2;
  vcfg.elevated_max_bytes = 120;
  orbit::VisualContextBuffer buf(&rm, vcfg);
  buf.enable();

  auto make_f = [&](std::size_t n, const char* lbl) {
    orbit::VisualFrame f;
    f.label = lbl;
    f.source = orbit::VisualSource::LanUpload;
    f.metadata.mime_type = "image/png";
    f.metadata.size_bytes = n;
    bool r = false;
    f.vision_buffer_handle = rm.acquire_vision_buffer(n, r);
    f.encoded_bytes = std::make_shared<std::vector<std::uint8_t>>(n, 0x55);
    return f;
  };
  assert(buf.push(make_f(40, "a")));
  assert(buf.push(make_f(40, "b")));
  assert(buf.push(make_f(40, "c")));
  buf.on_pressure_level(orbit::PressureLevel::Elevated);
  assert(buf.stats().frame_count == 2);
  buf.on_pressure_level(orbit::PressureLevel::Critical);
  assert(buf.is_pressure_suspended() && buf.stats().frame_count == 0);
  assert(rm.snapshot().vision_buffers.in_use_bytes == 0);

  // Multimodal prompt ordering + vision_supported gate.
  CaptureHttpTransport tr;
  orbit::ProviderConfig pcfg;
  pcfg.host = "127.0.0.1";
  pcfg.port = 8081;
  pcfg.stream = false;
  pcfg.max_retries = 0;
  orbit::OpenAiHttpProvider prov(tr, pcfg);

  orbit::InferenceRequest req;
  req.system_prompt = "sys";
  req.messages.push_back(orbit::ChatMessage{"", orbit::MessageRole::User, "hi", 0, "", "", false, ""});
  req.messages.push_back(orbit::ChatMessage{"", orbit::MessageRole::Assistant, "hello", 0, "", "", false, ""});
  req.messages.push_back(orbit::ChatMessage{"", orbit::MessageRole::User, "look", 0, "", "", false, ""});
  orbit::ImageAttachment att;
  att.mime_type = "image/png";
  att.encoded_bytes = std::make_shared<std::vector<std::uint8_t>>(make_valid_png(4, 4, 2));
  req.images.push_back(att);

  assert(!prov.complete(req).ok);
  assert(tr.call_count == 0);
  prov.set_vision_supported(true);
  assert(prov.complete(req).ok);
  const auto parsed = orbit::json::parse(tr.last_request.body);
  const auto* msgs = parsed.value.get("messages");
  assert(msgs && msgs->arr_val.size() == 4);
  assert(msgs->arr_val[0].get("content")->is_string());
  assert(msgs->arr_val[1].get("content")->is_string());
  assert(msgs->arr_val[2].get("content")->is_string());
  assert(msgs->arr_val[3].get("content")->is_array());

  // Priority scheduler preemption & critical pressure gate.
  orbit::ResourceManager rm2;
  orbit::InferenceScheduler sched(rm2);
  auto bg = sched.try_acquire_background("bg", true);
  assert(bg.allowed());
  std::atomic<bool> user_ok{false};
  std::thread t([&]() {
    auto it = sched.acquire_interactive("user", true, 1500);
    user_ok.store(it.allowed());
    sched.release(it);
  });
  for (int i = 0; i < 50 && !bg.cancel_flag->load(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  assert(bg.cancel_flag->load());
  sched.release(bg);
  t.join();
  assert(user_ok.load());

  orbit::MemorySnapshot crit;
  crit.direct_pool_total = orbit::MeasuredBytes::from_measured(12ull << 30);
  crit.direct_pool_free = orbit::MeasuredBytes::from_measured(100ull << 20);
  rm2.update_memory_snapshot(crit);
  assert(!sched.try_acquire_background("bg_crit", true).allowed());

  pass("test_buffer_pressure_multimodal_gate_and_scheduler");
}

}  // namespace

int main() {
  std::cout << "Running ORBIT Phase 2.4B.1 visual-input hardening tests...\n";
  test_full_png_crc_zlib_and_bomb_protection();
  test_strict_jpeg_validation_and_huffman_checks();
  test_directory_adapter_extension_mismatch_and_symlinks();
  test_token_generation_persistence_rotation_and_invalidation();
  test_lan_hardening_limits_rate_limit_concurrency_and_cleanup();
  test_buffer_pressure_multimodal_gate_and_scheduler();
  std::cout << "All " << g_passed << " Phase 2.4B.1 hardening tests passed.\n";
  return 0;
}
