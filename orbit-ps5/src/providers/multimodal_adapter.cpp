// SPDX-License-Identifier: GPL-3.0-or-later
#include "providers/multimodal_adapter.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <sstream>
#include <utility>

namespace orbit {

namespace {

std::string to_lower_copy(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string format_age_label(std::int64_t age_ms) {
  if (age_ms < 0) return "unknown age";
  if (age_ms < 1000) return std::to_string(age_ms) + " ms ago";
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.1f s ago", static_cast<double>(age_ms) / 1000.0);
  return std::string(buf);
}

struct TempBufferGuard {
  ResourceManager* resources = nullptr;
  std::uint64_t handle = 0;
  std::vector<ImageAttachment>* attachments = nullptr;
  bool* released_flag = nullptr;

  ~TempBufferGuard() {
    if (attachments) {
      attachments->clear();
      attachments->shrink_to_fit();
    }
    if (resources && handle != 0) {
      const bool ok = resources->release_vision_buffer(handle);
      if (released_flag) *released_flag = ok;
      handle = 0;
    } else if (released_flag) {
      *released_flag = true;
    }
  }
};

struct ScheduledTicketGuard {
  InferenceScheduler* scheduler = nullptr;
  ScheduledTicket ticket;

  ~ScheduledTicketGuard() {
    if (scheduler && ticket.resource_ticket_id != 0) {
      scheduler->release(ticket);
    }
  }
};

}  // namespace

bool MultimodalCapability::is_architecture_multimodal_candidate(const std::string& arch) {
  const std::string low = to_lower_copy(arch);
  if (low.empty()) return false;
  // Architectures supported via tools/mtmd in pinned llama.cpp d2bceda3d.
  static const char* const kSupported[] = {
      "qwen35",     "qwen35moe", "qwen2vl",   "qwen25vl", "qwen3vl",
      "qwen3next",  "qwen4exp",  "gemma3",    "gemma3n",  "gemma4",
      "gemma4-assistant", "minicpmv", "llava", "phi3",    "pixtral",
      "llama4",     "mistral3",  "clip",
  };
  for (const char* name : kSupported) {
    if (low == name) return true;
  }
  return false;
}

std::string MultimodalCapability::derive_reason(const MultimodalCapability& cap) {
  if (!cap.server_serving) {
    return "Local inference endpoint is not serving";
  }
  if (!cap.vision_model_loaded) {
    return "No model is loaded on the local inference endpoint";
  }
  if (!cap.architecture_supported) {
    return "Loaded model architecture '" +
           (cap.model_architecture.empty() ? std::string("unknown") : cap.model_architecture) +
           "' is not supported for multimodal image input in this runtime";
  }
  if (!cap.projector_loaded) {
    return "Missing compatible vision projector (mmproj) for model '" +
           (cap.model_id.empty() ? std::string("unknown") : cap.model_id) + "'";
  }
  if (!cap.image_input_supported) {
    return !cap.reason.empty() ? cap.reason : "Image input disabled by runtime policy";
  }
  return "Vision model and projector ready";
}

MultimodalInferenceAdapter::MultimodalInferenceAdapter(OpenAiHttpProvider& provider,
                                                       ResourceManager& resources,
                                                       InferenceScheduler& scheduler,
                                                       VisualContextBuffer& buffer)
    : provider_(provider), resources_(resources), scheduler_(scheduler), buffer_(buffer) {}

void MultimodalInferenceAdapter::update_capability(const MultimodalCapability& cap) {
  MultimodalCapability normalized = cap;
  normalized.projector_id = safe_basename(cap.projector_id);
  normalized.image_input_supported =
      cap.server_serving && cap.vision_model_loaded && cap.projector_loaded &&
      cap.architecture_supported && cap.image_input_supported;
  if (normalized.reason.empty() || normalized.image_input_supported ||
      normalized.reason == "Vision model and projector ready" ||
      normalized.reason == "Vision model ready") {
    normalized.reason = MultimodalCapability::derive_reason(normalized);
  }
  std::lock_guard<std::mutex> lock(mutex_);
  capability_ = std::move(normalized);
}

MultimodalCapability MultimodalInferenceAdapter::capability() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return capability_;
}

void MultimodalInferenceAdapter::set_pre_request_sync_callback(PreRequestSyncCallback cb) {
  std::lock_guard<std::mutex> lock(mutex_);
  pre_request_sync_ = std::move(cb);
}

std::string MultimodalInferenceAdapter::safe_basename(const std::string& path) {
  if (path.empty()) return {};
  const std::size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::int64_t MultimodalInferenceAdapter::monotonic_now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

MultimodalInferenceAdapter::PreparedAttachments MultimodalInferenceAdapter::validate_and_prepare(
    const std::vector<VisualFrame>& frames,
    const MultimodalPromptConfig& cfg) {
  PreparedAttachments out;
  out.attachments.reserve(frames.size());
  for (const auto& frame : frames) {
    if (!frame.encoded_bytes || frame.encoded_bytes->empty()) {
      ++out.rejected_count;
      out.rejection_reasons.push_back("empty frame payload");
      continue;
    }
    const auto val = validate_image_bytes(*frame.encoded_bytes, cfg.validation);
    if (!val.ok) {
      ++out.rejected_count;
      out.rejection_reasons.push_back(val.error.empty() ? "invalid image payload" : val.error);
      continue;
    }
    if (val.metadata.mime_type != "image/jpeg" && val.metadata.mime_type != "image/png") {
      ++out.rejected_count;
      out.rejection_reasons.push_back("unsupported MIME type");
      continue;
    }
    ImageAttachment att;
    att.mime_type = val.metadata.mime_type;
    att.label = safe_basename(frame.label);
    att.encoded_bytes = frame.encoded_bytes;  // Zero-copy immutable shared_ptr handoff.
    out.total_bytes += frame.encoded_bytes->size();
    out.attachments.push_back(std::move(att));
  }
  return out;
}

VisualContextSummary MultimodalInferenceAdapter::build_visual_context_summary(
    const std::vector<VisualFrame>& frames,
    std::int64_t now_ms,
    const MultimodalPromptConfig& cfg,
    bool vision_ready,
    const std::string& vision_unavailable_reason) {
  VisualContextSummary summary;
  summary.frames_considered = frames.size();

  if (frames.empty()) {
    summary.context_block =
        "[Visual context: no recent frame available. Do not claim real-time visual awareness.]";
    return summary;
  }

  std::ostringstream oss;
  const std::size_t n = frames.size();
  std::size_t fresh_count = 0;

  for (std::size_t i = 0; i < n; ++i) {
    const auto& f = frames[i];
    const std::int64_t age_ms =
        (now_ms > 0 && f.timestamp_ms > 0 && now_ms >= f.timestamp_ms) ? (now_ms - f.timestamp_ms)
                                                                       : -1;
    const bool is_stale =
        (age_ms >= 0 && cfg.stale_frame_threshold_ms > 0 && age_ms > cfg.stale_frame_threshold_ms);
    if (is_stale) {
      ++summary.frames_stale;
    } else if (age_ms >= 0) {
      ++fresh_count;
    }
    summary.frame_timestamps_ms.push_back(f.timestamp_ms);
    summary.frame_ages_ms.push_back(age_ms);
    summary.frame_labels.push_back(safe_basename(f.label));
  }

  summary.has_recent_frame = (fresh_count > 0);

  if (!vision_ready) {
    summary.used_text_only_fallback = true;
    summary.fallback_reason = vision_unavailable_reason.empty()
                                  ? "Vision model/projector unavailable"
                                  : vision_unavailable_reason;
    oss << "[Visual context unavailable — text-only fallback: " << summary.fallback_reason
        << ". No image was attached; do not describe or claim to see the screen.]";
    summary.context_block = oss.str();
    return summary;
  }

  oss << "[Visual context: " << n << (n == 1 ? " frame" : " frames")
      << " (chronological, oldest -> newest)";
  if (cfg.compare_frames && n >= 2) {
    oss << "; compare changes from earlier to latest frame";
  }
  oss << "]\n";

  for (std::size_t i = 0; i < n; ++i) {
    const auto& f = frames[i];
    const std::int64_t age_ms = summary.frame_ages_ms[i];
    const bool is_latest = (i + 1 == n);
    const bool is_stale =
        (age_ms >= 0 && cfg.stale_frame_threshold_ms > 0 && age_ms > cfg.stale_frame_threshold_ms);
    const char* recency = is_stale ? "stale" : (is_latest ? "current/latest" : "older");
    oss << "- Frame " << (i + 1) << " (" << recency << ", ts=" << f.timestamp_ms << "ms, "
        << format_age_label(age_ms);
    if (f.metadata.width > 0 && f.metadata.height > 0) {
      oss << ", " << f.metadata.width << "x" << f.metadata.height;
    }
    if (!summary.frame_labels[i].empty()) {
      oss << ", label=" << summary.frame_labels[i];
    }
    oss << ")\n";
  }

  if (!summary.has_recent_frame && summary.frames_stale == n) {
    oss << "[Notice: all supplied frames are stale (> " << (cfg.stale_frame_threshold_ms / 1000)
        << " s old). Do not claim real-time visual awareness.]";
  }

  summary.context_block = oss.str();
  return summary;
}

std::string MultimodalInferenceAdapter::build_user_prompt_with_context(
    const std::string& user_text,
    const VisualContextSummary& ctx) {
  if (ctx.context_block.empty()) return user_text;
  if (user_text.empty()) return ctx.context_block;
  return ctx.context_block + "\n\n" + user_text;
}

std::string MultimodalInferenceAdapter::build_user_prompt_with_contexts(
    const std::string& user_text,
    const VisualContextSummary& ctx,
    const std::string& knowledge_context_block,
    const std::string& memory_context_block) {
  if (knowledge_context_block.empty() && memory_context_block.empty()) {
    return build_user_prompt_with_context(user_text, ctx);
  }
  std::string out;
  if (!ctx.context_block.empty()) {
    out += ctx.context_block;
    out += "\n\n";
  }
  if (!memory_context_block.empty()) {
    out += memory_context_block;
    if (!knowledge_context_block.empty()) {
      out += "\n\n";
    }
  }
  if (!knowledge_context_block.empty()) {
    out += knowledge_context_block;
  }
  if (!user_text.empty()) {
    out += "\n\nUser question:\n";
    out += user_text;
  }
  return out;
}

void MultimodalInferenceAdapter::populate_budget_and_memory_before(
    MultimodalInferenceDiagnostics& diag) const {
  const auto snap = resources_.snapshot();
  diag.pressure_before = snap.pressure;
  diag.direct_free_before = snap.memory.direct_pool_free;
  diag.vision_buffers_in_use_before = snap.vision_buffers.in_use_bytes;
  diag.budget_weights_bytes = snap.budget.weights_bytes;
  diag.budget_mmproj_bytes = snap.budget.mmproj_bytes;
  diag.budget_kv_bytes = snap.budget.kv_bytes;
  diag.budget_image_buffer_bytes = snap.budget.image_buffer_bytes;
  diag.budget_temp_inference_bytes = snap.budget.temp_inference_bytes;
  diag.budget_background_obs_bytes = snap.budget.background_observation_bytes;
}

void MultimodalInferenceAdapter::populate_memory_after(MultimodalInferenceDiagnostics& diag) const {
  const auto snap = resources_.snapshot();
  diag.pressure_after = snap.pressure;
  diag.direct_free_after = snap.memory.direct_pool_free;
  diag.vision_buffers_in_use_after = snap.vision_buffers.in_use_bytes;
}

void MultimodalInferenceAdapter::record_aggregate(const MultimodalInferenceDiagnostics& diag,
                                                  std::size_t frames_attached,
                                                  std::size_t frames_rejected) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++agg_.total_requests;
  if (frames_attached > 0) {
    ++agg_.multimodal_requests;
    agg_.total_frames_attached += static_cast<std::uint64_t>(frames_attached);
  }
  if (diag.used_text_only_fallback) {
    ++agg_.text_only_fallbacks;
  }
  agg_.validation_failures += static_cast<std::uint64_t>(frames_rejected);
  if (diag.cancelled) {
    ++agg_.cancelled_requests;
  } else if (diag.failed) {
    ++agg_.failed_requests;
  }
  agg_.last_duration_ms = diag.inference_duration_ms;
  agg_.last_usage_reported = diag.usage_reported;
  agg_.last_completion_tokens = diag.completion_tokens;
  agg_.last_preprocessing_status = diag.preprocessing_status;
  agg_.last_reason = diag.reason;
}

MultimodalInferenceResult MultimodalInferenceAdapter::infer_interactive(
    const std::string& system_prompt,
    const std::vector<ChatMessage>& history,
    const std::string& user_text,
    const MultimodalPromptConfig& cfg,
    std::int64_t now_ms,
    std::function<void(const std::string&)> on_delta,
    const std::vector<VisualFrame>* explicit_frames,
    const std::shared_ptr<std::atomic<bool>>& external_cancel,
    const std::string& knowledge_context_block,
    const std::string& memory_context_block) {
  MultimodalInferenceResult result;
  result.response.provider_id = provider_.id();
  result.diagnostics.is_background = false;

  const auto cap = capability();
  PreRequestSyncCallback sync_cb;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    sync_cb = pre_request_sync_;
  }

