// Host unit & mock-transport tests for ORBIT Phase 2.4D MultimodalInferenceAdapter.
//
// IMPORTANT: These tests use an in-process MOCK IHttpTransport (never real llama-server
// or real multimodal model inference). Passing these tests validates adapter logic,
// prompt ordering, validation, fallback honesty, scheduling priority, cancellation,
// memory accounting, and buffer cleanup — NOT actual PS5 GPU multimodal inference.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/inference_scheduler.hpp"
#include "core/json_min.hpp"
#include "core/observation_controller.hpp"
#include "core/resource_manager.hpp"
#include "core/visual_input.hpp"
#include "providers/http_transport.hpp"
#include "providers/multimodal_adapter.hpp"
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
  push_be32(out, test_crc32(out.data() + type_off, 4u + payload.size()));
}

std::vector<std::uint8_t> make_valid_png(std::uint32_t w, std::uint32_t h, std::uint8_t seed = 0) {
  std::vector<std::uint8_t> out = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  std::vector<std::uint8_t> ihdr;
  push_be32(ihdr, w);
  push_be32(ihdr, h);
  ihdr.push_back(8);  // bit depth
  ihdr.push_back(2);  // RGB
  ihdr.push_back(0);
  ihdr.push_back(0);
  ihdr.push_back(0);
  push_png_chunk(out, "IHDR", ihdr);

  std::vector<std::uint8_t> raw_scan;
  raw_scan.reserve(h * (1u + w * 3u));
  for (std::uint32_t y = 0; y < h; ++y) {
    raw_scan.push_back(0);
    for (std::uint32_t x = 0; x < w * 3u; ++x) {
      raw_scan.push_back(static_cast<std::uint8_t>((x + y + seed) & 0xFFu));
    }
  }
  const std::uint16_t len = static_cast<std::uint16_t>(raw_scan.size());
  const std::uint16_t nlen = static_cast<std::uint16_t>(~len);
  std::vector<std::uint8_t> zstream = {
      0x78, 0x01, 0x01,
      static_cast<std::uint8_t>(len & 0xFFu),
      static_cast<std::uint8_t>((len >> 8) & 0xFFu),
      static_cast<std::uint8_t>(nlen & 0xFFu),
      static_cast<std::uint8_t>((nlen >> 8) & 0xFFu),
  };
  zstream.insert(zstream.end(), raw_scan.begin(), raw_scan.end());
  push_be32(zstream, test_adler32(raw_scan));
  push_png_chunk(out, "IDAT", zstream);
  push_png_chunk(out, "IEND", {});
  return out;
}

orbit::VisualFrame make_png_frame(const std::string& label,
                                  std::int64_t timestamp_ms,
                                  std::uint32_t w = 8,
                                  std::uint32_t h = 8,
                                  std::uint8_t seed = 0) {
  orbit::VisualFrame f;
  f.label = label;
  f.timestamp_ms = timestamp_ms;
  f.encoded_bytes = std::make_shared<std::vector<std::uint8_t>>(make_valid_png(w, h, seed));
  const auto val = orbit::validate_image_bytes(*f.encoded_bytes);
  assert(val.ok);
  f.metadata = val.metadata;
  return f;
}

orbit::MultimodalCapability ready_cap(const std::string& arch = "qwen35") {
  orbit::MultimodalCapability cap;
  cap.server_serving = true;
  cap.vision_model_loaded = true;
  cap.projector_loaded = true;
  cap.architecture_supported = orbit::MultimodalCapability::is_architecture_multimodal_candidate(arch);
  cap.image_input_supported = cap.architecture_supported;
  cap.causal_projector = (arch == "qwen35" || arch == "qwen3vl");
  cap.model_id = "mock-vision-model.gguf";
  cap.model_architecture = arch;
  cap.projector_id = "/data/ORBIT/models/mmproj-mock-F16.gguf";  // Must be stripped to basename.
  cap.projector_type = "qwen3vl_merger";
  cap.projector_bytes = 900ull * 1024ull * 1024ull;
  cap.image_max_tokens = 1280;
  cap.reason.clear();
  return cap;
}

