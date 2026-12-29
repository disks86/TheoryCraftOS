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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVbios.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"

namespace hardware::amd_si {
namespace {

constexpr uint32_t kConfigSpaceBytes = 4096;
constexpr uint16_t kPciCommand = 0x04;

// Copies `bytes` (a multiple of 4) of a register window into `out`, little-endian dword by dword.
[[nodiscard]] bool copy_window(driver::IRegisterSpace& space, uint64_t bytes, ByteBuffer& out) {
  out.clear();
  return out.append_filled(bytes, [&space](ByteView dest) {
    for (uint64_t at = 0; at < dest.size(); at += 4) {
      const uint32_t word = space.read32(at);
      dest[at] = static_cast<uint8_t>(word);
      dest[at + 1] = static_cast<uint8_t>(word >> 8);
      dest[at + 2] = static_cast<uint8_t>(word >> 16);
      dest[at + 3] = static_cast<uint8_t>(word >> 24);
    }
    return true;
  });
}

}  // namespace

// --- AmdSiAtomHost --------------------------------------------------------------------------------------------------------------------

uint32_t AmdSiAtomHost::read_register(uint32_t index) {
  if (index > 0x3FFFFFFFu) [[unlikely]] return 0;
  return access_.read(index * 4);
}

void AmdSiAtomHost::write_register(uint32_t index, uint32_t value) {
  if (index > 0x3FFFFFFFu) [[unlikely]] return;
  access_.write(index * 4, value);
}

bool AmdSiAtomHost::read_config(uint32_t offset, uint8_t bytes, uint32_t* value) {
  const bool width_ok = bytes == 1 || bytes == 2 || bytes == 4;
  if (!width_ok || offset >= kConfigSpaceBytes || (offset & 3) + bytes > 4) [[unlikely]] return false;
  const uint32_t dword = pci_.read32(address_, static_cast<uint16_t>(offset & ~3u));
  const uint32_t shift = (offset & 3) * 8;
  const uint32_t mask = bytes == 4 ? 0xFFFFFFFFu : (1u << (bytes * 8)) - 1;
  *value = (dword >> shift) & mask;
  return true;
}

bool AmdSiAtomHost::write_config(uint32_t offset, uint8_t bytes, uint32_t value) {
  const bool width_ok = bytes == 1 || bytes == 2 || bytes == 4;
  if (!width_ok || offset >= kConfigSpaceBytes || (offset & 3) + bytes > 4) [[unlikely]] return false;
  const uint16_t aligned = static_cast<uint16_t>(offset & ~3u);
  if (bytes == 4) {
    pci_.write32(address_, aligned, value);
    return true;
  }
  const uint32_t shift = (offset & 3) * 8;
  const uint32_t mask = ((1u << (bytes * 8)) - 1) << shift;
  const uint32_t old = pci_.read32(address_, aligned);
  pci_.write32(address_, aligned, (old & ~mask) | ((value << shift) & mask));
  return true;
}

// --- AmdSiRomBar ----------------------------------------------------------------------------------------------------------------------

bool AmdSiRomBar::copy_rom_bar(ByteBuffer& out) {
  const IPciBus* pci = services_.pci;
  if (!pci) [[unlikely]] return false;
  const uint32_t original = pci->read32(address_, kPciRomBarOffset);
  // Sizing: the address bits written as ones read back as the size mask (decode stays off while the BAR holds the mask).
  pci->write32(address_, kPciRomBarOffset, kPciRomBarAddressMask);
  const uint32_t mask = pci->read32(address_, kPciRomBarOffset) & kPciRomBarAddressMask;
  pci->write32(address_, kPciRomBarOffset, original);
  if (mask == 0) return false;   // no ROM BAR
  const uint64_t base = original & mask;
  if (base == 0) return false;   // implemented but given no address by the firmware
  const uint64_t size = uint64_t{~mask} + 1;
  const uint64_t bytes = size < kRomBarMaxCopy ? size : kRomBarMaxCopy;
  const uint32_t command = pci->read32(address_, kPciCommand) & 0xFFFFu;
  pci->write32(address_, kPciRomBarOffset, original | kPciRomBarEnable);
  if ((command & kPciCommandMemory) == 0) pci->write32(address_, kPciCommand, command | kPciCommandMemory);
  driver::MmioRegisterSpace storage;
  driver::IRegisterSpace* rom = driver::driver_register_space(services_, base, bytes, storage);
  const bool copied = rom && copy_window(*rom, bytes, out);
  pci->write32(address_, kPciRomBarOffset, original);
  if ((command & kPciCommandMemory) == 0) pci->write32(address_, kPciCommand, command);
  if (!copied) [[unlikely]] {
    out.clear();
    return false;
  }
  return true;
}

// --- AmdSiVbiosSources ----------------------------------------------------------------------------------------------------------------

bool AmdSiVbiosSources::read_vram(ByteBuffer& out) {
  const IPciBus* pci = services_.pci;
  if (!pci) [[unlikely]] return false;
  const uint64_t base = pci->memory_bar(address_, kFramebufferBar);
  if (base == 0) return false;
  driver::MmioRegisterSpace storage;
  driver::IRegisterSpace* window = driver::driver_register_space(services_, base, amd_atom::kVramImageBytes, storage);
  if (!window) return false;
  return copy_window(*window, amd_atom::kVramImageBytes, out);
}

bool AmdSiVbiosSources::read(amd_atom::AtomSource source, ByteBuffer& out) {
  using amd_atom::AtomSource;
  switch (source) {
    case AtomSource::Atrm:
    case AtomSource::Vfct:
    case AtomSource::PlatformRom:
      return platform_ && platform_->read(source, out);
    case AtomSource::Spm:
      return false;   // system memory as VRAM is a later family's (AtomBios.md 7.1.1); these chips have none
    case AtomSource::VramBar:
      return read_vram(out);
    case AtomSource::RomBar:
      return rom_bar_.copy_rom_bar(out);
    case AtomSource::RomPort: {
      if (info_.apu) return false;   // the ROM port is a discrete card's (7.1.2)
      amd_atom::AtomRomPort port;
      port.kind = info_.generation == Generation::Gfx6 ? amd_atom::AtomRomPortKind::Si : amd_atom::AtomRomPortKind::Cik;
      AmdSiRegisterAccess::RomLock lock(access_);
      return amd_atom::read_rom_port(lock.bar(), port, out) == amd_atom::AtomError::None;
    }
    case AtomSource::DisabledRom: {
      const amd_atom::AtomAmdgpuRomFamily family =
          info_.generation == Generation::Gfx6 ? amd_atom::AtomAmdgpuRomFamily::Si : amd_atom::AtomAmdgpuRomFamily::Cik;
      AmdSiRegisterAccess::RomLock lock(access_);
      return amd_atom::read_disabled_rom_amdgpu(lock.bar(), family, has_display(info_), rom_bar_, out) == amd_atom::AtomError::None;
    }
  }
  return false;
}

amd_atom::AtomFetchOrder vbios_fetch_order(const ChipInfo& info, bool posted, bool bar0_present) {
  amd_atom::AtomFetchFacts facts;
  facts.posted = posted;
  facts.bar0_present = bar0_present;
  return amd_atom::fetch_order(vbios_fetch_policy(info), facts);
}

// --- AmdSiVbios -----------------------------------------------------------------------------------------------------------------------

const char* vbios_status_name(VbiosStatus status) {
  switch (status) {
    case VbiosStatus::Ok: return "ok";
    case VbiosStatus::NoImage: return "no video BIOS image";
    case VbiosStatus::BadImage: return "video BIOS image does not open";
    case VbiosStatus::NoFirmwareInfo: return "video BIOS has no usable FirmwareInfo";
    case VbiosStatus::BadScratchPlan: return "video BIOS scratch plan refused";
    case VbiosStatus::OutOfMemory: return "out of memory";
    case VbiosStatus::NotLoaded: return "video BIOS not loaded";
    case VbiosStatus::NoClocks: return "video BIOS gives no boot clocks";
    case VbiosStatus::PostFailed: return "ASIC_Init failed";
  }
  return "unknown";
}

AmdSiVbios::AmdSiVbios(allocators::IAllocator& allocator, AmdSiRegisterAccess& access, const IPciBus& pci, PciAddress address)
    : allocator_(allocator), access_(access), host_(access, pci, address), image_(allocator) {}

VbiosStatus AmdSiVbios::fail(VbiosStatus status) {
  interpreter_ = UniquePointer<amd_atom::AmdAtomInterpreter>();
  atom_ = amd_atom::AmdAtomImage();
  image_.clear();
  return status;
}

VbiosStatus AmdSiVbios::load(amd_atom::IAtomImageSources& sources, const ChipInfo& info, bool posted, bool bar0_present) {
  // A second load replaces the first: the interpreter and the image view go before the bytes do.
  interpreter_ = UniquePointer<amd_atom::AmdAtomInterpreter>();
  atom_ = amd_atom::AmdAtomImage();
  facts_ = VbiosFacts();
  fetch_ = amd_atom::fetch_image(vbios_fetch_policy(info), vbios_fetch_order(info, posted, bar0_present), sources, image_);
  if (!fetch_.ok()) [[unlikely]] return fail(fetch_.error == amd_atom::AtomError::OutOfMemory ? VbiosStatus::OutOfMemory : VbiosStatus::NoImage);
  if (atom_.open(image_.view()) != amd_atom::AtomError::None) [[unlikely]] return fail(VbiosStatus::BadImage);
  facts_.source = fetch_.source;
  facts_.image_bytes = static_cast<uint32_t>(image_.size());
  facts_.firmware_revision = atom_.firmware_revision();

  // 7.1 step 4 and 15.5: the clocks of FirmwareInfo. SI and CIK images carry the legacy revisions; without the reference clock nothing that
  // counts time on the GPU can be set up, so the drivers give up here too.
  amd_atom::AtomFirmwareInfo firmware;
  if (amd_atom::read_firmware_info(atom_, &firmware) != amd_atom::AtomError::None || firmware.atomfirmware) [[unlikely]] {
    return fail(VbiosStatus::NoFirmwareInfo);
  }
  if (firmware.legacy.reference_clock == 0) [[unlikely]] return fail(VbiosStatus::NoFirmwareInfo);
  facts_.reference_10khz = firmware.legacy.reference_clock;
  facts_.memory_reference_10khz = firmware.legacy.memory_reference_clock;
  facts_.default_sclk_10khz = firmware.boot_sclk_10khz;
  facts_.default_mclk_10khz = firmware.boot_mclk_10khz;
  // The firmware's VRAM block (AtomBios.md 9.1); an image without the table keeps zeros.
  if (amd_atom::read_firmware_vram(atom_, &facts_.firmware_vram) != amd_atom::AtomError::None) facts_.firmware_vram = amd_atom::AtomFirmwareVram();

  // The PowerPlay BACO capability (SouthernSeaIslands.Baco.md); a board without a PPLib table has none.
  amd_atom::AmdAtomPowerPlay powerplay;
  if (powerplay.open(atom_) == amd_atom::AtomError::None) {
    facts_.powerplay = true;
    facts_.powerplay_baco = (powerplay.header().platform_caps & kPowerPlayCapBaco) != 0;
  }

  // 7.5, then the interpreter with the planned FB scratch.
  if (amd_atom::plan_scratch(atom_, amd_atom::kAmdgpuLegacyScratchBase, false, &facts_.scratch) != amd_atom::AtomError::None) [[unlikely]] {
    return fail(VbiosStatus::BadScratchPlan);
  }
  interpreter_ = UniquePointer<amd_atom::AmdAtomInterpreter>::make(allocator_, atom_, host_, access_.time(), allocator_);
  if (!interpreter_) [[unlikely]] return fail(VbiosStatus::OutOfMemory);
  amd_atom::AmdAtomInterpreter::Config config;
  config.scratch_bytes = facts_.scratch.scratch_bytes;
  // The workspace byte of a command table counts dwords in both Linux interpreters (AtomBios.md 19); real images are sized for that.
  config.workspace_in_dwords = true;
  if (interpreter_->initialize(config) != amd_atom::AtomError::None) [[unlikely]] return fail(VbiosStatus::OutOfMemory);
  // 7.5 steps 2-3 of legacy images; amdgpu always clears the DPMS state bit.
  amd_atom::init_scratch_registers(host_, facts_.scratch.scratch_base, true);
  return VbiosStatus::Ok;
}

VbiosStatus AmdSiVbios::post(amd_atom::AtomRun* run) {
  if (!loaded()) [[unlikely]] return VbiosStatus::NotLoaded;
  amd_atom::AtomRun local;
  amd_atom::AtomRun& result = run ? *run : local;
  result = amd_atom::AtomRun();
  const amd_atom::AtomError error = amd_atom::asic_init_legacy(*interpreter_, atom_, false, &result);
  if (error == amd_atom::AtomError::None) return VbiosStatus::Ok;
  // The checks before the run (no clocks, no table) leave the run untouched: it carries their error too.
  if (result.error == amd_atom::AtomError::None) result.error = error;
  return error == amd_atom::AtomError::NoClocks ? VbiosStatus::NoClocks : VbiosStatus::PostFailed;
}

}  // namespace hardware::amd_si
