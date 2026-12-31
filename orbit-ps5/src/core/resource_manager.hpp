// Central ORBIT runtime resource manager (portable C++17).
//
// Tracks measured memory figures separately from planned/budgeted estimates,
// enforces single-slot inference scheduling with pressure-based rejection,
// bounds KV/context limits, tracks reusable vision buffer pools, runs
// registered cleanup callbacks, and models safe model unloading on PS5
// (where in-process Vulkan unload leaks GPU direct memory and requires
// LoadExec process replacement).
//
// Zero fake telemetry: unmeasured fields carry measured == false and never
// silently masquerade as zero-usage or "Normal" headroom.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace orbit {

struct MeasuredBytes {
  std::uint64_t bytes = 0;
  bool measured = false;

  static MeasuredBytes unmeasured() { return MeasuredBytes{0, false}; }
  static MeasuredBytes from_measured(std::uint64_t value) { return MeasuredBytes{value, true}; }
};

struct MemorySnapshot {
  MeasuredBytes direct_pool_total;
  MeasuredBytes direct_pool_free;
  MeasuredBytes direct_largest_free_block;
  MeasuredBytes flexible_total;
  MeasuredBytes flexible_free;
  MeasuredBytes cpu_heap_mapped;
  MeasuredBytes cpu_heap_in_use;
  MeasuredBytes cpu_heap_peak;
  std::uint32_t cpu_heap_segments = 0;
  bool cpu_heap_segments_measured = false;
  MeasuredBytes vulkan_allocated;
  MeasuredBytes vulkan_free;
  std::uint64_t timestamp_ms = 0;
  std::string source;  // e.g. "sceKernel+heap_figures" or "uninitialized"
};

struct ModelBudget {
  bool active = false;
  std::string model_label;
  std::uint64_t weights_bytes = 0;
  std::uint64_t mmproj_bytes = 0;
  std::uint64_t kv_bytes = 0;
  std::uint64_t state_bytes = 0;
  std::uint64_t reserve_bytes = 0;
  std::uint64_t ui_overhead_bytes = 0;
  std::uint64_t image_buffer_bytes = 0;
  std::uint64_t temp_inference_bytes = 0;
  std::uint64_t background_observation_bytes = 0;
  // Explicitly budgeted (NOT measured telemetry) offline knowledge allocations.
  std::uint64_t knowledge_cache_bytes = 0;
  std::uint64_t knowledge_search_buffer_bytes = 0;
  // Explicitly budgeted (NOT measured telemetry) persistent memory allocations.
  std::uint64_t memory_cache_bytes = 0;
  std::uint64_t memory_search_buffer_bytes = 0;
  // Explicitly budgeted (NOT measured telemetry) portable voice allocations.
  // STT/TTS fields remain 0 until Phases 2.7D / 2.7E load an engine.
  std::uint64_t voice_pcm_buffer_bytes = 0;
  std::uint64_t voice_stt_model_bytes = 0;
  std::uint64_t voice_tts_model_bytes = 0;
  std::uint32_t ctx_tokens = 0;
  std::uint32_t ubatch = 0;
  std::string kv_type;
  bool mtp_enabled = false;

  std::uint64_t total_planned_bytes() const {
    return weights_bytes + mmproj_bytes + kv_bytes + state_bytes + reserve_bytes +
           ui_overhead_bytes + image_buffer_bytes + temp_inference_bytes +
           background_observation_bytes + knowledge_cache_bytes +
           knowledge_search_buffer_bytes + memory_cache_bytes +
           memory_search_buffer_bytes + voice_pcm_buffer_bytes +
           voice_stt_model_bytes + voice_tts_model_bytes;
  }
};

enum class PressureLevel {
  Unknown,
  Normal,
  Elevated,
  Critical,
};

const char* to_string(PressureLevel level);

