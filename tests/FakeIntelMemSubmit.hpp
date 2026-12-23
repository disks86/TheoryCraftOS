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

// A model of the family unit's scheduler behind IntelMemI915Execbuffer::submit(): every request it is asked to make, with its batch
// index, engines, parameters, the fences it waits for, the dwords emitted, and whether it was queued or skipped. A request's fence is a
// standalone fence the test signals (a skipped request's fence signals failed at once, as the scheduler's would). Ring space per call is
// set by the test, with an "oldest request" that frees the ring when it signals.
#pragma once

#include <memory>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Execbuffer.hpp"

namespace drivertest {

class FakeIntelMemSubmission final : public hardware::intel_mem::IIntelMemI915Submission {
 public:
  using Fence = hardware::intel_mem::IntelMemDmaFence;
  using FenceRef = SharedPointer<Fence>;

  struct Await {
    FenceRef fence;
    bool submit_only = false;
  };
  struct Request {
    uint32_t batch = 0;
    std::vector<uint32_t> engines;   // the engines it may run on
    hardware::intel_mem::I915RequestParams params;
    hardware::intel_mem::I915Sseu sseu;
    bool sseu_set = false;
    FenceRef fence;
    std::vector<Await> awaits;
    std::vector<uint32_t> dwords;
    bool queued = false;
    bool skipped = false;
    SharedPointer<hardware::intel_mem::I915RequestResources> resources;
  };

  explicit FakeIntelMemSubmission(allocators::IAllocator& allocator) : allocator_(allocator) {}

  uint32_t ring_space(hardware::intel_mem::IntelMemI915Context&, const hardware::intel_mem::I915ExecEngines&, uint32_t,
                      FenceRef* oldest) override {
    ++ring_queries;
    if (ring_full && ring_full->signaled()) ring_full = FenceRef();   // retired
    if (!ring_full) return 1 << 20;
    *oldest = ring_full;
    return space_when_full;
  }
  int32_t create_request(hardware::intel_mem::IntelMemI915Context&, const hardware::intel_mem::I915ExecEngines& engines, uint32_t batch,
                         const hardware::intel_mem::I915RequestParams& params, hardware::intel_mem::I915RequestSlot* slot) override {
    if (create_error != 0 && requests.size() + 1 >= create_error_at) return create_error;
    Request r;
    r.batch = batch;
    for (uint32_t s = 0; s < engines.siblings; ++s) r.engines.push_back(engines.engines[batch * engines.siblings + s]);
    r.params = params;
    r.sseu = engines.sseu;
    r.sseu_set = engines.sseu_set;
    r.fence = FenceRef::make(allocator_, allocator_, true);
    if (!r.fence) return -hardware::intel_mem::err::kNoMem;
    slot->token = requests.size();
    slot->fence = r.fence;
    requests.push_back(std::move(r));
    return 0;
  }
  int32_t await(hardware::intel_mem::I915RequestSlot& slot, const FenceRef& fence, bool submit_only) override {
    if (await_error != 0) return await_error;
    requests.at(slot.token).awaits.push_back(Await{fence, submit_only});
    return 0;
  }
  int32_t emit(hardware::intel_mem::I915RequestSlot& slot, ArrayView<const uint32_t> dwords) override {
    if (emit_error != 0) return emit_error;
    for (uint32_t d : dwords) requests.at(slot.token).dwords.push_back(d);
    return 0;
  }
  void queue(hardware::intel_mem::I915RequestSlot& slot, bool skip, SharedPointer<hardware::intel_mem::I915RequestResources> resources)
      override {
    Request& r = requests.at(slot.token);
    r.queued = true;
    r.skipped = skip;
    r.resources = std::move(resources);
    if (skip) (void)r.fence->signal(true);
  }
  void chipset_flush() override { ++chipset_flushes; }

  // Test side: the request finished (the scheduler retires it and drops its resources).
  void complete(size_t index) {
    (void)requests.at(index).fence->signal();
    requests.at(index).resources = SharedPointer<hardware::intel_mem::I915RequestResources>();
  }

  std::vector<Request> requests;
  FenceRef ring_full;               // while set and unsignalled: the ring has only space_when_full bytes
  uint32_t space_when_full = 512;
  uint32_t ring_queries = 0;
  uint32_t chipset_flushes = 0;
  int32_t create_error = 0;
  size_t create_error_at = 1;       // the n-th request (from 1) fails with create_error
  int32_t await_error = 0;
  int32_t emit_error = 0;

 private:
  allocators::IAllocator& allocator_;
};

}  // namespace drivertest
