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

// Hang detection and the two resets of docs/Hardware/AMD/SouthernSeaIslands.md section 15.6:
//   - the status registers (GRBM_STATUS, GRBM_STATUS2, SRBM_STATUS, SRBM_STATUS2, each DMA / SDMA engine's STATUS_REG, VM_L2_STATUS) read
//     once and decoded into the blocks that are stuck, with the "MC busy alone is no hang" rule;
//   - the reset masks of both generations (radeon's GFX7 form) for those blocks;
//   - the soft reset: gating off (the caller's hook), RLC stop, CP / MEC / engine halts, the MC stop of 7.4, GRBM then SRBM reset pulses,
//     the MC resumed;
//   - the full reset through PCI configuration space: the same stops, GFX6's switch of the engine clock to bypass and the SPLL power-down,
//     the GFX7 APU GMCON save, bus mastering off, the magic word at 0x7C, GFX7's CONFIG_MEMSIZE wait, the APU GMCON power state machine
//     programme and the restore.
// After either reset the caller runs the initialisation of section 7 again from the golden registers (and after the PCI reset, ASIC_Init).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiBaco.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRlc.hpp"

namespace hardware::amd_si {

// The blocks a reset can name (15.6 step 3).
inline constexpr uint32_t kHangGfx = 1u << 0;
inline constexpr uint32_t kHangCompute = 1u << 1;
inline constexpr uint32_t kHangCp = 1u << 2;
inline constexpr uint32_t kHangRlc = 1u << 3;
inline constexpr uint32_t kHangDma0 = 1u << 4;
inline constexpr uint32_t kHangDma1 = 1u << 5;
inline constexpr uint32_t kHangDisplay = 1u << 6;
inline constexpr uint32_t kHangIh = 1u << 7;
inline constexpr uint32_t kHangSem = 1u << 8;
inline constexpr uint32_t kHangGrbm = 1u << 9;
inline constexpr uint32_t kHangVmc = 1u << 10;
inline constexpr uint32_t kHangMc = 1u << 11;
inline constexpr uint32_t kHangAll = (1u << 12) - 1;

struct HangStatus {
  uint32_t grbm_status = 0, grbm_status2 = 0, srbm_status = 0, srbm_status2 = 0, vm_l2_status = 0;
  uint32_t dma_status[2] = {1, 1};   // bit 0 = idle
};
[[nodiscard]] HangStatus read_hang_status(AmdSiRegisterAccess& access);
// The stuck blocks the registers show (15.6 "Detection" and 5.2): graphics (the pipeline busy bits), CP (CP, CP_COHERENCY, CF and PF
// request pending), RLC (GRBM_STATUS2 RLC_BUSY), each engine whose idle bit is clear or whose SRBM_STATUS2 busy bit is set, IH, SEM, GRBM
// request pending, VMC (SRBM_STATUS or VM_L2_STATUS), MC (MCB, MCB non-display, MCC, MCD). MC alone is reported as no hang. Compute and
// display hangs are not visible in these registers: the caller adds them (a compute ring that does not move; DisplayCore's own state).
uint32_t detect_hangs(Generation generation, const HangStatus& status);

struct ResetMasks {
  uint32_t grbm = 0, srbm = 0;
};
// 15.6 step 3.
ResetMasks reset_masks(const ChipInfo& info, uint32_t hangs);

// Clock and power gating are switched off before a reset (15.6 step 1 of both resets). `AmdSiGating` implements this (its disable_gating());
// a caller with nothing gated passes no hooks.
class IAmdSiResetHooks {
 public:
  virtual void disable_gating() = 0;

 protected:
  IAmdSiResetHooks() = default;
  ~IAmdSiResetHooks() = default;
};

struct SoftResetResult {
  uint32_t hangs = 0;
  ResetMasks masks;
  McMapStatus mc_stop = McMapStatus::Ok;   // McBusy: the reset went on (as the drivers do) and the MC was resumed after it
  bool reset_done = false;                 // false only when there was nothing to reset or the display could not be stopped
};
// 15.6 soft reset of `hangs`. Nothing is done for 0 (or MC alone). The CP is halted whatever the mask (step 1); the engines named are
// stopped.
SoftResetResult soft_reset(AmdSiRegisterAccess& access, const ChipInfo& info, uint32_t hangs, AmdSiRlc& rlc, AmdSiCp& cp,
                           IAmdSiDisplayStop* display, IAmdSiResetHooks* hooks);

enum class PciResetStatus : uint8_t {
  Done,
  DisplayStopFailed,   // nothing past step 1 was done
  MemsizeTimeout,      // GFX7: CONFIG_MEMSIZE still read all ones after the time-out (the chip did not come back)
};
const char* pci_reset_status_name(PciResetStatus status);

struct PciResetResult {
  PciResetStatus status = PciResetStatus::Done;
  bool mc_idle = true;        // step 1's MC idle wait
  bool spll_changed = true;   // GFX6 step 2: SPLL_CHG_STATUS seen (the drivers go on without it)
};

inline constexpr uint16_t kPciCommandOffset = 0x04;
inline constexpr uint32_t kPciCommandBusMaster = 1u << 2;
inline constexpr uint16_t kPciConfigResetOffset = 0x7C;
inline constexpr uint32_t kPciConfigResetMagic = 0x39D5E86B;

// 15.6 full reset through PCI configuration space of the device at `address`.
PciResetResult pci_config_reset(AmdSiRegisterAccess& access, const ChipInfo& info, const IPciBus& pci, PciAddress address, AmdSiRlc& rlc,
                                AmdSiCp& cp, IAmdSiDisplayStop* display, IAmdSiResetHooks* hooks);

// 15.6 "How amdgpu sequences a full reset", step 1 (default `reset_method`): which full reset a chip gets.
enum class FullResetMethod : uint8_t {
  None,        // the APUs: amdgpu performs no full reset (the request succeeds without touching the hardware)
  PciConfig,   // the PCI configuration reset above
  Baco,        // Bonaire / Hawaii when BACO is supported: enter BACO, then exit (AmdSiBaco::reset)
};
const char* full_reset_method_name(FullResetMethod method);
// BACO is "supported" only with PowerPlay active, on a physical function, outside an S3 entry, and when the board test of the BACO
// companion passes (the PowerPlay BACO capability of the VBIOS and STRAP_BIF_PX_CAPABLE): a BACO request without PowerPlay does nothing,
// so the method test must hold all of them.
struct FullResetFacts {
  bool powerplay_active = false;
  bool virtual_function = false;
  bool entering_s3 = false;
  bool powerplay_baco_capability = false;
  uint32_t cc_bif_bx_fusestrap0 = 0;
};
FullResetMethod full_reset_method(const ChipInfo& info, Chip chip, const FullResetFacts& facts);

}  // namespace hardware::amd_si
