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

// The KFD PROFILER ioctl (docs/Hardware/AMD/AmdgpuCore.md 17.2.7; AmdgpuCore.Kfd.md `kfd_ioctl_profiler_args`,
// `kfd_profiler_ops`): one process at a time locks a GPU device for performance counters and turns the counters on or off for
// every queue on it (a queue created while the device is locked starts with them on), a process asks for PTL to be disabled or
// lets it be enabled again (the PSP's PTL_PERF_MON_SET, counted over every requester of the device), and VERSION returns the
// profiler interface version 1.
//
// PMC (op 0) needs CAP_PERFMON (EPERM). Its lock field: 1 locks (EALREADY when the caller holds the device, EBUSY when another
// process does; with PTL on the device the lock also asks for PTL to be disabled, and that request's error is returned with the lock
// kept), 0 unlocks the caller's lock (and lets PTL go; EINVAL when the caller does not hold it), anything else is EINVAL. After a
// successful lock or unlock the counters of the device's queues are set by perfcount_enable (1: on, anything else: off).
// PTL_CONTROL (op 3): enable 0 asks for PTL off, anything else withdraws the request; EOPNOTSUPP on a device without PTL. A
// process's request counts once per GPU. An unknown gpu_id is EINVAL, an unknown op EINVAL.
//
// The end of a process (process_release) turns the counters off if it held the lock, drops the lock, and withdraws its PTL requests
// for good (a failed re-enable is not retried).
//
// Locking: one kernel::Mutex for the lock owner and one for the PTL count, as the reference; the device is called with them held and
// must not call back into this object.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

// One GPU device (all its KFD nodes share it): the PSP's PTL and the queue manager.
class IKfdProfilerDevice {
 public:
  // The PSP reports PTL as supported by the hardware.
  virtual bool ptl_supported() = 0;
  // PSP PTL_PERF_MON_SET with the device's preferred formats. 0 or a negative errno (kEopnotsupp without the PSP command).
  [[nodiscard]] virtual int ptl_control(bool enable) = 0;
  // Updates the MQD of every queue on the device: the compute performance counters on or off.
  virtual void set_perfcount(bool enable) = 0;

 protected:
  constexpr IKfdProfilerDevice() = default;
  ~IKfdProfilerDevice() = default;
};

class AmdCoreKfdProfiler {
 public:
  AmdCoreKfdProfiler(allocators::IAllocator& allocator, IKfdProfilerDevice& device);
  AmdCoreKfdProfiler(const AmdCoreKfdProfiler&) = delete;
  AmdCoreKfdProfiler& operator=(const AmdCoreKfdProfiler&) = delete;

  // `process`: the KFD process (any value but 0); `gpu_id`: the node it names (its PTL request is counted per node).
  // `op`: 1 lock, 0 unlock. 0 or a negative errno.
  [[nodiscard]] int lock(uint64_t process, uint32_t gpu_id, uint32_t op);
  [[nodiscard]] int ptl_disable_request(uint64_t process, uint32_t gpu_id);
  // `final`: the process is ending (a failed re-enable is not kept for a retry).
  [[nodiscard]] int ptl_disable_release(uint64_t process, uint32_t gpu_id, bool final);
  // The end of a process on the node `gpu_id` (called for each of its nodes on this device).
  void process_release(uint64_t process, uint32_t gpu_id);
  // PMC's perfcount_enable after a successful lock or unlock: every queue's counters on or off.
  void device_set_perfcount(bool enable) { device_.set_perfcount(enable); }

  // A new queue's MQD turns the counters on (compute_perfcount_enable) while a process holds the device.
  bool perfcount_forced() const;
  [[nodiscard]] Optional<uint64_t> owner() const;
  uint32_t ptl_disable_count() const;
  // The profiler's bit of the PTL disable bitmap.
  bool ptl_disabled_by_profiler() const;
  bool has_ptl_request(uint64_t process, uint32_t gpu_id) const;

 private:
  struct PtlRequest {
    uint64_t process = 0;
    uint32_t gpu_id = 0;
  };
  PtlRequest* find_request(uint64_t process, uint32_t gpu_id);
  const PtlRequest* find_request(uint64_t process, uint32_t gpu_id) const;

  IKfdProfilerDevice& device_;
  mutable kernel::Mutex owner_lock_;
  uint64_t owner_ = 0;   // 0: unlocked
  mutable kernel::Mutex ptl_lock_;
  uint32_t ptl_refs_ = 0;
  bool ptl_profiler_bit_ = false;
  Hive<PtlRequest> requests_;
};

// The process's view of its GPUs for PROFILER.
class IKfdProfilerNodes {
 public:
  // The profiler of the device behind one of the process's GPUs; nullptr when the process has no such GPU.
  virtual AmdCoreKfdProfiler* device(uint32_t gpu_id) = 0;
  // The caller has CAP_PERFMON (or CAP_SYS_ADMIN).
  virtual bool perfmon_capable() = 0;

 protected:
  constexpr IKfdProfilerNodes() = default;
  ~IKfdProfilerNodes() = default;
};
// PROFILER (kfd_ioctl_profiler_args); VERSION writes `version`. 0 or a negative errno; kEinval for a short buffer.
[[nodiscard]] int kfd_ioctl_profiler(ByteView args, IKfdProfilerNodes& nodes, uint64_t process);

}  // namespace hardware::amd_core
