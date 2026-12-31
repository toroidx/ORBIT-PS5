// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/resource_manager.hpp"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace orbit {

namespace {

std::string format_bytes(const MeasuredBytes& m) {
  if (!m.measured) {
    return "unmeasured";
  }
  char buf[64];
  constexpr double kMiB = 1024.0 * 1024.0;
  constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
  if (m.bytes >= 1024ull * 1024ull * 1024ull) {
    std::snprintf(buf, sizeof(buf), "%.2f GiB (measured)", static_cast<double>(m.bytes) / kGiB);
  } else {
    std::snprintf(buf, sizeof(buf), "%.1f MiB (measured)", static_cast<double>(m.bytes) / kMiB);
  }
  return buf;
}

std::string format_budget_bytes(std::uint64_t bytes) {
  char buf[64];
  constexpr double kMiB = 1024.0 * 1024.0;
  constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
  if (bytes >= 1024ull * 1024ull * 1024ull) {
    std::snprintf(buf, sizeof(buf), "%.2f GiB (budgeted)", static_cast<double>(bytes) / kGiB);
  } else {
    std::snprintf(buf, sizeof(buf), "%.1f MiB (budgeted)", static_cast<double>(bytes) / kMiB);
  }
  return buf;
}

std::uint64_t saturating_add(std::uint64_t a, std::uint64_t b) {
  const std::uint64_t max_u64 = ~std::uint64_t{0};
  return (a > max_u64 - b) ? max_u64 : (a + b);
}

}  // namespace

const char* to_string(PressureLevel level) {
  switch (level) {
    case PressureLevel::Unknown:  return "unknown";
    case PressureLevel::Normal:   return "normal";
    case PressureLevel::Elevated: return "elevated";
    case PressureLevel::Critical: return "critical";
  }
  return "unknown";
}

const char* to_string(SchedulerDecision decision) {
  switch (decision) {
    case SchedulerDecision::Allowed:                return "allowed";
    case SchedulerDecision::RejectedBusy:           return "rejected_busy";
    case SchedulerDecision::RejectedMemoryPressure: return "rejected_memory_pressure";
    case SchedulerDecision::RejectedUnloadPending:  return "rejected_unload_pending";
  }
  return "unknown";
}

const char* to_string(UnloadStrategy strategy) {
  switch (strategy) {
    case UnloadStrategy::InProcess:              return "in_process";
    case UnloadStrategy::RestartProcessLoadExec: return "restart_process_loadexec";
  }
  return "restart_process_loadexec";
}

ResourceManager::ResourceManager(UnloadStrategy default_unload_strategy)
    : unload_strategy_(default_unload_strategy) {}

void ResourceManager::set_thresholds(const PressureThresholds& thresholds) {
  std::lock_guard<std::mutex> lock(mutex_);
  thresholds_ = thresholds;
  pressure_ = evaluate_pressure_locked(memory_, pressure_);
}

PressureThresholds ResourceManager::thresholds() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return thresholds_;
}

void ResourceManager::set_kv_policy(const KvPolicy& policy) {
  std::lock_guard<std::mutex> lock(mutex_);
  kv_policy_ = policy;
}

KvPolicy ResourceManager::kv_policy() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return kv_policy_;
}

void ResourceManager::set_unload_strategy(UnloadStrategy strategy) {
  std::lock_guard<std::mutex> lock(mutex_);
  unload_strategy_ = strategy;
}

UnloadStrategy ResourceManager::unload_strategy() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return unload_strategy_;
}