  result.diagnostics.vision_model_available = cap.vision_model_loaded && cap.server_serving;
  result.diagnostics.projector_available = cap.projector_loaded;
  result.diagnostics.model_id = cap.model_id;
  result.diagnostics.model_architecture = cap.model_architecture;
  result.diagnostics.projector_id = cap.projector_id;
  result.diagnostics.projector_type = cap.projector_type;
  populate_budget_and_memory_before(result.diagnostics);

  if (external_cancel && external_cancel->load()) {
    result.diagnostics.cancelled = true;
    result.diagnostics.preprocessing_status = "cancelled_before_dispatch";
    result.diagnostics.reason = "Request cancelled";
    result.response.status.state = EndpointState::Disconnected;
    result.response.error = "Request cancelled";
    populate_memory_after(result.diagnostics);
    record_aggregate(result.diagnostics, 0, 0);
    return result;
  }

  // Bound requested frame count safely for PS5 direct memory.
  std::size_t frame_limit = std::min(cfg.max_frames, std::max<std::size_t>(1, cfg.max_frames_cap));
  if (result.diagnostics.pressure_before == PressureLevel::Elevated) {
    frame_limit = std::min<std::size_t>(frame_limit, 1);
  }

  std::vector<VisualFrame> frames;
  if (explicit_frames != nullptr) {
    const std::size_t start =
        explicit_frames->size() > frame_limit ? explicit_frames->size() - frame_limit : 0;
    frames.assign(explicit_frames->begin() + static_cast<std::ptrdiff_t>(start),
                  explicit_frames->end());
  } else if (frame_limit > 0) {
    frames = buffer_.snapshot_latest(frame_limit);
  }

