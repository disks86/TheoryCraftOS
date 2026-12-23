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

// The A4xx hardware initialization (docs/Hardware/Qualcomm/AdrenoA4xx.md 5, 7, 8, 15): the MMIO start sequence that must run after every power-up
// because the GPU loses all state, the register-protection list, the SP/TP power rail of A430/A418, the VBIF halt and the soft reset of recovery, and
// the CP start (ring registers, microcode upload, CP_ME_INIT, idle wait).
//
// Everything here is a sequence of register accesses over IRegisterSpace (dword offsets of AdrenoA4xxRegisters.hpp, times 4) with every wait through
// the ITimeSource it is given. The PM4 framing, the ring and its memptrs block, the firmware images and CP_ME_INIT come from the AdrenoCommandStream
// unit.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxMicrocode.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"

namespace hardware::adreno_a4xx {

// --- Values of section 7 ---
inline constexpr uint32_t kGpuBusyMaskAll = 0xffffffffu;
inline constexpr uint32_t kSpHysteresis = 0x10, kWaitIdleClocks = 0x10, kWaitIdleClocks2 = 0x30;
inline constexpr uint32_t kAhbCtl0 = 1, kAhbCtl1 = 0xa6ffffffu;
inline constexpr uint32_t kRbbmCtlPowerCounters = 0x30;
inline constexpr uint32_t kInterfaceHangDetect = (1u << 30) | 0xFFFF;
inline constexpr uint32_t kUcheWaysVfd = 7;
inline constexpr uint32_t kUcheTrapBase = 0xffff0000u;
inline constexpr uint32_t kCpDebugMiu128 = 1u << 25, kCpDebugSkipIb2Disable = 1u << 29, kCpDebugBootstrapChicken = 1u << 14;
inline constexpr uint32_t kRegfileSleep = 0x441;
inline constexpr uint32_t kHlsqEarlyCycles = 2;
inline constexpr uint32_t kProtectCtrlOn = 7;
// The interrupt enables (14). Linux enables 0x0231EF22 and KGSL 0xF371EE7E (its base mask plus MISC_HANG_DETECT); the unit enables both sets, so that
// every error bit either driver reports is logged and a hang raises MISC_HANG_DETECT (section 14: "log all error bits").
inline constexpr uint32_t kInterruptMaskLinux = 0x0231EF22u, kInterruptMaskKgsl = 0xF371EE7Eu;
inline constexpr uint32_t kInterruptMask = kInterruptMaskLinux | kInterruptMaskKgsl;
static_assert(kInterruptMask == 0xF371EF7Eu);
inline constexpr uint32_t kRbCntl = 0x0800020Cu;   // BUFSZ 12, BLKSZ 2, NO_UPDATE (7 step 19)
inline constexpr uint32_t kPowerCntlIpOn = 0x00778000u, kPowerCntlIpCollapse = 0x00778001u;
inline constexpr uint32_t kPowerStatusSpTpOn = 1u << 20;
inline constexpr uint64_t kSpTpPollUs = 5, kSpTpTimeoutUs = 10'000;   // 15: every 5 us; Linux has no limit, the unit waits 10 ms
inline constexpr uint32_t kRbbmStatusGpuBusy = 1u << 31;

// --- VBIF (7 step 1) ---
void program_vbif(driver::IRegisterSpace& registers, const ChipInfo& chip);
// --- Clock gating (15) ---
void program_clock_gating(driver::IRegisterSpace& registers, const ChipInfo& chip);

// --- Register protection (5) ---
// The IOMMU whose registers the protect list covers (5, KGSL list item 6).
enum class IommuKind : uint8_t {
  None,     // no IOMMU in front of the GPU (or the old IOMMU v0): nothing protected for it
  SmmuV1,   // APQ8084, MSM8994, MSM8992: the SMMU v1 inside the GPU window, dwords 0x4000-0x7fff
  Mmu500,   // MSM8939 (A405): the MMU-500's AHB alias at byte 0x48000, 1024 dwords
};
inline constexpr uint32_t kMaxProtectSlots = 24;
struct ProtectList {
  uint32_t entries[kMaxProtectSlots] = {};
  uint32_t count = 0;
};
// One CP_PROTECT value: 0x60000000 | log2(count) << 24 | (dword << 2) (trap reads and writes). Empty when the byte address does not fit 20 bits,
// log2_count is over 31, or the base is not aligned to the length.
[[nodiscard]] Optional<uint32_t> protect_entry(uint32_t dword, uint32_t log2_count);
// The vendor kernel's list in its order (5): RBBM, (no secure mode: no SECVID slots), CP, RB, HLSQ, VPC, the XPU ranges on A420/A430/A418, the
// IOMMU. False when it does not fit the part's slots.
[[nodiscard]] bool build_protect_list(const ChipInfo& chip, IommuKind iommu, ProtectList* out);
// The dword offset of slot n: 0x0240 + n for n < 16, 0x0251 + (n - 16) on parts with 24 slots.
constexpr uint32_t protect_slot_register(uint32_t slot) { return slot < 16 ? 0x0240 + slot : 0x0251 + (slot - 16); }
// CP_PROTECT_CTRL = 7, then every entry in its slot. False when the list has more entries than the part has slots.
[[nodiscard]] bool program_protect(driver::IRegisterSpace& registers, const ChipInfo& chip, const ProtectList& list);

// --- Hardware initialization, steps 1-17 of section 7 ---
struct InitParams {
  const ChipInfo* chip = nullptr;
  uint32_t gmem_base = 0;          // the GMEM address the OCMEM driver handed out (relative to the OCMEM region: 0 in practice)
  IommuKind iommu = IommuKind::None;
  bool bootstrap = false;          // the microcode is loaded with the KGSL bootstrap: CP_DEBUG bit 14 is set for it (8)
  bool sptp_hardware_collapse = false;   // CP_POWER_COLLAPSE_CNTL = 0x00400010 on A430/A418 (KGSL SPTP_PC, off by default: 15)
  uint32_t interrupt_mask = kInterruptMask;
};
enum class InitError : uint8_t { None, NoChip, Protect, Ring, OutOfMemory, Firmware, Stream, NotIdle, PowerRail, VbifNotHalted };
const char* init_error_name(InitError error);
[[nodiscard]] InitError init_hardware(driver::IRegisterSpace& registers, const InitParams& params);
// Step 11: bit 25, bit 29 on A420, bit 14 while bootstrapping on the parts that take the chicken bit.
uint32_t cp_debug_value(const ChipInfo& chip, bool bootstrap);

// --- SP/TP hardware power collapse (15) ---
inline constexpr uint32_t kPowerCollapseEnable = 0x00400010u, kPowerCollapseEnabledBit = 1u << 4;
// KGSL's idle rule: SP/TP count as idle when the part has no rail, the feature is off (CP_POWER_COLLAPSE_CNTL bit 4 clear), or the hardware has
// powered them down (RBBM_POWER_STATUS bit 20 clear).
[[nodiscard]] bool sptp_idle(driver::IRegisterSpace& registers, const ChipInfo& chip);

// Step 17 and the level changes of section 15: peak-power detection (A430 patch 1).
inline constexpr uint32_t kPpdEnable = 0x1002E40Cu, kPpdNonTurboReset = 0x1002E40Eu, kPpdTurboReset = 0x1002E40Au, kPpdTurbo = 0x1002E408u;
void program_peak_power(driver::IRegisterSpace& registers);
// Entering the turbo (highest) power level or leaving it: the two RBBM_PPD_CTRL writes of section 15. Nothing on parts without PPD.
void peak_power_level_change(driver::IRegisterSpace& registers, const ChipInfo& chip, bool turbo);

// --- SP/TP power rail (A430, A418: 7 step 3, 15) ---
// RBBM_POWER_CNTL_IP = 0x00778000 and a poll of RBBM_POWER_STATUS bit 20 every 5 us for at most 10 ms. True at once on parts without the rail.
[[nodiscard]] bool sptp_power_up(driver::IRegisterSpace& registers, const ChipInfo& chip, driver::ITimeSource& time);
// RBBM_POWER_CNTL_IP = 0x00778001 (the clocks must still be on). Nothing on parts without the rail.
void sptp_collapse(driver::IRegisterSpace& registers, const ChipInfo& chip);

// --- Recovery helpers (15) ---
inline constexpr uint32_t kVbifXinClients = 0x1F;
inline constexpr uint64_t kVbifHaltTimeoutUs = 100'000;
// VBIF_XIN_HALT_CTRL0 = 0x1F, poll CTRL1 until (value & 0x1F) == 0x1F for at most 100 ms, then CTRL0 = 0. True when the bus drained.
[[nodiscard]] bool halt_vbif(driver::IRegisterSpace& registers, driver::ITimeSource& time);
// RBBM_SW_RESET_CMD = 1, read back (to post the write), = 0.
void soft_reset(driver::IRegisterSpace& registers);

// --- CP start, steps 18-24 of section 7 ---
// The idle test of the idle wait: RBBM_STATUS.GPU_BUSY (bit 31) clear.
class RbbmIdleTest final : public adreno_cs::ICpIdleTest {
 public:
  explicit RbbmIdleTest(driver::IRegisterSpace& registers) : registers_(registers) {}
  bool idle() override;