PressureLevel ResourceManager::evaluate_pressure_locked(const MemorySnapshot& mem,
                                                        PressureLevel prev) const {
  if (!mem.direct_pool_free.measured && !mem.flexible_free.measured) {
    return PressureLevel::Unknown;
  }

  auto eval_axis = [](const MeasuredBytes& free_m,
                      std::uint64_t elevated_at,
                      std::uint64_t critical_at,
                      std::uint64_t hyst,
                      PressureLevel prior) -> PressureLevel {
    if (!free_m.measured) {
      return PressureLevel::Unknown;
    }
    const std::uint64_t v = free_m.bytes;
    if (v < critical_at) {
      return PressureLevel::Critical;
    }
    if (prior == PressureLevel::Critical && v < saturating_add(critical_at, hyst)) {
      return PressureLevel::Critical;
    }
    if (v < elevated_at) {
      return PressureLevel::Elevated;
    }
    if (prior == PressureLevel::Elevated && v < saturating_add(elevated_at, hyst)) {
      return PressureLevel::Elevated;
    }
    return PressureLevel::Normal;
  };

  const PressureLevel direct_lvl = eval_axis(mem.direct_pool_free,
                                             thresholds_.elevated_direct_free_bytes,
                                             thresholds_.critical_direct_free_bytes,
                                             thresholds_.direct_hysteresis_bytes,
                                             prev);
  const PressureLevel flex_lvl = eval_axis(mem.flexible_free,
                                           thresholds_.elevated_flexible_free_bytes,
                                           thresholds_.critical_flexible_free_bytes,
                                           thresholds_.flexible_hysteresis_bytes,
                                           prev);

  auto rank = [](PressureLevel lvl) -> int {
    switch (lvl) {
      case PressureLevel::Unknown:  return 0;
      case PressureLevel::Normal:   return 1;
      case PressureLevel::Elevated: return 2;
      case PressureLevel::Critical: return 3;
    }
    return 0;
  };

  // Never report Normal unless direct_pool_free is measured; flexible-only
  // snapshots can still escalate to Elevated or Critical.
  const PressureLevel worst = (rank(direct_lvl) >= rank(flex_lvl)) ? direct_lvl : flex_lvl;
  if (worst == PressureLevel::Normal && !mem.direct_pool_free.measured) {
    return PressureLevel::Unknown;
  }
  return worst;
}

PressureLevel ResourceManager::update_memory_snapshot(const MemorySnapshot& snapshot) {
  std::vector<CleanupRegistration> pending;
  PressureLevel result = PressureLevel::Unknown;
  std::string cleanup_reason;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const PressureLevel prev = pressure_;
    memory_ = snapshot;
    pressure_ = evaluate_pressure_locked(memory_, prev);
    result = pressure_;
    if ((pressure_ == PressureLevel::Elevated || pressure_ == PressureLevel::Critical) &&
        pressure_ != prev) {
      cleanup_reason = pressure_ == PressureLevel::Critical
                           ? "critical_memory_pressure"
                           : "elevated_memory_pressure";
      pending = prepare_cleanup_locked(cleanup_reason, result);
    }
  }
  if (!cleanup_reason.empty()) {
    (void)invoke_cleanups_unlocked(pending, result, cleanup_reason);
  }
  return result;
}

void ResourceManager::set_model_budget(const ModelBudget& budget) {
  std::lock_guard<std::mutex> lock(mutex_);
  budget_ = budget;
  budget_.active = true;
}

void ResourceManager::clear_model_budget() {
  std::lock_guard<std::mutex> lock(mutex_);
  budget_ = ModelBudget{};
}

void ResourceManager::set_voice_stt_budget_bytes(std::uint64_t bytes) {
  std::lock_guard<std::mutex> lock(mutex_);
  budget_.voice_stt_model_bytes = bytes;
}

void ResourceManager::set_voice_tts_budget_bytes(std::uint64_t bytes) {
  std::lock_guard<std::mutex> lock(mutex_);
  budget_.voice_tts_model_bytes = bytes;
}

std::uint32_t ResourceManager::recommended_ctx_limit(std::uint32_t requested_ctx) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::uint32_t cap = kv_policy_.max_ctx_tokens;
  if (pressure_ == PressureLevel::Elevated) {
    cap = std::min(cap, kv_policy_.elevated_ctx_cap);
  } else if (pressure_ == PressureLevel::Critical) {
    cap = std::min(cap, kv_policy_.critical_ctx_cap);
  }
  if (requested_ctx == 0) {
    return cap;
  }
  return std::min(requested_ctx, cap);
}