  const bool vision_ready = cap.is_vision_ready();
  const std::string unavail_reason = MultimodalCapability::derive_reason(cap);

  // Refuse GPU image attachment under Critical memory pressure.
  if (result.diagnostics.pressure_before == PressureLevel::Critical) {
    result.diagnostics.failed = true;
    result.diagnostics.preprocessing_status = "rejected_critical_pressure";
    result.diagnostics.reason = "Critical memory pressure: refusing multimodal GPU inference";
    result.response.status.state = EndpointState::ModelUnavailable;
    result.response.error = result.diagnostics.reason;
    populate_memory_after(result.diagnostics);
    record_aggregate(result.diagnostics, 0, 0);
    return result;
  }

  result.visual_context =
      build_visual_context_summary(frames, now_ms, cfg, vision_ready, unavail_reason);

  PreparedAttachments prepared;
  bool send_images = false;
  if (!frames.empty() && vision_ready) {
    prepared = validate_and_prepare(frames, cfg);
    result.visual_context.frames_rejected = prepared.rejected_count;
    if (!prepared.attachments.empty()) {
      send_images = true;
      result.visual_context.frames_attached = prepared.attachments.size();
      result.diagnostics.preprocessing_status =
          prepared.rejected_count > 0 ? "partial_validated" : "validated";
    } else {
      result.diagnostics.preprocessing_status = "validation_failed";
      result.visual_context.used_text_only_fallback = cfg.allow_text_only_fallback;
      result.visual_context.fallback_reason =
          prepared.rejection_reasons.empty() ? "All supplied frames failed image validation"
                                             : prepared.rejection_reasons.front();
      if (!cfg.allow_text_only_fallback) {
        result.diagnostics.failed = true;
        result.diagnostics.reason = result.visual_context.fallback_reason;
        result.response.status.state = EndpointState::ModelUnavailable;
        result.response.error =
            "Multimodal input rejected: " + result.visual_context.fallback_reason;
        populate_memory_after(result.diagnostics);
        record_aggregate(result.diagnostics, 0, prepared.rejected_count);
        return result;
      }
      result.visual_context.context_block =
          "[Visual context unavailable — text-only fallback: " +
          result.visual_context.fallback_reason +
          ". No image was attached; do not describe or claim to see the screen.]";
    }
  } else if (!frames.empty() && !vision_ready) {
    result.diagnostics.preprocessing_status = "vision_unavailable";
    if (!cfg.allow_text_only_fallback) {
      result.diagnostics.failed = true;
      result.diagnostics.reason = unavail_reason;
      result.response.status.state = EndpointState::ModelUnavailable;
      result.response.error = "Multimodal input unavailable: " + unavail_reason;
      populate_memory_after(result.diagnostics);
      record_aggregate(result.diagnostics, 0, 0);
      return result;
    }
  } else {
    result.diagnostics.preprocessing_status = "no_frames";
  }