 private:
  driver::IRegisterSpace& registers_;
};

struct CpStartParams {
  adreno_cs::Ring* ring = nullptr;
  adreno_cs::Memptrs* memptrs = nullptr;
  const adreno_cs::FirmwareImage* pm4 = nullptr;
  const adreno_cs::FirmwareImage* pfp = nullptr;
  uint32_t last_fence_issued = 0;
  bool error_checking = true;      // CP_ME_INIT dword 14 = 0x20000000 (KGSL; section 7 recommends it with register protection)
  MicrocodeLoad load = MicrocodeLoad::Registers;   // steps 21-23, or the bootstrap / warm start of section 8
  const ChipInfo* chip = nullptr;  // needed for the bootstrap (CP_DEBUG bit 14)
};
// Steps 18 to 24: ring reset with the fence clamp, CP_RB_CNTL, CP_RB_BASE, the microcode (the ME and PFP uploads and CP_ME_CNTL = 0; or the
// bootstrap of section 8 with its idle wait and CP_DEBUG bit 14 cleared; or the jump tables only), CP_ME_INIT and the idle wait.
// A failure after the CP was started halts it again (CP_ME_CNTL = HALT).
[[nodiscard]] InitError start_cp(driver::IRegisterSpace& registers, allocators::IAllocator& allocator, const CpStartParams& params,
                                 driver::ITimeSource& time);

}  // namespace hardware::adreno_a4xx
