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

// KGSL's GMU fault paths (docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md section 7, with section 3's CM3_FW_INIT_RESULT bits): the NMI that makes the
// GMU firmware save its state to memory for a snapshot, and the A6xx cooperative reset that asks the firmware to prepare for the reset first and
// falls back to the NMI. The boot rewrites CM3_CFG = 0x4052 (main document section 7.4 step 8), which takes the core off its NMI path again.
//
// Thread context (200 us and 2 ms waits through the ITimeSource); the recovery path of the GMU instance calls them before the forced off.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_gmu {

// GMU_CX_GMU_WDOG_CTRL: not in the document's register tables; 0x1f813 is KGSL's a6xx_reg.h and gen7_reg.h (consulted fact, status file).
inline constexpr uint32_t kGmuCxGmuWdogCtrl = 0x1f813;
inline constexpr uint32_t kFwInitResetActive = 0xe00;      // CM3_FW_INIT_RESULT bits 11:9: the firmware is in its NMI / reset path
inline constexpr uint32_t kFwInitSnapshotReady = 0x800;    // bit 11: the answer to a cooperative reset
inline constexpr uint32_t kCm3CfgNmi = 1u << 9;
inline constexpr uint32_t kHost2GmuCooperativeReset = 1u << 17;
inline constexpr uint64_t kNmiWaitUs = 200;
inline constexpr uint64_t kCooperativeResetTimeoutUs = 2000, kCooperativeResetPollUs = 10;

enum class NmiResult : uint8_t {
  Sent,
  SkippedFault,    // a CM3 fault interrupt was already received: the firmware has saved its state
  SkippedActive,   // CM3_FW_INIT_RESULT bits 11:9 are set: the firmware is already in its NMI / reset path
};
// Unless `force`: skip when `cm3_fault_seen` or bits 11:9 are set. Then GMU2HOST_INTR_MASK = all (the NMI must not raise an interrupt), barrier,
// CM3_CFG |= bit 9, barrier, 200 us. NMI_CONTROL_STATUS (register-based HFI) is not written: no chip of the catalog uses register-based HFI.
NmiResult send_gmu_nmi(AdrenoGmuRegisterMap& map, driver::ITimeSource& time, bool cm3_fault_seen, bool force);

struct CooperativeResetReport {
  bool supported = true;        // A6xx GMU chips (legacy or HFI v2) only
  bool snapshot_ready = false;  // bit 11 came within 2 ms (or after the NMI fallback)
  bool nmi_sent = false;        // the fallback ran
  uint32_t init_result = 0;     // CM3_FW_INIT_RESULT at the end
};
// A6xx: WDOG_CTRL = 0, HOST2GMU_INTR_SET bit 17, poll CM3_FW_INIT_RESULT bit 11 for 2 ms; without it the forced NMI.
CooperativeResetReport cooperative_reset(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, driver::ITimeSource& time);

}  // namespace hardware::adreno_gmu
