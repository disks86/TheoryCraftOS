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

// The firmware objects a PowerVR Volcanic core needs before its firmware starts (docs/Hardware/Imagination/PowerVrRogue.Volcanic.md section 8,
// "Initialisation structures" and "Protocol after boot"; section 15 for the power units), in the DDK default layouts of
// PowerVrRogue.VolcanicFirmwareInterface.md (PvrRogueVolcanicFwif.hpp):
//
//   config sub-heap   connection control at + 0, OSINIT (128 bytes) at + 64 KiB, SYSINIT (544 bytes) at + 128 KiB
//   main sub-heap     SYSDATA, OSDATA, RUNTIME_CFG, the power-sync word, the HWR info buffer, the MMU sync word, the GPU-utilisation block, the
//                     register-configuration lists, the trace-buffer control and one trace buffer per firmware thread; the kernel CCB (1024 slots
//                     of 112 bytes, a 16-byte control block, 1024 return slots) and the firmware CCB (32 slots)
//   fault page        4 KiB of DMA memory outside the heap (SYSINIT sFaultPhysAddr)
//
// SYSDATA, OSDATA and the trace-buffer control have a second layout on cores with one firmware thread (every RISC-V core); the thread count follows the
// companion's rule (two threads on a META core with at least 96 KiB of core memory and PIPELINED_DATAMASTERS_VERSION 0). The open-source-firmware
// layouts are not used: the driver is built as the DDK default build (VolcanicDriverBuild), and the firmware file check refuses an image whose
// OPEN_SOURCE option differs.
//
// Every object is uncached on the device side. A hard reset zeroes every object but the trace buffers and writes the init values again.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmwareMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanic.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFwProtocol.hpp"