orbit::MemorySnapshot make_memory_snapshot(std::uint64_t direct_free_mib) {
  orbit::MemorySnapshot snap;
  snap.direct_pool_total = orbit::MeasuredBytes::from_measured(12190ull * 1024ull * 1024ull);
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(direct_free_mib * 1024ull * 1024ull);
  snap.flexible_free = orbit::MeasuredBytes::from_measured(256ull * 1024ull * 1024ull);
  snap.source = "mock-test";
  return snap;
}

class MockHttpTransport final : public orbit::IHttpTransport {
 public:
  std::mutex mu;
  std::vector<orbit::HttpRequest> requests;
  int next_status = 200;
  std::string next_models_body = R"({"data":[{"id":"mock-vision-model.gguf"}]})";
  std::string next_chat_body =
      R"({"choices":[{"message":{"content":"Mock reply"}}],"usage":{"prompt_tokens":42,"completion_tokens":7}})";
  bool use_sse = false;
  std::vector<std::string> sse_lines;
  int delay_ms = 0;
  bool fail_transport = false;
  std::atomic<bool> saw_cancel{false};
  std::atomic<int> in_flight_chat{0};
  std::atomic<bool> entered_chat{false};

  void reset_calls() {
    std::lock_guard<std::mutex> lock(mu);
    requests.clear();
    saw_cancel.store(false);
    entered_chat.store(false);
  }

