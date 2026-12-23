/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Host tests only: the family unit's side of the xe interface (IIntelMemXeBackend) for the Intel memory-and-submission unit. Objects,
// VMs and queues are numbered tokens; every bind and exec job is recorded with its steps, batches and waits and answered with a new
// unsignalled fence the test signals; queue state (jobs in flight, banned, reset, ban reasons), purged objects and invalid PXP keys are
// set by the test; `fail_*` makes the next call of that kind fail with the given errno; `report_fault` plays the page-fault handler.
// Assumption: page tables and the scheduler are the family unit's; nothing here models them beyond what the ioctls hand over. Thread-safe.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp"

namespace drivertest {

class FakeIntelMemXeBackend final : public hardware::intel_mem::IIntelMemXeBackend {
 public:
  using Fence = hardware::intel_mem::IntelMemDmaFence;
  using FenceRef = SharedPointer<Fence>;
  struct BindRecord {
    uint64_t vm = 0, queue = 0;
    std::vector<hardware::intel_mem::XeBindStep> steps;
    std::vector<FenceRef> waits;
    hardware::intel_mem::XeUserFence user_fence;
    FenceRef fence;
  };
  struct ExecRecord {
    uint64_t queue = 0, vm = 0;
    std::vector<uint64_t> batches;
    std::vector<FenceRef> waits;
    hardware::intel_mem::XeUserFence user_fence;
    bool long_running = false;
    FenceRef fence;
  };
  struct UserFenceAfter {
    FenceRef fence;
    uint64_t address = 0, value = 0;
  };

  explicit FakeIntelMemXeBackend(allocators::IAllocator& allocator) : allocator_(allocator) {}

  int32_t create_object(const hardware::intel_mem::XeObjectDesc& desc, uint64_t* token) override {
    std::lock_guard<std::mutex> g(m_);
    if (take(fail_object)) return last_fail_;
    *token = ++next_;
    objects[*token] = desc;
    return 0;
  }
  void destroy_object(uint64_t token) override {
    std::lock_guard<std::mutex> g(m_);
    objects.erase(token);
    destroyed_objects.push_back(token);
  }
  bool object_purged(uint64_t token) override {
    std::lock_guard<std::mutex> g(m_);
    return purged.count(token) != 0;
  }
  void set_purgeable(uint64_t token, bool purgeable) override {
    std::lock_guard<std::mutex> g(m_);
    purgeable_state[token] = purgeable;
  }
  bool pxp_key_valid(uint64_t token) override {
    std::lock_guard<std::mutex> g(m_);
    return invalid_keys.count(token) == 0;
  }
  int32_t create_vm(uint32_t flags, uint64_t* token) override {
    std::lock_guard<std::mutex> g(m_);
    if (take(fail_vm)) return last_fail_;
    *token = ++next_;
    vms[*token] = flags;
    return 0;
  }
  void destroy_vm(uint64_t token) override {
    std::lock_guard<std::mutex> g(m_);
    vms.erase(token);
    fault_logs.erase(token);
    destroyed_vms.push_back(token);
  }
  void attach_fault_log(uint64_t token, const SharedPointer<hardware::intel_mem::IntelMemXeFaultLog>& log) override {
    std::lock_guard<std::mutex> g(m_);
    fault_logs[token] = log;
  }
  // The family unit's page-fault handler: a fault the GuC reported for the VM `token`. False when it was not kept.
  bool report_fault(uint64_t token, const hardware::intel_mem::XeVmFaultRecord& record) {
    SharedPointer<hardware::intel_mem::IntelMemXeFaultLog> log;
    {
      std::lock_guard<std::mutex> g(m_);
      auto it = fault_logs.find(token);
      if (it == fault_logs.end()) return false;
      log = it->second;
    }
    return log->add(record);
  }
  int32_t bind(const hardware::intel_mem::XeBindJob& job, FenceRef* fence) override {
    std::lock_guard<std::mutex> g(m_);
    if (take(fail_bind)) return last_fail_;
    BindRecord r;
    r.vm = job.vm_token;
    r.queue = job.queue_token;
    for (const auto& s : job.steps) r.steps.push_back(s);
    for (const auto& w : job.waits) r.waits.push_back(w);
    r.user_fence = job.user_fence;
    r.fence = FenceRef::make(allocator_, allocator_, true);
    *fence = r.fence;
    binds.push_back(r);
    return 0;
  }
  void invalidate_range(uint64_t vm, uint64_t start, uint64_t end) override {
    std::lock_guard<std::mutex> g(m_);
    invalidations.push_back({vm, start, end});
  }
  int32_t repin_userptrs(uint64_t) override {
    std::lock_guard<std::mutex> g(m_);
    ++repins;
    if (take(fail_repin)) return last_fail_;
    return 0;
  }
  int32_t create_queue(const hardware::intel_mem::XeQueueDesc& desc, uint64_t* token) override {
    std::lock_guard<std::mutex> g(m_);
    if (take(fail_queue)) return last_fail_;
    *token = ++next_;
    queues[*token] = desc;
    return 0;
  }
  void kill_queue(uint64_t token) override {
    std::lock_guard<std::mutex> g(m_);
    killed.push_back(token);
  }
  hardware::intel_mem::XeQueueStatus queue_status(uint64_t token) override {
    std::lock_guard<std::mutex> g(m_);
    auto it = status.find(token);
    return it == status.end() ? hardware::intel_mem::XeQueueStatus{} : it->second;
  }
  int32_t set_group_priority(uint64_t token, uint64_t priority) override {
    std::lock_guard<std::mutex> g(m_);
    if (take(fail_priority)) return last_fail_;
    queues[token].group_priority = priority;
    return 0;
  }
  int32_t submit(const hardware::intel_mem::XeExecJob& job, FenceRef* fence) override {
    std::lock_guard<std::mutex> g(m_);
    if (take(fail_submit)) return last_fail_;
    ExecRecord r;
    r.queue = job.queue_token;
    r.vm = job.vm_token;
    for (uint64_t b : job.batches) r.batches.push_back(b);
    for (const auto& w : job.waits) r.waits.push_back(w);
    r.user_fence = job.user_fence;
    r.long_running = job.long_running;
    r.fence = FenceRef::make(allocator_, allocator_, true);
    *fence = r.fence;
    execs.push_back(r);
    return 0;
  }
  void user_fence_after(const FenceRef& fence, uint64_t address, uint64_t value) override {
    std::lock_guard<std::mutex> g(m_);
    after.push_back({fence, address, value});
  }