PressureLevel ResourceManager::pressure_level() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return pressure_;
}

void ResourceManager::register_cleanup_callback(
    const std::string& name,
    std::function<std::uint64_t(PressureLevel, const std::string&)> cb) {
  if (!cb) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!name.empty()) {
    for (auto& existing : cleanups_) {
      if (existing.name == name) {
        existing.callback = std::move(cb);
        return;
      }
    }
  }
  cleanups_.push_back(CleanupRegistration{name, std::move(cb)});
}

bool ResourceManager::unregister_cleanup_callback(const std::string& name) {
  if (name.empty()) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = std::remove_if(cleanups_.begin(), cleanups_.end(),
                                 [&](const CleanupRegistration& reg) { return reg.name == name; });
  if (it == cleanups_.end()) {
    return false;
  }
  cleanups_.erase(it, cleanups_.end());
  return true;
}

std::vector<CleanupRegistration> ResourceManager::prepare_cleanup_locked(
    const std::string& reason,
    PressureLevel& level_out) {
  purge_idle_vision_locked();
  level_out = pressure_;
  cleanup_summary_.run_count += 1;
  cleanup_summary_.last_reason = reason;
  cleanup_summary_.callbacks_invoked = static_cast<std::uint32_t>(cleanups_.size());
  return cleanups_;
}

std::uint32_t ResourceManager::invoke_cleanups_unlocked(
    const std::vector<CleanupRegistration>& regs,
    PressureLevel level,
    const std::string& reason) {
  std::uint32_t invoked = 0;
  for (const auto& reg : regs) {
    if (reg.callback) {
      (void)reg.callback(level, reason);
      ++invoked;
    }
  }
  return invoked;
}

std::uint32_t ResourceManager::run_cleanup(const std::string& reason) {
  std::vector<CleanupRegistration> pending;
  PressureLevel level = PressureLevel::Unknown;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pending = prepare_cleanup_locked(reason, level);
  }
  return invoke_cleanups_unlocked(pending, level, reason);
}

InferenceTicket ResourceManager::try_acquire_inference(InferencePriority priority,
                                                       bool requires_gpu_model,
                                                       const std::string& label) {
  InferenceTicket ticket;
  std::vector<CleanupRegistration> pending_cleanup;
  PressureLevel cleanup_level = PressureLevel::Unknown;
  bool should_cleanup = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);

    if (requires_gpu_model && unload_pending_) {
      ticket.decision = SchedulerDecision::RejectedUnloadPending;
      ticket.reason = "Model unload or process restart is pending";
      scheduler_.rejected_unload_count += 1;
      scheduler_.last_rejection_reason = ticket.reason;
      return ticket;
    }

    if (scheduler_.in_flight) {
      ticket.decision = SchedulerDecision::RejectedBusy;
      ticket.reason = "Single GPU inference slot is busy";
      scheduler_.rejected_busy_count += 1;
      scheduler_.last_rejection_reason = ticket.reason;
      return ticket;
    }

    if (requires_gpu_model && pressure_ == PressureLevel::Critical) {
      pending_cleanup = prepare_cleanup_locked("pre_inference_critical_pressure", cleanup_level);
      should_cleanup = true;
      ticket.decision = SchedulerDecision::RejectedMemoryPressure;
      ticket.reason = "Critical memory pressure: refusing GPU inference for stability" +
                      (label.empty() ? std::string() : " (" + label + ")");
      scheduler_.rejected_pressure_count += 1;
      scheduler_.last_rejection_reason = ticket.reason;
    } else if (requires_gpu_model && pressure_ == PressureLevel::Elevated &&
               priority == InferencePriority::Background) {
      ticket.decision = SchedulerDecision::RejectedMemoryPressure;
      ticket.reason = "Elevated memory pressure: deferring background inference";
      scheduler_.rejected_pressure_count += 1;
      scheduler_.last_rejection_reason = ticket.reason;
      return ticket;
    } else {
      ticket.id = next_ticket_id_++;
      ticket.decision = SchedulerDecision::Allowed;
      scheduler_.in_flight = true;
      scheduler_.active_ticket_id = ticket.id;
      scheduler_.admitted_count += 1;
      return ticket;
    }
  }
  if (should_cleanup) {
    (void)invoke_cleanups_unlocked(pending_cleanup, cleanup_level, "pre_inference_critical_pressure");
  }
  return ticket;
}

