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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4I915Device.hpp"

namespace hardware::intel_gen4 {

using namespace intel_mem;

UniquePointer<IntelGen4I915Device> IntelGen4I915Device::create(const IntelGen4I915Config& config, MemStatus* status) {
  *status = MemStatus::BadArgument;
  if (!config.core || !config.allocator || !config.time || !config.sync_files) [[unlikely]] return UniquePointer<IntelGen4I915Device>();
  UniquePointer<IntelGen4I915Device> device = UniquePointer<IntelGen4I915Device>::make(*config.allocator, config);
  if (!device) [[unlikely]] {
    *status = MemStatus::OutOfMemory;
    return device;
  }
  *status = device->init();
  if (*status != MemStatus::Ok) [[unlikely]] device.reset();
  return device;
}

IntelGen4I915Device::IntelGen4I915Device(const IntelGen4I915Config& config)
    : config_(config),
      core_(*config.core),
      allocator_(*config.allocator),
      memory_(*config.core, *config.allocator, config.mapper),
      scheduler_(*config.core, state_, *config.time, *config.allocator),
      waiter_(scheduler_, *config.time, config.tick_us) {}

IntelGen4I915Device::~IntelGen4I915Device() {
  // The requests first (they hold objects and contexts), then the bindings (their GGTT entries go back to scratch), the objects, and
  // last the range the bindings lived in.
  scheduler_.shutdown();
  sync_.reset();
  bindings_.reset();
  gem_.reset();
  if (range_taken_) core_.release_user_range();
}

MemStatus IntelGen4I915Device::init() {
  if (!core_.running()) [[unlikely]] return MemStatus::NotReady;
  Gen4I915Inputs inputs;
  inputs.video_started = core_.features().video_ring;
  inputs.fsb_hz = config_.fsb_hz;
  inputs.system_memory_bytes = config_.system_memory_bytes;
  inputs.system_memory_free = config_.system_memory_free;
  inputs.vtd_active = config_.vtd_active;
  MemStatus status = make_gen4_i915_facts(core_.row(), config_.revision, inputs, &facts_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  gem_config_ = gen4_gem_config(core_.group(), core_.swizzle());

  uint64_t mappable_end = 0;
  status = core_.reserve_user_range(&user_start_, &user_end_, &mappable_end);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  range_taken_ = true;
  memory_.set_user_range(user_start_, user_end_);

  gem_ = UniquePointer<IntelMemI915Gem>::make(allocator_, facts_, gem_config_, memory_, waiter_, allocator_);
  if (!gem_) [[unlikely]] return MemStatus::OutOfMemory;
  bindings_ = UniquePointer<IntelMemI915Bindings>::make(allocator_, *gem_, memory_, waiter_, allocator_);
  if (!bindings_) [[unlikely]] return MemStatus::OutOfMemory;
  gem_->set_observer(bindings_.get());
  I915SpaceConfig space;
  space.token = 0;
  space.start = user_start_;
  space.end = user_end_;
  space.mappable_end = mappable_end;
  space.ggtt = true;
  space.aliasing = false;
  space.guard_page = false;   // the guard page between cache levels is Sandy Bridge's (9.2 of MemoryAndSubmission)
  const int32_t set = bindings_->set_ggtt(space);
  if (set != 0) [[unlikely]] return set == -err::kNoMem ? MemStatus::OutOfMemory : MemStatus::BadArgument;
  sync_ = UniquePointer<IntelMemSyncObjects>::make(allocator_, waiter_, *config_.sync_files, allocator_);
  if (!sync_) [[unlikely]] return MemStatus::OutOfMemory;
  return MemStatus::Ok;
}

int32_t IntelGen4I915Device::getparam(const IntelMemCaller& caller, const uapi_i915::I915Getparam& arg, IIntelMemUserMemory& user) {
  return i915_getparam(facts_, caller, arg, user);
}

int32_t IntelGen4I915Device::query(const IntelMemCaller& caller, const uapi_i915::I915Query& arg, IIntelMemUserMemory& user) {
  return i915_query(facts_, caller, arg, user);
}

// ---------------------------------------------------------------- one open file

IntelGen4I915File::IntelGen4I915File(IntelGen4I915Device& device)
    : device_(device),
      contexts_(device.facts(), device.state(), device.memory(), device.allocator(), device.core().ggtt_bytes()),
      objects_(device.gem(), device.allocator()),
      syncobjs_(device.sync(), device.allocator()),
      execbuffer_(device.facts(), device.state(), contexts_, device.gem(), objects_, device.sync(), syncobjs_, device.bindings(),
                  device.allocator()) {}

IntelGen4I915File::~IntelGen4I915File() { device_.scheduler().forget_sink(this); }

int32_t IntelGen4I915File::open() { return contexts_.open(); }

int32_t IntelGen4I915File::execbuffer(uapi_i915::I915GemExecbuffer2* args, const IntelMemCaller& caller, IIntelMemUserMemory& user,
                                      bool nonblocking) {
  return execbuffer_.execute(args, caller, user, *this, nonblocking);
}

}  // namespace hardware::intel_gen4