  // Makes the next call of one kind fail with `errno_value` (negated by the fake).
  void fail_next(int& which, int32_t errno_value) {
    std::lock_guard<std::mutex> g(m_);
    which = 1;
    last_fail_ = -errno_value;
  }

  // State the test reads or sets (under no lock: tests touch it between calls, or use the accessors above from threads).
  std::map<uint64_t, hardware::intel_mem::XeObjectDesc> objects;
  std::vector<uint64_t> destroyed_objects;
  std::map<uint64_t, uint32_t> vms;
  std::vector<uint64_t> destroyed_vms;
  std::map<uint64_t, SharedPointer<hardware::intel_mem::IntelMemXeFaultLog>> fault_logs;
  std::map<uint64_t, hardware::intel_mem::XeQueueDesc> queues;
  std::vector<uint64_t> killed;
  std::map<uint64_t, hardware::intel_mem::XeQueueStatus> status;
  std::set<uint64_t> purged;
  std::map<uint64_t, bool> purgeable_state;
  std::set<uint64_t> invalid_keys;
  std::vector<BindRecord> binds;
  std::vector<ExecRecord> execs;
  std::vector<UserFenceAfter> after;
  struct Range {
    uint64_t vm, start, end;
  };
  std::vector<Range> invalidations;
  uint64_t repins = 0;
  int fail_object = 0, fail_vm = 0, fail_bind = 0, fail_queue = 0, fail_submit = 0, fail_repin = 0, fail_priority = 0;

 private:
  bool take(int& flag) {
    if (!flag) return false;
    flag = 0;
    return true;
  }
  allocators::IAllocator& allocator_;
  std::mutex m_;
  uint64_t next_ = 0x1000;
  int32_t last_fail_ = 0;
};

// A waiter on a test clock: a wait that is not satisfied moves the clock by its whole timeout (a bounded one); `hook` runs at the
// next wait (once) before the fence is looked at, to change user memory or signal something "while the caller sleeps".
class FakeIntelMemXeWaiter final : public hardware::intel_mem::IIntelMemFenceWaiter {
 public:
  uint64_t now_ns() override {
    std::lock_guard<std::mutex> g(m_);
    return now;
  }
  uint64_t tick_ns() override { return 4000000; }
  Result wait(const hardware::intel_mem::IntelMemDmaFence& fence, uint64_t timeout_ns) override {
    std::function<void()> h;
    {
      std::lock_guard<std::mutex> g(m_);
      ++waits;
      timeouts.push_back(timeout_ns);
      h = std::move(hook);
      hook = nullptr;
    }
    if (h) h();
    std::lock_guard<std::mutex> g(m_);
    if (interrupt) {
      interrupt = false;
      return Result::Interrupted;
    }
    if (fence.signaled()) {
      now += step_on_signal;
      return Result::Signaled;
    }
    if (timeout_ns != kForeverNs) now += timeout_ns;
    return Result::TimedOut;
  }
  uint64_t now = 1000000000;
  uint64_t step_on_signal = 0;
  bool interrupt = false;
  uint64_t waits = 0;
  std::vector<uint64_t> timeouts;
  std::function<void()> hook;

 private:
  std::mutex m_;
};

}  // namespace drivertest
