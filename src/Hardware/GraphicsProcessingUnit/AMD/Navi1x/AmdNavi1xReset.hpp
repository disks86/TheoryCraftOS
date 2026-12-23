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

// The whole-chip reset of Navi1x.md 15.1 (and 7.1 step 2, the quirk rows of 16): the detection of a chip an earlier owner left running
// (MP0_SMN_C2PMSG_81 on a discrete chip), the choice of method (BACO when the SMU supports it, else mode 1, a PCI function reset as the last
// resort), and the three sequences: BACO through the SMU (with the doorbell interrupt disabled around it while RAS is active), mode 1 (bus
// mastering off, configuration saved, the reset, configuration restored, RCC_CONFIG_MEMSIZE polled out of 0xFFFFFFFF every 1 us for up to
// 100 ms), and the PCI reset with the same framing.
//
// Mode 1 goes through the SMU's Mode1Reset when the MP1 back end has that message; the Navi 1x SMU message table (Navi1x.Smu.md) lists
// none, so on these chips mode 1 is the PSP's (MP0 11, FirmwarePspSmu.md 8.12: C2PMSG_64 = MODE1_RST, 500 ms). See the status file.
//
// After any reset the caller re-posts the card, reloads the firmware and runs section 7 again. Thread context only (waits sleep).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPsp.hpp"

namespace hardware::amd_navi1x {

// The PCI function's configuration space, as the PCI layer offers it.
class IAmdNavi1xPciFunction {
 public:
  virtual void set_bus_master(bool enable) = 0;
  // Saves (restores) the configuration space header and capabilities. False: not saved (restored).
  [[nodiscard]] virtual bool save_config() = 0;
  [[nodiscard]] virtual bool restore_config() = 0;
  // A function-level or secondary-bus reset of this function. False: the platform has no way to reset it.
  [[nodiscard]] virtual bool function_reset() = 0;

 protected:
  constexpr IAmdNavi1xPciFunction() = default;
  ~IAmdNavi1xPciFunction() = default;
};

// 15.1 / 16: whether a chip must be reset before initialisation: a discrete chip whose PSP already runs (C2PMSG_81 non-zero).
[[nodiscard]] bool reset_needed(AmdNavi1xGc& gc, const ChipInfo& chip);

// 15.6: BACO is usable when the power-play table's platform capabilities have BACO (0x8) or MACO (0x10) and RCC_BIF_STRAP0.STRAP_PX_CAPABLE
// (bit 7, NBIO segment 2 word 0) is 1.
inline constexpr uint32_t kPlatformCapBaco = 0x8, kPlatformCapMaco = 0x10;
inline constexpr uint32_t kRccBifStrap0 = 4 * (0xD20 + 0x0000);   // NBIO segment 2 word 0 (not in Navi1x.KernelRegisters.md)
inline constexpr uint32_t kStrapPxCapable = 1u << 7;
constexpr bool platform_baco(uint32_t platform_caps, uint32_t bif_strap0) {
  return (platform_caps & (kPlatformCapBaco | kPlatformCapMaco)) != 0 && (bif_strap0 & kStrapPxCapable) != 0;
}

enum class ResetMethod : uint8_t { kNone, kBaco, kMode1, kPci };
struct ResetInputs {
  bool smu = false;                  // an SMU (and PSP) to send the reset through
  bool platform_baco = false;        // platform_baco() of the power-play table and the strap
  bool baco_feature_exists = false;  // the back end has the BACO feature (Navi10 back end: yes)
  bool baco_feature_enabled = false; // ... and the firmware reports it enabled
  bool pci = false;                  // a PCI function to save and reset
};
// 15.1: BACO when usable, else mode 1, else the PCI reset. Cyan Skillfish (an APU) has no BACO (15.6) and no mode 1 in 15.1.
ResetMethod choose_reset_method(const ChipInfo& chip, const ResetInputs& inputs);

enum class ResetStatus : uint8_t {
  kOk,
  kNoMethod,        // the method needs something not given (no SMU, no PSP, no PCI function), or kNone
  kSmuFailed,       // EnterBaco / ExitBaco / Mode1Reset failed (`smu` says how)
  kPspFailed,       // the PSP mode 1 failed (`psp` says how)
  kConfigFailed,    // the configuration space could not be saved or restored
  kPciResetFailed,  // the platform could not reset the function
  kTimeout,         // RCC_CONFIG_MEMSIZE still read 0xFFFFFFFF after 100 ms
};
const char* reset_status_name(ResetStatus status);

struct ResetReport {
  ResetStatus status = ResetStatus::kOk;
  ResetMethod method = ResetMethod::kNone;
  amd_fw::SmuStatus smu = amd_fw::SmuStatus::Ok;
  PspResult psp = PspResult::kOk;
  bool through_psp = false;   // mode 1 went through the PSP (no Mode1Reset in the SMU back end)
};

inline constexpr uint32_t kMemsizePollUs = 1;
inline constexpr uint32_t kMemsizeTimeoutUs = 100'000;

class AmdNavi1xReset {
 public:
  // Any of `pci`, `smu` and `psp` may be null; a method that needs a missing one answers kNoMethod (`psp` is AmdNavi1xPsp in the kernel).
  AmdNavi1xReset(AmdNavi1xGc& gc, IAmdNavi1xPciFunction* pci, AmdNavi1xSmu* smu, IAmdNavi1xPspReset* psp)
      : gc_(gc), pci_(pci), smu_(smu), psp_(psp) {}
  AmdNavi1xReset(const AmdNavi1xReset&) = delete;
  AmdNavi1xReset& operator=(const AmdNavi1xReset&) = delete;

  // Runs `method`. `ras_active`: BACO disables the doorbell interrupt around the reset (16) and uses the RAS entry sequence.
  [[nodiscard]] ResetReport reset(ResetMethod method, bool ras_active);

  // 15.1's mode-1 tail: RCC_CONFIG_MEMSIZE no longer 0xFFFFFFFF (1 us steps, 100 ms).
  [[nodiscard]] bool wait_out_of_reset();

 private:
  ResetReport baco(bool ras_active);
  ResetReport mode1();
  ResetReport pci_reset();
  // Bus mastering off and the configuration saved; false (bus mastering back on) when it could not be saved.
  [[nodiscard]] bool quiesce();

  AmdNavi1xGc& gc_;
  IAmdNavi1xPciFunction* pci_;
  AmdNavi1xSmu* smu_;
  IAmdNavi1xPspReset* psp_;
};

}  // namespace hardware::amd_navi1x