struct PressureThresholds {
  std::uint64_t elevated_direct_free_bytes = 1280ull * 1024ull * 1024ull;  // 1.25 GiB
  std::uint64_t critical_direct_free_bytes = 512ull * 1024ull * 1024ull;   // 512 MiB
  std::uint64_t direct_hysteresis_bytes = 128ull * 1024ull * 1024ull;      // 128 MiB
  std::uint64_t elevated_flexible_free_bytes = 48ull * 1024ull * 1024ull;  // 48 MiB
  std::uint64_t critical_flexible_free_bytes = 24ull * 1024ull * 1024ull;  // 24 MiB
  std::uint64_t flexible_hysteresis_bytes = 8ull * 1024ull * 1024ull;      // 8 MiB
};

struct KvPolicy {
  std::uint32_t max_ctx_tokens = 65536;
  std::uint32_t elevated_ctx_cap = 32768;
  std::uint32_t critical_ctx_cap = 4096;
  std::uint32_t ubatch_floor = 64;
  std::uint32_t max_vision_images_in_flight = 1;
  std::uint32_t max_vision_image_tokens = 1280;
  std::string preferred_kv_type = "q4_0";
};

enum class InferencePriority {
  Interactive,
  Background,
  Diagnostic,
};

enum class SchedulerDecision {
  Allowed,
  RejectedBusy,
  RejectedMemoryPressure,
  RejectedUnloadPending,
};

const char* to_string(SchedulerDecision decision);

struct SchedulerStats {
  bool in_flight = false;
  std::uint64_t active_ticket_id = 0;
  std::uint64_t admitted_count = 0;
  std::uint64_t completed_count = 0;
  std::uint64_t rejected_busy_count = 0;
  std::uint64_t rejected_pressure_count = 0;
  std::uint64_t rejected_unload_count = 0;
  std::string last_rejection_reason;
};

struct InferenceTicket {
  std::uint64_t id = 0;
  SchedulerDecision decision = SchedulerDecision::RejectedBusy;
  std::string reason;

  bool allowed() const { return decision == SchedulerDecision::Allowed && id != 0; }
};

enum class UnloadStrategy {
  InProcess,
  RestartProcessLoadExec,
};

const char* to_string(UnloadStrategy strategy);

struct UnloadPlan {
  UnloadStrategy strategy = UnloadStrategy::RestartProcessLoadExec;
  bool requires_process_restart = true;
  bool had_active_inference = false;
  std::string reason;
  std::string recommended_action;
};

struct VisionBufferStats {
  std::uint64_t allocated_bytes = 0;
  std::uint64_t in_use_bytes = 0;
  std::uint64_t idle_bytes = 0;
  std::uint64_t high_water_bytes = 0;
  std::uint32_t active_buffers = 0;
  std::uint32_t idle_buffers = 0;
  std::uint64_t alloc_count = 0;
  std::uint64_t reuse_hits = 0;
  std::uint64_t purge_count = 0;
};

// Optional hook invoked during cleanup or memory pressure. Returns an estimate
// of bytes handed back (0 if unknown); callers should re-measure afterwards.
struct CleanupRegistration {
  std::string name;
  std::function<std::uint64_t(PressureLevel level, const std::string& reason)> callback;
};

struct CleanupSummary {
  std::uint64_t run_count = 0;
  std::string last_reason;
  std::uint32_t callbacks_invoked = 0;
};

struct ResourceSnapshot {
  MemorySnapshot memory;
  ModelBudget budget;
  PressureLevel pressure = PressureLevel::Unknown;
  UnloadStrategy unload_strategy = UnloadStrategy::RestartProcessLoadExec;
  bool unload_pending = false;
  KvPolicy kv_policy;
  SchedulerStats scheduler;
  VisionBufferStats vision_buffers;
  CleanupSummary cleanup;
};

class ResourceManager {
 public:
  explicit ResourceManager(UnloadStrategy default_unload_strategy = UnloadStrategy::RestartProcessLoadExec);

  void set_thresholds(const PressureThresholds& thresholds);
  PressureThresholds thresholds() const;

  void set_kv_policy(const KvPolicy& policy);
  KvPolicy kv_policy() const;

  void set_unload_strategy(UnloadStrategy strategy);
  UnloadStrategy unload_strategy() const;