  // Acquire temporary ResourceManager vision scratch handle (RAII released on every exit).
  TempBufferGuard temp_guard;
  temp_guard.resources = &resources_;
  temp_guard.attachments = &prepared.attachments;
  temp_guard.released_flag = &result.diagnostics.temp_vision_handle_released;
  if (send_images && prepared.total_bytes > 0) {
    bool reused = false;
    temp_guard.handle = resources_.acquire_vision_buffer(prepared.total_bytes, reused);
    result.diagnostics.temp_attachment_bytes_peak = prepared.total_bytes;
    result.diagnostics.temp_vision_handle_bytes = prepared.total_bytes;
  }

  // Interactive requests ALWAYS preempt background visual work on the single -np 1 slot.
  ScheduledTicketGuard ticket_guard;
  ticket_guard.ticket = scheduler_.acquire_interactive(
      send_images ? "multimodal_chat" : "text_fallback_chat", cfg.requires_gpu_slot,
      cfg.interactive_wait_ms);
  if (!ticket_guard.ticket.allowed()) {
    result.diagnostics.failed = true;
    result.diagnostics.reason = ticket_guard.ticket.reason;
    result.response.status.state = EndpointState::Disconnected;
    result.response.error = ticket_guard.ticket.reason;
    populate_memory_after(result.diagnostics);
    record_aggregate(result.diagnostics, 0, prepared.rejected_count);
    return result;
  }
  ticket_guard.scheduler = &scheduler_;

