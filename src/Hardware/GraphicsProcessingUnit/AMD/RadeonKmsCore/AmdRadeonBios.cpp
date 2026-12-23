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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_radeon {
namespace {

// Registers of the disabled-ROM procedure (7.2) and of the posted test (7.3), with their bits.
constexpr uint32_t kBusCntlLegacy = 0x0030, kBusCntlLegacyRomDisable = 1u << 12;
constexpr uint32_t kBusCntlPcie = 0x004c, kBusCntlPcieRomDisable = 1u << 2;
constexpr uint32_t kSepromCntl1 = 0x01c0, kSepromPrescaleMask = 0xff000000u, kSepromPrescale = 0x0c000000u;
constexpr uint32_t kViphControl = 0x0c40, kViphEnable = 1u << 21;
constexpr uint32_t kCrtcGenCntl = 0x0050, kCrtc2GenCntl = 0x03f8, kCrtcExtCntl = 0x0054, kFp2GenCntl = 0x0288;
constexpr uint32_t kCrtcEnable = 0x02000000u, kCrtcDisplayRequestDisable = 0x04000000u, kCrtcExtDisplayEnable = 0x01000000u;
constexpr uint32_t kFp2On = 1u << 2;
constexpr uint32_t kCrtcCrtOn = 1u << 15, kCrtcSyncTristate = 1u << 11, kCrtcDisplayDisable = 1u << 10;
constexpr uint32_t kGpiopadMask = 0x0198, kGpiopadA = 0x019c, kGpiopadEn = 0x01a0;
constexpr uint32_t kVgaRenderControl = 0x0300, kVgaVstatusMask = 0x00030000u;
constexpr uint32_t kD1VgaControl = 0x0330, kD2VgaControl = 0x0338, kVgaModeAndTiming = (1u << 0) | (1u << 8);
constexpr uint32_t kBusCntlR600 = 0x5420, kBusCntlR600RomDisable = 1u << 1;
constexpr uint32_t kRomCntl = 0x1600, kRomSckOverwrite = 1u << 1, kRomPrescaleMask = 0xf0000000u, kRomPrescaleOne = 0x10000000u;
constexpr uint32_t kGeneralPwrmgt = 0x0618, kOpenDrainPads = 1u << 11;
constexpr uint32_t kGpioBit10 = 1u << 10;
constexpr uint32_t kCgSpllFuncCntl = 0x0600, kSpllBypass = 1u << 3, kCgSpllStatus = 0x060c, kSpllChangeStatus = 1u << 1;
constexpr uint32_t kD1CrtcControl = 0x6080, kD2CrtcControl = 0x6880;
constexpr uint32_t kConfigMemsizeLegacy = 0x00f8, kConfigMemsizeR600 = 0x5428;

// One register of the procedure: the bits cleared, then the bits set. A `clear` of all ones writes `set` as the whole value.
struct Change {
  uint32_t reg;
  uint32_t clear;
  uint32_t set;
};

constexpr uint32_t kMaxChanges = 12;

struct Plan {
  Change changes[kMaxChanges] = {};
  uint32_t count = 0;
  bool rv730_spll = false;
  void add(uint32_t reg, uint32_t clear, uint32_t set) {
    if (count < kMaxChanges) changes[count++] = {reg, clear, set};
  }
};

void add_vga_disable(Plan& plan) {
  plan.add(kD1VgaControl, kVgaModeAndTiming, 0);
  plan.add(kD2VgaControl, kVgaModeAndTiming, 0);
  plan.add(kVgaRenderControl, kVgaVstatusMask, 0);
}

// The register changes of 7.2's table for the chip's class, in the table's order.
Plan disabled_rom_plan(const AmdRadeonChip& chip) {
  Plan plan;
  if (chip.legacy_display()) {
    plan.add(kSepromCntl1, kSepromPrescaleMask, kSepromPrescale);
    plan.add(kViphControl, kViphEnable, 0);
    if (chip.pcie()) plan.add(kBusCntlPcie, kBusCntlPcieRomDisable, 0);
    else plan.add(kBusCntlLegacy, kBusCntlLegacyRomDisable, 0);
    plan.add(kCrtcGenCntl, kCrtcEnable, kCrtcDisplayRequestDisable | kCrtcExtDisplayEnable);
    if (!chip.has(flag::kSingleCrtc)) plan.add(kCrtc2GenCntl, kCrtcEnable, kCrtcDisplayRequestDisable);
    if (chip.device_id() == 0x5159) plan.add(kFp2GenCntl, kFp2On, 0);
    plan.add(kCrtcExtCntl, kCrtcCrtOn, kCrtcSyncTristate | kCrtcDisplayDisable);
  } else if (chip.before(Family::R600)) {   // AVIVO before R600
    plan.add(kSepromCntl1, kSepromPrescaleMask, kSepromPrescale);
    plan.add(kGpiopadA, 0xffffffffu, 0);
    plan.add(kGpiopadEn, 0xffffffffu, 0);
    plan.add(kGpiopadMask, 0xffffffffu, 0);
    plan.add(kViphControl, kViphEnable, 0);
    plan.add(kBusCntlPcie, kBusCntlPcieRomDisable, 0);
    add_vga_disable(plan);
  } else if (chip.before(Family::RV770)) {  // R600 to RS880
    plan.add(kViphControl, kViphEnable, 0);
    plan.add(kBusCntlR600, kBusCntlR600RomDisable, 0);
    add_vga_disable(plan);
    plan.add(kRomCntl, kRomPrescaleMask, kRomPrescaleOne | kRomSckOverwrite);
    plan.add(kGeneralPwrmgt, kOpenDrainPads, 0);
    plan.add(0x0724, kGpioBit10, 0);
    plan.add(0x0720, kGpioBit10, 0);
    plan.add(0x071c, kGpioBit10, 0);
    plan.add(0x0718, kGpioBit10, 0);
    plan.add(0x0710, 0, kGpioBit10);
  } else if (chip.before(Family::Barts)) {  // RV770 to Sumo2
    plan.add(kViphControl, kViphEnable, 0);
    plan.add(kBusCntlR600, kBusCntlR600RomDisable, 0);
    add_vga_disable(plan);
    if (chip.is(Family::RV730)) plan.rv730_spll = true;   // ROM_CNTL is handled with the SPLL steps
    else plan.add(kRomCntl, 0, kRomSckOverwrite);
  } else {                                  // Barts and later
    plan.add(kBusCntlR600, kBusCntlR600RomDisable, 0);
    if (chip.has_display()) add_vga_disable(plan);
    plan.add(kRomCntl, 0, kRomSckOverwrite);
  }
  return plan;
}

bool wait_spll_change(AmdRadeonRegisterAccess& access) {
  driver::ITimeSource& time = access.time();
  return driver::IRegisterSpace::poll(time, AmdRadeonBios::kSpllTimeoutUs, AmdRadeonBios::kSpllPollUs,
                                      [&] { return (access.read(kCgSpllStatus) & kSpllChangeStatus) != 0; });
}

bool starts_with_signature(const ByteBuffer& image) {
  uint8_t first = 0, second = 0;
  return image.view().try_get(0, &first) && image.view().try_get(1, &second) && first == 0x55 && second == 0xaa;
}

bool read_aperture_image(IAmdRadeonBiosSources& sources, ByteBuffer& out, bool* out_of_memory) {
  out.clear();
  if (!out.put_zeros(AmdRadeonBios::kIgpReadBytes)) [[unlikely]] {
    *out_of_memory = true;
    out.clear();
    return false;
  }
  if (!sources.read_aperture(out.writable_view())) {
    out.clear();
    return false;
  }
  return true;
}

constexpr const char* kCheckNames[] = {"ok", "no 0x55 0xaa signature", "pointer outside the image", "not x86 code", "no BIOS header"};
constexpr const char* kSourceNames[] = {"none", "ACPI ATRM", "ACPI VFCT", "IGP aperture", "expansion ROM", "disabled ROM", "platform ROM"};

}  // namespace

const char* bios_check_name(BiosCheck check) {
  const uint32_t index = static_cast<uint32_t>(check);
  return index < sizeof(kCheckNames) / sizeof(kCheckNames[0]) ? kCheckNames[index] : "unknown";
}

const char* bios_source_name(BiosSource source) {
  const uint32_t index = static_cast<uint32_t>(source);
  return index < sizeof(kSourceNames) / sizeof(kSourceNames[0]) ? kSourceNames[index] : "unknown";
}

BiosCheck check_bios_image(ConstByteView image, BiosImageInfo* info) {
  ByteReader reader(image);
  const uint16_t signature = reader.le16();
  if (!reader.ok() || signature != 0xaa55) [[unlikely]] return BiosCheck::NoSignature;
  uint16_t pci_data = 0, header = 0;
  uint8_t code_type = 0;
  if (!reader.seek(0x18)) [[unlikely]] return BiosCheck::Truncated;
  pci_data = reader.le16();
  if (!reader.ok() || !image.try_get(uint64_t{pci_data} + 0x14, &code_type)) [[unlikely]] return BiosCheck::Truncated;
  if (code_type != 0) [[unlikely]] return BiosCheck::NotX86Code;
  if (!reader.seek(0x48)) [[unlikely]] return BiosCheck::Truncated;
  header = reader.le16();
  if (!reader.ok()) [[unlikely]] return BiosCheck::Truncated;
  if (header == 0) [[unlikely]] return BiosCheck::NoHeader;
  ConstByteView magic;
  if (!image.try_subview(uint64_t{header} + 4, 4, &magic)) [[unlikely]] return BiosCheck::Truncated;
  const bool atom = (magic[0] == 'A' && magic[1] == 'T' && magic[2] == 'O' && magic[3] == 'M') ||
                    (magic[0] == 'M' && magic[1] == 'O' && magic[2] == 'T' && magic[3] == 'A');
  info->kind = atom ? BiosKind::Atom : BiosKind::Combios;
  info->pci_data_offset = pci_data;
  info->header_offset = header;
  return BiosCheck::Ok;
}

bool find_in_vfct(ConstByteView table, PciLocation location, uint16_t device_id, ConstByteView* image) {
  constexpr uint64_t kImageOffsetField = 0x34, kRecordHeaderBytes = 28;
  constexpr uint16_t kAtiVendor = 0x1002;
  ByteReader reader(table);
  if (!reader.seek(kImageOffsetField)) [[unlikely]] return false;
  uint64_t offset = reader.le32();
  if (!reader.ok()) [[unlikely]] return false;
  // Every record moves the offset forward by at least its header, so the walk ends.
  while (offset <= table.size() && table.size() - offset >= kRecordHeaderBytes) {
    ByteReader record(table.subview(offset, kRecordHeaderBytes));
    const uint32_t bus = record.le32(), device = record.le32(), function = record.le32();
    const uint16_t vendor = record.le16(), device_field = record.le16();
    record.skip(8);   // subsystem vendor and device, revision
    const uint32_t length = record.le32();
    const uint64_t data = offset + kRecordHeaderBytes;
    if (length > table.size() - data) [[unlikely]] return false;   // an image running past the table ends the walk
    if (vendor == kAtiVendor && device_field == device_id && bus == location.bus && device == location.device && function == location.function) {
      *image = table.subview(data, length);
      return true;
    }
    offset = data + length;
  }
  return false;
}

bool AmdRadeonBios::read_disabled_rom(AmdRadeonRegisterAccess& access, IAmdRadeonBiosSources& sources, ByteBuffer& out, uint32_t* spll_timeouts) {
  const AmdRadeonChip& chip = access.chip();
  if (chip.igp()) {
    bool out_of_memory = false;
    return read_aperture_image(sources, out, &out_of_memory);
  }
  const Plan plan = disabled_rom_plan(chip);
  uint32_t saved[kMaxChanges] = {};
  for (uint32_t i = 0; i < plan.count; ++i) {
    const Change& change = plan.changes[i];
    saved[i] = access.read(change.reg);
    access.write(change.reg, (saved[i] & ~change.clear) | change.set);
  }
  uint32_t spll_saved = 0, rom_saved = 0, timeouts = 0;
  if (plan.rv730_spll) {
    rom_saved = access.read(kRomCntl);
    spll_saved = access.read(kCgSpllFuncCntl);
    access.write(kCgSpllFuncCntl, spll_saved | kSpllBypass);
    if (!wait_spll_change(access)) [[unlikely]] ++timeouts;
    access.write(kRomCntl, rom_saved & ~kRomSckOverwrite);
  }
  out.clear();
  const bool read = sources.expansion_rom(out);
  if (plan.rv730_spll) {
    access.write(kCgSpllFuncCntl, spll_saved);
    if (!wait_spll_change(access)) [[unlikely]] ++timeouts;
  }
  for (uint32_t i = 0; i < plan.count; ++i) access.write(plan.changes[i].reg, saved[i]);
  if (plan.rv730_spll) access.write(kRomCntl, rom_saved);
  if (spll_timeouts) *spll_timeouts = timeouts;
  if (!read) out.clear();
  return read;
}

BiosResult AmdRadeonBios::find(AmdRadeonRegisterAccess& access, IAmdRadeonBiosSources& sources, ByteBuffer& out) {
  BiosResult result;
  const bool igp = access.chip().igp();
  bool found = false;
  auto take = [&](bool got, BiosSource source) {
    if (found) return;
    if (got && starts_with_signature(out)) {
      found = true;
      result.source = source;
    } else {
      out.clear();
    }
  };
  if (!igp) {
    out.clear();
    take(sources.atrm(out), BiosSource::Atrm);
  }
  if (!found) {
    out.clear();
    take(sources.vfct(out), BiosSource::Vfct);
  }
  if (!found && igp) take(read_aperture_image(sources, out, &result.out_of_memory), BiosSource::IgpAperture);
  if (!found) {
    out.clear();
    take(sources.expansion_rom(out), BiosSource::ExpansionRom);
  }
  if (!found) take(read_disabled_rom(access, sources, out), BiosSource::DisabledRom);
  if (!found) {
    out.clear();
    take(sources.platform_rom(out), BiosSource::Platform);
  }
  if (!found) {
    result.check = BiosCheck::NoSignature;
    return result;
  }
  result.check = check_bios_image(out.view(), &result.info);
  return result;
}

bool AmdRadeonBios::posted(AmdRadeonRegisterAccess& access, bool virtual_machine, bool apple_efi) {
  const AmdRadeonChip& chip = access.chip();
  if (virtual_machine && chip.at_least(Family::Bonaire)) return false;
  if (apple_efi && chip.before(Family::R600)) return false;
  if (chip.has_display()) {
    uint32_t enabled = 0;
    if (chip.dce4()) {
      const uint32_t crtcs = chip.crtc_count();
      for (uint32_t crtc = 0; crtc < crtcs && crtc < 6; ++crtc) enabled |= access.read(kDce4CrtcControl + kCrtcOffsets[crtc]) & 1u;
    } else if (chip.avivo()) {
      enabled = (access.read(kD1CrtcControl) | access.read(kD2CrtcControl)) & 1u;
    } else {
      uint32_t value = access.read(kCrtcGenCntl);
      if (chip.crtc_count() > 1) value |= access.read(kCrtc2GenCntl);
      enabled = (value & kCrtcEnable) != 0;
    }
    if (enabled) return true;
  }
  return access.read(chip.at_least(Family::R600) ? kConfigMemsizeR600 : kConfigMemsizeLegacy) != 0;
}

uint32_t AmdRadeonBios::scratch_register(const AmdRadeonChip& chip, uint32_t index) {
  const uint32_t base = chip.at_least(Family::R600) ? 0x1724 : 0x0010;
  return base + 4 * (index & 7);
}

void AmdRadeonBios::save_scratch(AmdRadeonRegisterAccess& access, uint32_t (&saved)[kScratchCount]) {
  for (uint32_t i = 0; i < kScratchCount; ++i) saved[i] = access.read(scratch_register(access.chip(), i));
}

void AmdRadeonBios::restore_scratch(AmdRadeonRegisterAccess& access, const uint32_t (&saved)[kScratchCount]) {
  for (uint32_t i = 0; i < kScratchCount; ++i) access.write(scratch_register(access.chip(), i), saved[i]);
}

}  // namespace hardware::amd_radeon
