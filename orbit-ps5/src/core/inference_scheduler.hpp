// Thin priority inference scheduler wrapping ORBIT's existing ResourceManager.
//
// Does NOT duplicate ResourceManager or create a second inference server.
// Enforces the single llama-server slot (-np 1):
//   - Interactive user requests ALWAYS take priority.
//   - In-flight background visual processing exposes a cancellation token and
//     is signaled immediately when an interactive request arrives or when
//     memory pressure reaches Critical.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include "core/resource_manager.hpp"

namespace orbit {

struct ScheduledTicket {
  std::uint64_t resource_ticket_id = 0;
  InferencePriority priority = InferencePriority::Interactive;
  SchedulerDecision decision = SchedulerDecision::RejectedBusy;
  std::shared_ptr<std::atomic<bool>> cancel_flag;
  std::string reason;

  bool allowed() const {
    return decision == SchedulerDecision::Allowed && resource_ticket_id != 0;
  }

  bool is_cancelled() const {
    return cancel_flag && cancel_flag->load();
  }
};

struct InferenceSchedulerStats {
  bool background_in_flight = false;
  std::uint32_t interactive_waiting = 0;
  std::uint64_t background_cancelled_count = 0;
  std::uint64_t background_deferred_count = 0;
  std::uint64_t interactive_preemptions = 0;
};

class InferenceScheduler {
 public:
  explicit InferenceScheduler(ResourceManager& resources);

  // Acquires the single inference slot for a user request. Cancels any active
  // background visual job and waits up to wait_ms for it to unwind.
  ScheduledTicket acquire_interactive(const std::string& label,
                                      bool requires_gpu_model = true,
                                      int wait_ms = 2000);

  // Attempts to acquire the single inference slot for background visual work.
  // Fails immediately if an interactive request is waiting, memory pressure is
  // Critical, unload is pending, or the slot is busy.
  ScheduledTicket try_acquire_background(const std::string& label,
                                         bool requires_gpu_model = true);

  // Cancels any currently active background visual job (e.g., on Critical
  // memory pressure, pause, disable, or shutdown).
  bool cancel_active_background(const char* reason = "cancelled");

  // Releases a previously granted ticket and wakes any waiting interactive caller.
  void release(ScheduledTicket& ticket);

  InferenceSchedulerStats stats() const;

 private:
  ResourceManager& resources_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::uint32_t interactive_waiting_ = 0;
  bool background_in_flight_ = false;
  std::uint64_t active_bg_ticket_id_ = 0;
  std::shared_ptr<std::atomic<bool>> active_bg_cancel_;
  std::uint64_t bg_cancelled_count_ = 0;
  std::uint64_t bg_deferred_count_ = 0;
  std::uint64_t interactive_preemptions_ = 0;
};

}  // namespace orbit
