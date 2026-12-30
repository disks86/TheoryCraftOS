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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Reset.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_gfx9 {
namespace {

constexpr uint16_t kPciCommandDword = 1;           // 0x04: command (low half), status (high half, write-one-to-clear)
constexpr uint16_t kPciClassDword = 2;             // 0x08: class code and revision, read-only
constexpr uint32_t kPciFirstBarDword = 4;          // 0x10-0x24: BAR 0-5
constexpr uint32_t kPciBarDwords = 6;
constexpr uint32_t kPciCommandKeep = (1u << 1) | (1u << 2);   // memory space, bus master: must read back as saved
constexpr uint16_t kPciCommandOffset = 0x04;
constexpr uint32_t kPciCommandBusMaster = 1u << 2;
constexpr uint16_t kExtendedCapabilityStart = 0x100;
constexpr uint16_t kRebarCapabilityId = 0x15;
constexpr uint32_t kMaxExtendedCapabilities = 64;  // a loop in a corrupt list stops here
constexpr uint32_t kRebarSizeMask = 0x3Fu << 8;    // BAR size (log2 MiB) in the control register
constexpr uint32_t kPciConfigBytes = 4096;

// The MODE1 hooks of AmdgpuCore on a GFX9 GPU.
class Mode1Platform final : public amd_core::IMode1Platform {
 public:
  Mode1Platform(const ResetTarget& target, IResetFirmware& firmware) : target_(target), firmware_(firmware) {}
  void set_engine_hung_flag(bool hung) override {
    if (target_.atom) amd_atom::mark_engine_hung(*target_.atom, target_.scratch_base, hung);
  }
  bool save_pci_config() override { return snapshot_.save(*target_.pci, target_.address); }
  bool restore_pci_config() override { return snapshot_.restore(*target_.pci, target_.address); }
  void set_bus_master(bool enabled) override {
    const uint32_t value = target_.pci->read32(target_.address, kPciCommandOffset);
    if (value == 0xFFFFFFFFu) [[unlikely]] return;
    const uint32_t command = enabled ? (value & 0xFFFF) | kPciCommandBusMaster : (value & 0xFFFF) & ~kPciCommandBusMaster;
    if (command != (value & 0xFFFF)) target_.pci->write32(target_.address, kPciCommandOffset, command);   // status written as 0
  }
  bool send_mode1() override { return firmware_.psp_mode1_reset(); }
  // D51: the PSP form of 15.9 has already waited for the boot loader (C2PMSG_33) inside psp_mode1_reset; GFX9 has no other wait
  // (amd_core::post_waits_for_psp_bootloader is false for every chip of this unit).
  bool wait_psp_bootloader() override { return true; }

 private:
  const ResetTarget& target_;
  IResetFirmware& firmware_;
  PciConfigSnapshot snapshot_;
};

}  // namespace

const char* reset_status_name(ResetStatus status) {
  switch (status) {
    case ResetStatus::kOk: return "ok";
    case ResetStatus::kDropped: return "dropped on this part";
    case ResetStatus::kNotRunning: return "engines not running";
    case ResetStatus::kNotSupported: return "method not supported";
    case ResetStatus::kSaveFailed: return "PCI configuration not saved";
    case ResetStatus::kResetFailed: return "reset refused";
    case ResetStatus::kRestoreFailed: return "PCI configuration not restored";
    case ResetStatus::kMemsizeTimeout: return "memory controller did not return";
    case ResetStatus::kNoVbios: return "no video BIOS to post";
    case ResetStatus::kPostFailed: return "ASIC_Init failed";
    case ResetStatus::kResumeFailed: return "bring-up after reset failed";
  }
  return "unknown";
}

const char* reset_method_name(ResetMethod method) {
  switch (method) {
    case ResetMethod::kMode1: return "mode 1";
    case ResetMethod::kMode2: return "mode 2";
    case ResetMethod::kBaco: return "BACO";
    case ResetMethod::kNone: return "none";
  }
  return "unknown";
}

// --- PciConfigSnapshot -------------------------------------------------------------------------------------------------------------------

bool PciConfigSnapshot::save(const IPciBus& pci, PciAddress address) {
  saved_ = false;
  rebar_count_ = 0;
  for (uint32_t i = 0; i < kPciHeaderDwords; ++i) header_[i] = pci.read32(address, static_cast<uint16_t>(4 * i));
  if (header_[0] == 0xFFFFFFFFu) [[unlikely]] return false;
  // The Resizable BAR controls (PCIe extended capability 0x15): a reset puts every BAR back to its default size.
  uint16_t at = kExtendedCapabilityStart;
  for (uint32_t walked = 0; walked < kMaxExtendedCapabilities && at >= kExtendedCapabilityStart; ++walked) {
    const uint32_t capability = pci.read32(address, at);
    if (capability == 0 || capability == 0xFFFFFFFFu) break;   // no extended space
    if ((capability & 0xFFFF) == kRebarCapabilityId) {
      const uint32_t first = pci.read32(address, static_cast<uint16_t>(at + 8));
      uint32_t count = (first >> 5) & 0x7;
      count = count == 0 || count > kMaxRebarControls ? kMaxRebarControls : count;
      for (uint32_t i = 0; i < count; ++i) {
        const uint16_t control_at = static_cast<uint16_t>(at + 8 + 8 * i);
        rebar_at_[i] = control_at;
        rebar_control_[i] = pci.read32(address, control_at);
      }
      rebar_count_ = static_cast<uint8_t>(count);
      break;
    }
    at = static_cast<uint16_t>(capability >> 20);
  }
  saved_ = true;
  return true;
}

bool PciConfigSnapshot::restore(const IPciBus& pci, PciAddress address) const {
  if (!saved_) [[unlikely]] return false;
  if (pci.read32(address, 0) == 0xFFFFFFFFu) [[unlikely]] return false;
  for (uint32_t i = 0; i < rebar_count_; ++i) {
    const uint32_t now = pci.read32(address, rebar_at_[i]);
    if ((now & kRebarSizeMask) != (rebar_control_[i] & kRebarSizeMask)) {
      pci.write32(address, rebar_at_[i], (now & ~kRebarSizeMask) | (rebar_control_[i] & kRebarSizeMask));
    }
  }
  for (uint32_t i = kPciHeaderDwords - 1; i >= 1; --i) {
    if (i == kPciClassDword) continue;
    const uint16_t at = static_cast<uint16_t>(4 * i);
    const uint32_t now = pci.read32(address, at);
    if (i == kPciCommandDword) {
      if ((now & 0xFFFF) != (header_[i] & 0xFFFF)) pci.write32(address, at, header_[i] & 0xFFFF);
      continue;
    }
    if (now != header_[i]) pci.write32(address, at, header_[i]);
  }
  for (uint32_t b = 0; b < kPciBarDwords; ++b) {
    const uint16_t at = static_cast<uint16_t>(4 * (kPciFirstBarDword + b));
    if (pci.read32(address, at) != header_[kPciFirstBarDword + b]) [[unlikely]] return false;
  }
  const uint32_t command = pci.read32(address, kPciCommandOffset);
  return (command & kPciCommandKeep) == (header_[kPciCommandDword] & kPciCommandKeep);
}

// --- AmdGfx9AtomHost -----------------------------------------------------------------------------------------------------------------------

bool AmdGfx9AtomHost::fits(uint32_t offset, uint8_t bytes) {
  const bool size_ok = bytes == 1 || bytes == 2 || bytes == 4;
  return size_ok && offset < kPciConfigBytes && (offset & 3) + bytes <= 4;
}

bool AmdGfx9AtomHost::read_config(uint32_t offset, uint8_t bytes, uint32_t* value) {
  if (pci_ == nullptr || !fits(offset, bytes)) [[unlikely]] return false;
  const uint32_t dword = pci_->read32(address_, static_cast<uint16_t>(offset & ~3u));
  const uint32_t shift = 8 * (offset & 3);
  const uint32_t mask = bytes == 4 ? 0xFFFFFFFFu : (1u << (8 * bytes)) - 1;
  *value = (dword >> shift) & mask;
  return true;
}

bool AmdGfx9AtomHost::write_config(uint32_t offset, uint8_t bytes, uint32_t value) {
  if (pci_ == nullptr || !fits(offset, bytes)) [[unlikely]] return false;
  const uint16_t at = static_cast<uint16_t>(offset & ~3u);
  if (bytes == 4) {
    pci_->write32(address_, at, value);
    return true;
  }
  const uint32_t shift = 8 * (offset & 3);
  const uint32_t mask = ((1u << (8 * bytes)) - 1) << shift;
  uint32_t dword = pci_->read32(address_, at);
  // The status half of the command dword is write-one-to-clear: a byte write to the command must not clear it by writing it back.
  if (at == kPciCommandOffset && shift < 16) dword &= 0xFFFF;
  dword = (dword & ~mask) | ((value << shift) & mask);
  pci_->write32(address_, at, dword);
  return true;
}

// --- The sequences -------------------------------------------------------------------------------------------------------------------------

ResetStatus gfx9_mode1_reset(const ResetTarget& target, IResetFirmware& firmware, uint32_t timeout_us) {
  if (target.mmio == nullptr || target.pci == nullptr) [[unlikely]] return ResetStatus::kNotSupported;
  Mode1Platform platform(target, firmware);
  switch (amd_core::mode1_reset(*target.mmio, platform, target.memsize_dword, timeout_us)) {
    case amd_core::Mode1Status::kOk: return ResetStatus::kOk;
    case amd_core::Mode1Status::kSaveFailed: return ResetStatus::kSaveFailed;
    case amd_core::Mode1Status::kResetFailed: return ResetStatus::kResetFailed;
    case amd_core::Mode1Status::kRestoreFailed: return ResetStatus::kRestoreFailed;
    case amd_core::Mode1Status::kBootloaderTimeout: return ResetStatus::kResetFailed;
    case amd_core::Mode1Status::kMemsizeTimeout: return ResetStatus::kMemsizeTimeout;
  }
  return ResetStatus::kResetFailed;
}

ResetStatus gfx9_mode2_reset(const ResetTarget& target, IResetFirmware& firmware) {
  if (target.mmio == nullptr) [[unlikely]] return ResetStatus::kNotSupported;
  if (target.atom) amd_atom::mark_engine_hung(*target.atom, target.scratch_base, true);
  if (!firmware.smu_mode2_reset()) [[unlikely]] return ResetStatus::kResetFailed;
  // The memory controller stays up through a mode 2 (15.6); a device that is gone reads all ones here.
  if (target.mmio->read(target.memsize_dword) == amd_core::kMemsizeNotReady) [[unlikely]] return ResetStatus::kMemsizeTimeout;
  return ResetStatus::kOk;
}

ResetStatus post_after_gfx9_reset(allocators::IAllocator& allocator, driver::ITimeSource& time, const amd_atom::AmdAtomImage& image,
                                  amd_atom::IAmdAtomHost& host, uint32_t scratch_base, amd_atom::AtomPostResult* result) {
  *result = amd_atom::AtomPostResult();
  amd_atom::AtomScratchPlan scratch;
  const amd_atom::AtomError planned = amd_atom::plan_scratch(image, amd_atom::kAmdgpuLegacyScratchBase, false, &scratch);
  if (planned != amd_atom::AtomError::None) [[unlikely]] {
    result->error = planned;
    return ResetStatus::kPostFailed;
  }
  UniquePointer<amd_atom::AmdAtomInterpreter> interpreter = UniquePointer<amd_atom::AmdAtomInterpreter>::make(allocator, image, host, time,
                                                                                                             allocator);
  if (!interpreter) [[unlikely]] {
    result->error = amd_atom::AtomError::OutOfMemory;
    return ResetStatus::kPostFailed;
  }
  amd_atom::AmdAtomInterpreter::Config config;
  config.scratch_bytes = scratch.scratch_bytes;
  const amd_atom::AtomError ready = interpreter->initialize(config);
  if (ready != amd_atom::AtomError::None) [[unlikely]] {
    result->error = ready;
    return ResetStatus::kPostFailed;
  }
  amd_atom::AtomPostPlan plan;
  plan.form = amd_atom::AtomPostForm::V2_1;
  plan.test = amd_atom::AtomPostTest::Scratch7;
  plan.scratch_base = scratch_base;
  *result = amd_atom::post_after_reset(*interpreter, image, host, plan);
  if (!result->posted) [[unlikely]] return ResetStatus::kPostFailed;
  return ResetStatus::kOk;
}

}  // namespace hardware::amd_gfx9
