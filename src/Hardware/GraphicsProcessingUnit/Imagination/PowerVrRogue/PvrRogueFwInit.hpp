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

// The firmware objects a PowerVR Rogue core needs before its firmware starts (docs/Hardware/Imagination/PowerVrRogue.md section 8, "Initialisation
// structures", and "Protocol after boot"): the connection control, OS init and system init structures at their fixed places in the config area; system
// data, OS data, runtime configuration, power-sync word, HWR info buffer, MMU sync word, GPU-utilisation control, register-configuration lists, trace-buffer control and its two
// buffers; the kernel CCB (128 slots of 88 bytes, its control block and its 128 return slots) and the firmware CCB (32 slots); and the fault page, a
// 4 KiB DMA page outside the heap filled with 0xDEADBEE0.
//
// Every object is uncached on the device side. initialize() writes every value section 8 gives; a hard reset (section 15) zeroes every object and runs
// it again, except the trace-buffer control object and its two buffers, which keep their contents.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmwareMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwProtocol.hpp"

namespace hardware::pvr_rogue {

struct FwInitInputs {
  const PvrRogueDeviceInfo* info = nullptr;
  uint32_t core_clock_hz = 0;             // the `core` clock rate (initial_core_clock_speed, core_clock_speed)
  uint32_t coremem_data_fw_address = 0;   // firmware address of the coremem data object (0: none)
  uint32_t trace_groups = 0;              // trace log groups (kTraceGroup*); 0: tracing off
};

class PvrRogueFwInit {
 public:
  explicit PvrRogueFwInit(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~PvrRogueFwInit() { destroy(); }
  PvrRogueFwInit(const PvrRogueFwInit&) = delete;
  PvrRogueFwInit& operator=(const PvrRogueFwInit&) = delete;

  // Allocates every object from `heap` and writes its init values (the trace buffer's too). A failure frees what was allocated.
  [[nodiscard]] FwMemoryError create(PvrRogueFirmwareHeap& heap, const FwInitInputs& inputs);
  void destroy();
  bool created() const { return osinit_.valid(); }
  // Section 15, hard reset step 4: every object but the trace-buffer control and its buffers zeroed, then initialised again (CCB offsets back to 0).
  void reinitialize();
  // FirmwareServices section 5 step 4: the new `core` rate in runtime_cfg.core_clock_speed (and in the values a hard reset writes again).
  void set_core_clock(uint32_t hertz);
  uint32_t core_clock_hz() const { return inputs_.core_clock_hz; }
  // Sets the trace groups in the trace-buffer control object (the caller sends LOGTYPE_UPDATE if the firmware runs).
  void set_trace_groups(uint32_t groups);

  const PvrRogueFwObject& connection() const { return connection_; }
  const PvrRogueFwObject& osinit() const { return osinit_; }
  const PvrRogueFwObject& sysinit() const { return sysinit_; }
  const PvrRogueFwObject& sysdata() const { return sysdata_; }
  const PvrRogueFwObject& osdata() const { return osdata_; }
  const PvrRogueFwObject& runtime_cfg() const { return runtime_cfg_; }
  const PvrRogueFwObject& power_sync() const { return power_sync_; }
  const PvrRogueFwObject& hwr_info() const { return hwr_info_; }
  const PvrRogueFwObject& mmu_sync() const { return mmu_sync_; }
  const PvrRogueFwObject& gpu_util() const { return gpu_util_; }
  const PvrRogueFwObject& reg_cfg() const { return reg_cfg_; }
  const PvrRogueFwObject& trace_ctl() const { return trace_ctl_; }
  const PvrRogueFwObject& trace_buffer(uint32_t thread) const { return trace_buffers_[thread < kTraceThreads ? thread : 0]; }
  const PvrRogueFwObject& kccb_ctl() const { return kccb_ctl_; }
  const PvrRogueFwObject& kccb() const { return kccb_; }
  const PvrRogueFwObject& kccb_rtn() const { return kccb_rtn_; }
  const PvrRogueFwObject& fwccb_ctl() const { return fwccb_ctl_; }
  const PvrRogueFwObject& fwccb() const { return fwccb_; }
  uint64_t fault_page_physical() const { return fault_page_.bus(); }
  ConstByteView fault_page() const { return ConstByteView(fault_page_.view()); }

 private:
  void write_init_values();
  void write_trace_values();
  void init_ccb(const PvrRogueFwObject& ctl, uint32_t slots);

  allocators::IAllocator& allocator_;
  FwInitInputs inputs_;
  PvrRogueFwObject connection_, osinit_, sysinit_;
  PvrRogueFwObject sysdata_, osdata_, runtime_cfg_, power_sync_, hwr_info_, mmu_sync_, gpu_util_, reg_cfg_;
  PvrRogueFwObject trace_ctl_, trace_buffers_[kTraceThreads];
  PvrRogueFwObject kccb_ctl_, kccb_, kccb_rtn_, fwccb_ctl_, fwccb_;
  driver::DmaBuffer fault_page_;
};

}  // namespace hardware::pvr_rogue