  if (sync_cb) {
    sync_cb(provider_);
  }
  provider_.set_vision_supported(send_images && vision_ready);

  InferenceRequest req;
  req.system_prompt = system_prompt;
  req.messages = history;
  ChatMessage user_msg;
  user_msg.role = MessageRole::User;
  user_msg.content = build_user_prompt_with_contexts(
      user_text, result.visual_context, knowledge_context_block, memory_context_block);
  req.messages.push_back(std::move(user_msg));
  req.memory_context_block = memory_context_block;
  req.knowledge_context_block = knowledge_context_block;
  if (send_images) {
    req.images = std::move(prepared.attachments);
  }
  req.cancel_flag = external_cancel;
  req.on_delta = std::move(on_delta);

  const std::int64_t t0 = monotonic_now_ms();
  result.response = provider_.complete(req);
  result.diagnostics.inference_duration_ms = std::max<std::int64_t>(0, monotonic_now_ms() - t0);

  // Release temporary attachments immediately after provider returns.
  req.images.clear();
  req.images.shrink_to_fit();

  result.diagnostics.ok = result.response.ok;
  result.diagnostics.used_text_only_fallback = result.visual_context.used_text_only_fallback;
  result.diagnostics.prompt_tokens = result.response.prompt_tokens;
  result.diagnostics.completion_tokens = result.response.completion_tokens;
  result.diagnostics.usage_reported = result.response.usage_reported;

  if (external_cancel && external_cancel->load()) {
    result.diagnostics.cancelled = true;
    result.diagnostics.reason = "Request cancelled";
  } else if (!result.response.ok) {
    result.diagnostics.failed = true;
    result.diagnostics.reason =
        !result.response.error.empty() ? result.response.error : "Inference request failed";
  } else if (result.visual_context.used_text_only_fallback) {
    result.diagnostics.reason = "text_only_fallback: " + result.visual_context.fallback_reason;
  } else {
    result.diagnostics.reason = send_images ? "multimodal_ok" : "text_ok";
  }

  // Ensure ticket + temp vision handle are released BEFORE reading post-inference memory state.
  if (ticket_guard.scheduler != nullptr && ticket_guard.ticket.resource_ticket_id != 0) {
    ticket_guard.scheduler->release(ticket_guard.ticket);
    ticket_guard.scheduler = nullptr;
  }
  if (temp_guard.handle != 0) {
    result.diagnostics.temp_vision_handle_released =
        resources_.release_vision_buffer(temp_guard.handle);
    temp_guard.handle = 0;
  }