namespace hardware::pvr_rogue {

// The members whose place depends on the firmware thread count.
struct VolcanicFwLayout {
  uint32_t threads = 2;
  uint32_t sysdata_bytes = vfwif::Sysdata::kSize;
  vfwif::Member sysdata_pow_state = vfwif::Sysdata::ePowState;
  vfwif::Member sysdata_config_flags = vfwif::Sysdata::ui32ConfigFlags;
  vfwif::Member sysdata_hwr_state_flags = vfwif::Sysdata::ui32HWRStateFlags;
  uint32_t osdata_bytes = vfwif::Osdata::kSize;
  vfwif::Member osdata_interrupt_count = vfwif::Osdata::aui32InterruptCount;   // u32 per thread
  vfwif::Member osdata_kccb_executed = vfwif::Osdata::ui32KCCBCmdsExecuted;
  vfwif::Member osdata_power_sync = vfwif::Osdata::sPowerSync;
  uint32_t tracebuf_bytes = vfwif::Tracebuf::kSize;
  vfwif::Member tracebuf_log_type = vfwif::Tracebuf::ui32LogType;
  vfwif::Member tracebuf_spaces = vfwif::Tracebuf::sTraceBuf;                  // RGXFWIF_TRACEBUF_SPACE per thread
  vfwif::Member tracebuf_size_dwords = vfwif::Tracebuf::ui32TraceBufSizeInDWords;
  vfwif::Member tracebuf_flags = vfwif::Tracebuf::ui32TracebufFlags;
};
inline constexpr uint32_t kVolcanicMaxFwThreads = 2;
// RGXFW_THREAD_NUM of the companion's build table.
uint32_t volcanic_firmware_threads(const PvrRogueVolcanicInfo& info);
VolcanicFwLayout volcanic_fw_layout(const PvrRogueVolcanicInfo& info);

// Section 15: every SPU of the core ((1 << NUM_SPU) - 1) and every ray-acceleration cluster ((1 << RAC count) - 1). The RAC count is not defined by the
// document; it is the DDK's (rgxbvnc.c): NUM_SPU with RT_RAC_PER_SPU, else 1, on cores with RAY_TRACING_ARCH > 1; 0 otherwise.
uint32_t volcanic_all_spu_mask(const PvrRogueVolcanicInfo& info);
uint32_t volcanic_rac_count(const PvrRogueVolcanicInfo& info);
uint32_t volcanic_all_rac_mask(const PvrRogueVolcanicInfo& info);

// Section 8, SYSINIT: the heap bases the firmware is given.
namespace vheap {
inline constexpr uint64_t kPdsExecBase = 0xDA'0000'0000ull, kUscExecBase = 0xE0'0000'0000ull;
inline constexpr uint64_t kFbcdcStateTableBase = 0xEC'0000'0000ull, kFbcdcLargeStateTableBase = 0xEC'4000'0000ull, kTextureHeapBase = 0xF0'0000'0000ull;
inline constexpr uint64_t kPdsIndirectHeapBase = 0xED'0000'0000ull;
}  // namespace vheap
inline constexpr uint32_t kVolcanicFaultPagePattern = 0xDEADBEE0u;
inline constexpr uint32_t kVolcanicTraceBufferDwords = static_cast<uint32_t>(vfwif::RGXFW_TRACE_BUF_DEFAULT_SIZE_IN_DWORDS);

struct VolcanicFwInitInputs {
  const PvrRogueVolcanicInfo* info = nullptr;
  uint32_t core_clock_hz = 0;            // ui32InitialCoreClockSpeed, RUNTIME_CFG.ui32CoreClockSpeed (from the platform)
  uint32_t soc_clock_hz = 0;             // ui32InitialSOCClockSpeed, ui32SOCClockSpeed
  uint32_t active_pm_latency_ms = 0;     // ui32InitialActivePMLatencyms, ui32ActivePMLatencyms
  uint32_t available_spu_mask = ~0u;     // the AvailablePowUnitsMask application hint (ANDed with the core's SPUs)
  uint32_t available_rac_mask = ~0u;     // the AvailableRACMask hint (ANDed with the core's RACs)
  uint32_t log_type = 0;                 // RGXFWIF_TRACEBUF.ui32LogType: 0 tracing off, else RGXFWIF_LOG_TYPE_TRACE | groups
};

enum class VolcanicInitError : uint8_t {
  None,
  NotReady,      // no core information, or the heap was not initialised for a Volcanic core
  SpuMask,       // the available SPU mask leaves no SPU powered (section 15 step 1)
  OutOfSpace,    // the main sub-heap is full
  OutOfMemory,   // no device memory
  BadRange,      // a fixed placement failed
  Unreachable,   // memory above what the bus or the GPU MMU can address
};
const char* volcanic_init_error_name(VolcanicInitError error);

class PvrRogueVolcanicFwInit {
 public:
  explicit PvrRogueVolcanicFwInit(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~PvrRogueVolcanicFwInit() { destroy(); }
  PvrRogueVolcanicFwInit(const PvrRogueVolcanicFwInit&) = delete;
  PvrRogueVolcanicFwInit& operator=(const PvrRogueVolcanicFwInit&) = delete;

  // Allocates every object from `heap` (initialised with volcanic = true) and writes its init values. A failure frees what was allocated.
  [[nodiscard]] VolcanicInitError create(PvrRogueFirmwareHeap& heap, const VolcanicFwInitInputs& inputs);
  void destroy();
  bool created() const { return osinit_.valid(); }
  // Hard reset: every object but the trace buffers zeroed and initialised again (CCB offsets back to 0, the SPU state the current one).
  void reinitialize();

  const VolcanicFwLayout& layout() const { return layout_; }
  const PvrRogueVolcanicInfo& info() const { return *inputs_.info; }
  uint32_t all_spu_mask() const { return all_spu_; }
  uint32_t all_rac_mask() const { return all_rac_; }
  // RUNTIME_CFG.ui32PowUnitsState / ui32RACUnitsState (section 15 step 2 writes the new state here before POW is sent).
  uint32_t spu_state() const { return spu_state_; }
  void set_spu_state(uint32_t mask);
  void set_core_clock(uint32_t hertz);
  // ui32ActivePMLatencyms and bActivePMLatencyPersistant (APM_LATENCY_CHANGE is sent by the caller).
  void set_active_pm_latency(uint32_t ms, bool persistent);
  // ui32LogType (LOGTYPE_UPDATE is sent by the caller).
  void set_log_type(uint32_t log_type);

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
  const PvrRogueFwObject& trace_buffer(uint32_t thread) const { return trace_buffers_[thread < kVolcanicMaxFwThreads ? thread : 0]; }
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

  allocators::IAllocator& allocator_;
  VolcanicFwInitInputs inputs_;
  VolcanicFwLayout layout_;
  uint32_t all_spu_ = 0, all_rac_ = 0, spu_state_ = 0, rac_state_ = 0;
  bool apm_persistent_ = true;
  PvrRogueFwObject connection_, osinit_, sysinit_;
  PvrRogueFwObject sysdata_, osdata_, runtime_cfg_, power_sync_, hwr_info_, mmu_sync_, gpu_util_, reg_cfg_;
  PvrRogueFwObject trace_ctl_, trace_buffers_[kVolcanicMaxFwThreads];
  PvrRogueFwObject kccb_ctl_, kccb_, kccb_rtn_, fwccb_ctl_, fwccb_;
  driver::DmaBuffer fault_page_;
};

}  // namespace hardware::pvr_rogue
