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

// The GMU's two interrupt lines and the guard around GPU interrupt handling (docs/Hardware/Qualcomm/AdrenoGmu.md sections 7.2 steps 6 and 10,
// 14, 15.5 step 6 and 15.6 step 2):
//
// - `gmu` (the AO block): WDOG_BITE (the GMU hung), FENCE_ERR (with AHB_FENCE_STATUS read for the log), HOST_AHB_BUS_ERROR;
// - `hfi` (GMU2HOST): the CM3 fault. Linux places it at bit 23, KGSL at bit 15; until a hardware test settles it (section 19) both are unmasked
//   and either counts as a firmware fault, as section 14 advises. MSGQ stays masked: the HFI channel polls.
// - the GPU-interrupt guard: the power-collapse keepalive and the wait for the AHB fence to allow writes, around the family unit's reading and
//   clearing of the RBBM interrupt state (section 14, KGSL's handler on every generation, A8xx included).
//
// The two fast routines (on_gmu_line, on_hfi_line) only read and write GMU registers and atomics, so they run in interrupt context on any core;
// what they saw is collected in atomic counters and fault bits that the GMU instance's thread half takes with take_faults(). Everything else
// here runs in a thread.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_gmu {

// AO_HOST_INTERRUPT_STATUS / _MASK / _CLR bits (section 5).
inline constexpr uint32_t kAoWdogBite = 1u << 0, kAoRsccComp = 1u << 1, kAoVdroop = 1u << 2, kAoFenceErr = 1u << 3, kAoDbdWakeup = 1u << 4,
                          kAoHostAhbBusError = 1u << 5;
inline constexpr uint32_t kAoUnmasked = kAoWdogBite | kAoFenceErr | kAoHostAhbBusError;
inline constexpr uint32_t kAoMask = ~kAoUnmasked;   // 0xffffffd6 (1 = masked)
// GMU2HOST_INTR_INFO CM3 fault, at Linux's bit 23 and KGSL's bit 15 (section 14).
inline constexpr uint32_t kCm3FaultLinux = 1u << 23, kCm3FaultKgsl = 1u << 15;
inline constexpr uint32_t kHfiUnmasked = kCm3FaultLinux | kCm3FaultKgsl;
inline constexpr uint32_t kHfiMask = ~kHfiUnmasked;   // 0xff7f7fff
inline constexpr uint32_t kAllMasked = 0xffffffffu;

// Fault bits for the thread half.
enum GmuFault : uint32_t {
  kFaultWatchdog = 1u << 0,   // WDOG_BITE: the GMU watchdog fired; mark the GMU hung and recover
  kFaultCm3 = 1u << 1,        // CM3_FAULT: the firmware faulted; mark hung and recover
};

class AdrenoGmuInterrupts {
 public:
  void bind(AdrenoGmuRegisterMap& map) { map_ = &map; }

  // Section 7.2 step 6: AO_HOST_INTERRUPT_CLR = all, MASK = ~(WDOG_BITE | FENCE_ERR | HOST_AHB_BUS_ERROR). The caller then enables the line.
  void unmask_gmu_line();
  // Section 7.2 step 10: GMU2HOST_INTR_CLR = all, MASK with both candidate CM3_FAULT bits unmasked. The caller then enables the line.
  void unmask_hfi_line();
  // Section 15.5 step 6 and 15.6 step 2: both masks to all-ones (the caller disables the lines first).
  void mask_all();

  // The fast routines: read the status, write it back to the clear register, record what it means. False: nothing was pending (not ours, the
  // line may be shared).
  bool on_gmu_line();
  bool on_hfi_line();

  // The fault bits gathered since the last call (GmuFault), cleared.
  uint32_t take_faults() { return __atomic_exchange_n(&faults_, 0, __ATOMIC_ACQ_REL); }
  uint32_t watchdog_count() const { return load(watchdog_); }
  uint32_t fence_error_count() const { return load(fence_errors_); }
  uint32_t bus_error_count() const { return load(bus_errors_); }
  uint32_t cm3_fault_count() const { return load(cm3_faults_); }
  // AHB_FENCE_STATUS as read at the last FENCE_ERR, and which CM3_FAULT bits fired so far (the hardware test of section 18 item 12).
  uint32_t last_fence_status() const { return load(last_fence_status_); }
  uint32_t cm3_fault_bits_seen() const { return load(cm3_bits_seen_); }

 private:
  static uint32_t load(const uint32_t& value) { return __atomic_load_n(&value, __ATOMIC_RELAXED); }
  static void add(uint32_t& value) { __atomic_add_fetch(&value, 1, __ATOMIC_RELAXED); }

  AdrenoGmuRegisterMap* map_ = nullptr;
  uint32_t faults_ = 0;
  uint32_t watchdog_ = 0, fence_errors_ = 0, bus_errors_ = 0, cm3_faults_ = 0, last_fence_status_ = 0, cm3_bits_seen_ = 0;
};

// ------------------------------------------------------------------------------------------------------------------- GPU interrupt guard

struct GpuInterruptGuard {
  bool serviced = true;          // false: the fence did not open; the caller must not read the RBBM interrupt state this time
  bool gmu_fault = false;        // A8xx (KGSL): a fence timeout is a GMU fault, start recovery
  uint32_t fence_value = 0;      // on a timeout: AO_AHB_FENCE_CTRL
  uint32_t unmasked_status = 0;  // on a timeout: GMU_RBBM_INT_UNMASKED_STATUS (the A8xx shadow at the same offset)
  bool keepalive_taken = false;
};

// Steps 1 and 2 of section 14: PWR_COL_KEEPALIVE = 1, then AO_AHB_FENCE_CTRL until it reads 0, every 1 us for up to 100 us. Nothing on wrapper
// chips. `hardware_scheduling` (KGSL's A8xx mode): the keepalive without the fence poll. On a timeout the keepalive is dropped again at once
// (step 5) and `serviced` is false. Runs in the thread half (the 1 us waits go through `time`).
[[nodiscard]] GpuInterruptGuard begin_gpu_interrupt(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, driver::ITimeSource& time,
                                                    bool hardware_scheduling = false);
// Step 5: PWR_COL_KEEPALIVE = 0, unless a hard fault is being handled (KGSL leaves the vote to the recovery, whose forced-off path clears it).
void end_gpu_interrupt(AdrenoGmuRegisterMap& map, GpuInterruptGuard& guard, bool hard_fault = false);

}  // namespace hardware::adreno_gmu