void ResourceManager::release_inference(std::uint64_t ticket_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (scheduler_.in_flight && scheduler_.active_ticket_id == ticket_id) {
    scheduler_.in_flight = false;
    scheduler_.active_ticket_id = 0;
    scheduler_.completed_count += 1;
  }
}

std::uint64_t ResourceManager::acquire_vision_buffer(std::uint64_t bytes, bool& reused_out) {
  std::lock_guard<std::mutex> lock(mutex_);
  reused_out = false;
  if (bytes == 0) {
    return 0;
  }

  // Prefer the smallest idle buffer that fits to avoid fragmentation.
  std::size_t best_idx = vision_slots_.size();
  for (std::size_t i = 0; i < vision_slots_.size(); ++i) {
    if (!vision_slots_[i].in_use && vision_slots_[i].bytes >= bytes) {
      if (best_idx == vision_slots_.size() ||
          vision_slots_[i].bytes < vision_slots_[best_idx].bytes) {
        best_idx = i;
      }
    }
  }

  if (best_idx < vision_slots_.size()) {
    vision_slots_[best_idx].in_use = true;
    reused_out = true;
    vision_reuse_hits_ += 1;
    return vision_slots_[best_idx].handle;
  }

  VisionSlot slot;
  slot.handle = next_vision_handle_++;
  slot.bytes = bytes;
  slot.in_use = true;
  vision_slots_.push_back(slot);
  vision_alloc_count_ += 1;

  std::uint64_t total = 0;
  for (const auto& s : vision_slots_) {
    total = saturating_add(total, s.bytes);
  }
  if (total > vision_high_water_bytes_) {
    vision_high_water_bytes_ = total;
  }
  return slot.handle;
}

bool ResourceManager::release_vision_buffer(std::uint64_t handle) {
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto& slot : vision_slots_) {
    if (slot.handle == handle && slot.in_use) {
      slot.in_use = false;
      if (pressure_ == PressureLevel::Critical || pressure_ == PressureLevel::Elevated) {
        purge_idle_vision_locked();
      }
      return true;
    }
  }
  return false;
}

std::uint64_t ResourceManager::purge_idle_vision_locked() {
  std::uint64_t freed = 0;
  std::vector<VisionSlot> kept;
  kept.reserve(vision_slots_.size());
  for (const auto& slot : vision_slots_) {
    if (slot.in_use) {
      kept.push_back(slot);
    } else {
      freed = saturating_add(freed, slot.bytes);
    }
  }
  if (freed > 0) {
    vision_purge_count_ += 1;
  }
  vision_slots_ = std::move(kept);
  return freed;
}

std::uint64_t ResourceManager::purge_idle_vision_buffers() {
  std::lock_guard<std::mutex> lock(mutex_);
  return purge_idle_vision_locked();
}

VisionBufferStats ResourceManager::vision_stats_locked() const {
  VisionBufferStats st;
  for (const auto& s : vision_slots_) {
    st.allocated_bytes = saturating_add(st.allocated_bytes, s.bytes);
    if (s.in_use) {
      st.in_use_bytes = saturating_add(st.in_use_bytes, s.bytes);
      st.active_buffers += 1;
    } else {
      st.idle_bytes = saturating_add(st.idle_bytes, s.bytes);
      st.idle_buffers += 1;
    }
  }
  st.high_water_bytes = vision_high_water_bytes_;
  st.alloc_count = vision_alloc_count_;
  st.reuse_hits = vision_reuse_hits_;
  st.purge_count = vision_purge_count_;
  return st;
}

