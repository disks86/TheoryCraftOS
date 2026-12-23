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

// Whole-chip resets of GC 10.3 (docs/Hardware/AMD/Navi2x.md 15.1, 9.3; Navi1x.md 15.1; AmdgpuCore.md 15.3; FirmwarePspSmu.md 15.8, 15.9):
//   - the method: mode 1 on the discrete chips (MP1 11.0.7 to 11.0.13), mode 2 on the APUs (MP1 11.5.x, 13.0.x), BACO-or-mode-1 for an
//     MP1 version the table does not list, unless a module option forces mode 1, mode 2, BACO or a PCI reset;
//   - mode 1: AmdgpuCore's sequence (hung flag, configuration space saved, bus mastering off, Mode1Reset through the SMU, configuration
//     restored, the PSP bootloader, the NBIO memory size) with the PSP bootloader wait of the chip's MP0 version; when the SMU does not
//     offer the message (no SMU, or its back end answers "not supported") the PSP's mode-1 command (C2PMSG_64 = 0x70000, FirmwarePspSmu.md
//     15.9) resets the chip instead ("whole-chip reset through the SMU/PSP", 15.1);
//   - mode 2: the seven steps of 15.1 (a refused SMU message is reported, the sequence goes on), with the GFXHUB halted and its registers
//     saved before and restored after (9.3);
//   - BACO: enter then exit through the SMU, with the doorbell interrupt off around it while RAS is active (Navi1x.md 15.1);
//   - whether a device left running by an earlier owner must be reset before init (MP0_SMN_C2PMSG_81, Navi1x.md 15.1).
// After any reset the caller re-runs the bring-up (7, 9: the hubs, rings and firmware); after mode 1 and BACO the VRAM is lost.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xHub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xNbio23.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPspReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"

namespace hardware::amd_navi2x {

// What a reset needs from the PCI layer and the ATOM BIOS scratch registers (AtomBios.md).
class IResetPlatform {
 public:
  virtual void set_engine_hung_flag(bool hung) = 0;
  [[nodiscard]] virtual bool save_pci_config() = 0;
  [[nodiscard]] virtual bool restore_pci_config() = 0;
  virtual void set_bus_master(bool enabled) = 0;
  // A PCI function-level reset (the forced "PCI" method). False: the platform cannot do one.
  [[nodiscard]] virtual bool pci_function_reset() = 0;

 protected:
  constexpr IResetPlatform() = default;
  ~IResetPlatform() = default;
};

enum class Navi2xResetMethod : uint8_t { kMode1, kMode2, kBaco, kPci };
const char* reset_method_name(Navi2xResetMethod method);
// The module option: none (the table of 15.1 decides), or the forced method.
enum class ResetOption : uint8_t { kAuto, kMode1, kMode2, kBaco, kPci };
// 15.1: the method for a chip's reset row, after the option. `baco_usable` decides the "BACO if supported, else mode 1" row.
Navi2xResetMethod choose_reset_method(ResetMethod table, ResetOption option, bool baco_usable);
// Whether VRAM content is lost: always after mode 1, BACO and a PCI reset; mode 2 keeps it (15.1: memory and display survive).
bool reset_loses_vram(Navi2xResetMethod method);

enum class Navi2xResetStatus : uint8_t {
  kOk,
  kNotSupported,       // the method needs something this device does not have (no SMU, no BACO, no PCI reset)
  kHaltFailed,         // the GFXHUB did not drain before the reset
  kSaveFailed,         // the PCI configuration space could not be saved (nothing was reset)
  kResetFailed,        // the SMU refused the reset message (mode 2: the sequence still ran to the end)
  kRestoreFailed,      // the configuration space could not be restored
  kBootloaderTimeout,  // mode 1: the PSP bootloader did not come back
  kMemsizeTimeout,     // the chip did not come back (RCC_CONFIG_MEMSIZE stayed all-ones)
  kHubRestoreFailed,   // mode 2: the saved GFXHUB registers could not be written back
};
const char* reset_status_name(Navi2xResetStatus status);

inline constexpr uint32_t kChipBackPolls = 100'000;   // 15.1 step 6: 1 us apart, the driver's register time-out
inline constexpr uint32_t kMp0C2pmsg81Offset = 0x0091;   // MP0 segment 0
inline constexpr uint32_t kPspBootloaderPollsPerRetry = 100'000;

// Navi1x.md 15.1 / AmdgpuCore.md 7.4: a discrete chip whose PSP already runs (C2PMSG_81 non-zero before the driver did anything) is reset
// before init. `mp0_segment0` is the MP0 segment-0 base of the discovery table.
bool reset_needed_before_init(amd_core::AmdCoreMmio& mmio, uint32_t mp0_segment0, bool apu);

struct ResetContext {
  amd_core::AmdCoreMmio* mmio = nullptr;      // the register BAR
  amd_fw::IAmdFwDevice* fw_device = nullptr;  // for the PSP bootloader wait (MP0 registers)
  IResetPlatform* platform = nullptr;
  AmdNavi2xSmu* smu = nullptr;                // null: no SMU (mode 1 then only through the PSP; mode 2 and BACO impossible)
  IPspMode1Reset* psp = nullptr;              // the PSP after init (AmdNavi2xPsp): mode 1 when the SMU does not offer it; null: SMU only
  AmdNavi2xHub* gfxhub = nullptr;             // null: no hub to halt, save or restore (the bring-up has not reached 9.3)
  uint64_t fb_start = 0, fb_end = 0;          // the FB location the GFXHUB restore writes back (9.3)
  IpVersion mp0;                              // the PSP version (bootloader wait)
  uint32_t memsize_word = 0x0378C / 4;        // RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE
  bool ras_active = false;
  AmdNavi2xNbio23* nbio = nullptr;            // NBIO 2.3: the doorbell interrupt is turned off around BACO with RAS
};

struct ResetReport {
  Navi2xResetMethod method = Navi2xResetMethod::kMode1;
  bool smu_refused = false;       // mode 2: GfxDeviceDriverReset was refused (reported, the sequence went on)
  bool hub_saved = false;
  bool vram_lost = false;
};

class AmdNavi2xReset {
 public:
  explicit AmdNavi2xReset(const ResetContext& context) : ctx_(context) {}

  [[nodiscard]] Navi2xResetStatus reset(Navi2xResetMethod method, ResetReport* report);

  // The steps, exposed for the tests.
  [[nodiscard]] Navi2xResetStatus mode1();
  [[nodiscard]] Navi2xResetStatus mode2(bool* smu_refused);
  [[nodiscard]] Navi2xResetStatus baco();
  // MP0 C2PMSG_35 until (value & ready_mask) == 0x80000000, ready_retries x 100 000 polls of 1 us (FirmwarePspSmu.md 6.2 step 3).
  [[nodiscard]] bool wait_psp_bootloader();
  [[nodiscard]] bool wait_chip_back();

 private:
  ResetContext ctx_;
  HubSaveArea saved_;
};

}  // namespace hardware::amd_navi2x
