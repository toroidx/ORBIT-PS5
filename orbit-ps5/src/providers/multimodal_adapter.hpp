// ORBIT Phase 2.4D — Multimodal Inference Adapter (portable C++17).
//
// Reuses ORBIT's single existing OpenAiHttpProvider and single llama-server
// slot (-np 1) via InferenceScheduler. Zero second server, zero second model
// instance, zero direct retail-game framebuffer capture, zero fake telemetry,
// and zero image-byte or secret logging.
//
// Prompt ordering invariant (matches llama.cpp patch 0104-sys-cache-mtmd):
//   1. Static text-only system prompt
//   2. Text-only conversation history
//   3. Visual context timestamp/frame-age metadata + trailing user text +
//      validated image_url attachments on the trailing user turn ONLY.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/inference_scheduler.hpp"
#include "core/resource_manager.hpp"
#include "core/visual_input.hpp"
#include "providers/openai_http_provider.hpp"

namespace orbit {

// Runtime multimodal capability derived strictly from live server & model metadata.
// Never assumes a model supports vision without explicit projector confirmation.
struct MultimodalCapability {
  bool server_serving = false;
  bool vision_model_loaded = false;
  bool projector_loaded = false;
  bool architecture_supported = true;
  bool image_input_supported = false;
  bool causal_projector = false;
  std::string model_id;
  std::string model_architecture;
  std::string projector_id;    // Safe basename only (never full private path).
  std::string projector_type;  // e.g. "qwen3vl_merger", "gemma", etc.
  std::uint64_t projector_bytes = 0;
  std::uint32_t image_max_tokens = 0;
  std::string reason = "No compatible vision model/projector (mmproj) loaded";

  // Evaluates whether all requirements for sending image attachments are met.
  bool is_vision_ready() const {
    return server_serving && vision_model_loaded && projector_loaded &&
           architecture_supported && image_input_supported;
  }

  // Known architectures in the pinned llama.cpp revision (d2bceda3d) that accept
  // separate mmproj vision encoders through tools/mtmd.
  static bool is_architecture_multimodal_candidate(const std::string& arch);

  // Returns a human-readable reason describing the first missing prerequisite.
  static std::string derive_reason(const MultimodalCapability& cap);
};

struct MultimodalPromptConfig {
  std::int64_t stale_frame_threshold_ms = 10000;  // 10 s default: older frames marked stale.
  std::size_t max_frames = 1;
  std::size_t max_frames_cap = 3;  // Hard upper bound for PS5 direct-memory safety.
  bool allow_text_only_fallback = true;
  bool compare_frames = false;  // Explicitly instruct chronological frame comparison (>=2 frames).
  int interactive_wait_ms = 2000;
  bool requires_gpu_slot = true;
  VisualValidationConfig validation{};
};

// Metadata-only summary of visual context attached to (or withheld from) a turn.
// Holds zero raw image bytes or base64 strings so it is safe for logs & history.
struct VisualContextSummary {
  std::size_t frames_considered = 0;
  std::size_t frames_attached = 0;
  std::size_t frames_rejected = 0;
  std::size_t frames_stale = 0;
  bool has_recent_frame = false;
  bool used_text_only_fallback = false;
  std::string fallback_reason;
  std::string context_block;
  std::vector<std::int64_t> frame_timestamps_ms;
  std::vector<std::int64_t> frame_ages_ms;
  std::vector<std::string> frame_labels;
};

struct MultimodalInferenceDiagnostics {
  // Capability state at dispatch time.
  bool vision_model_available = false;
  bool projector_available = false;
  std::string model_id;
  std::string model_architecture;
  std::string projector_id;
  std::string projector_type;

  // Request outcome.
  bool ok = false;
  bool cancelled = false;
  bool failed = false;
  bool is_background = false;
  bool used_text_only_fallback = false;
  std::string preprocessing_status = "not_run";
  std::string reason;

  // Timing & token counts (usage_reported == false when server did not emit usage).
  std::int64_t inference_duration_ms = 0;
  std::uint64_t prompt_tokens = 0;
  std::uint64_t completion_tokens = 0;
  bool usage_reported = false;

  // Memory snapshots before/after (measured fields carry measured == true).
  PressureLevel pressure_before = PressureLevel::Unknown;
  PressureLevel pressure_after = PressureLevel::Unknown;
  MeasuredBytes direct_free_before;
  MeasuredBytes direct_free_after;
  std::uint64_t vision_buffers_in_use_before = 0;
  std::uint64_t vision_buffers_in_use_after = 0;
  std::uint64_t temp_attachment_bytes_peak = 0;
  std::uint64_t temp_vision_handle_bytes = 0;
  bool temp_vision_handle_released = true;

