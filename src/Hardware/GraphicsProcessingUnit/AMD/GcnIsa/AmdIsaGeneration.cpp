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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGeneration.hpp"

namespace hardware::amd_isa {

namespace {

constexpr OpcodeColumn kColumnOf[kGfxLevelCount] = {
    OpcodeColumn::Gfx6,  OpcodeColumn::Gfx7,  OpcodeColumn::Gfx8,    OpcodeColumn::Gfx9,  OpcodeColumn::Gfx10,   OpcodeColumn::Gfx10,
    OpcodeColumn::Gfx11, OpcodeColumn::Gfx11, OpcodeColumn::Gfx11_7, OpcodeColumn::Gfx12, OpcodeColumn::Gfx12_5, OpcodeColumn::Gfx13,
};
constexpr SmemFamily kSmemOf[kGfxLevelCount] = {
    SmemFamily::Smrd,  SmemFamily::Smrd,  SmemFamily::Gfx8,  SmemFamily::Gfx8,  SmemFamily::Gfx10, SmemFamily::Gfx10,
    SmemFamily::Gfx10, SmemFamily::Gfx10, SmemFamily::Gfx10, SmemFamily::Gfx12, SmemFamily::Gfx12, SmemFamily::Gfx12,
};
constexpr Vop3Family kVop3Of[kGfxLevelCount] = {
    Vop3Family::Gfx6,  Vop3Family::Gfx6,  Vop3Family::Gfx8,  Vop3Family::Gfx8,  Vop3Family::Gfx10, Vop3Family::Gfx10,
    Vop3Family::Gfx10, Vop3Family::Gfx10, Vop3Family::Gfx10, Vop3Family::Gfx10, Vop3Family::Gfx10, Vop3Family::Gfx10,
};
constexpr MemFamily kMemOf[kGfxLevelCount] = {
    MemFamily::Gfx6,  MemFamily::Gfx6,  MemFamily::Gfx8,  MemFamily::Gfx8,  MemFamily::Gfx10, MemFamily::Gfx10,
    MemFamily::Gfx11, MemFamily::Gfx11, MemFamily::Gfx11, MemFamily::Gfx12, MemFamily::Gfx12, MemFamily::Gfx12,
};
constexpr const char* kLevelNames[kGfxLevelCount] = {"GFX6",    "GFX7",    "GFX8",    "GFX9", "GFX10",   "GFX10.3",
                                                     "GFX11",   "GFX11.5", "GFX11.7", "GFX12", "GFX12.5", "GFX13"};

constexpr uint32_t index_of(GfxLevel level) {
  const uint32_t i = static_cast<uint8_t>(level);
  return i < kGfxLevelCount ? i : 0;
}

struct ChipInfo {
  Chip chip;
  GfxLevel level;
  uint32_t quirks;
};
// Section 1 (chips per level), section 16 (quirks by chip) and 3.2 (the wave limit of Polaris to VegaM; the 768-VGPR GFX11 chips).
constexpr ChipInfo kChips[] = {
    {Chip::Tahiti, GfxLevel::Gfx6, kQuirkExportChannel0},
    {Chip::Pitcairn, GfxLevel::Gfx6, kQuirkExportChannel0},
    {Chip::CapeVerde, GfxLevel::Gfx6, kQuirkExportChannel0},
    {Chip::Oland, GfxLevel::Gfx6, 0},
    {Chip::Hainan, GfxLevel::Gfx6, 0},
    {Chip::Bonaire, GfxLevel::Gfx7, 0},
    {Chip::Hawaii, GfxLevel::Gfx7, 0},
    {Chip::Kaveri, GfxLevel::Gfx7, 0},
    {Chip::Kabini, GfxLevel::Gfx7, kQuirkLds16Banks},
    {Chip::Mullins, GfxLevel::Gfx7, 0},
    {Chip::Tonga, GfxLevel::Gfx8, kQuirkSgprInitBug | kQuirkD16Unpacked},
    {Chip::Iceland, GfxLevel::Gfx8, kQuirkSgprInitBug | kQuirkD16Unpacked},
    {Chip::Fiji, GfxLevel::Gfx8, kQuirkD16Unpacked},
    {Chip::Carrizo, GfxLevel::Gfx8, kQuirkD16Unpacked},
    {Chip::Stoney, GfxLevel::Gfx8, kQuirkLds16Banks},
    {Chip::Polaris10, GfxLevel::Gfx8, kQuirkD16Unpacked | kQuirkEightWavesPerSimd},
    {Chip::Polaris11, GfxLevel::Gfx8, kQuirkD16Unpacked | kQuirkEightWavesPerSimd},
    {Chip::Polaris12, GfxLevel::Gfx8, kQuirkD16Unpacked | kQuirkEightWavesPerSimd},
    {Chip::VegaM, GfxLevel::Gfx8, kQuirkD16Unpacked | kQuirkEightWavesPerSimd},
    {Chip::Navi31, GfxLevel::Gfx11, kQuirkVgprFile768},
    {Chip::Navi32, GfxLevel::Gfx11, kQuirkVgprFile768},
    {Chip::StrixHalo, GfxLevel::Gfx11_5, kQuirkVgprFile768},
};

}  // namespace

OpcodeColumn opcode_column(GfxLevel level) { return kColumnOf[index_of(level)]; }
SmemFamily smem_family(GfxLevel level) { return kSmemOf[index_of(level)]; }
Vop3Family vop3_family(GfxLevel level) { return kVop3Of[index_of(level)]; }
MemFamily mem_family(GfxLevel level) { return kMemOf[index_of(level)]; }
const char* level_name(GfxLevel level) { return kLevelNames[index_of(level)]; }

Optional<IsaTarget> target_for_chip(Chip chip) {
  for (const ChipInfo& info : kChips) {
    if (info.chip != chip) continue;
    IsaTarget target;
    target.level = info.level;
    target.chip = chip;
    target.quirks = info.quirks;
    return target;
  }
  return {};
}

Optional<IsaTarget> target_for_gc_ip(uint32_t major, uint32_t minor, uint32_t revision) {
  (void)revision;   // no level of section 1 depends on the revision
  IsaTarget target;
  if (major == 9) {
    target.level = GfxLevel::Gfx9;
  } else if (major == 10 && minor == 1) {
    target.level = GfxLevel::Gfx10;
  } else if (major == 10 && minor == 3) {
    target.level = GfxLevel::Gfx10_3;
  } else if (major == 11 && minor == 0) {
    target.level = GfxLevel::Gfx11;
  } else if (major == 11 && minor == 5) {
    target.level = GfxLevel::Gfx11_5;
  } else if (major == 11 && minor == 7) {
    target.level = GfxLevel::Gfx11_7;
  } else if (major == 12 && minor == 0) {
    target.level = GfxLevel::Gfx12;
  } else if (major == 12 && minor == 1) {
    target.level = GfxLevel::Gfx12_5;
    target.quirks = kQuirkXnack;   // gfx1250 has XNACK (5.9.1); Linux disables retry (section 9), the SMEM clause rule still applies
  } else if (major == 13) {
    target.level = GfxLevel::Gfx13;
  } else {
    return {};
  }
  return target;
}

IsaTarget cdna_target(Cdna cdna) {
  IsaTarget target;
  target.level = GfxLevel::Gfx9;
  target.cdna = cdna;
  return target;
}

IsaLimits limits(const IsaTarget& t) {
  IsaLimits l{};
  const GfxLevel level = t.level;
  const bool rdna = at_least(t, GfxLevel::Gfx10);
  // 3.2: waves per SIMD. GFX11.7, GFX12.5 and GFX13 are not in the table: taken as GFX12's 16 (open gap in the status file).
  if (!rdna) {
    l.max_waves_per_simd = (t.quirks & kQuirkEightWavesPerSimd) ? 8 : 10;
  } else {
    l.max_waves_per_simd = level == GfxLevel::Gfx10 ? 20 : 16;
  }
  // SGPRs.
  if (below(t, GfxLevel::Gfx8)) {
    l.physical_sgprs = 512;
    l.max_sgprs_per_wave = 104;
    l.sgpr_granule = 8;
  } else if (!rdna) {
    l.physical_sgprs = 800;
    l.max_sgprs_per_wave = (t.quirks & kQuirkSgprInitBug) ? 96 : 102;
    l.sgpr_granule = 16;
  } else {
    l.physical_sgprs = 0;
    l.max_sgprs_per_wave = 108;
    l.sgpr_granule = 0;
  }
  // VGPRs (wave64 units).
  if (!rdna) {
    l.vgprs_per_simd = 256;
    l.vgpr_alloc_granule = 4;
  } else if (level == GfxLevel::Gfx10) {
    l.vgprs_per_simd = 512;
    l.vgpr_alloc_granule = 4;
  } else {
    const bool file768 = at_least(t, GfxLevel::Gfx12) || (t.quirks & kQuirkVgprFile768);
    l.vgprs_per_simd = file768 ? 768 : 512;
    l.vgpr_alloc_granule = static_cast<uint8_t>(l.vgprs_per_simd / 64);   // physical / 64
  }
  l.max_vgprs = 256;
  if (level == GfxLevel::Gfx12_5) l.max_vgprs = 1024;                          // wave32 (5.9.1, 5.9.5)
  if (t.cdna == Cdna::Gfx90a || t.cdna == Cdna::Gfx942 || t.cdna == Cdna::Gfx950) l.max_vgprs = 512;   // unified VGPR + AGPR file (5.8)
  // LDS (3.2, 5.9.1) and its granules (11.3, 5.9.1).
  if (level == GfxLevel::Gfx6) {
    l.lds_bytes = 32 * 1024;
    l.lds_alloc_granule = 256;
    l.lds_size_unit = 256;
  } else {
    l.lds_bytes = level == GfxLevel::Gfx12_5 ? 320 * 1024 : level == GfxLevel::Gfx13 ? 192 * 1024 : 64 * 1024;
    l.lds_alloc_granule = at_least(t, GfxLevel::Gfx10_3) ? 1024 : 512;
    l.lds_size_unit = level == GfxLevel::Gfx12_5 ? 2048 : level == GfxLevel::Gfx13 ? 1024 : 512;
  }
  l.lds_size_unit_ps = at_least(t, GfxLevel::Gfx11) ? 1024 : l.lds_size_unit;
  if (level == GfxLevel::Gfx12_5 || level == GfxLevel::Gfx13) l.lds_size_unit_ps = l.lds_size_unit;
  // Scratch (6.5).
  l.scratch_wave_granule = at_least(t, GfxLevel::Gfx11) ? 256 : 1024;
  // Wave sizes (3.1, 5.9.1).
  l.wave32 = rdna;
  l.wave64 = level != GfxLevel::Gfx12_5;
  return l;
}

bool find_opcode(Format format, OpcodeColumn column, uint16_t opcode, uint32_t* index) {
  if (opcode == kNo) [[unlikely]] return false;
  const FormatTable& table = format_table(format);
  const uint8_t c = static_cast<uint8_t>(column);
  for (uint32_t i = 0; i < table.count; ++i) {
    if (table.rows[i].opcode[c] == opcode) {
      *index = i;
      return true;
    }
  }
  return false;
}

const CdnaMatrixRow* find_cdna_matrix(uint8_t opcode, uint8_t target_bit, bool scaled) {
  for (const CdnaMatrixRow& row : kCdnaMatrix)
    if (row.opcode == opcode && (row.targets & target_bit) != 0 && row.scaled == scaled) return &row;
  return nullptr;
}

uint16_t gfx1251_opcode(Format format, uint32_t index) {
  for (const Gfx1251Opcode& g : kGfx1251Opcodes)
    if (g.format == static_cast<uint8_t>(format) && g.index == index) return g.opcode;
  return kNo;
}

}  // namespace hardware::amd_isa
