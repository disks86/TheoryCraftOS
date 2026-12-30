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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xResetHost.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xVbios.hpp"

namespace hardware::amd_navi3x {

const char* bootloader_wait_name(BootloaderWait wait) {
  switch (wait) {
    case BootloaderWait::kNotWaited: return "not waited";
    case BootloaderWait::kReady: return "ready";
    case BootloaderWait::kNoStages: return "no bootloader stages";
    case BootloaderWait::kUnknownMp0: return "unknown MP0";
    case BootloaderWait::kNoRegister: return "no bootloader register";
    case BootloaderWait::kTimeout: return "timed out";
  }
  return "unknown";
}

void AmdNavi3xResetHost::set_engine_hung_flag(bool hung) {
  if (scratch_base_ == 0 || scratch_base_ > UINT32_MAX - kBiosScratchCount) [[unlikely]] {
    ++hung_flag_skipped_;
    return;
  }
  (void)mmio_.update(scratch_base_ + kBiosScratchHung, kEngineHung, hung ? kEngineHung : 0);
}

bool AmdNavi3xResetHost::save_pci_config() { return function_.save_config(); }

bool AmdNavi3xResetHost::restore_pci_config() { return function_.restore_config() == amd_core::PciStatus::kOk; }

void AmdNavi3xResetHost::set_bus_master(bool enabled) {
  if (function_.set_bus_master(enabled) != amd_core::PciStatus::kOk) [[unlikely]] ++bus_master_failures_;
}

bool AmdNavi3xResetHost::wait(uint32_t word, uint32_t mask, uint32_t expected, uint32_t retries) {
  for (uint32_t retry = 0; retry < retries; ++retry) {
    for (uint32_t poll = 0; poll < kPspBasicWaitPolls; ++poll) {
      if ((mmio_.read(word) & mask) == expected) return true;
      time_.delay_us(kPspPollIntervalUs);
    }
  }
  return false;
}

bool AmdNavi3xResetHost::wait_psp_bootloader() {
  const amd_core::IpEntry* mp0 = table_.find(amd_core::Ip::kMp0);
  amd_fw::PspTraits traits;
  if (!mp0 || !amd_fw::psp_traits(amd_fw::ip(mp0->version.major, mp0->version.minor, mp0->version.revision), &traits)) [[unlikely]] {
    last_wait_ = BootloaderWait::kUnknownMp0;
    return false;
  }
  // 6.2: these variants hand the PSP no stages; the boot firmware starts the sOS by itself.
  if (traits.stages == 0) {
    last_wait_ = BootloaderWait::kNoStages;
    return true;
  }
  amd_fw::PspRegisterMap map;
  if (!amd_fw::psp_registers(amd_fw::ip(mp0->version.major, mp0->version.minor, mp0->version.revision), false, &map)) [[unlikely]] {
    last_wait_ = BootloaderWait::kUnknownMp0;
    return false;
  }
  const auto word_of = [this](const amd_fw::PspRegisterMap& m, amd_fw::PspReg reg, uint32_t* out) {
    if (!m.has(reg)) return false;
    const amd_fw::RegisterName name = m.name(reg);
    amd_core::Ip ip = amd_core::Ip::kMp0;
    if (!discovery_ip(name.ip, &ip)) return false;
    const amd_core::IpEntry* entry = table_.find(ip);
    if (!entry || name.segment >= entry->base_count) return false;
    return !__builtin_add_overflow(entry->base[name.segment], name.offset, out);
  };
  uint32_t c2p35 = 0;
  if (!word_of(map, amd_fw::PspReg::C2p35, &c2p35)) [[unlikely]] {
    last_wait_ = BootloaderWait::kNoRegister;
    return false;
  }
  // 6.2 step 2.
  if (traits.wait_c2pmsg33_first) {
    uint32_t c2p33 = 0;
    if (!word_of(map, amd_fw::PspReg::C2p33, &c2p33)) [[unlikely]] {
      last_wait_ = BootloaderWait::kNoRegister;
      return false;
    }
    if (!wait(c2p33, 0xFFFFFFFFu, kBootloaderReady, kC2pmsg33Retries)) [[unlikely]] {
      last_wait_ = BootloaderWait::kTimeout;
      return false;
    }
  }
  // 6.2 step 3.
  if (!wait(c2p35, traits.ready_mask, kBootloaderReady, traits.ready_retries)) [[unlikely]] {
    last_wait_ = BootloaderWait::kTimeout;
    return false;
  }
  last_wait_ = BootloaderWait::kReady;
  return true;
}

}  // namespace hardware::amd_navi3x