  populate_memory_after(result.diagnostics);
  record_aggregate(result.diagnostics,
                   send_images ? result.visual_context.frames_attached : 0,
                   prepared.rejected_count);
  return result;
}

MultimodalInferenceResult MultimodalInferenceAdapter::infer_background(
    const std::string& system_prompt,
    const std::string& prompt,
    const VisualFrame& frame,
    const std::shared_ptr<std::atomic<bool>>& cancel_flag,
    const MultimodalPromptConfig& cfg,
    std::int64_t now_ms) {
  MultimodalInferenceResult result;
  result.response.provider_id = provider_.id();
  result.diagnostics.is_background = true;

  const auto cap = capability();
  PreRequestSyncCallback sync_cb;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    sync_cb = pre_request_sync_;
  }

  result.diagnostics.vision_model_available = cap.vision_model_loaded && cap.server_serving;
  result.diagnostics.projector_available = cap.projector_loaded;
  result.diagnostics.model_id = cap.model_id;
  result.diagnostics.model_architecture = cap.model_architecture;
  result.diagnostics.projector_id = cap.projector_id;
  result.diagnostics.projector_type = cap.projector_type;
  populate_budget_and_memory_before(result.diagnostics);

  if (cancel_flag && cancel_flag->load()) {
    result.diagnostics.cancelled = true;
    result.diagnostics.preprocessing_status = "cancelled_before_dispatch";
    result.diagnostics.reason = "Background observation cancelled";
    result.response.error = result.diagnostics.reason;
    populate_memory_after(result.diagnostics);
    record_aggregate(result.diagnostics, 0, 0);
    return result;
  }

  if (!cap.is_vision_ready()) {
    result.diagnostics.failed = true;
    result.diagnostics.preprocessing_status = "vision_unavailable";
    result.diagnostics.reason = MultimodalCapability::derive_reason(cap);
    result.response.status.state = EndpointState::ModelUnavailable;
    result.response.error = result.diagnostics.reason;
    populate_memory_after(result.diagnostics);
    record_aggregate(result.diagnostics, 0, 0);
    return result;
  }

  if (result.diagnostics.pressure_before == PressureLevel::Critical ||
      result.diagnostics.pressure_before == PressureLevel::Elevated) {
    result.diagnostics.failed = true;
    result.diagnostics.preprocessing_status = "deferred_memory_pressure";
    result.diagnostics.reason = "Memory pressure precludes background visual inference";
    result.response.status.state = EndpointState::ModelUnavailable;
    result.response.error = result.diagnostics.reason;
    populate_memory_after(result.diagnostics);
    record_aggregate(result.diagnostics, 0, 0);
    return result;
  }

  std::vector<VisualFrame> single{frame};
  PreparedAttachments prepared = validate_and_prepare(single, cfg);
  if (prepared.attachments.empty()) {
    result.diagnostics.failed = true;
    result.diagnostics.preprocessing_status = "validation_failed";
    result.diagnostics.reason = prepared.rejection_reasons.empty()
                                    ? "Frame failed image validation"
                                    : prepared.rejection_reasons.front();
    result.response.status.state = EndpointState::ModelUnavailable;
    result.response.error = result.diagnostics.reason;
    populate_memory_after(result.diagnostics);
    record_aggregate(result.diagnostics, 0, prepared.rejected_count);
    return result;
  }

  result.visual_context = build_visual_context_summary(single, now_ms, cfg, true, {});
  result.visual_context.frames_attached = prepared.attachments.size();
  result.diagnostics.preprocessing_status = "validated";

  TempBufferGuard temp_guard;
  temp_guard.resources = &resources_;
  temp_guard.attachments = &prepared.attachments;
  temp_guard.released_flag = &result.diagnostics.temp_vision_handle_released;
  bool reused = false;
  temp_guard.handle = resources_.acquire_vision_buffer(prepared.total_bytes, reused);
  result.diagnostics.temp_attachment_bytes_peak = prepared.total_bytes;
  result.diagnostics.temp_vision_handle_bytes = prepared.total_bytes;

  // Background calls never preempt user requests and never hold the slot when busy.
  if (sync_cb) {
    sync_cb(provider_);
  }
  provider_.set_vision_supported(true);

  InferenceRequest req;
  req.system_prompt = system_prompt;
  ChatMessage user_msg;
  user_msg.role = MessageRole::User;
  user_msg.content = build_user_prompt_with_context(prompt, result.visual_context);
  req.messages.push_back(std::move(user_msg));
  req.images = std::move(prepared.attachments);
  req.cancel_flag = cancel_flag;

  const std::int64_t t0 = monotonic_now_ms();
  result.response = provider_.complete(req);
  result.diagnostics.inference_duration_ms = std::max<std::int64_t>(0, monotonic_now_ms() - t0);

  req.images.clear();
  req.images.shrink_to_fit();

  result.diagnostics.ok = result.response.ok;
  result.diagnostics.prompt_tokens = result.response.prompt_tokens;
  result.diagnostics.completion_tokens = result.response.completion_tokens;
  result.diagnostics.usage_reported = result.response.usage_reported;

  if (cancel_flag && cancel_flag->load()) {
    result.diagnostics.cancelled = true;
    result.diagnostics.reason = "Background observation cancelled";
  } else if (!result.response.ok) {
    result.diagnostics.failed = true;
    result.diagnostics.reason =
        !result.response.error.empty() ? result.response.error : "Observation inference failed";
  } else {
    result.diagnostics.reason = "background_multimodal_ok";
  }

  if (temp_guard.handle != 0) {
    result.diagnostics.temp_vision_handle_released =
        resources_.release_vision_buffer(temp_guard.handle);
    temp_guard.handle = 0;
  }

  populate_memory_after(result.diagnostics);
  record_aggregate(result.diagnostics, result.visual_context.frames_attached,
                   prepared.rejected_count);
  return result;
}

