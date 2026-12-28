// ORBIT Phase 2.4C — Observation Controller & Background Observation tests.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/inference_scheduler.hpp"
#include "core/observation_controller.hpp"
#include "core/resource_manager.hpp"
#include "core/visual_input.hpp"

namespace {

using orbit::InferenceScheduler;
using orbit::MemorySnapshot;
using orbit::ObservationConfig;
using orbit::ObservationController;
using orbit::ObservationState;
using orbit::PressureLevel;
using orbit::ResourceManager;
using orbit::VisualContextBuffer;
using orbit::VisualContextConfig;
using orbit::VisualFrame;
using orbit::VisualSource;

std::int64_t epoch_now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

VisualFrame make_frame(std::uint64_t id,
                       std::uint8_t fill_byte,
                       std::size_t size = 1024,
                       std::uint32_t w = 640,
                       std::uint32_t h = 360) {
  VisualFrame f;
  f.id = id;
  f.source = VisualSource::LanUpload;
  f.timestamp_ms = epoch_now_ms();
  f.label = "frame_" + std::to_string(id) + ".png";
  f.metadata.format = orbit::ImageFormat::Png;
  f.metadata.width = w;
  f.metadata.height = h;
  f.metadata.size_bytes = size;
  f.metadata.mime_type = "image/png";
  f.metadata.extension = ".png";
  auto bytes = std::make_shared<std::vector<std::uint8_t>>(size, fill_byte);
  f.encoded_bytes = std::move(bytes);
  return f;
}

template <typename Pred>
bool wait_until(Pred pred, int timeout_ms = 2000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return pred();
}

void set_memory_pressure(ResourceManager& rm, std::uint64_t free_direct_mib,
                         std::uint64_t free_flex_mib = 128) {
  MemorySnapshot snap;
  snap.direct_pool_total = orbit::MeasuredBytes::from_measured(12ull << 30);
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(free_direct_mib << 20);
  snap.flexible_total = orbit::MeasuredBytes::from_measured(256ull << 20);
  snap.flexible_free = orbit::MeasuredBytes::from_measured(free_flex_mib << 20);
  snap.source = "host-test";
  rm.update_memory_snapshot(snap);
}

void test_state_transitions_and_lifecycle() {
  ResourceManager rm;
  set_memory_pressure(rm, 4096);
  InferenceScheduler sched(rm);
  VisualContextBuffer buf(&rm);
  ObservationConfig cfg;
  cfg.sample_interval_ms = 100;
  cfg.requires_gpu_slot = false;
  ObservationController ctrl(rm, sched, buf, cfg);

  assert(ctrl.state() == ObservationState::Disabled);
  assert(std::string(orbit::to_string(ObservationState::MemoryLimited)) == "Memory Limited");

  // Starting without source or vision model must report Unavailable honestly.
  std::string reason;
  assert(!ctrl.start(&reason));
  assert(ctrl.state() == ObservationState::Unavailable);

  // Supplying source without vision model still stays Unavailable.
  ctrl.set_source_available(true);
  assert(ctrl.state() == ObservationState::Unavailable);

  // Enabling vision model transitions automatically to Observing.
  ctrl.set_vision_ready(true);
  assert(ctrl.state() == ObservationState::Observing);

  // Pause & Resume transitions.
  ctrl.pause();
  assert(ctrl.state() == ObservationState::Paused);
  std::string rej;
  assert(!ctrl.notify_frame_received(make_frame(1, 0x10), &rej));
  const auto st_paused = ctrl.stats();
  assert(st_paused.frames_received == 1);
  assert(st_paused.frames_processed == 0);  // Never conflate received vs processed!
  assert(st_paused.frames_rejected == 1);

  assert(ctrl.resume(&reason));
  assert(ctrl.state() == ObservationState::Observing);

  // Stop transitions to Disabled, releases buffer, and prevents resume until start().
  assert(ctrl.notify_frame_received(make_frame(2, 0x20)));
  ctrl.stop();
  assert(ctrl.state() == ObservationState::Disabled);
  assert(buf.stats().frame_count == 0);
  assert(buf.stats().total_bytes == 0);
  assert(!ctrl.resume(&reason));
  std::cout << "  [PASS] test_state_transitions_and_lifecycle\n";
}

void test_deduplication_scene_changes_and_eviction() {
  ResourceManager rm;
  set_memory_pressure(rm, 4096);
  InferenceScheduler sched(rm);
  VisualContextConfig bcfg;
  bcfg.max_frames = 3;
  bcfg.max_total_bytes = 8192;
  VisualContextBuffer buf(&rm, bcfg);
  ObservationConfig cfg;
  cfg.sample_interval_ms = 100;
  cfg.scene_change_threshold = 0.08f;
  cfg.max_event_candidates = 3;
  cfg.requires_gpu_slot = false;
  ObservationController ctrl(rm, sched, buf, cfg);
  ctrl.set_source_available(true);
  ctrl.set_vision_ready(true);

  std::atomic<int> analyzed{0};
  ctrl.set_analyze_callback([&](const VisualFrame&, const std::shared_ptr<std::atomic<bool>>&,
                                std::string& summary, std::string&) {
    ++analyzed;
    summary = "checked";
    return true;
  });
  assert(ctrl.start());

  // Send 1 frame + 2 identical duplicates: duplicates must not trigger re-analysis.
  assert(ctrl.notify_frame_received(make_frame(1, 0x10, 512)));
  assert(!ctrl.notify_frame_received(make_frame(2, 0x10, 512)));
  assert(!ctrl.notify_frame_received(make_frame(3, 0x10, 512)));

  assert(wait_until([&]() { return ctrl.stats().frames_processed >= 1; }));
  std::this_thread::sleep_for(std::chrono::milliseconds(150));

  auto st = ctrl.stats();
  assert(st.frames_received == 3);
  assert(st.frames_deduplicated == 2);
  assert(st.frames_processed == 1);
  assert(analyzed.load() == 1);
  assert(st.last_received_timestamp_ms > 0);
  assert(st.last_processed_timestamp_ms > 0);

  // Send 4 distinct scenes: triggers scene-change event candidates (capped at 3)
  // and rolling-buffer eviction (capped at 3 frames).
  assert(ctrl.notify_frame_received(make_frame(4, 0x55, 512)));
  assert(ctrl.notify_frame_received(make_frame(5, 0xAA, 512)));
  assert(ctrl.notify_frame_received(make_frame(6, 0xF0, 512)));
  assert(ctrl.notify_frame_received(make_frame(7, 0x05, 512)));

  st = ctrl.stats();
  assert(st.scene_changes_detected == 4);
  assert(st.event_candidates_count == 3);  // Bounded at max_event_candidates.
  assert(buf.stats().frame_count == 3);    // Bounded eviction.
  assert(buf.stats().evicted_count >= 2);

  const auto events = ctrl.recent_events(10);
  assert(events.size() == 3);
  for (const auto& ev : events) {
    assert(ev.kind == "scene_change_signal");
    assert(!ev.semantic_verified);  // Honest: never claimed as semantic gameplay event.
    assert(ev.change_score >= 0.08f);
  }
  ctrl.stop();
  std::cout << "  [PASS] test_deduplication_scene_changes_and_eviction\n";
}

void test_user_priority_and_background_cancellation() {
  ResourceManager rm;
  set_memory_pressure(rm, 4096);
  orbit::ModelBudget budget;
  budget.active = true;
  budget.model_label = "test-vl";
  budget.weights_bytes = 2ull << 30;
  rm.set_model_budget(budget);
  InferenceScheduler sched(rm);
  VisualContextBuffer buf(&rm);
  ObservationConfig cfg;
  cfg.sample_interval_ms = 100;
  cfg.requires_gpu_slot = true;
  ObservationController ctrl(rm, sched, buf, cfg);
  ctrl.set_source_available(true);
  ctrl.set_vision_ready(true);

  std::mutex m;
  std::condition_variable entered_cv;
  bool bg_entered = false;
  std::atomic<bool> bg_saw_cancel{false};

  ctrl.set_analyze_callback([&](const VisualFrame&,
                                const std::shared_ptr<std::atomic<bool>>& cancel_flag,
                                std::string&, std::string& err) {
    {
      std::lock_guard<std::mutex> lk(m);
      bg_entered = true;
    }
    entered_cv.notify_all();
    while (!cancel_flag->load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    bg_saw_cancel.store(true);
    err = "cancelled";
    return false;
  });

  assert(ctrl.start());
  assert(ctrl.notify_frame_received(make_frame(1, 0x33, 512)));
  {
    std::unique_lock<std::mutex> lk(m);
    assert(entered_cv.wait_for(lk, std::chrono::seconds(2), [&]() { return bg_entered; }));
  }
  assert(ctrl.state() == ObservationState::Processing);

  // Interactive user request MUST preempt background observation and acquire slot.
  auto user_ticket = sched.acquire_interactive("user_question", true, 2000);
  assert(user_ticket.allowed());
  assert(bg_saw_cancel.load());
  assert(sched.stats().interactive_preemptions >= 1);
  sched.release(user_ticket);

  assert(wait_until([&]() { return ctrl.stats().frames_cancelled >= 1; }));
  const auto st = ctrl.stats();
  assert(st.frames_processed == 0);  // Cancelled job must NOT count as processed!

  // Verify structured diagnostic captured user_preemption without secrets/bytes.
  bool saw_preempt_diag = false;
  for (const auto& d : ctrl.recent_diagnostics(64)) {
    if (d.category == "user_preemption") saw_preempt_diag = true;
  }
  assert(saw_preempt_diag);

  ctrl.stop();
  std::cout << "  [PASS] test_user_priority_and_background_cancellation\n";
}

void test_memory_pressure_degradation() {
  ResourceManager rm;
  set_memory_pressure(rm, 4096);
  InferenceScheduler sched(rm);
  VisualContextBuffer buf(&rm);
  ObservationConfig cfg;
  cfg.sample_interval_ms = 500;
  cfg.elevated_interval_multiplier = 2;
  cfg.requires_gpu_slot = false;
  ObservationController ctrl(rm, sched, buf, cfg);
  ctrl.set_source_available(true);
  ctrl.set_vision_ready(true);
  assert(ctrl.start());

  assert(ctrl.effective_sample_interval_ms() == 500);
  assert(ctrl.notify_frame_received(make_frame(1, 0x11, 512)));
  assert(ctrl.notify_frame_received(make_frame(2, 0x44, 512)));
  assert(ctrl.notify_frame_received(make_frame(3, 0x77, 512)));
  assert(buf.stats().frame_count == 3);

  // Elevated pressure reduces sampling rate (500ms -> 1000ms) and buffer cap (4 -> 2).
  set_memory_pressure(rm, 900, 36);
  ctrl.on_pressure_level(rm.pressure_level());
  assert(ctrl.effective_sample_interval_ms() == 1000);
  assert(ctrl.stats().elevated_pressure);
  assert(buf.stats().frame_count <= 2);

  // Critical pressure suspends background observation and releases ALL buffers.
  set_memory_pressure(rm, 256, 12);
  ctrl.on_pressure_level(rm.pressure_level());
  assert(ctrl.state() == ObservationState::MemoryLimited);
  assert(ctrl.stats().memory_limited);
  assert(buf.stats().frame_count == 0);
  assert(buf.stats().total_bytes == 0);
  assert(!ctrl.notify_frame_received(make_frame(4, 0xAA, 512)));

  // Recovering memory returns cleanly to Observing.
  set_memory_pressure(rm, 4096, 128);
  ctrl.on_pressure_level(rm.pressure_level());
  assert(ctrl.state() == ObservationState::Observing);
  assert(ctrl.effective_sample_interval_ms() == 500);
  assert(!ctrl.stats().memory_limited);

  ctrl.stop();
  std::cout << "  [PASS] test_memory_pressure_degradation\n";
}

void test_shutdown_during_active_processing_and_repeated_cycles() {
  ResourceManager rm;
  set_memory_pressure(rm, 4096);
  InferenceScheduler sched(rm);
  VisualContextBuffer buf(&rm);
  ObservationConfig cfg;
  cfg.sample_interval_ms = 100;
  cfg.requires_gpu_slot = false;
  ObservationController ctrl(rm, sched, buf, cfg);
  ctrl.set_source_available(true);
  ctrl.set_vision_ready(true);

  std::atomic<bool> started_work{false};
  ctrl.set_analyze_callback([&](const VisualFrame&,
                                const std::shared_ptr<std::atomic<bool>>& cancel_flag,
                                std::string&, std::string&) {
    started_work.store(true);
    while (!cancel_flag->load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  });

  // Stop while actively processing must cancel cleanly with zero deadlock.
  assert(ctrl.start());
  assert(ctrl.notify_frame_received(make_frame(1, 0x55, 256)));
  assert(wait_until([&]() { return started_work.load(); }));
  ctrl.stop();
  assert(ctrl.state() == ObservationState::Disabled);
  assert(buf.stats().total_bytes == 0);

  // Repeated start/stop cycles must stay healthy and leak zero buffer bytes.
  ctrl.set_analyze_callback([](const VisualFrame&, const std::shared_ptr<std::atomic<bool>>&,
                               std::string& s, std::string&) {
    s = "ok";
    return true;
  });
  for (int i = 0; i < 10; ++i) {
    assert(ctrl.start());
    assert(ctrl.notify_frame_received(make_frame(static_cast<std::uint64_t>(10 + i),
                                                 static_cast<std::uint8_t>(i * 19 + 7), 256)));
    ctrl.stop();
    assert(ctrl.state() == ObservationState::Disabled);
    assert(buf.stats().frame_count == 0);
    assert(buf.stats().total_bytes == 0);
  }
  assert(rm.snapshot().vision_buffers.in_use_bytes == 0);
  std::cout << "  [PASS] test_shutdown_during_active_processing_and_repeated_cycles\n";
}

void test_diagnostics_never_leak_tokens_or_payload_bytes() {
  ResourceManager rm;
  set_memory_pressure(rm, 4096);
  InferenceScheduler sched(rm);
  VisualContextBuffer buf(&rm);
  ObservationConfig cfg;
  cfg.sample_interval_ms = 100;
  cfg.requires_gpu_slot = false;
  ObservationController ctrl(rm, sched, buf, cfg);
  ctrl.set_source_available(true);
  ctrl.set_vision_ready(true);

  std::vector<std::string> forwarded;
  ctrl.set_log_callback([&](const std::string& cat, const std::string& msg) {
    forwarded.push_back(cat + ":" + msg);
  });

  // Construct payload containing a sentinel secret marker; diagnostics must never echo bytes.
  const std::string sentinel = "SECRET_FRAME_PAYLOAD_SHOULD_NEVER_BE_LOGGED";
  auto frame = make_frame(42, 0x00, 128);
  auto bytes = std::make_shared<std::vector<std::uint8_t>>(sentinel.begin(), sentinel.end());
  frame.encoded_bytes = std::move(bytes);
  frame.metadata.size_bytes = sentinel.size();

  assert(ctrl.start());
  assert(ctrl.notify_frame_received(std::move(frame)));
  ctrl.stop();

  const auto diags = ctrl.recent_diagnostics(64);
  assert(!diags.empty());
  for (const auto& d : diags) {
    assert(d.message.find(sentinel) == std::string::npos);
    assert(d.message.find("Authorization") == std::string::npos);
    assert(d.message.find("Bearer ") == std::string::npos);
  }
  for (const auto& line : forwarded) {
    assert(line.find(sentinel) == std::string::npos);
  }
  std::cout << "  [PASS] test_diagnostics_never_leak_tokens_or_payload_bytes\n";
}

}  // namespace

int main() {
  std::cout << "Running ORBIT Phase 2.4C observation controller tests...\n";
  test_state_transitions_and_lifecycle();
  test_deduplication_scene_changes_and_eviction();
  test_user_priority_and_background_cancellation();
  test_memory_pressure_degradation();
  test_shutdown_during_active_processing_and_repeated_cycles();
  test_diagnostics_never_leak_tokens_or_payload_bytes();
  std::cout << "All 6 Phase 2.4C observation controller test groups passed.\n";
  return 0;
}
