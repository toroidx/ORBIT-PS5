// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/inference_scheduler.hpp"

#include <chrono>

namespace orbit {

InferenceScheduler::InferenceScheduler(ResourceManager& resources) : resources_(resources) {}

ScheduledTicket InferenceScheduler::acquire_interactive(const std::string& label,
                                                        bool requires_gpu_model,
                                                        int wait_ms) {
  ScheduledTicket out;
  out.priority = InferencePriority::Interactive;

  {
    std::unique_lock<std::mutex> lock(mutex_);
    ++interactive_waiting_;

    if (background_in_flight_ && active_bg_cancel_) {
      if (!active_bg_cancel_->exchange(true)) {
        ++bg_cancelled_count_;
        ++interactive_preemptions_;
      }
      if (wait_ms > 0) {
        cv_.wait_for(lock, std::chrono::milliseconds(wait_ms),
                     [this]() { return !background_in_flight_; });
      }
    }
    --interactive_waiting_;
  }

  const auto ticket =
      resources_.try_acquire_inference(InferencePriority::Interactive, requires_gpu_model, label);
  out.resource_ticket_id = ticket.id;
  out.decision = ticket.decision;
  out.reason = ticket.reason;
  return out;
}

ScheduledTicket InferenceScheduler::try_acquire_background(const std::string& label,
                                                           bool requires_gpu_model) {
  ScheduledTicket out;
  out.priority = InferencePriority::Background;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (interactive_waiting_ > 0) {
      ++bg_deferred_count_;
      out.decision = SchedulerDecision::RejectedBusy;
      out.reason = "Deferred: interactive user request waiting";
      return out;
    }
    if (resources_.pressure_level() == PressureLevel::Critical) {
      ++bg_deferred_count_;
      out.decision = SchedulerDecision::RejectedMemoryPressure;
      out.reason = "Background visual processing disabled under critical memory pressure";
      return out;
    }
  }

  const auto ticket =
      resources_.try_acquire_inference(InferencePriority::Background, requires_gpu_model, label);
  out.resource_ticket_id = ticket.id;
  out.decision = ticket.decision;
  out.reason = ticket.reason;
  if (!ticket.allowed()) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++bg_deferred_count_;
    return out;
  }

  auto cancel = std::make_shared<std::atomic<bool>>(false);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    background_in_flight_ = true;
    active_bg_ticket_id_ = ticket.id;
    active_bg_cancel_ = cancel;
  }
  out.cancel_flag = std::move(cancel);
  return out;
}

bool InferenceScheduler::cancel_active_background(const char* /*reason*/) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!background_in_flight_ || !active_bg_cancel_) return false;
  if (!active_bg_cancel_->exchange(true)) {
    ++bg_cancelled_count_;
  }
  return true;
}

void InferenceScheduler::release(ScheduledTicket& ticket) {
  if (ticket.resource_ticket_id == 0) return;
  const std::uint64_t tid = ticket.resource_ticket_id;
  ticket.resource_ticket_id = 0;

  resources_.release_inference(tid);

  bool notify = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (tid == active_bg_ticket_id_) {
      background_in_flight_ = false;
      active_bg_ticket_id_ = 0;
      active_bg_cancel_.reset();
      notify = true;
    }
  }
  if (notify) {
    cv_.notify_all();
  }
}

InferenceSchedulerStats InferenceScheduler::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  InferenceSchedulerStats s;
  s.background_in_flight = background_in_flight_;
  s.interactive_waiting = interactive_waiting_;
  s.background_cancelled_count = bg_cancelled_count_;
  s.background_deferred_count = bg_deferred_count_;
  s.interactive_preemptions = interactive_preemptions_;
  return s;
}

}  // namespace orbit