UnloadPlan ResourceManager::request_safe_unload(const std::string& reason) {
  std::vector<CleanupRegistration> pending_cleanup;
  PressureLevel cleanup_level = PressureLevel::Unknown;
  const std::string cleanup_reason = "safe_unload: " + reason;
  UnloadPlan plan;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    unload_pending_ = true;
    pending_cleanup = prepare_cleanup_locked(cleanup_reason, cleanup_level);

    plan.strategy = unload_strategy_;
    plan.requires_process_restart = (unload_strategy_ == UnloadStrategy::RestartProcessLoadExec);
    plan.had_active_inference = scheduler_.in_flight;
    plan.reason = reason;
    if (plan.requires_process_restart) {
      plan.recommended_action =
          "Write \"none\" to model.txt, shut down ORBIT cleanly, and invoke "
          "sceSystemServiceLoadExec(\"/app0/eboot.bin\", nullptr) to reclaim GPU direct memory.";
    } else {
      plan.recommended_action = "Unload model in-process and re-measure direct memory free.";
    }
  }
  (void)invoke_cleanups_unlocked(pending_cleanup, cleanup_level, cleanup_reason);
  return plan;
}

void ResourceManager::clear_unload_pending() {
  std::lock_guard<std::mutex> lock(mutex_);
  unload_pending_ = false;
}

bool ResourceManager::is_unload_pending() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return unload_pending_;
}

ResourceSnapshot ResourceManager::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  ResourceSnapshot snap;
  snap.memory = memory_;
  snap.budget = budget_;
  snap.pressure = pressure_;
  snap.unload_strategy = unload_strategy_;
  snap.unload_pending = unload_pending_;
  snap.kv_policy = kv_policy_;
  snap.scheduler = scheduler_;
  snap.vision_buffers = vision_stats_locked();
  snap.cleanup = cleanup_summary_;
  return snap;
}

std::string ResourceManager::status_line() const {
  const ResourceSnapshot s = snapshot();
  std::ostringstream oss;
  oss << "pressure=" << to_string(s.pressure)
      << " direct_free=" << (s.memory.direct_pool_free.measured
                                 ? std::to_string(s.memory.direct_pool_free.bytes / (1024ull * 1024ull)) + "MiB"
                                 : "unmeasured")
      << " flex_free=" << (s.memory.flexible_free.measured
                               ? std::to_string(s.memory.flexible_free.bytes / (1024ull * 1024ull)) + "MiB"
                               : "unmeasured")
      << " unload=" << to_string(s.unload_strategy)
      << " pending=" << (s.unload_pending ? "yes" : "no")
      << " in_flight=" << (s.scheduler.in_flight ? "yes" : "no")
      << " rejected_mem=" << s.scheduler.rejected_pressure_count;
  return oss.str();
}

