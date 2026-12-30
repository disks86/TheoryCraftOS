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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Vbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Registers.hpp"

namespace hardware::amd_gfx9 {

using amd_atom::AtomError;
using amd_atom::AtomSource;

namespace {

constexpr uint8_t ip_major(uint32_t v) { return static_cast<uint8_t>(v >> 24); }
constexpr uint8_t ip_minor(uint32_t v) { return static_cast<uint8_t>(v >> 16); }
constexpr uint8_t ip_revision(uint32_t v) { return static_cast<uint8_t>(v >> 8); }
constexpr amd_atom::AtomIpVersion atom_version(uint32_t v) { return {ip_major(v), ip_minor(v), ip_revision(v)}; }

// 7.1.1 / 7.2: an image starts with 55 AA. Checked on the first word so that a VRAM without an image costs one read, not 64 Ki.
constexpr uint32_t kRomSignatureMask = 0xFFFF;
constexpr uint32_t kRomSignature = 0xAA55;   // bytes 55 AA, little-endian

// G-DFCHAN: IntLvNumChan -> HBM channels for DF 3.6. The companion gives the field, not its encoding; the values are the reference
// driver's (df_v3_6.c, read for the fact only). 0: an encoding that names no channel count.
constexpr uint8_t kDf36Channels[16] = {1, 2, 0, 4, 0, 8, 0, 16, 32, 0, 0, 0, 2, 4, 8, 0};

// The scratch registers the facts read (BIOS_SCRATCH_0..7, AtomBios.md 5.1) must lie in the register BAR.
constexpr uint32_t kScratchRegisters = 8;

}  // namespace

amd_atom::AtomFetchPolicy vbios_policy(Chip chip) {
  return chip_info(chip).apu ? amd_atom::AtomFetchPolicy::AmdgpuApu : amd_atom::AtomFetchPolicy::AmdgpuDiscrete;
}

bool AmdGfx9VbiosSources::read(AtomSource source, ByteBuffer& out) {
  ++reads_[static_cast<uint32_t>(source) & 7];
  switch (source) {
    case AtomSource::VramBar: return read_vram(out);
    case AtomSource::RomPort: return read_rom_port(out);
    case AtomSource::Atrm:
    case AtomSource::Vfct:
    case AtomSource::Spm:
    case AtomSource::RomBar:
    case AtomSource::PlatformRom:
    case AtomSource::DisabledRom: break;   // no service for them in the driver contract (request R5)
  }
  return false;
}

bool AmdGfx9VbiosSources::read_vram(ByteBuffer& out) {
  out.clear();
  if (vram_ == nullptr) return false;
  const uint64_t bytes = vram_->vram_bytes() < amd_atom::kVramImageBytes ? vram_->vram_bytes() & ~uint64_t{3} : amd_atom::kVramImageBytes;
  uint32_t first = 0;
  if (bytes < 4 || !vram_->read32(0, &first)) [[unlikely]] return false;
  if ((first & kRomSignatureMask) != kRomSignature) return false;   // no image copy at VRAM offset 0: the next source
  // Read the region into a scratch buffer, then hand it to the AtomBios copy rule (which keeps at most 256 KiB).
  ByteBuffer region(allocator_);
  if (!region.reserve_more(bytes)) [[unlikely]] return false;
  for (uint64_t offset = 0; offset < bytes; offset += 4) {
    uint32_t word = 0;
    if (!vram_->read32(offset, &word) || !region.put32(word)) [[unlikely]] return false;
  }
  return amd_atom::copy_vram_image(region.view(), out) == AtomError::None;
}

bool AmdGfx9VbiosSources::read_rom_port(ByteBuffer& out) {
  out.clear();
  const ChipInfo& info = chip_info(chip_);
  if (info.apu || info.ip.smuio == 0 || info.ip.nbio == 0) [[unlikely]] return false;   // 7.1.2: no ROM port on an APU
  const Bases b = bases(chip_);
  amd_atom::AtomRomPort port;
  // NBIO 6.1 / 7.4 have no REGS_ROM_OFFSET_CTRL (AtomBios.md 5.2): segment 5 is never read, so 0 is passed.
  if (amd_atom::rom_port_soc15(registers_, false, atom_version(info.ip.smuio), b.smuio[0], atom_version(info.ip.nbio), 0, &port) !=
      AtomError::None) [[unlikely]] {
    return false;
  }
  return amd_atom::read_rom_port(registers_, port, out) == AtomError::None;
}

amd_atom::AtomFetchResult fetch_vbios(allocators::IAllocator& allocator, driver::IRegisterSpace& registers, AmdGfx9VramAccess* vram,
                                      Chip chip, bool posted, ByteBuffer& out, amd_atom::AmdAtomImage* image) {
  amd_atom::AtomFetchFacts facts;
  facts.posted = posted;
  facts.bar0_present = vram != nullptr;
  const amd_atom::AtomFetchPolicy policy = vbios_policy(chip);
  const amd_atom::AtomFetchOrder order = amd_atom::fetch_order(policy, facts);
  AmdGfx9VbiosSources sources(allocator, registers, vram, chip);
  amd_atom::AtomFetchResult result = amd_atom::fetch_image(policy, order, sources, out);
  if (!result.ok()) [[unlikely]] return result;
  const AtomError open = image->open(out.view());
  if (open != AtomError::None) [[unlikely]] result.error = open;
  return result;
}

AtomError read_vbios_facts(const amd_atom::AmdAtomImage& image, driver::IRegisterSpace& registers, Chip chip, VbiosFacts* out) {
  *out = VbiosFacts();
  amd_atom::AtomScratchPlan plan;
  const AtomError planned = amd_atom::plan_scratch(image, amd_atom::kAmdgpuLegacyScratchBase, false, &plan);
  if (planned != AtomError::None) [[unlikely]] return planned;
  VbiosFacts facts;
  facts.scratch_base = plan.scratch_base;
  facts.firmware_capability = plan.firmware_capability;
  // The base comes from the image: check that the eight scratch registers are inside the BAR before reading one.
  const uint64_t bar_dwords = registers.length() / 4;
  facts.scratch_readable = plan.scratch_base < bar_dwords && bar_dwords - plan.scratch_base >= kScratchRegisters;
  if (facts.scratch_readable) facts.bios_scratch4 = registers.read32(uint64_t{plan.scratch_base + 4} * 4);
  // AtomBios.md 9.2: IntegratedSystemInfo on an APU, VRAM_Info on a discrete board.
  facts.memory_error = chip_info(chip).apu ? amd_atom::memory_from_integrated_info(image, &facts.memory)
                                           : amd_atom::memory_from_vram_info(image, facts.bios_scratch4, &facts.memory);
  facts.memory_present = facts.memory_error == AtomError::None;
  if (amd_atom::boot_clocks(image, &facts.boot_sclk_10khz, &facts.boot_mclk_10khz) != AtomError::None) {
    facts.boot_sclk_10khz = 0;   // the image gives no boot clocks: they stay unknown
    facts.boot_mclk_10khz = 0;
  }
  *out = facts;
  return AtomError::None;
}

bool df_channel_register_known(Chip chip) {
  const uint32_t df = chip_info(chip).ip.df;
  return ip_major(df) == 3 && ip_minor(df) == 6;
}

uint32_t df_hbm_channels(Chip chip, uint32_t dram_base_address0) {
  if (!df_channel_register_known(chip)) return 0;
  const uint32_t encoding = reg::df::kDfCsUmcAon0DramBaseAddress0_IntLvNumChan.take(dram_base_address0);
  return kDf36Channels[encoding & 0xF];
}

uint32_t read_df_hbm_channels(amd_core::AmdCoreMmio& mmio, Chip chip) {
  if (!df_channel_register_known(chip)) return 0;
  const Bases b = bases(chip);
  if (b.df == 0) [[unlikely]] return 0;
  const uint32_t value = mmio.read(b.df + reg::df::kDfCsUmcAon0DramBaseAddress0.offset);
  if (value == 0xFFFFFFFFu) [[unlikely]] return 0;   // a lost device
  return df_hbm_channels(chip, value);
}

const char* vram_width_source_name(VramWidthSource source) {
  switch (source) {
    case VramWidthSource::kNone: return "unknown";
    case VramWidthSource::kVbios: return "VBIOS";
    case VramWidthSource::kDataFabric: return "data fabric";
    case VramWidthSource::kVfDefault: return "VF default";
  }
  return "unknown";
}

VramWidth vram_width(Chip chip, bool sriov_vf, const VbiosFacts* vbios, uint32_t df_channels) {
  VramWidth w;
  if (sriov_vf && chip == Chip::kVega10) {
    w.bits = kVega10VfVramWidthBits;   // 16: a Vega 10 VF cannot read the table
    w.source = VramWidthSource::kVfDefault;
    return w;
  }
  if (vbios != nullptr && vbios->memory_present && vbios->memory.width_bits != 0) {
    w.bits = vbios->memory.width_bits;
    w.source = VramWidthSource::kVbios;
    return w;
  }
  if (df_channels != 0) {
    w.bits = df_channels * (chip_info(chip).apu ? kHbmChannelBitsApu : kHbmChannelBitsDiscrete);
    w.source = VramWidthSource::kDataFabric;
  }
  return w;
}

}  // namespace hardware::amd_gfx9
