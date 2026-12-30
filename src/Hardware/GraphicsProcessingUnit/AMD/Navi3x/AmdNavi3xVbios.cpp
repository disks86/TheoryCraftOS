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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xVbios.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

namespace hardware::amd_navi3x {

namespace {

constexpr uint16_t kCommand = 0x04;
constexpr uint32_t kCommandHalf = 0x0000FFFFu;   // writing 0 to the status half clears nothing (its bits are write-one-to-clear)
constexpr uint32_t kMemoryDecode = 1u << 1;
constexpr uint32_t kRomHeaderBytes = 3;          // 55 AA and the length byte
constexpr uint32_t kRomBlockBytes = 512;

amd_atom::AtomIpVersion atom_version(const amd_core::IpVersion& v) { return amd_atom::AtomIpVersion{v.major, v.minor, v.revision}; }

// Copies `bytes` bytes from the start of a register window into `out`, a dword at a time with the tail by bytes.
bool copy_window(driver::IRegisterSpace& space, uint64_t bytes, ByteBuffer& out) {
  out.clear();
  if (!out.append_unwritten(bytes)) [[unlikely]] return false;
  ByteView dest = out.writable_view();
  const uint64_t whole = bytes & ~uint64_t{3};
  for (uint64_t at = 0; at < whole; at += 4) {
    const uint32_t v = space.read32(at);
    dest[at] = static_cast<uint8_t>(v);
    dest[at + 1] = static_cast<uint8_t>(v >> 8);
    dest[at + 2] = static_cast<uint8_t>(v >> 16);
    dest[at + 3] = static_cast<uint8_t>(v >> 24);
  }
  for (uint64_t at = whole; at < bytes; ++at) dest[at] = space.read8(at);
  return true;
}

}  // namespace

const char* rom_bar_status_name(RomBarStatus status) {
  switch (status) {
    case RomBarStatus::kOk: return "ok";
    case RomBarStatus::kGone: return "function does not answer";
    case RomBarStatus::kAbsent: return "no ROM BAR";
    case RomBarStatus::kMap: return "ROM not mappable";
    case RomBarStatus::kNoSignature: return "no 55 AA ROM";
    case RomBarStatus::kNoMemory: return "out of memory";
  }
  return "unknown";
}

const char* vbios_error_name(VbiosError error) {
  switch (error) {
    case VbiosError::kNone: return "ok";
    case VbiosError::kBadConfig: return "no register access";
    case VbiosError::kNoImage: return "no video BIOS image";
    case VbiosError::kNoMemory: return "out of memory";
    case VbiosError::kBadImage: return "video BIOS not an atomfirmware image";
    case VbiosError::kNoScratch: return "no BIOS scratch registers";
  }
  return "unknown";
}

RomBarStatus read_pci_rom_bar(const IPciBus& bus, PciAddress address, const driver::DriverServices& services, ByteBuffer& out) {
  out.clear();
  const uint32_t original = bus.read32(address, kPciRomBar);
  const uint32_t command = bus.read32(address, kCommand);
  if (original == 0xFFFFFFFFu || command == 0xFFFFFFFFu) [[unlikely]] return RomBarStatus::kGone;
  const uint32_t saved_command = command & kCommandHalf;

  // Size it with decoding off, so the all-ones address never claims a cycle.
  if (saved_command & kMemoryDecode) bus.write32(address, kCommand, saved_command & ~kMemoryDecode);
  bus.write32(address, kPciRomBar, kPciRomAddressMask);
  const uint32_t mask = bus.read32(address, kPciRomBar) & kPciRomAddressMask;
  const uint32_t base = original & kPciRomAddressMask;
  if (mask == 0 || base == 0) [[unlikely]] {
    bus.write32(address, kPciRomBar, original);
    if (saved_command & kMemoryDecode) bus.write32(address, kCommand, saved_command);
    return RomBarStatus::kAbsent;
  }
  const uint64_t size = uint64_t{~mask} + 1;   // the bits below the size read as zero
  // The ROM decodes only with memory decoding on as well as its own enable.
  bus.write32(address, kPciRomBar, base | kPciRomEnable);
  bus.write32(address, kCommand, saved_command | kMemoryDecode);

  RomBarStatus status = RomBarStatus::kOk;
  driver::MmioRegisterSpace storage;
  driver::IRegisterSpace* rom = driver::driver_register_space(services, base, size, storage);
  if (!rom || rom->length() < kRomHeaderBytes) [[unlikely]] {
    status = RomBarStatus::kMap;
  } else if (rom->read8(0) != 0x55 || rom->read8(1) != 0xAA || rom->read8(2) == 0) [[unlikely]] {
    status = RomBarStatus::kNoSignature;
  } else {
    // Cut to the BAR (and to the window, should the services lend a shorter one).
    const uint64_t window = rom->length() < size ? rom->length() : size;
    uint64_t bytes = uint64_t{rom->read8(2)} * kRomBlockBytes;
    bytes = bytes < window ? bytes : window;
    if (!copy_window(*rom, bytes, out)) [[unlikely]] status = RomBarStatus::kNoMemory;
  }
  if (status != RomBarStatus::kOk) out.clear();
  // Back as the firmware left it (a mapped window is unmapped with `storage`).
  bus.write32(address, kPciRomBar, original);
  bus.write32(address, kCommand, saved_command);
  return status;
}

// The sources this unit can read (header comment); the others answer "absent" so that fetch_image moves on.
class AmdNavi3xVbios::Sources final : public amd_atom::IAtomImageSources {
 public:
  explicit Sources(const VbiosSources& s) : s_(s) {}