std::string ResourceManager::diagnostics_report() const {
  const ResourceSnapshot s = snapshot();
  std::ostringstream oss;
  oss << "ORBIT Resource Manager Diagnostics\n"
      << "pressure_level: " << to_string(s.pressure) << "\n"
      << "measurement_source: " << (s.memory.source.empty() ? "uninitialized" : s.memory.source) << "\n"
      << "direct_pool_total: " << format_bytes(s.memory.direct_pool_total) << "\n"
      << "direct_pool_free: " << format_bytes(s.memory.direct_pool_free) << "\n"
      << "direct_largest_free_block: " << format_bytes(s.memory.direct_largest_free_block) << "\n"
      << "flexible_total: " << format_bytes(s.memory.flexible_total) << "\n"
      << "flexible_free: " << format_bytes(s.memory.flexible_free) << "\n"
      << "cpu_heap_mapped: " << format_bytes(s.memory.cpu_heap_mapped) << "\n"
      << "cpu_heap_in_use: " << format_bytes(s.memory.cpu_heap_in_use) << "\n"
      << "cpu_heap_peak: " << format_bytes(s.memory.cpu_heap_peak) << "\n"
      << "cpu_heap_segments: "
      << (s.memory.cpu_heap_segments_measured ? std::to_string(s.memory.cpu_heap_segments) : "unmeasured")
      << "\n"
      << "vulkan_allocated: " << format_bytes(s.memory.vulkan_allocated) << "\n"
      << "vulkan_free: " << format_bytes(s.memory.vulkan_free) << "\n"
      << "model_budget_active: " << (s.budget.active ? "yes" : "no") << "\n";
  if (s.budget.active) {
    oss << "model_budget_label: " << s.budget.model_label << "\n"
        << "model_budget_weights: " << format_budget_bytes(s.budget.weights_bytes) << "\n"
        << "model_budget_mmproj: " << format_budget_bytes(s.budget.mmproj_bytes) << "\n"
        << "model_budget_kv: " << format_budget_bytes(s.budget.kv_bytes) << "\n"
        << "model_budget_state: " << format_budget_bytes(s.budget.state_bytes) << "\n"
        << "model_budget_reserve: " << format_budget_bytes(s.budget.reserve_bytes) << "\n"
        << "model_budget_ui_overhead: " << format_budget_bytes(s.budget.ui_overhead_bytes) << "\n"
        << "model_budget_image_buffers: " << format_budget_bytes(s.budget.image_buffer_bytes) << "\n"
        << "model_budget_temp_inference: " << format_budget_bytes(s.budget.temp_inference_bytes) << "\n"
        << "model_budget_background_obs: " << format_budget_bytes(s.budget.background_observation_bytes) << "\n"
        << "model_budget_knowledge_cache: " << format_budget_bytes(s.budget.knowledge_cache_bytes) << "\n"
        << "model_budget_knowledge_search_buffer: " << format_budget_bytes(s.budget.knowledge_search_buffer_bytes) << "\n"
        << "model_budget_memory_cache: " << format_budget_bytes(s.budget.memory_cache_bytes) << "\n"
        << "model_budget_memory_search_buffer: " << format_budget_bytes(s.budget.memory_search_buffer_bytes) << "\n"
        << "model_budget_voice_pcm_buffer: " << format_budget_bytes(s.budget.voice_pcm_buffer_bytes) << "\n"
        << "model_budget_voice_stt_model: " << format_budget_bytes(s.budget.voice_stt_model_bytes) << "\n"
        << "model_budget_voice_tts_model: " << format_budget_bytes(s.budget.voice_tts_model_bytes) << "\n"
        << "model_budget_total: " << format_budget_bytes(s.budget.total_planned_bytes()) << "\n"
        << "model_budget_ctx: " << s.budget.ctx_tokens << " (" << s.budget.kv_type
        << ", ub=" << s.budget.ubatch << ", mtp=" << (s.budget.mtp_enabled ? "on" : "off") << ")\n";
  }
  oss << "kv_policy_max_ctx: " << s.kv_policy.max_ctx_tokens
      << " (elevated=" << s.kv_policy.elevated_ctx_cap
      << ", critical=" << s.kv_policy.critical_ctx_cap << ")\n"
      << "unload_strategy: " << to_string(s.unload_strategy)
      << " (pending=" << (s.unload_pending ? "yes" : "no") << ")\n"
      << "scheduler: admitted=" << s.scheduler.admitted_count
      << " completed=" << s.scheduler.completed_count
      << " rejected_busy=" << s.scheduler.rejected_busy_count
      << " rejected_pressure=" << s.scheduler.rejected_pressure_count
      << " rejected_unload=" << s.scheduler.rejected_unload_count << "\n"
      << "vision_buffers: active=" << s.vision_buffers.active_buffers
      << " idle=" << s.vision_buffers.idle_buffers
      << " allocs=" << s.vision_buffers.alloc_count
      << " reuse_hits=" << s.vision_buffers.reuse_hits
      << " purges=" << s.vision_buffers.purge_count << "\n"
      << "cleanup: runs=" << s.cleanup.run_count
      << " last_reason=" << (s.cleanup.last_reason.empty() ? "(none)" : s.cleanup.last_reason) << "\n";
  return oss.str();
}

}  // namespace orbit
