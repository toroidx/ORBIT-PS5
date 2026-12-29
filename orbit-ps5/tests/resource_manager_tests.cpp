// Host unit tests for ORBIT's central portable C++17 ResourceManager.
//
// Verifies honest unmeasured defaults, pressure hysteresis, KV context clamping,
// single-slot inference scheduling, pressure-based rejection, vision buffer reuse
// and purge, cleanup callbacks, and PS5 LoadExec safe unload planning.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>

#include "core/resource_manager.hpp"

namespace {

constexpr std::uint64_t MiB(std::uint64_t n) { return n * 1024ull * 1024ull; }
constexpr std::uint64_t GiB(std::uint64_t n) { return n * 1024ull * 1024ull * 1024ull; }

int passed = 0;

void pass(const char* name) {
  ++passed;
  std::cout << "[PASS] " << name << "\n";
}

void test_unmeasured_defaults_never_claim_normal() {
  orbit::ResourceManager rm;
  assert(rm.pressure_level() == orbit::PressureLevel::Unknown);
  const auto diag = rm.diagnostics_report();
  assert(diag.find("pressure_level: unknown") != std::string::npos);
  assert(diag.find("direct_pool_free: unmeasured") != std::string::npos);
  assert(diag.find("vulkan_allocated: unmeasured") != std::string::npos);

  // Flexible-only measurement with healthy free bytes must NOT claim Normal
  // when direct_pool_free has not been measured.
  orbit::MemorySnapshot flex_only;
  flex_only.flexible_total = orbit::MeasuredBytes::from_measured(MiB(256));
  flex_only.flexible_free = orbit::MeasuredBytes::from_measured(MiB(120));
  assert(rm.update_memory_snapshot(flex_only) == orbit::PressureLevel::Unknown);

  // Flexible-only critical free bytes MUST still escalate to Critical.
  flex_only.flexible_free = orbit::MeasuredBytes::from_measured(MiB(12));
  assert(rm.update_memory_snapshot(flex_only) == orbit::PressureLevel::Critical);
  pass("unmeasured defaults never claim normal");
}

void test_pressure_transitions_and_hysteresis() {
  orbit::ResourceManager rm;
  orbit::MemorySnapshot snap;
  snap.direct_pool_total = orbit::MeasuredBytes::from_measured(GiB(12));
  snap.flexible_total = orbit::MeasuredBytes::from_measured(MiB(256));
  snap.flexible_free = orbit::MeasuredBytes::from_measured(MiB(140));

  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(2048));
  assert(rm.update_memory_snapshot(snap) == orbit::PressureLevel::Normal);

  // Drop below 1280 MiB -> Elevated.
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(1100));
  assert(rm.update_memory_snapshot(snap) == orbit::PressureLevel::Elevated);

  // Recover to 1350 MiB (still below 1280 + 128 = 1408 MiB hysteresis) -> stays Elevated.
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(1350));
  assert(rm.update_memory_snapshot(snap) == orbit::PressureLevel::Elevated);

  // Recover above 1408 MiB -> returns to Normal.
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(1500));
  assert(rm.update_memory_snapshot(snap) == orbit::PressureLevel::Normal);

  // Drop below 512 MiB -> Critical.
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(400));
  assert(rm.update_memory_snapshot(snap) == orbit::PressureLevel::Critical);

  // Recover to 600 MiB (< 512 + 128 = 640 MiB) -> stays Critical.
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(600));
  assert(rm.update_memory_snapshot(snap) == orbit::PressureLevel::Critical);

  // Recover to 700 MiB (>= 640, < 1280) -> steps down to Elevated.
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(700));
  assert(rm.update_memory_snapshot(snap) == orbit::PressureLevel::Elevated);
  pass("pressure transitions and hysteresis");
}

void test_kv_context_clamping() {
  orbit::ResourceManager rm;
  assert(rm.recommended_ctx_limit(131072) == 65536);
  assert(rm.recommended_ctx_limit(16384) == 16384);

  orbit::MemorySnapshot snap;
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(900));  // Elevated
  rm.update_memory_snapshot(snap);
  assert(rm.recommended_ctx_limit(65536) == 32768);

  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(300));  // Critical
  rm.update_memory_snapshot(snap);
  assert(rm.recommended_ctx_limit(32768) == 4096);
  assert(rm.recommended_ctx_limit(0) == 4096);
  pass("kv context clamping by pressure");
}

void test_scheduler_exclusivity_and_pressure_rejection() {
  orbit::ResourceManager rm;
  int cleanup_calls = 0;
  rm.register_cleanup_callback("test_trim", [&](orbit::PressureLevel, const std::string&) {
    ++cleanup_calls;
    return std::uint64_t{0};
  });

  orbit::MemorySnapshot snap;
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(2048));
  rm.update_memory_snapshot(snap);

  auto t1 = rm.try_acquire_inference(orbit::InferencePriority::Interactive, true, "turn1");
  assert(t1.allowed());

  auto t2 = rm.try_acquire_inference(orbit::InferencePriority::Interactive, true, "turn2");
  assert(!t2.allowed());
  assert(t2.decision == orbit::SchedulerDecision::RejectedBusy);

  rm.release_inference(t1.id);

  // Elevated pressure defers Background but allows Interactive.
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(1000));
  rm.update_memory_snapshot(snap);
  auto bg = rm.try_acquire_inference(orbit::InferencePriority::Background, true, "bg");
  assert(!bg.allowed());
  assert(bg.decision == orbit::SchedulerDecision::RejectedMemoryPressure);
  auto fg = rm.try_acquire_inference(orbit::InferencePriority::Interactive, true, "fg");
  assert(fg.allowed());
  rm.release_inference(fg.id);

  // Critical pressure refuses GPU inference and triggers cleanup.
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(256));
  rm.update_memory_snapshot(snap);
  const int before = cleanup_calls;
  auto blocked = rm.try_acquire_inference(orbit::InferencePriority::Interactive, true, "blocked");
  assert(!blocked.allowed());
  assert(blocked.decision == orbit::SchedulerDecision::RejectedMemoryPressure);
  assert(cleanup_calls == before + 1);

  // Non-GPU offline fallback is still allowed under Critical pressure.
  auto offline = rm.try_acquire_inference(orbit::InferencePriority::Interactive, false, "offline");
  assert(offline.allowed());
  rm.release_inference(offline.id);

  const auto st = rm.snapshot().scheduler;
  assert(st.admitted_count == 3);
  assert(st.completed_count == 3);
  assert(st.rejected_busy_count == 1);
  assert(st.rejected_pressure_count == 2);
  pass("scheduler exclusivity and pressure rejection");
}

