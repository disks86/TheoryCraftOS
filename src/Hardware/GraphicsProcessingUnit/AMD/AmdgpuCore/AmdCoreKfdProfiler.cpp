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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfdProfiler.hpp"

namespace hardware::amd_core {

namespace k = uapi::kfd;
using namespace uapi_err;

AmdCoreKfdProfiler::AmdCoreKfdProfiler(allocators::IAllocator& allocator, IKfdProfilerDevice& device)
    : device_(device), requests_(allocator) {}

AmdCoreKfdProfiler::PtlRequest* AmdCoreKfdProfiler::find_request(uint64_t process, uint32_t gpu_id) {
  for (PtlRequest& r : requests_) {
    if (r.process == process && r.gpu_id == gpu_id) return &r;
  }
  return nullptr;
}

const AmdCoreKfdProfiler::PtlRequest* AmdCoreKfdProfiler::find_request(uint64_t process, uint32_t gpu_id) const {
  for (const PtlRequest& r : requests_) {
    if (r.process == process && r.gpu_id == gpu_id) return &r;
  }
  return nullptr;
}

// --- PTL -----------------------------------------------------------------------------------------------------------------------------

int AmdCoreKfdProfiler::ptl_disable_request(uint64_t process, uint32_t gpu_id) {
  if (!device_.ptl_supported()) [[unlikely]] return kEopnotsupp;
  kernel::ScopedMutex hold(ptl_lock_);
  if (find_request(process, gpu_id) != nullptr) return 0;   // asked before: counted once
  // The record first, so that nothing has to be undone at the PSP when there is no memory for it.
  PtlRequest* request = requests_.emplace();
  if (request == nullptr) [[unlikely]] return kEnomem;
  request->process = process;
  request->gpu_id = gpu_id;
  if (ptl_refs_ == 0) {
    const int r = device_.ptl_control(false);
    if (r != 0) [[unlikely]] {
      (void)requests_.erase(request);
      return r;
    }
  }
  ++ptl_refs_;
  ptl_profiler_bit_ = true;
  return 0;
}

int AmdCoreKfdProfiler::ptl_disable_release(uint64_t process, uint32_t gpu_id, bool final) {
  if (!device_.ptl_supported()) [[unlikely]] return kEopnotsupp;
  kernel::ScopedMutex hold(ptl_lock_);
  PtlRequest* request = find_request(process, gpu_id);
  if (request == nullptr) return 0;   // nothing asked
  int r = 0;
  if (--ptl_refs_ == 0) {
    ptl_profiler_bit_ = false;
    r = device_.ptl_control(true);
    if (r != 0 && !final) [[unlikely]] {
      // Kept: the process may try again. An ending process gives up the request whatever happened.
      ++ptl_refs_;
      ptl_profiler_bit_ = true;
      return r;
    }
  }
  (void)requests_.erase(request);
  return r;
}

// --- the device lock -----------------------------------------------------------------------------------------------------------------

int AmdCoreKfdProfiler::lock(uint64_t process, uint32_t gpu_id, uint32_t op) {
  {
    kernel::ScopedMutex hold(owner_lock_);
    if (op == 1) {
      if (owner_ == process) return kEalready;
      if (owner_ != 0) return kEbusy;
      owner_ = process;
    } else if (op == 0 && owner_ != 0 && owner_ == process) {
      owner_ = 0;
    } else {
      return kEinval;
    }
  }
  // Outside the owner lock, as the reference: the PTL count has its own.
  if (!device_.ptl_supported()) return 0;
  return op == 1 ? ptl_disable_request(process, gpu_id) : ptl_disable_release(process, gpu_id, false);
}

void AmdCoreKfdProfiler::process_release(uint64_t process, uint32_t gpu_id) {
  {
    kernel::ScopedMutex hold(owner_lock_);
    if (owner_ != 0 && owner_ == process) {
      device_.set_perfcount(false);
      owner_ = 0;
    }
  }
  if (device_.ptl_supported()) (void)ptl_disable_release(process, gpu_id, true);
}

bool AmdCoreKfdProfiler::perfcount_forced() const {
  kernel::ScopedMutex hold(owner_lock_);
  return owner_ != 0;
}

Optional<uint64_t> AmdCoreKfdProfiler::owner() const {
  kernel::ScopedMutex hold(owner_lock_);
  if (owner_ == 0) return {};
  return owner_;
}

uint32_t AmdCoreKfdProfiler::ptl_disable_count() const {
  kernel::ScopedMutex hold(ptl_lock_);
  return ptl_refs_;
}

bool AmdCoreKfdProfiler::ptl_disabled_by_profiler() const {
  kernel::ScopedMutex hold(ptl_lock_);
  return ptl_profiler_bit_;
}

bool AmdCoreKfdProfiler::has_ptl_request(uint64_t process, uint32_t gpu_id) const {
  kernel::ScopedMutex hold(ptl_lock_);
  return find_request(process, gpu_id) != nullptr;
}

// --- PROFILER ------------------------------------------------------------------------------------------------------------------------

int kfd_ioctl_profiler(ByteView args, IKfdProfilerNodes& nodes, uint64_t process) {
  namespace f = k::kfd_ioctl_profiler_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const auto field = [&](const uapi::UapiField& which) { return static_cast<uint32_t>(uapi_get(args, which).value_or(0)); };
  switch (field(f::op)) {
    case k::kfd_profiler_ops::kKfdIocProfilerVersion:
      (void)uapi_put(args, f::version, k::kKfdIocProfilerVersionNum);
      return 0;
    case k::kfd_profiler_ops::kKfdIocProfilerPmc: {
      if (!nodes.perfmon_capable()) [[unlikely]] return kEperm;
      const uint32_t gpu_id = field(f::pmc_gpu_id);
      AmdCoreKfdProfiler* device = nodes.device(gpu_id);
      if (device == nullptr) [[unlikely]] return kEinval;
      const int r = device->lock(process, gpu_id, field(f::pmc_lock));
      if (r != 0) [[unlikely]] return r;
      device->device_set_perfcount(field(f::pmc_perfcount_enable) == 1);
      return 0;
    }
    case k::kfd_profiler_ops::kKfdIocProfilerPtlControl: {
      const uint32_t gpu_id = field(f::ptl_gpu_id);
      AmdCoreKfdProfiler* device = nodes.device(gpu_id);
      if (device == nullptr) [[unlikely]] return kEinval;
      return field(f::ptl_enable) == 0 ? device->ptl_disable_request(process, gpu_id)
                                       : device->ptl_disable_release(process, gpu_id, false);
    }
    default:
      return kEinval;
  }
}

}  // namespace hardware::amd_core