  bool read(amd_atom::AtomSource source, ByteBuffer& out) override {
    out.clear();
    ++tried;
    switch (source) {
      case amd_atom::AtomSource::VramBar: return read_vram(out);
      case amd_atom::AtomSource::RomBar: return read_rom_bar(out);
      case amd_atom::AtomSource::RomPort: return read_rom_port(out);
      case amd_atom::AtomSource::Atrm:
      case amd_atom::AtomSource::Vfct:
      case amd_atom::AtomSource::Spm:
      case amd_atom::AtomSource::PlatformRom:
      case amd_atom::AtomSource::DisabledRom: return false;
    }
    return false;
  }

  uint32_t tried = 0;

 private:
  bool read_vram(ByteBuffer& out) {
    if (!s_.vram_bytes.empty()) return amd_atom::copy_vram_image(s_.vram_bytes, out) == amd_atom::AtomError::None;
    if (!s_.vram_space || s_.vram_space->length() == 0) return false;
    const uint64_t length = s_.vram_space->length();
    return copy_window(*s_.vram_space, length < amd_atom::kVramImageBytes ? length : amd_atom::kVramImageBytes, out);
  }

  bool read_rom_bar(ByteBuffer& out) {
    if (!s_.pci || !s_.services) return false;
    return read_pci_rom_bar(*s_.pci, s_.address, *s_.services, out) == RomBarStatus::kOk;
  }

  bool read_rom_port(ByteBuffer& out) {
    if (s_.apu || !s_.registers || !s_.table) return false;   // APUs have no SMUIO ROM port (AtomBios.md 5.2)
    const amd_core::IpEntry* smuio = s_.table->find(amd_core::Ip::kSmuio);
    const amd_core::IpEntry* nbio = s_.table->find(amd_core::Ip::kNbio);
    if (!smuio || smuio->base_count == 0 || !nbio) return false;
    const amd_atom::AtomIpVersion nbio_version = atom_version(nbio->version);
    // REGS_ROM_OFFSET_CTRL lives in NBIO segment 5; a version that has it needs that base.
    constexpr uint32_t kNbioSegment = 5;
    uint32_t nbio_segment5 = 0;
    if (nbio->base_count > kNbioSegment) {
      nbio_segment5 = nbio->base[kNbioSegment];
    } else if (amd_atom::nbio_has_rom_offset(nbio_version)) {
      return false;
    }
    amd_atom::AtomRomPort port;
    if (amd_atom::rom_port_soc15(*s_.registers, false, atom_version(smuio->version), smuio->base[0], nbio_version, nbio_segment5, &port) !=
        amd_atom::AtomError::None) {
      return false;
    }
    return amd_atom::read_rom_port(*s_.registers, port, out) == amd_atom::AtomError::None;
  }