void test_vision_buffer_reuse_and_purge() {
  orbit::ResourceManager rm;
  orbit::MemorySnapshot snap;
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(2048));
  rm.update_memory_snapshot(snap);

  bool reused = true;
  const auto h1 = rm.acquire_vision_buffer(MiB(8), reused);
  assert(h1 != 0 && !reused);
  assert(rm.release_vision_buffer(h1));

  // Normal pressure keeps idle buffer for reuse.
  const auto h2 = rm.acquire_vision_buffer(MiB(4), reused);
  assert(h2 == h1 && reused);
  assert(rm.release_vision_buffer(h2));

  auto stats = rm.snapshot().vision_buffers;
  assert(stats.alloc_count == 1);
  assert(stats.reuse_hits == 1);
  assert(stats.idle_bytes == MiB(8));

  // Escalating to Elevated automatically purges idle vision buffers.
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(1000));
  rm.update_memory_snapshot(snap);
  stats = rm.snapshot().vision_buffers;
  assert(stats.idle_bytes == 0);
  assert(stats.purge_count == 1);
  pass("vision buffer reuse and pressure purge");
}

void test_safe_unload_plan_and_budget_diagnostics() {
  orbit::ResourceManager rm(orbit::UnloadStrategy::RestartProcessLoadExec);
  orbit::ModelBudget budget;
  budget.model_label = "Qwen3.8-27B-UD-Q2_K_XL";
  budget.weights_bytes = 9828981664ull;
  budget.kv_bytes = MiB(800);
  budget.state_bytes = MiB(256);
  budget.reserve_bytes = MiB(1024);
  budget.ui_overhead_bytes = MiB(358);
  budget.ctx_tokens = 65536;
  budget.ubatch = 256;
  budget.kv_type = "q4_0";
  budget.mtp_enabled = false;
  rm.set_model_budget(budget);

  const auto plan = rm.request_safe_unload("switch_model");
  assert(plan.strategy == orbit::UnloadStrategy::RestartProcessLoadExec);
  assert(plan.requires_process_restart);
  assert(plan.recommended_action.find("sceSystemServiceLoadExec") != std::string::npos);
  assert(rm.is_unload_pending());

  auto blocked = rm.try_acquire_inference(orbit::InferencePriority::Interactive, true, "post_unload");
  assert(!blocked.allowed());
  assert(blocked.decision == orbit::SchedulerDecision::RejectedUnloadPending);

  const auto diag = rm.diagnostics_report();
  assert(diag.find("model_budget_weights: 9.15 GiB (budgeted)") != std::string::npos);
  assert(diag.find("direct_pool_free: unmeasured") != std::string::npos);
  pass("safe unload plan and budgeted vs measured diagnostics");
}

void test_cleanup_callback_reentrancy() {
  orbit::ResourceManager rm;
  bool reentered = false;
  rm.register_cleanup_callback("reentrant_observer", [&](orbit::PressureLevel lvl, const std::string&) {
    const auto snap = rm.snapshot();
    assert(snap.pressure == lvl);
    assert(rm.pressure_level() == lvl);
    reentered = true;
    return std::uint64_t{0};
  });

  orbit::MemorySnapshot mem;
  mem.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(256));  // Critical -> triggers cleanup
  assert(rm.update_memory_snapshot(mem) == orbit::PressureLevel::Critical);
  assert(reentered);
  pass("cleanup callback reentrancy (no deadlock)");

  int old_calls = 0;
  int new_calls = 0;
  rm.register_cleanup_callback("replaceable_hook", [&](orbit::PressureLevel, const std::string&) {
    ++old_calls;
    return std::uint64_t{0};
  });
  rm.register_cleanup_callback("replaceable_hook", [&](orbit::PressureLevel, const std::string&) {
    ++new_calls;
    return std::uint64_t{0};
  });
  (void)rm.run_cleanup("verify_replace");
  assert(old_calls == 0);
  assert(new_calls == 1);
  pass("cleanup callback replacement by name");
}

}  // namespace

int main() {
  test_unmeasured_defaults_never_claim_normal();
  test_pressure_transitions_and_hysteresis();
  test_kv_context_clamping();
  test_scheduler_exclusivity_and_pressure_rejection();
  test_vision_buffer_reuse_and_purge();
  test_safe_unload_plan_and_budget_diagnostics();
  test_cleanup_callback_reentrancy();
  std::cout << "All " << passed << " resource manager tests passed.\n";
  return 0;
}