  // Records a real measurement snapshot (unmeasured fields remain marked measured=false).
  // Returns the updated PressureLevel evaluated with hysteresis.
  PressureLevel update_memory_snapshot(const MemorySnapshot& snapshot);

  // Records the planner's budgeted model footprint (strictly separate from measured telemetry).
  void set_model_budget(const ModelBudget& budget);
  void clear_model_budget();
  // Atomically updates only ModelBudget::voice_stt_model_bytes (explicitly budgeted).
  void set_voice_stt_budget_bytes(std::uint64_t bytes);
  // Atomically updates only ModelBudget::voice_tts_model_bytes (explicitly budgeted).
  void set_voice_tts_budget_bytes(std::uint64_t bytes);

  // Returns the clamped context limit allowed by policy and current pressure level.
  std::uint32_t recommended_ctx_limit(std::uint32_t requested_ctx) const;

  // Current pressure level (Unknown until direct_pool_free is measured).
  PressureLevel pressure_level() const;

  // Registers a named cleanup hook (e.g., heap trim, prompt cache flush).
  // Re-registering the same non-empty name replaces the previous callback.
  void register_cleanup_callback(const std::string& name,
                                 std::function<std::uint64_t(PressureLevel, const std::string&)> cb);
  // Removes a named cleanup hook (returns true if found and removed).
  bool unregister_cleanup_callback(const std::string& name);

  // Runs all registered cleanup hooks and purges idle vision buffer accounting.
  std::uint32_t run_cleanup(const std::string& reason);

  // Single-slot GPU inference gate. Offline fallback does not need a ticket.
  InferenceTicket try_acquire_inference(InferencePriority priority,
                                        bool requires_gpu_model,
                                        const std::string& label);
  void release_inference(std::uint64_t ticket_id);

  // Vision scratch buffer reuse accounting (hooks for Phase 2.4 / Phase 6).
  // Returns a non-zero handle representing either a reused idle slot or a new allocation.
  std::uint64_t acquire_vision_buffer(std::uint64_t bytes, bool& reused_out);
  bool release_vision_buffer(std::uint64_t handle);
  std::uint64_t purge_idle_vision_buffers();

  // Requests a safe model unload: runs cleanup, purges idle vision buffers,
  // marks unload_pending, and emits the recommended unload strategy.
  UnloadPlan request_safe_unload(const std::string& reason);
  void clear_unload_pending();
  bool is_unload_pending() const;

  ResourceSnapshot snapshot() const;
  std::string status_line() const;
  std::string diagnostics_report() const;

 private:
  struct VisionSlot {
    std::uint64_t handle = 0;
    std::uint64_t bytes = 0;
    bool in_use = false;
  };

  PressureLevel evaluate_pressure_locked(const MemorySnapshot& mem, PressureLevel prev) const;
  std::vector<CleanupRegistration> prepare_cleanup_locked(const std::string& reason,
                                                          PressureLevel& level_out);
  std::uint32_t invoke_cleanups_unlocked(const std::vector<CleanupRegistration>& regs,
                                         PressureLevel level,
                                         const std::string& reason);
  std::uint64_t purge_idle_vision_locked();
  VisionBufferStats vision_stats_locked() const;

  mutable std::mutex mutex_;
  PressureThresholds thresholds_;
  KvPolicy kv_policy_;
  UnloadStrategy unload_strategy_ = UnloadStrategy::RestartProcessLoadExec;
  MemorySnapshot memory_;
  ModelBudget budget_;
  PressureLevel pressure_ = PressureLevel::Unknown;
  bool unload_pending_ = false;

  std::uint64_t next_ticket_id_ = 1;
  SchedulerStats scheduler_;

  std::uint64_t next_vision_handle_ = 1;
  std::vector<VisionSlot> vision_slots_;
  std::uint64_t vision_high_water_bytes_ = 0;
  std::uint64_t vision_alloc_count_ = 0;
  std::uint64_t vision_reuse_hits_ = 0;
  std::uint64_t vision_purge_count_ = 0;

  std::vector<CleanupRegistration> cleanups_;
  CleanupSummary cleanup_summary_;
};

}  // namespace orbit