  // Configured/budgeted footprint (strictly separate from measured hardware figures).
  std::uint64_t budget_weights_bytes = 0;
  std::uint64_t budget_mmproj_bytes = 0;
  std::uint64_t budget_kv_bytes = 0;
  std::uint64_t budget_image_buffer_bytes = 0;
  std::uint64_t budget_temp_inference_bytes = 0;
  std::uint64_t budget_background_obs_bytes = 0;
};

struct MultimodalAggregateDiagnostics {
  std::uint64_t total_requests = 0;
  std::uint64_t multimodal_requests = 0;
  std::uint64_t text_only_fallbacks = 0;
  std::uint64_t validation_failures = 0;
  std::uint64_t failed_requests = 0;
  std::uint64_t cancelled_requests = 0;
  std::uint64_t total_frames_attached = 0;
  std::int64_t last_duration_ms = 0;
  bool last_usage_reported = false;
  std::uint64_t last_completion_tokens = 0;
  std::string last_preprocessing_status = "none";
  std::string last_reason;
};

struct MultimodalInferenceResult {
  InferenceResponse response;
  VisualContextSummary visual_context;
  MultimodalInferenceDiagnostics diagnostics;
};

class MultimodalInferenceAdapter {
 public:
  MultimodalInferenceAdapter(OpenAiHttpProvider& provider,
                             ResourceManager& resources,
                             InferenceScheduler& scheduler,
                             VisualContextBuffer& buffer);

  // Updates live runtime vision capability (must reflect real server/mmproj state).
  void update_capability(const MultimodalCapability& cap);
  MultimodalCapability capability() const;

  // Formats chronological visual context metadata (timestamps, ages, current vs older,
  // stale warning, or honest "no recent frame" notice). Never contains raw image bytes.
  static VisualContextSummary build_visual_context_summary(
      const std::vector<VisualFrame>& frames,
      std::int64_t now_ms,
      const MultimodalPromptConfig& cfg,
      bool vision_ready,
      const std::string& vision_unavailable_reason);

  // Prepends safe visual context metadata onto the trailing user turn text.
  static std::string build_user_prompt_with_context(const std::string& user_text,
                                                    const VisualContextSummary& ctx);

  // Composes visual context metadata, an optional bounded game knowledge block,
  // and an optional bounded personal memory block onto the trailing user turn text
  // while keeping system_prompt and history clean.
  static std::string build_user_prompt_with_contexts(const std::string& user_text,
                                                     const VisualContextSummary& ctx,
                                                     const std::string& knowledge_context_block,
                                                     const std::string& memory_context_block = {});

  // Runs an interactive multimodal turn with user-request priority on the single -np 1 slot.
  // If explicit_frames is null, reads up to cfg.max_frames latest frames from VisualContextBuffer.
  // Note: does NOT touch ConversationManager or persist raw image bytes or retrieved passages.
  MultimodalInferenceResult infer_interactive(
      const std::string& system_prompt,
      const std::vector<ChatMessage>& history,
      const std::string& user_text,
      const MultimodalPromptConfig& cfg,
      std::int64_t now_ms,
      std::function<void(const std::string&)> on_delta = nullptr,
      const std::vector<VisualFrame>* explicit_frames = nullptr,
      const std::shared_ptr<std::atomic<bool>>& external_cancel = nullptr,
      const std::string& knowledge_context_block = {},
      const std::string& memory_context_block = {});

  // Runs a single cancellable background observation inference on the -np 1 slot.
  // Never uses text-only fallback, defers when busy or under Elevated/Critical pressure,
  // and releases all temporary buffers via RAII on every exit path.
  MultimodalInferenceResult infer_background(
      const std::string& system_prompt,
      const std::string& prompt,
      const VisualFrame& frame,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag,
      const MultimodalPromptConfig& cfg,
      std::int64_t now_ms);

  // Optional hook invoked right before executing provider_.complete() so OrbitApp
  // can synchronize fresh loopback host/port/in-memory API key config.
  using PreRequestSyncCallback = std::function<void(OpenAiHttpProvider& provider)>;
  void set_pre_request_sync_callback(PreRequestSyncCallback cb);

  MultimodalAggregateDiagnostics aggregate_diagnostics() const;
  std::string diagnostics_report() const;

 private:
  struct PreparedAttachments {
    std::vector<ImageAttachment> attachments;
    std::uint64_t total_bytes = 0;
    std::size_t rejected_count = 0;
    std::vector<std::string> rejection_reasons;
  };

  static PreparedAttachments validate_and_prepare(const std::vector<VisualFrame>& frames,
                                                  const MultimodalPromptConfig& cfg);
  static std::string safe_basename(const std::string& path);
  static std::int64_t monotonic_now_ms();
  void populate_budget_and_memory_before(MultimodalInferenceDiagnostics& diag) const;
  void populate_memory_after(MultimodalInferenceDiagnostics& diag) const;
  void record_aggregate(const MultimodalInferenceDiagnostics& diag,
                        std::size_t frames_attached,
                        std::size_t frames_rejected);

  OpenAiHttpProvider& provider_;
  ResourceManager& resources_;
  InferenceScheduler& scheduler_;
  VisualContextBuffer& buffer_;

  mutable std::mutex mutex_;
  MultimodalCapability capability_;
  PreRequestSyncCallback pre_request_sync_;
  MultimodalAggregateDiagnostics agg_;
};

}  // namespace orbit
