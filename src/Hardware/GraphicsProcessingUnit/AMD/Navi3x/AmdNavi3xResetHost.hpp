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

// The device instance's side of a whole-chip reset (IResetHost of AmdNavi3xReset; Navi3x.md 15.4 "Mode 1", FirmwarePspSmu.md 6.1, 6.2):
//
//   - the "engine hung" flag: BIOS_SCRATCH_3 bit 29 (ATOM_S3_ASIC_GUI_ENGINE_HUNG, AtomBios.md 5.1), read-modify-written at the scratch
//     base of the image's firmware_info (AmdNavi3xVbios). Without a scratch base (no image) nothing is written and hung_flag_skipped()
//     counts it: the flag is a hint to the system BIOS, the reset itself does not depend on it;
//   - the PCI configuration space saved and restored, and bus mastering, through AmdgpuCore's AmdCorePciFunction;
//   - the PSP bootloader wait of FirmwarePspSmu.md 6.2 steps 1 to 3 after the reset, with the MP0 version's register map and wait
//     (amd_fw::psp_traits / psp_registers): an MP0 without bootloader stages has nothing to wait for (the boot firmware starts the sOS);
//     the 13.0.6 class waits for C2PMSG_33 first; then (C2PMSG_35 & mask) == 0x80000000 for the variant's number of basic waits (6.1:
//     100 000 polls 1 us apart each). The registers' segment bases come from IP discovery.
//
// Threads: one reset runs at a time (AmdNavi3xReset holds its lock); the calls are made from that thread only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xReset.hpp"

namespace hardware::amd_navi3x {

// FirmwarePspSmu.md 6.1: one basic PSP wait.
inline constexpr uint32_t kPspBasicWaitPolls = 100000;
inline constexpr uint32_t kPspPollIntervalUs = 1;
inline constexpr uint32_t kBootloaderReady = 0x80000000u;
inline constexpr uint32_t kC2pmsg33Retries = 3000;

enum class BootloaderWait : uint8_t {
  kNotWaited,
  kReady,
  kNoStages,       // the MP0 version runs no bootloader stages
  kUnknownMp0,     // no MP0 in the discovery table, or a version FirmwarePspSmu does not list
  kNoRegister,     // C2PMSG_33 / C2PMSG_35 have no place for this version, or their segment base is missing
  kTimeout,
};
const char* bootloader_wait_name(BootloaderWait wait);

class AmdNavi3xResetHost final : public IResetHost {
 public:
  // `scratch_base`: BIOS_SCRATCH_0 as a dword index, 0 when not known.
  AmdNavi3xResetHost(amd_core::AmdCoreMmio& mmio, amd_core::AmdCorePciFunction& function, const amd_core::DiscoveryTable& table,
                     driver::ITimeSource& time, uint32_t scratch_base)
      : mmio_(mmio), function_(function), table_(table), time_(time), scratch_base_(scratch_base) {}
  AmdNavi3xResetHost(const AmdNavi3xResetHost&) = delete;
  AmdNavi3xResetHost& operator=(const AmdNavi3xResetHost&) = delete;

  void set_engine_hung_flag(bool hung) override;
  [[nodiscard]] bool save_pci_config() override;
  [[nodiscard]] bool restore_pci_config() override;
  void set_bus_master(bool enabled) override;
  [[nodiscard]] bool wait_psp_bootloader() override;

  BootloaderWait last_wait() const { return last_wait_; }
  uint32_t hung_flag_skipped() const { return hung_flag_skipped_; }
  uint32_t bus_master_failures() const { return bus_master_failures_; }

 private:
  // Polls `word` for `retries` basic waits until (value & mask) == expected.
  [[nodiscard]] bool wait(uint32_t word, uint32_t mask, uint32_t expected, uint32_t retries);

  amd_core::AmdCoreMmio& mmio_;
  amd_core::AmdCorePciFunction& function_;
  const amd_core::DiscoveryTable& table_;
  driver::ITimeSource& time_;
  uint32_t scratch_base_;
  BootloaderWait last_wait_ = BootloaderWait::kNotWaited;
  uint32_t hung_flag_skipped_ = 0;
  uint32_t bus_master_failures_ = 0;
};

}  // namespace hardware::amd_navi3x
