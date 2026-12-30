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

// The whole-chip and GFX-only resets of a GC 11 part (K7; Navi3x.md 15.4 "Choosing a method" and "Mode 1"; FirmwarePspSmu.md 15.8, 15.9):
// the method per MP1 version (or the one forced by the reset-method option), and each method carried out through the FirmwarePspSmu unit:
//   - mode 1: the ATOM "engine hung" flag, PCI configuration space saved, bus mastering off, the SMU's mode-1 reset (Mode1Reset, or the
//     debug mailbox on MP1 13.0.0 / 13.0.10, with the RAS fatal bit where the PMFW takes it), or the PSP's (C2PMSG_64 = MODE1_RST) when
//     the SMU cannot, configuration space restored, the PSP bootloader awaited, the NBIO memory-size register polled every microsecond until
//     it no longer reads 0xFFFFFFFF, the flag cleared (amd_core::mode1_reset). Everything is then initialised again from 7.1;
//   - mode 2 (APUs): GfxDeviceDriverReset with 2 (on the 13.0.6 class sent asynchronously, PCI configuration space restored after), then
//     GfxDriverResetRecovery, which waits for the PMFW (skipped where the back end has no such message);
//   - BACO: EnterBaco then ExitBaco (15.8) with the BIOS scratch clears.
// `prepare()` sends PrepareMp1ForReset (15.9: the PMFW is told before a reset). The PCI layer and the ATOM BIOS scratch flag are the host's
// (IResetHost). One reset runs at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

// AmdFwPsp.hpp and AmdFwSmuPower.hpp both define amd_fw::kMode1WaitUs and cannot be included in one translation unit (an integration
// request to FirmwarePspSmu in the status file): this header names the classes only, and the PSP call lives in AmdNavi3xResetPsp.cpp.
namespace hardware::amd_fw {
class AmdFwPsp;
class AmdFwSmuPower;
}  // namespace hardware::amd_fw

namespace hardware::amd_navi3x {

// The amd_core name of a method of the 15.4 table.
amd_core::ResetMethod core_reset_method(ResetMethod method);
// The method for `mp1`: the forced one (the reset-method option) when it is mode 1, mode 2 or BACO and usable here (BACO only with
// `baco_supported`, mode 2 only on the APUs of the table), else the 15.4 default.
ResetMethod choose_reset_method(IpVersion mp1, bool baco_supported, Optional<amd_core::ResetMethod> forced);

// What the reset needs from outside the GPU: the ATOM BIOS scratch flag (AtomBios.md), the PCI configuration space and bus mastering
// (the PCI layer), and the PSP bootloader ready wait (MP0 C2PMSG_35 bit 31, FirmwarePspSmu.md 6.2 step 3).
class IResetHost {
 public:
  virtual void set_engine_hung_flag(bool hung) = 0;
  [[nodiscard]] virtual bool save_pci_config() = 0;
  [[nodiscard]] virtual bool restore_pci_config() = 0;
  virtual void set_bus_master(bool enabled) = 0;
  [[nodiscard]] virtual bool wait_psp_bootloader() = 0;

 protected:
  constexpr IResetHost() = default;
  ~IResetHost() = default;
};

// AmdgpuCore.md 7.4 / 7.5 rule 4 and its GC 11 paragraph: after a reset that loses the chip's state the GPU is POSTed again, the ATOM
// firmware's ASIC_Init (v2.1 form, memflag 0) after the PSP bootloader is ready. The device instance's AmdNavi3xPost over the video BIOS;
// false when the GPU could not be posted (no image, or ASIC_Init failed).
class IAsicPost {
 public:
  [[nodiscard]] virtual bool post_after_reset() = 0;

 protected:
  constexpr IAsicPost() = default;
  ~IAsicPost() = default;
};

enum class ResetStatus : uint8_t {
  kOk,
  kNotSupported,   // the method is not one of this chip's, or neither the SMU nor the PSP can carry it out
  kSmuFailed,      // the SMU refused or did not answer
  kPspFailed,      // the PSP fallback refused or timed out
  kPciFailed,      // the configuration space could not be saved or restored
  kTimeout,        // the PSP bootloader or the memory-size register did not come back
};
const char* reset_status_name(ResetStatus status);

// The PSP's answer to its mode-1 reset.
enum class PspResetResult : uint8_t { kNotTried, kOk, kNotSupported, kFailed };
// AmdFwPsp::mode1_reset() (FirmwarePspSmu.md 8.12: v3.1, v11 and v12 only; MP0 13 answers kNotSupported).
[[nodiscard]] PspResetResult psp_mode1_reset(amd_fw::AmdFwPsp& psp);

struct ResetReport {
  bool through_psp = false;       // mode 1 went through the PSP
  bool restored_pci = false;      // mode 2 on the 13.0.6 class: the configuration space was restored
  amd_fw::SmuStatus smu = amd_fw::SmuStatus::Ok;
  PspResetResult psp = PspResetResult::kNotTried;
  amd_core::Mode1Status mode1 = amd_core::Mode1Status::kOk;
};

class AmdNavi3xReset {
 public:
  // `smu` and `psp` may be null when that firmware is not running (an SMU-less bring-up). `memsize_word` is the dword index of the NBIO
  // RCC_*_CONFIG_MEMSIZE register (AmdNavi3xNbio::word(registers().memsize)).
  AmdNavi3xReset(amd_core::AmdCoreMmio& mmio, IResetHost& host, amd_fw::AmdFwSmuPower* smu, amd_fw::AmdFwPsp* psp, uint32_t memsize_word,
                 uint32_t usec_timeout = amd_core::kDefaultUsecTimeout)
      : mmio_(mmio), host_(host), smu_(smu), psp_(psp), memsize_word_(memsize_word), usec_timeout_(usec_timeout) {}

  // PrepareMp1ForReset. kNotSupported without an SMU.
  [[nodiscard]] ResetStatus prepare(ResetReport* report = nullptr);
  [[nodiscard]] ResetStatus mode1(bool ras_fatal, ResetReport* report = nullptr);
  [[nodiscard]] ResetStatus mode2(ResetReport* report = nullptr);
  [[nodiscard]] ResetStatus baco(bool ras, ResetReport* report = nullptr);
  // One of the three by amd_core name (the IRecoveryPlatform::reset entry); kNotSupported for LEGACY, LINK and PCI.
  [[nodiscard]] ResetStatus reset(amd_core::ResetMethod method, bool ras, ResetReport* report = nullptr);

 private:
  [[nodiscard]] ResetStatus mode1_locked(bool ras_fatal, ResetReport& report);

  amd_core::AmdCoreMmio& mmio_;
  IResetHost& host_;
  amd_fw::AmdFwSmuPower* smu_;
  amd_fw::AmdFwPsp* psp_;
  uint32_t memsize_word_;
  uint32_t usec_timeout_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::amd_navi3x
