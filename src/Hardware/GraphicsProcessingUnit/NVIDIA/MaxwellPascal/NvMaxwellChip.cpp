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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include <stddef.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPciIds.hpp"

namespace hardware::nv_maxwell {
namespace {

using Id = NvMaxwellChipId;

struct ChipRow {
  uint16_t chipset;
  Id id;
  const char* name;
};
// Table 1.1.
constexpr ChipRow kChips[] = {
    {0x117, Id::Gm107, "GM107"}, {0x118, Id::Gm108, "GM108"}, {0x120, Id::Gm200, "GM200"}, {0x124, Id::Gm204, "GM204"},
    {0x126, Id::Gm206, "GM206"}, {0x12b, Id::Gm20b, "GM20B"}, {0x130, Id::Gp100, "GP100"}, {0x132, Id::Gp102, "GP102"},
    {0x134, Id::Gp104, "GP104"}, {0x136, Id::Gp106, "GP106"}, {0x137, Id::Gp107, "GP107"}, {0x138, Id::Gp108, "GP108"},
    {0x13b, Id::Gp10b, "GP10B"},
};

// The 11.2 constant rows.
constexpr NvMaxwellGrConstants kGrGm107 = {0x8000, 0x3000, 0x180, 0x2c0, 0xff0, 0xaa0, 0x1800, 0x1000, 0};
constexpr NvMaxwellGrConstants kGrGm200 = {0x20000, 0x3000, 0x180, 0x780, 0x600, 0x400, 0x1800, 0x1000, 0};
constexpr NvMaxwellGrConstants kGrGm20b = {0x8000, 0x1800, 0x182, 0x1c0, 0x600, 0x400, 0xc00, 0x800, 0};
constexpr NvMaxwellGrConstants kGrGp100 = {0x20000, 0x3000, 0x180, 0x1080, 0x660, 0x440, 0xc00, 0x800, 0};
constexpr NvMaxwellGrConstants kGrGp102 = {0x20000, 0x3000, 0x180, 0x900, 0x4b0, 0x320, 0xc00, 0x800, 0xba8};
constexpr NvMaxwellGrConstants kGrGp107 = {0x20000, 0x3000, 0x180, 0x300, 0x15de, 0x540, 0xc00, 0x800, 0xe94};

void maxwell1(NvMaxwellChip& c) {
  c.family = NvMaxwellFamily::Maxwell1;
  c.sm_major = 5, c.sm_minor = 0;
  c.mc = NvMaxwellMc::Gk20a, c.bar = NvMaxwellBar::Gm107, c.devinit = NvMaxwellDevinit::Host, c.fb = NvMaxwellFb::Gm107;
  c.ltc = NvMaxwellLtc::Gm107, c.mmu = NvMaxwellMmu::Gk104V1, c.privring = NvMaxwellPrivring::Gk104, c.therm = NvMaxwellTherm::Gm107;
  c.clocks = NvMaxwellClocks::Gk104, c.pmu = NvMaxwellPmu::Gm107Fuc, c.acr = NvMaxwellAcr::None, c.fifo = NvMaxwellFifo::Gm107;
  c.gr = NvMaxwellGr::Gm107, c.display = NvMaxwellDisplay::Gm107, c.msi_rearm = NvMaxwellMsiRearm::ConfigByte68;
  c.ce_mask = 0x5, c.nvdec_mask = 1, c.nvenc_mask = 0x3;
  c.class_3d = kMaxwellA, c.class_compute = kMaxwellComputeA;
  c.class_copy[0] = kMaxwellDmaCopyA, c.class_copy[1] = kKeplerDmaCopyA;
  c.class_channel = kKeplerChannelGpfifoB, c.class_display_core = kGm107Disp;
  c.gpc_max = 0, c.tpc_max = 0, c.ppc_per_gpc = 2, c.sm_per_tpc = 1, c.shared_memory_bytes = 64 * 1024, c.tpc_per_gpc = 0;
  c.gr_constants = kGrGm107;
}

void maxwell2(NvMaxwellChip& c) {
  c.family = NvMaxwellFamily::Maxwell2;
  c.sm_major = 5, c.sm_minor = 2;
  c.mc = NvMaxwellMc::Gk20a, c.bar = NvMaxwellBar::Gm107, c.devinit = NvMaxwellDevinit::Pmu, c.fb = NvMaxwellFb::Gm200;
  c.ltc = NvMaxwellLtc::Gm200, c.mmu = NvMaxwellMmu::Gm200V1, c.privring = NvMaxwellPrivring::Gm200, c.therm = NvMaxwellTherm::Gm200;
  c.clocks = NvMaxwellClocks::None, c.pmu = NvMaxwellPmu::Gm200Hs, c.acr = NvMaxwellAcr::Gm200, c.fifo = NvMaxwellFifo::Gm200;
  c.gr = NvMaxwellGr::Gm200, c.display = NvMaxwellDisplay::Gm200, c.msi_rearm = NvMaxwellMsiRearm::ConfigByte68;
  c.ce_mask = 0x7, c.nvdec_mask = 1, c.nvenc_mask = 0x3;
  c.class_3d = kMaxwellB, c.class_compute = kMaxwellComputeB;
  c.class_copy[0] = kMaxwellDmaCopyA, c.class_copy[1] = 0;
  c.class_channel = kMaxwellChannelGpfifoA, c.class_display_core = kGm200Disp;
  c.gpc_max = 0, c.tpc_max = 4, c.ppc_per_gpc = 2, c.sm_per_tpc = 1, c.shared_memory_bytes = 96 * 1024, c.tpc_per_gpc = 4;
  c.gr_constants = kGrGm200;
}

void pascal(NvMaxwellChip& c) {
  c.family = NvMaxwellFamily::Pascal;
  c.sm_major = 6, c.sm_minor = 1;
  c.mc = NvMaxwellMc::Gp100, c.bar = NvMaxwellBar::Gm107, c.devinit = NvMaxwellDevinit::Pmu, c.fb = NvMaxwellFb::Gp102;
  c.ltc = NvMaxwellLtc::Gp102, c.mmu = NvMaxwellMmu::Gp100V2, c.fault_buffer = NvMaxwellFaultBuffer::Gp100;
  c.privring = NvMaxwellPrivring::Gm200, c.therm = NvMaxwellTherm::Gp100, c.clocks = NvMaxwellClocks::None;
  c.pmu = NvMaxwellPmu::Gp102HsUnload, c.sec2 = NvMaxwellSec2::Gp102, c.acr = NvMaxwellAcr::Gp102, c.fifo = NvMaxwellFifo::Gp100;
  c.gr = NvMaxwellGr::Gp102, c.display = NvMaxwellDisplay::Gp102, c.msi_rearm = NvMaxwellMsiRearm::ConfigDword704;
  c.ce_mask = 0xf, c.nvdec_mask = 1, c.nvenc_mask = 0x3;
  c.class_3d = kPascalB, c.class_compute = kPascalComputeB;
  c.class_copy[0] = kPascalDmaCopyB, c.class_copy[1] = kPascalDmaCopyA;
  c.class_channel = kPascalChannelGpfifoA, c.class_display_core = kGp102Disp;
  c.tsg_required = true;
  c.gpc_max = 6, c.tpc_max = 5, c.ppc_per_gpc = 3, c.sm_per_tpc = 1, c.shared_memory_bytes = 96 * 1024, c.tpc_per_gpc = 5;
  c.gr_constants = kGrGp102;
}

void fill(Id id, NvMaxwellChip& c) {
  switch (id) {
    case Id::Gm107:
      maxwell1(c);
      return;
    case Id::Gm108:
      maxwell1(c);
      c.nvdec_mask = 0, c.nvenc_mask = 0;   // "GM108: none" (1.3), and nouveau's nv118 entry has neither engine
      return;
    case Id::Gm200:
    case Id::Gm204:
      maxwell2(c);
      return;
    case Id::Gm206:
      maxwell2(c);
      c.nvenc_mask = 0x1;
      return;
    case Id::Gm20b:
      maxwell2(c);
      c.sm_minor = 3, c.tegra = true;
      c.bar = NvMaxwellBar::Gm20b, c.devinit = NvMaxwellDevinit::None, c.fb = NvMaxwellFb::Gm20b, c.privring = NvMaxwellPrivring::Gk20a;
      c.therm = NvMaxwellTherm::None, c.clocks = NvMaxwellClocks::Gm20b, c.pmu = NvMaxwellPmu::Gm20bRtos, c.acr = NvMaxwellAcr::Gm20b;
      c.gr = NvMaxwellGr::Gm20b, c.display = NvMaxwellDisplay::None, c.msi_rearm = NvMaxwellMsiRearm::None;
      c.ce_mask = 0x4, c.nvdec_mask = 0, c.nvenc_mask = 0, c.class_display_core = 0;
      c.gpc_max = 0, c.tpc_max = 0, c.ppc_per_gpc = 1, c.shared_memory_bytes = 64 * 1024, c.tpc_per_gpc = 4;
      c.gr_constants = kGrGm20b;
      return;
    case Id::Gp100:
      pascal(c);
      c.sm_minor = 0;
      c.fb = NvMaxwellFb::Gp100, c.ltc = NvMaxwellLtc::Gp100, c.pmu = NvMaxwellPmu::Gm200Hs, c.sec2 = NvMaxwellSec2::None;
      c.acr = NvMaxwellAcr::Gm200, c.gr = NvMaxwellGr::Gp100, c.display = NvMaxwellDisplay::Gp100;
      c.ce_mask = 0x3f, c.nvenc_mask = 0x7;
      c.class_3d = kPascalA, c.class_compute = kPascalComputeA, c.class_copy[0] = kPascalDmaCopyA, c.class_copy[1] = 0;
      c.class_display_core = kGp100Disp;
      c.gpc_max = 6, c.tpc_max = 5, c.ppc_per_gpc = 2, c.sm_per_tpc = 2, c.shared_memory_bytes = 64 * 1024, c.tpc_per_gpc = 5;
      c.gr_constants = kGrGp100;
      return;
    case Id::Gp102:
      pascal(c);
      return;
    case Id::Gp104:
      pascal(c);
      c.gr = NvMaxwellGr::Gp104;
      return;
    case Id::Gp106:
      pascal(c);
      c.gr = NvMaxwellGr::Gp104;   // table 1.3 "GP102/GP104/GP104/GP107": GP106 runs the GP104 GR (status file, decisions)
      c.nvenc_mask = 0x1;
      return;
    case Id::Gp107:
      pascal(c);
      c.gr = NvMaxwellGr::Gp107;
      c.gpc_max = 2, c.tpc_max = 3, c.ppc_per_gpc = 1, c.tpc_per_gpc = 3;
      c.gr_constants = kGrGp107;
      return;
    case Id::Gp108:
      pascal(c);
      c.sec2 = NvMaxwellSec2::Gp108, c.acr = NvMaxwellAcr::Gp108, c.gr = NvMaxwellGr::Gp108;
      c.nvenc_mask = 0;
      c.gpc_max = 2, c.tpc_max = 3, c.ppc_per_gpc = 1, c.tpc_per_gpc = 3;
      c.gr_constants = kGrGp107;
      return;
    case Id::Gp10b:
      pascal(c);
      c.sm_minor = 2, c.tegra = true;
      c.mc = NvMaxwellMc::Gp10b, c.bar = NvMaxwellBar::Gm20b, c.devinit = NvMaxwellDevinit::None, c.fb = NvMaxwellFb::Gp10b;
      c.ltc = NvMaxwellLtc::Gp10b, c.fault_buffer = NvMaxwellFaultBuffer::Gp10b, c.privring = NvMaxwellPrivring::Gp10b;
      c.therm = NvMaxwellTherm::None, c.clocks = NvMaxwellClocks::Gp10b, c.pmu = NvMaxwellPmu::Gp10bRtos, c.sec2 = NvMaxwellSec2::None;
      c.acr = NvMaxwellAcr::Gp10b, c.gr = NvMaxwellGr::Gp10b, c.display = NvMaxwellDisplay::None, c.msi_rearm = NvMaxwellMsiRearm::None;
      c.ce_mask = 0x1, c.nvdec_mask = 0, c.nvenc_mask = 0;
      c.class_3d = kPascalA, c.class_compute = kPascalComputeA, c.class_copy[0] = kPascalDmaCopyA, c.class_copy[1] = 0;
      c.class_display_core = 0;
      c.gpc_max = 1, c.tpc_max = 2, c.ppc_per_gpc = 1, c.sm_per_tpc = 1, c.shared_memory_bytes = 64 * 1024, c.tpc_per_gpc = 2;
      c.gr_constants = kGrGp100;
      return;
  }
}

}  // namespace

bool nvmaxwell_describe(uint32_t boot0, NvMaxwellChip* out) {
  if (!out || boot0 == 0xffffffffu) [[unlikely]] return false;
  const uint16_t chipset = nvmaxwell_chipset(boot0);
  for (const ChipRow& row : kChips) {
    if (row.chipset != chipset) continue;
    NvMaxwellChip c;
    c.chipset = chipset;
    c.revision = static_cast<uint8_t>(boot0 & 0xff);
    c.id = row.id;
    c.name = row.name;
    fill(row.id, c);
    *out = c;
    return true;
  }
  return false;
}

const char* nvmaxwell_chip_name(NvMaxwellChipId id) {
  for (const ChipRow& row : kChips)
    if (row.id == id) return row.name;
  return "unknown";
}

uint32_t nvmaxwell_crystal_khz(uint32_t strap) {
  switch (strap & 0x00400040u) {
    case 0x00000000u: return 13500;
    case 0x00000040u: return 14318;
    case 0x00400000u: return 27000;
    default: return 25000;   // 0x00400040
  }
}

namespace {

template <size_t N>
const NvMaxwellPciName* find_base(const NvMaxwellPciName (&table)[N], uint16_t device) {
  size_t low = 0, high = N;   // ascending by device (generate_tables.py checks it)
  while (low < high) {
    const size_t middle = low + (high - low) / 2;
    if (table[middle].device < device) low = middle + 1;
    else high = middle;
  }
  return low < N && table[low].device == device ? &table[low] : nullptr;
}

template <size_t N>
const char* find_subsystem(const NvMaxwellPciSubsystemName (&table)[N], uint16_t device, uint16_t vendor, uint16_t subdevice) {
  for (const NvMaxwellPciSubsystemName& entry : table)
    if (entry.device == device && entry.subsystem_vendor == vendor && entry.subsystem_device == subdevice) return entry.name;
  return nullptr;
}

}  // namespace

const char* nvmaxwell_product_name(uint16_t device, uint16_t subsystem_vendor, uint16_t subsystem_device) {
  if (const char* name = find_subsystem(kNvMaxwellNvidiaSubsystemNames, device, subsystem_vendor, subsystem_device)) return name;
  if (const NvMaxwellPciName* entry = find_base(kNvMaxwellNvidiaNames, device)) return entry->name;
  if (const char* name = find_subsystem(kNvMaxwellNouveauSubsystemNames, device, subsystem_vendor, subsystem_device)) return name;
  if (const NvMaxwellPciName* entry = find_base(kNvMaxwellNouveauNames, device)) return entry->name;
  return nullptr;
}

Optional<NvMaxwellChipId> nvmaxwell_expected_chip(uint16_t device) {
  if (const NvMaxwellPciName* entry = find_base(kNvMaxwellNvidiaNames, device)) return entry->chip;
  if (const NvMaxwellPciName* entry = find_base(kNvMaxwellNouveauNames, device)) return entry->chip;
  return {};
}

}  // namespace hardware::nv_maxwell
