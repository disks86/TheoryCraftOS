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

// The i915 kernel-to-user interface of one Gen4/G4X/Ironlake device (docs/Hardware/Intel/Gen4Gen5.md section 17; the ioctls themselves
// are MemoryAndSubmission's, MemoryAndSubmission.md 17.1): the device-wide parts and one open DRM file, put together on the running
// IntelGen4Core.
//
//  - IntelGen4I915Device: the facts (GETPARAM, QUERY), the GEM object manager on this unit's storage (IntelGen4I915Memory), the GGTT
//    user range as the one address space (IntelMemI915Bindings), the device state (wedged, reset count), the scheduler and its polling
//    fence waiter, and the DRM sync objects. Created after the core started; destroyed before the core stops (it gives the user range
//    back). service(): one pump of the scheduler (completion, hang check), for a thread that polls while nobody waits.
//  - IntelGen4I915File: one open file: its contexts (IntelMemI915File, the default context made at open), GEM handles, sync objects
//    and execbuffer; GET_RESET_STATS sees the hangs its requests were in (the file is the scheduler's reset sink for them).
//
// The DRM layer that turns ioctl numbers into these calls, sync-file descriptors (IIntelMemSyncFiles) and the CPU mapping of objects
// (IIntelGen4UserMapper) are the integration's (R8): the device takes them as given.
//
// Threads: every call may come from any thread; the parts lock themselves (see each class).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Core.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4I915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4I915Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4I915Scheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Bind.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Execbuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Gem.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemSyncObj.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen4 {

struct IntelGen4I915Config {
  IntelGen4Core* core = nullptr;                      // running
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  intel_mem::IIntelMemSyncFiles* sync_files = nullptr;   // the kernel's sync-file descriptors
  IIntelGen4UserMapper* mapper = nullptr;             // null: no CPU mappings (R8)
  uint8_t revision = 0;
  bool vtd_active = false;
  uint64_t fsb_hz = 0;                                // 965: for CS_TIMESTAMP_FREQUENCY (0: unknown)
  uint64_t system_memory_bytes = 0;
  uint64_t system_memory_free = 0;
  uint64_t tick_us = 1000;                            // the scheduler tick (GEM_WAIT's rounding)
};

class IntelGen4I915Device {
 public:
  // Null with `*status` set: BadArgument for a missing part of `config` or inconsistent memory sizes, NotReady when the core does not
  // run, NoSpace when the GGTT has no room for a user range, OutOfMemory.
  static UniquePointer<IntelGen4I915Device> create(const IntelGen4I915Config& config, MemStatus* status);
  explicit IntelGen4I915Device(const IntelGen4I915Config& config);
  ~IntelGen4I915Device();   // requests failed, bindings and objects dropped, the user range given back
  IntelGen4I915Device(const IntelGen4I915Device&) = delete;
  IntelGen4I915Device& operator=(const IntelGen4I915Device&) = delete;

  const intel_mem::I915DeviceFacts& facts() const { return facts_; }
  intel_mem::IntelMemI915Gem& gem() { return *gem_; }
  intel_mem::IntelMemI915Bindings& bindings() { return *bindings_; }
  intel_mem::IntelMemI915DeviceState& state() { return state_; }
  IntelGen4I915Scheduler& scheduler() { return scheduler_; }
  IntelGen4I915Waiter& waiter() { return waiter_; }
  intel_mem::IntelMemSyncObjects& sync() { return *sync_; }
  IntelGen4I915Memory& memory() { return memory_; }
  IntelGen4Core& core() { return core_; }
  allocators::IAllocator& allocator() { return allocator_; }
  uint64_t user_start() const { return user_start_; }
  uint64_t user_end() const { return user_end_; }

  // One pump of the scheduler.
  void service() { scheduler_.pump(); }
  // DRM_IOCTL_I915_GETPARAM / QUERY / REG_READ for any file.
  [[nodiscard]] int32_t getparam(const intel_mem::IntelMemCaller& caller, const intel_mem::uapi_i915::I915Getparam& arg,
                                 intel_mem::IIntelMemUserMemory& user);
  [[nodiscard]] int32_t query(const intel_mem::IntelMemCaller& caller, const intel_mem::uapi_i915::I915Query& arg,
                              intel_mem::IIntelMemUserMemory& user);