MultimodalAggregateDiagnostics MultimodalInferenceAdapter::aggregate_diagnostics() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return agg_;
}

std::string MultimodalInferenceAdapter::diagnostics_report() const {
  MultimodalCapability cap;
  MultimodalAggregateDiagnostics agg;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    cap = capability_;
    agg = agg_;
  }
  const auto snap = resources_.snapshot();
  std::ostringstream oss;
  oss << "ORBIT Multimodal Inference Diagnostics\n"
      << "vision_model_available: " << ((cap.server_serving && cap.vision_model_loaded) ? "yes" : "no") << "\n"
      << "projector_available: " << (cap.projector_loaded ? "yes" : "no") << "\n"
      << "image_input_ready: " << (cap.is_vision_ready() ? "yes" : "no") << "\n"
      << "model_id: " << (cap.model_id.empty() ? "(none)" : cap.model_id) << "\n"
      << "model_arch: " << (cap.model_architecture.empty() ? "(none)" : cap.model_architecture) << "\n"
      << "projector_id: " << (cap.projector_id.empty() ? "(none)" : cap.projector_id) << "\n"
      << "projector_type: " << (cap.projector_type.empty() ? "(none)" : cap.projector_type) << "\n"
      << "projector_bytes: " << cap.projector_bytes << "\n"
      << "image_max_tokens: " << cap.image_max_tokens << "\n"
      << "vision_status_reason: " << cap.reason << "\n"
      << "requests_total: " << agg.total_requests << "\n"
      << "requests_multimodal: " << agg.multimodal_requests << "\n"
      << "requests_text_only_fallback: " << agg.text_only_fallbacks << "\n"
      << "validation_failures: " << agg.validation_failures << "\n"
      << "requests_failed: " << agg.failed_requests << "\n"
      << "requests_cancelled: " << agg.cancelled_requests << "\n"
      << "frames_attached_total: " << agg.total_frames_attached << "\n"
      << "last_preprocessing_status: " << agg.last_preprocessing_status << "\n"
      << "last_duration_ms: " << agg.last_duration_ms << "\n"
      << "last_completion_tokens: "
      << (agg.last_usage_reported ? std::to_string(agg.last_completion_tokens) : "unreported") << "\n"
      << "last_reason: " << (agg.last_reason.empty() ? "(none)" : agg.last_reason) << "\n"
      << "budget_image_buffers: " << snap.budget.image_buffer_bytes << " (budgeted)\n"
      << "budget_temp_inference: " << snap.budget.temp_inference_bytes << " (budgeted)\n"
      << "budget_background_obs: " << snap.budget.background_observation_bytes << " (budgeted)\n";
  return oss.str();
}

}  // namespace orbit