  orbit::HttpResponse execute(const orbit::HttpRequest& req) override {
    orbit::HttpResponse resp;
    {
      std::lock_guard<std::mutex> lock(mu);
      requests.push_back(req);
    }
    if (req.method == "GET" && req.path.find("/models") != std::string::npos) {
      resp.transport_ok = !fail_transport;
      resp.status_code = fail_transport ? 0 : 200;
      resp.body = next_models_body;
      resp.error = fail_transport ? "mock transport failure" : "";
      return resp;
    }

    entered_chat.store(true);
    ++in_flight_chat;
    for (int elapsed = 0; elapsed < delay_ms; elapsed += 5) {
      if (req.cancel_flag && req.cancel_flag->load()) {
        saw_cancel.store(true);
        --in_flight_chat;
        resp.transport_ok = false;
        resp.error = "Request cancelled";
        return resp;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    --in_flight_chat;

    if (req.cancel_flag && req.cancel_flag->load()) {
      saw_cancel.store(true);
      resp.transport_ok = false;
      resp.error = "Request cancelled";
      return resp;
    }

    if (fail_transport) {
      resp.transport_ok = false;
      resp.status_code = 0;
      resp.error = "mock connection reset";
      return resp;
    }

    resp.transport_ok = true;
    resp.status_code = next_status;
    if (use_sse && req.on_line) {
      resp.headers.push_back({"content-type", "text/event-stream"});
      for (const auto& line : sse_lines) {
        req.on_line(line);
      }
      resp.body.clear();
    } else {
      resp.headers.push_back({"content-type", "application/json"});
      resp.body = next_chat_body;
    }
    return resp;
  }

  orbit::HttpRequest last_chat_request() {
    std::lock_guard<std::mutex> lock(mu);
    for (auto it = requests.rbegin(); it != requests.rend(); ++it) {
      if (it->method == "POST") return *it;
    }
    return {};
  }

  std::size_t chat_count() {
    std::lock_guard<std::mutex> lock(mu);
    std::size_t n = 0;
    for (const auto& r : requests) {
      if (r.method == "POST") ++n;
    }
    return n;
  }
};

orbit::ProviderConfig mock_provider_cfg() {
  orbit::ProviderConfig cfg;
  cfg.host = "127.0.0.1";
  cfg.port = 8081;
  cfg.path_prefix = "/v1";
  cfg.model = "mock-vision-model.gguf";
  cfg.stream = false;
  cfg.max_retries = 0;
  return cfg;
}

}  // namespace

int main() {
  std::cout << "Running ORBIT Phase 2.4D multimodal adapter tests (MOCK transport)...\n";

  // 1. Prompt ordering, KV cache prefix invariant, multi-frame comparison & basename sanitization.
  {
    MockHttpTransport tx;
    orbit::OpenAiHttpProvider prov(tx, mock_provider_cfg());
    orbit::ResourceManager rm;
    rm.update_memory_snapshot(make_memory_snapshot(4096));
    orbit::InferenceScheduler sched(rm);
    orbit::VisualContextBuffer buf(&rm);
    orbit::MultimodalInferenceAdapter adapter(prov, rm, sched, buf);
    const auto cap = ready_cap("qwen35");
    adapter.update_capability(cap);
    assert(adapter.capability().projector_id == "mmproj-mock-F16.gguf");
    assert(adapter.capability().projector_id.find('/') == std::string::npos);

    std::vector<orbit::ChatMessage> history;
    orbit::ChatMessage u0;
    u0.role = orbit::MessageRole::User;
    u0.content = "Previous question";
    orbit::ChatMessage a0;
    a0.role = orbit::MessageRole::Assistant;
    a0.content = "Previous answer";
    history.push_back(u0);
    history.push_back(a0);

    const std::vector<orbit::VisualFrame> frames = {
        make_png_frame("/secret/path/frame_old.png", 1000, 8, 8, 1),
        make_png_frame("/secret/path/frame_new.png", 4500, 8, 8, 9),
    };
    orbit::MultimodalPromptConfig cfg;
    cfg.max_frames = 2;
    cfg.compare_frames = true;
    cfg.stale_frame_threshold_ms = 10000;

    const auto res = adapter.infer_interactive(
        "Static ORBIT system prompt", history, "What changed?", cfg, 5000, nullptr, &frames);
    assert(res.response.ok);
    assert(res.diagnostics.ok);
    assert(res.visual_context.frames_attached == 2);
    assert(res.visual_context.has_recent_frame);
    assert(res.diagnostics.usage_reported);
    assert(res.diagnostics.prompt_tokens == 42);
    assert(res.diagnostics.completion_tokens == 7);
    assert(res.diagnostics.temp_vision_handle_released);
    assert(rm.snapshot().vision_buffers.active_buffers == 0);
    assert(rm.snapshot().vision_buffers.in_use_bytes == 0);

    // Verify JSON payload keeps system + history pure text and attaches image_url ONLY on trailing user turn.
    const auto req = tx.last_chat_request();
    const auto parsed = orbit::json::parse(req.body);
    assert(parsed.ok);
    const auto* msgs = parsed.value.get("messages");
    assert(msgs && msgs->is_array() && msgs->arr_val.size() == 4);
    assert(msgs->arr_val[0].get_string("role") == "system");
    assert(msgs->arr_val[0].get("content")->is_string());
    assert(msgs->arr_val[1].get("content")->is_string());
    assert(msgs->arr_val[2].get("content")->is_string());
    const auto* last_content = msgs->arr_val[3].get("content");
    assert(last_content && last_content->is_array());
    std::size_t image_parts = 0;
    std::string combined_text;
    for (const auto& part : last_content->arr_val) {
      const std::string type = part.get_string("type");
      if (type == "image_url") {
        ++image_parts;
        const std::string url = part.get("image_url")->get_string("url");
        assert(url.find("data:image/png;base64,") == 0);
      } else if (type == "text") {
        combined_text += part.get_string("text");
      }
    }
    assert(image_parts == 2);
    assert(combined_text.find("oldest -> newest") != std::string::npos);
    assert(combined_text.find("compare changes") != std::string::npos);
    assert(combined_text.find("older") != std::string::npos);
    assert(combined_text.find("current/latest") != std::string::npos);
    assert(combined_text.find("4.0 s ago") != std::string::npos);
    assert(combined_text.find("500 ms ago") != std::string::npos);
    assert(combined_text.find("/secret/path/") == std::string::npos);
    assert(combined_text.find("frame_old.png") != std::string::npos);
    assert(combined_text.find("frame_new.png") != std::string::npos);
    assert(combined_text.find("What changed?") != std::string::npos);
    pass("Prompt ordering, KV prefix purity, multi-frame comparison & basename sanitization");
  }

  // 2. Corrupt/invalid/unsupported image validation (strict reject vs honest fallback).
  {
    MockHttpTransport tx;
    orbit::OpenAiHttpProvider prov(tx, mock_provider_cfg());
    orbit::ResourceManager rm;
    rm.update_memory_snapshot(make_memory_snapshot(4096));
    orbit::InferenceScheduler sched(rm);
    orbit::VisualContextBuffer buf(&rm);
    orbit::MultimodalInferenceAdapter adapter(prov, rm, sched, buf);
    adapter.update_capability(ready_cap("qwen35"));

    orbit::VisualFrame bad_empty;
    bad_empty.label = "empty.png";
    bad_empty.timestamp_ms = 1000;
    bad_empty.encoded_bytes = std::make_shared<std::vector<std::uint8_t>>();

    orbit::VisualFrame bad_corrupt;
    bad_corrupt.label = "corrupt.jpg";
    bad_corrupt.timestamp_ms = 1000;
    bad_corrupt.encoded_bytes =
        std::make_shared<std::vector<std::uint8_t>>(std::vector<std::uint8_t>{0x01, 0x02, 0x03, 0x04});

    std::vector<orbit::VisualFrame> bad_frames = {bad_empty, bad_corrupt};

    orbit::MultimodalPromptConfig strict_cfg;
    strict_cfg.max_frames = 2;
    strict_cfg.allow_text_only_fallback = false;
    const auto strict_res = adapter.infer_interactive(
        "sys", {}, "Describe this", strict_cfg, 2000, nullptr, &bad_frames);
    assert(!strict_res.response.ok);
    assert(strict_res.diagnostics.failed);
    assert(strict_res.diagnostics.preprocessing_status == "validation_failed");
    assert(strict_res.visual_context.frames_rejected == 2);
    assert(tx.chat_count() == 0);

    orbit::MultimodalPromptConfig fb_cfg;
    fb_cfg.max_frames = 2;
    fb_cfg.allow_text_only_fallback = true;
    const auto fb_res = adapter.infer_interactive(
        "sys", {}, "Describe this", fb_cfg, 2000, nullptr, &bad_frames);
    assert(fb_res.response.ok);
    assert(fb_res.visual_context.used_text_only_fallback);
    assert(fb_res.visual_context.frames_attached == 0);
    assert(fb_res.diagnostics.used_text_only_fallback);
    assert(tx.last_chat_request().body.find("text-only fallback") != std::string::npos);
    assert(tx.last_chat_request().body.find("image_url") == std::string::npos);
    pass("Corrupt/empty image rejection (strict mode & honest text-only fallback)");
  }

  // 3. Missing projector (mmproj) handling & downgrade reason refresh.
  {
    MockHttpTransport tx;
    orbit::OpenAiHttpProvider prov(tx, mock_provider_cfg());
    orbit::ResourceManager rm;
    rm.update_memory_snapshot(make_memory_snapshot(4096));
    orbit::InferenceScheduler sched(rm);
    orbit::VisualContextBuffer buf(&rm);
    orbit::MultimodalInferenceAdapter adapter(prov, rm, sched, buf);

    auto cap = ready_cap("qwen35");
    adapter.update_capability(cap);
    assert(adapter.capability().is_vision_ready());

    // Downgrade to missing projector while keeping old "ready" string to verify reason refresh.
    cap.projector_loaded = false;
    cap.projector_id.clear();
    adapter.update_capability(cap);
    assert(!adapter.capability().is_vision_ready());
    assert(adapter.capability().reason.find("mmproj") != std::string::npos);

    const std::vector<orbit::VisualFrame> frames = {make_png_frame("screen.png", 1000)};
    orbit::MultimodalPromptConfig strict_cfg;
    strict_cfg.allow_text_only_fallback = false;
    const auto strict_res = adapter.infer_interactive(
        "sys", {}, "What is on screen?", strict_cfg, 1200, nullptr, &frames);
    assert(!strict_res.response.ok);
    assert(strict_res.response.error.find("mmproj") != std::string::npos);
    assert(strict_res.diagnostics.projector_available == false);

    orbit::MultimodalPromptConfig fb_cfg;
    fb_cfg.allow_text_only_fallback = true;
    const auto fb_res = adapter.infer_interactive(
        "sys", {}, "What is on screen?", fb_cfg, 1200, nullptr, &frames);
    assert(fb_res.response.ok);
    assert(fb_res.visual_context.used_text_only_fallback);
    assert(tx.last_chat_request().body.find("do not describe or claim to see the screen") !=
           std::string::npos);
    pass("Missing mmproj projector detection, reason refresh & honest fallback");
  }

  // 4. Unsupported model architecture handling.
  {
    MockHttpTransport tx;
    orbit::OpenAiHttpProvider prov(tx, mock_provider_cfg());
    orbit::ResourceManager rm;
    rm.update_memory_snapshot(make_memory_snapshot(4096));
    orbit::InferenceScheduler sched(rm);
    orbit::VisualContextBuffer buf(&rm);
    orbit::MultimodalInferenceAdapter adapter(prov, rm, sched, buf);

    auto cap = ready_cap("llama");  // Text-only architecture.
    assert(!orbit::MultimodalCapability::is_architecture_multimodal_candidate("llama"));
    cap.architecture_supported = false;
    adapter.update_capability(cap);
    assert(!adapter.capability().is_vision_ready());
    assert(adapter.capability().reason.find("llama") != std::string::npos);

    const std::vector<orbit::VisualFrame> frames = {make_png_frame("screen.png", 1000)};
    orbit::MultimodalPromptConfig cfg;
    cfg.allow_text_only_fallback = false;
    const auto res = adapter.infer_interactive("sys", {}, "Check", cfg, 1500, nullptr, &frames);
    assert(!res.response.ok);
    assert(res.diagnostics.preprocessing_status == "vision_unavailable");
    assert(res.diagnostics.reason.find("not supported") != std::string::npos);
    pass("Unsupported model architecture rejected cleanly");
  }

  // 5. Stale frame & empty buffer notices (never claim real-time awareness).
  {
    orbit::MultimodalPromptConfig cfg;
    cfg.stale_frame_threshold_ms = 5000;
    const auto empty_sum = orbit::MultimodalInferenceAdapter::build_visual_context_summary(
        {}, 20000, cfg, true, {});
    assert(empty_sum.frames_considered == 0);
    assert(!empty_sum.has_recent_frame);
    assert(empty_sum.context_block.find("no recent frame") != std::string::npos);

    const std::vector<orbit::VisualFrame> stale_frames = {
        make_png_frame("old.png", 1000),
    };
    const auto stale_sum = orbit::MultimodalInferenceAdapter::build_visual_context_summary(
        stale_frames, 20000, cfg, true, {});
    assert(stale_sum.frames_stale == 1);
    assert(!stale_sum.has_recent_frame);
    assert(stale_sum.context_block.find("stale") != std::string::npos);
    assert(stale_sum.context_block.find("Do not claim real-time visual awareness") !=
           std::string::npos);
    pass("Empty-buffer and stale-frame notices suppress false real-time claims");
  }

  // 6. User-request priority preempts active background visual job & cleans up buffers.
  {
    MockHttpTransport tx;
    tx.delay_ms = 250;
    orbit::OpenAiHttpProvider prov(tx, mock_provider_cfg());
    orbit::ResourceManager rm;
    rm.update_memory_snapshot(make_memory_snapshot(4096));
    orbit::InferenceScheduler sched(rm);
    orbit::VisualContextBuffer buf(&rm);
    orbit::MultimodalInferenceAdapter adapter(prov, rm, sched, buf);
    adapter.update_capability(ready_cap("qwen35"));

    auto bg_ticket = sched.try_acquire_background("bg_obs", true);
    assert(bg_ticket.allowed());
    const orbit::VisualFrame frame = make_png_frame("bg.png", 1000);
    orbit::MultimodalPromptConfig cfg;

    orbit::MultimodalInferenceResult bg_res;
    std::thread bg_thread([&]() {
      bg_res = adapter.infer_background("sys", "Observe", frame, bg_ticket.cancel_flag, cfg, 1100);
      sched.release(bg_ticket);
    });

    while (!tx.entered_chat.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    // Interactive request must preempt the active background visual job.
    tx.delay_ms = 0;
    const auto fg_res = adapter.infer_interactive("sys", {}, "Hi ORBIT", cfg, 1200);
    bg_thread.join();

    assert(bg_res.diagnostics.cancelled);
    assert(bg_res.diagnostics.temp_vision_handle_released);
    assert(tx.saw_cancel.load());
    assert(fg_res.response.ok);
    assert(adapter.aggregate_diagnostics().cancelled_requests >= 1);
    assert(rm.snapshot().vision_buffers.active_buffers == 0);
    assert(rm.snapshot().vision_buffers.in_use_bytes == 0);
    pass("Interactive request preempts background visual job and unwinds cleanly");
  }

  // 7. Memory-pressure handling (Elevated caps frames & defers bg; Critical rejects GPU multimodal).
  {
    MockHttpTransport tx;
    orbit::OpenAiHttpProvider prov(tx, mock_provider_cfg());
    orbit::ResourceManager rm;
    orbit::InferenceScheduler sched(rm);
    orbit::VisualContextBuffer buf(&rm);
    orbit::MultimodalInferenceAdapter adapter(prov, rm, sched, buf);
    adapter.update_capability(ready_cap("qwen35"));

    // Elevated pressure (< 1280 MiB direct free): background refused, interactive capped to 1 frame.
    rm.update_memory_snapshot(make_memory_snapshot(900));
    assert(rm.pressure_level() == orbit::PressureLevel::Elevated);

    const std::vector<orbit::VisualFrame> two_frames = {
        make_png_frame("f1.png", 1000, 8, 8, 1),
        make_png_frame("f2.png", 2000, 8, 8, 2),
    };
    orbit::MultimodalPromptConfig cfg;
    cfg.max_frames = 3;

    auto cancel = std::make_shared<std::atomic<bool>>(false);
    const auto bg_elev = adapter.infer_background("sys", "Observe", two_frames[1], cancel, cfg, 2100);
    assert(bg_elev.diagnostics.failed);
    assert(bg_elev.diagnostics.preprocessing_status == "deferred_memory_pressure");
    assert(tx.chat_count() == 0);

    const auto fg_elev = adapter.infer_interactive(
        "sys", {}, "What is this?", cfg, 2100, nullptr, &two_frames);
    assert(fg_elev.response.ok);
    assert(fg_elev.visual_context.frames_attached == 1);

    // Critical pressure (< 512 MiB direct free): interactive multimodal refused cleanly.
    rm.update_memory_snapshot(make_memory_snapshot(300));
    assert(rm.pressure_level() == orbit::PressureLevel::Critical);
    const auto fg_crit = adapter.infer_interactive(
        "sys", {}, "What is this?", cfg, 2200, nullptr, &two_frames);
    assert(!fg_crit.response.ok);
    assert(fg_crit.diagnostics.preprocessing_status == "rejected_critical_pressure");
    assert(rm.snapshot().vision_buffers.active_buffers == 0);
    assert(rm.snapshot().vision_buffers.in_use_bytes == 0);
    pass("Elevated caps interactive frames & defers bg; Critical rejects multimodal");
  }

  // 8. Inference failure & repeated lifecycle cleanup (zero buffer leak + reuse accounting).
  {
    MockHttpTransport tx;
    orbit::OpenAiHttpProvider prov(tx, mock_provider_cfg());
    orbit::ResourceManager rm;
    rm.update_memory_snapshot(make_memory_snapshot(4096));
    orbit::InferenceScheduler sched(rm);
    orbit::VisualContextBuffer buf(&rm);
    orbit::MultimodalInferenceAdapter adapter(prov, rm, sched, buf);
    adapter.update_capability(ready_cap("qwen35"));

    const std::vector<orbit::VisualFrame> frames = {make_png_frame("cycle.png", 1000)};
    orbit::MultimodalPromptConfig cfg;

    // HTTP 500 failure releases ticket and vision buffer handle.
    tx.next_status = 500;
    tx.next_chat_body = R"({"error":{"message":"mock internal error"}})";
    const auto fail_res = adapter.infer_interactive("sys", {}, "Fail?", cfg, 1100, nullptr, &frames);
    assert(!fail_res.response.ok);
    assert(fail_res.diagnostics.failed);
    assert(fail_res.diagnostics.temp_vision_handle_released);
    assert(rm.snapshot().vision_buffers.active_buffers == 0);
    assert(rm.snapshot().vision_buffers.in_use_bytes == 0);

    // Transport error failure also cleans up.
    tx.fail_transport = true;
    const auto tx_fail = adapter.infer_interactive("sys", {}, "Fail2?", cfg, 1100, nullptr, &frames);
    assert(!tx_fail.response.ok);
    assert(tx_fail.diagnostics.temp_vision_handle_released);
    assert(rm.snapshot().vision_buffers.active_buffers == 0);

    // 12 successful cycles: zero leaks and buffer reuse confirmed.
    tx.fail_transport = false;
    tx.next_status = 200;
    tx.next_chat_body = R"({"choices":[{"message":{"content":"ok"}}]})";  // No usage field.
    for (int i = 0; i < 12; ++i) {
      const auto ok_res = adapter.infer_interactive("sys", {}, "Cycle", cfg, 1100 + i, nullptr, &frames);
      assert(ok_res.response.ok);
      assert(!ok_res.diagnostics.usage_reported);  // Honest: never fabricate token counts!
      assert(ok_res.diagnostics.prompt_tokens == 0);
      assert(ok_res.diagnostics.completion_tokens == 0);
      assert(ok_res.diagnostics.temp_vision_handle_released);
      assert(rm.snapshot().vision_buffers.active_buffers == 0);
      assert(rm.snapshot().vision_buffers.in_use_bytes == 0);
    }
    const auto agg = adapter.aggregate_diagnostics();
    assert(agg.multimodal_requests == 14);
    assert(agg.failed_requests == 2);
    assert(agg.total_frames_attached == 14);
    assert(!agg.last_usage_reported);
    pass("Failure cleanup, 12-cycle buffer reuse & honest omitted usage reporting");
  }

  // 9. SSE streaming usage parsing + provider zero-valid-attachments guard.
  {
    MockHttpTransport tx;
    tx.use_sse = true;
    tx.sse_lines = {
        R"(data: {"choices":[{"delta":{"content":"Saw "}}]})",
        R"(data: {"choices":[{"delta":{"content":"a boss."}}]})",
        R"(data: {"choices":[],"usage":{"prompt_tokens":128,"completion_tokens":3}})",
        "data: [DONE]",
    };
    auto cfg = mock_provider_cfg();
    cfg.stream = true;
    orbit::OpenAiHttpProvider prov(tx, cfg);
    orbit::ResourceManager rm;
    rm.update_memory_snapshot(make_memory_snapshot(4096));
    orbit::InferenceScheduler sched(rm);
    orbit::VisualContextBuffer buf(&rm);
    orbit::MultimodalInferenceAdapter adapter(prov, rm, sched, buf);
    adapter.update_capability(ready_cap("qwen3vl"));

    const std::vector<orbit::VisualFrame> frames = {make_png_frame("boss.png", 5000)};
    std::string streamed;
    const auto res = adapter.infer_interactive(
        "sys", {}, "What is that?", orbit::MultimodalPromptConfig{}, 5500,
        [&](const std::string& d) { streamed += d; }, &frames);
    assert(res.response.ok);
    assert(streamed == "Saw a boss.");
    assert(res.diagnostics.usage_reported);
    assert(res.diagnostics.prompt_tokens == 128);
    assert(res.diagnostics.completion_tokens == 3);

    // Direct provider guard rejects multimodal request when zero valid JPEG/PNG attachments survive.
    orbit::InferenceRequest bad_req;
    orbit::ChatMessage um;
    um.role = orbit::MessageRole::User;
    um.content = "hi";
    bad_req.messages.push_back(std::move(um));
    orbit::ImageAttachment bad_att;
    bad_att.mime_type = "image/webp";  // Unsupported MIME.
    bad_att.encoded_bytes = std::make_shared<std::vector<std::uint8_t>>(std::vector<std::uint8_t>{1, 2, 3});
    bad_req.images.push_back(std::move(bad_att));
    const auto rejected = prov.complete(bad_req);
    assert(!rejected.ok);
    pass("SSE usage token parsing & provider zero-valid-attachment guard");
  }

  // 10. Diagnostics report labels budgeted fields explicitly and contains no image bytes.
  {
    MockHttpTransport tx;
    orbit::OpenAiHttpProvider prov(tx, mock_provider_cfg());
    orbit::ResourceManager rm;
    orbit::ModelBudget budget;
    budget.active = true;
    budget.model_label = "Qwen3.5-9B-Q4_K_M.gguf";
    budget.weights_bytes = 5680ull * 1024ull * 1024ull;
    budget.mmproj_bytes = 880ull * 1024ull * 1024ull;
    budget.image_buffer_bytes = 8ull * 1024ull * 1024ull;
    budget.temp_inference_bytes = 16ull * 1024ull * 1024ull;
    budget.background_observation_bytes = 8ull * 1024ull * 1024ull;
    rm.set_model_budget(budget);
    assert(rm.snapshot().budget.total_planned_bytes() ==
           budget.weights_bytes + budget.mmproj_bytes + budget.image_buffer_bytes +
               budget.temp_inference_bytes + budget.background_observation_bytes);
    const std::string rm_diag = rm.diagnostics_report();
    assert(rm_diag.find("(budgeted)") != std::string::npos);

    orbit::InferenceScheduler sched(rm);
    orbit::VisualContextBuffer buf(&rm);
    orbit::MultimodalInferenceAdapter adapter(prov, rm, sched, buf);
    adapter.update_capability(ready_cap("qwen35"));
    const std::string report = adapter.diagnostics_report();
    assert(report.find("vision_model_available: yes") != std::string::npos);
    assert(report.find("projector_available: yes") != std::string::npos);
    assert(report.find("mmproj-mock-F16.gguf") != std::string::npos);
    assert(report.find("(budgeted)") != std::string::npos);
    assert(report.find("data:image/") == std::string::npos);
    assert(report.find("/data/ORBIT/models/") == std::string::npos);
    pass("ResourceManager & adapter diagnostics distinguish budgeted values cleanly");
  }

  std::cout << "All " << g_passed << " ORBIT Phase 2.4D multimodal adapter tests passed!\n";
  return 0;
}