 private:
  [[nodiscard]] MemStatus init();

  IntelGen4I915Config config_;
  IntelGen4Core& core_;
  allocators::IAllocator& allocator_;
  intel_mem::I915DeviceFacts facts_;
  intel_mem::I915GemConfig gem_config_;
  intel_mem::IntelMemI915DeviceState state_;
  IntelGen4I915Memory memory_;
  IntelGen4I915Scheduler scheduler_;
  IntelGen4I915Waiter waiter_;
  UniquePointer<intel_mem::IntelMemI915Gem> gem_;
  UniquePointer<intel_mem::IntelMemI915Bindings> bindings_;
  UniquePointer<intel_mem::IntelMemSyncObjects> sync_;
  uint64_t user_start_ = 0, user_end_ = 0;
  bool range_taken_ = false;
};

class IntelGen4I915File final : private IIntelGen4I915ResetSink, private intel_mem::IIntelMemI915Submission {
 public:
  explicit IntelGen4I915File(IntelGen4I915Device& device);
  ~IntelGen4I915File();
  IntelGen4I915File(const IntelGen4I915File&) = delete;
  IntelGen4I915File& operator=(const IntelGen4I915File&) = delete;

  // The default context (IntelMemI915File::open): 0, ENOMEM.
  [[nodiscard]] int32_t open();

  intel_mem::IntelMemI915File& contexts() { return contexts_; }
  intel_mem::IntelMemI915GemFile& objects() { return objects_; }
  intel_mem::IntelMemSyncObjFile& syncobjs() { return syncobjs_; }
  // DRM_IOCTL_I915_GEM_EXECBUFFER2(_WR). `nonblocking`: the file's O_NONBLOCK.
  [[nodiscard]] int32_t execbuffer(intel_mem::uapi_i915::I915GemExecbuffer2* args, const intel_mem::IntelMemCaller& caller,
                                   intel_mem::IIntelMemUserMemory& user, bool nonblocking);

 private:
  // IIntelGen4I915ResetSink: the contexts of this file's requests.
  void guilty(intel_mem::IntelMemI915Context& context) override { contexts_.note_guilty(context); }
  void victim(intel_mem::IntelMemI915Context& context) override { contexts_.note_victim(context); }
  // IIntelMemI915Submission: the scheduler, with this file as the reset sink of the requests it makes.
  uint32_t ring_space(intel_mem::IntelMemI915Context& context, const intel_mem::I915ExecEngines& engines, uint32_t batch,
                      SharedPointer<intel_mem::IntelMemDmaFence>* oldest) override {
    return device_.scheduler().ring_space(context, engines, batch, oldest);
  }
  [[nodiscard]] int32_t create_request(intel_mem::IntelMemI915Context& context, const intel_mem::I915ExecEngines& engines, uint32_t batch,
                                       const intel_mem::I915RequestParams& params, intel_mem::I915RequestSlot* slot) override {
    return device_.scheduler().create_request_for(this, context, engines, batch, params, slot);
  }
  [[nodiscard]] int32_t await(intel_mem::I915RequestSlot& slot, const SharedPointer<intel_mem::IntelMemDmaFence>& fence,
                              bool submit_only) override {
    return device_.scheduler().await(slot, fence, submit_only);
  }
  [[nodiscard]] int32_t emit(intel_mem::I915RequestSlot& slot, ArrayView<const uint32_t> dwords) override {
    return device_.scheduler().emit(slot, dwords);
  }
  void queue(intel_mem::I915RequestSlot& slot, bool skip, SharedPointer<intel_mem::I915RequestResources> resources) override {
    device_.scheduler().queue(slot, skip, static_cast<SharedPointer<intel_mem::I915RequestResources>&&>(resources));
  }
  void chipset_flush() override { device_.scheduler().chipset_flush(); }

  IntelGen4I915Device& device_;
  intel_mem::IntelMemI915File contexts_;
  intel_mem::IntelMemI915GemFile objects_;
  intel_mem::IntelMemSyncObjFile syncobjs_;
  intel_mem::IntelMemI915Execbuffer execbuffer_;
};

}  // namespace hardware::intel_gen4