  const VbiosSources& s_;
};

void AmdNavi3xVbios::clear() {
  image_.clear();
  atom_ = amd_atom::AmdAtomImage();
  firmware_info_ = amd_atom::AtomFirmwareInfo();
  smc_dpm_info_ = ConstByteView();
  present_ = false;
}

VbiosError AmdNavi3xVbios::open_image() {
  // GC 11 images are atomfirmware: a 2.x ROM header and a 3.x firmware_info (AtomBios.md 1.1, 8.1).
  if (atom_.open(image_.view()) != amd_atom::AtomError::None || !atom_.atomfirmware_header()) [[unlikely]] return VbiosError::kBadImage;
  if (amd_atom::read_firmware_info(atom_, &firmware_info_) != amd_atom::AtomError::None || !firmware_info_.atomfirmware) [[unlikely]] {
    return VbiosError::kBadImage;
  }
  const uint32_t base = firmware_info_.scratch_base;
  if (base == 0 || base > UINT32_MAX - kBiosScratchCount) [[unlikely]] return VbiosError::kNoScratch;
  // The board table is optional (the APUs' images carry none).
  const amd_atom::AtomTable dpm = atom_.data_table(amd_atom::data::ksmc_dpm_info);
  const ConstByteView bytes = image_.view();
  if (dpm.present() && dpm.offset <= bytes.size() && dpm.size <= bytes.size() - dpm.offset) {
    smc_dpm_info_ = bytes.subview(dpm.offset, dpm.size);
  }
  return VbiosError::kNone;
}

VbiosError AmdNavi3xVbios::fetch(const VbiosSources& sources) {
  clear();
  needs_post_ = vram_copy_dropped_ = false;
  tried_ = 0;
  result_ = amd_atom::AtomFetchResult();
  if (!sources.mmio) [[unlikely]] return VbiosError::kBadConfig;

  const amd_atom::AtomFetchPolicy policy = sources.apu ? amd_atom::AtomFetchPolicy::AmdgpuApu : amd_atom::AtomFetchPolicy::AmdgpuDiscrete;
  amd_atom::AtomFetchFacts facts;
  facts.posted = true;   // taken as posted until the image's own scratch registers say otherwise (header comment)
  facts.bar0_present = !sources.vram_bytes.empty() || (sources.vram_space && sources.vram_space->length() != 0);

  for (uint32_t round = 0; round < 2; ++round) {
    Sources reader(sources);
    result_ = amd_atom::fetch_image(policy, amd_atom::fetch_order(policy, facts), reader, image_);
    tried_ += reader.tried;
    if (!result_.ok()) [[unlikely]] {
      clear();
      return result_.error == amd_atom::AtomError::OutOfMemory ? VbiosError::kNoMemory : VbiosError::kNoImage;
    }
    if (const VbiosError e = open_image(); e != VbiosError::kNone) [[unlikely]] {
      clear();
      return e;
    }
    // AtomBios.md 7.4 rule 6.
    needs_post_ = (sources.mmio->read(firmware_info_.scratch_base + kBiosScratchInit) & kAsicInitComplete) == 0;
    // 7.1.1 step 4: a discrete GPU's VRAM copy counts only when the GPU is posted.
    if (!(needs_post_ && !sources.apu && result_.source == amd_atom::AtomSource::VramBar)) break;
    vram_copy_dropped_ = true;
    clear();
    facts.posted = false;
    if (round == 1) [[unlikely]] return VbiosError::kNoImage;   // unreachable: the second order has no VRAM copy
  }
  present_ = true;
  return VbiosError::kNone;
}

}  // namespace hardware::amd_navi3x
