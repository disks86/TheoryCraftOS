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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"

namespace hardware::amd_gfx9 {
namespace {

constexpr uint32_t v(uint32_t major, uint32_t minor, uint32_t revision) { return ip_version(major, minor, revision); }

// 1.1 device IDs, sorted ascending.
struct DeviceRow {
  uint16_t device;
  PciChip chip;
};
constexpr DeviceRow kDevices[] = {
    {0x15D8, PciChip::kPicasso},      {0x15DD, PciChip::kRaven},        {0x15E7, PciChip::kGreenSardine},
    {0x1636, PciChip::kRenoir},       {0x1638, PciChip::kGreenSardine}, {0x164C, PciChip::kRenoir},
    {0x66A0, PciChip::kVega20},       {0x66A1, PciChip::kVega20},       {0x66A2, PciChip::kVega20},
    {0x66A3, PciChip::kVega20},       {0x66A4, PciChip::kVega20},       {0x66A7, PciChip::kVega20},
    {0x66AF, PciChip::kVega20},       {0x6860, PciChip::kVega10},       {0x6861, PciChip::kVega10},
    {0x6862, PciChip::kVega10},       {0x6863, PciChip::kVega10},       {0x6864, PciChip::kVega10},
    {0x6867, PciChip::kVega10},       {0x6868, PciChip::kVega10},       {0x6869, PciChip::kVega10},
    {0x686A, PciChip::kVega10},       {0x686B, PciChip::kVega10},       {0x686C, PciChip::kVega10},
    {0x686D, PciChip::kVega10},       {0x686E, PciChip::kVega10},       {0x686F, PciChip::kVega10},
    {0x687F, PciChip::kVega10},       {0x69A0, PciChip::kVega12},       {0x69A1, PciChip::kVega12},
    {0x69A2, PciChip::kVega12},       {0x69A3, PciChip::kVega12},       {0x69AF, PciChip::kVega12},
    {0x7388, PciChip::kArcturus},     {0x738C, PciChip::kArcturus},     {0x738E, PciChip::kArcturus},
    {0x7390, PciChip::kArcturus},     {0x7408, PciChip::kAldebaran},    {0x740C, PciChip::kAldebaran},
    {0x740F, PciChip::kAldebaran},    {0x7410, PciChip::kAldebaran},
};
constexpr uint32_t kDeviceCount = sizeof(kDevices) / sizeof(kDevices[0]);

constexpr bool devices_sorted() {
  for (uint32_t i = 1; i < kDeviceCount; ++i) {
    if (kDevices[i - 1].device >= kDevices[i].device) return false;
  }
  return true;
}
static_assert(devices_sorted(), "the device table must be sorted for the binary search");

constexpr bool ids_match_table() {
  if (kDeviceCount != kPciDeviceIdCount) return false;
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    if (kDevices[i].device != kPciDeviceIds[i]) return false;
  }
  return true;
}
static_assert(ids_match_table(), "kPciDeviceIds must list the device table's IDs in the same order");

// 1.3 / 4.3 / 12 / 13: one row per chip, in Chip order.
//                gc            sdma          mmhub         athub         osssys        hdp           nbio          df            umc
//                mp0           mp1           thm           smuio         sdma# umc#
constexpr ChipInfo kChips[kChipCount] = {
    {Chip::kVega10, "Vega 10", "vega10", kFamilyAi, false, true, false, false, 0, DoorbellLayout::kVega10, Display::kDce12,
     Video::kUvd7Vce4,
     {v(9, 0, 1), v(4, 0, 0), v(9, 0, 0), v(9, 0, 0), v(4, 0, 0), v(4, 0, 0), v(6, 1, 0), v(2, 1, 0), v(6, 0, 0), v(9, 0, 0),
      v(9, 0, 0), v(9, 0, 0), v(9, 0, 0), 2, 4}},
    {Chip::kVega12, "Vega 12", "vega12", kFamilyAi, false, true, false, false, 0, DoorbellLayout::kVega10, Display::kDce12,
     Video::kUvd7Vce4,
     {v(9, 2, 1), v(4, 0, 1), v(9, 3, 0), v(9, 3, 0), v(4, 0, 1), v(4, 0, 1), v(6, 2, 0), v(2, 5, 0), v(6, 1, 0), v(9, 0, 0),
      v(9, 0, 0), v(9, 0, 0), v(9, 0, 1), 2, 4}},
    {Chip::kVega20, "Vega 20", "vega20", kFamilyAi, false, true, true, true, 4, DoorbellLayout::kVega20, Display::kDce12_1,
     Video::kUvd7x2Vce4_1,
     {v(9, 4, 0), v(4, 2, 0), v(9, 4, 0), v(9, 4, 0), v(4, 2, 0), v(4, 2, 0), v(7, 4, 0), v(3, 6, 0), v(6, 1, 1), v(11, 0, 2),
      v(11, 0, 2), v(11, 0, 2), v(11, 0, 2), 2, 8}},
    {Chip::kRaven, "Raven", "raven", kFamilyRv, true, true, false, false, 0, DoorbellLayout::kVega10, Display::kDcn1_0,
     Video::kVcn1_0,
     {v(9, 1, 0), v(4, 1, 0), v(9, 1, 0), v(9, 1, 0), v(4, 1, 0), v(4, 1, 0), v(7, 0, 0), v(2, 1, 0), v(7, 0, 0), v(10, 0, 0),
      v(10, 0, 0), v(10, 0, 0), v(10, 0, 0), 1, 2}},
    {Chip::kPicasso, "Picasso", "picasso", kFamilyRv, true, true, false, false, 0, DoorbellLayout::kVega10, Display::kDcn1_0,
     Video::kVcn1_0,
     {v(9, 1, 0), v(4, 1, 0), v(9, 1, 0), v(9, 1, 0), v(4, 1, 0), v(4, 1, 0), v(7, 0, 0), v(2, 1, 0), v(7, 0, 0), v(10, 0, 0),
      v(10, 0, 0), v(10, 0, 0), v(10, 0, 0), 1, 2}},
    {Chip::kRaven2, "Raven2", "raven2", kFamilyRv, true, true, false, false, 0, DoorbellLayout::kVega10, Display::kDcn1_0_1,
     Video::kVcn1_0_1,
     {v(9, 2, 2), v(4, 1, 1), v(9, 2, 0), v(9, 2, 0), v(4, 1, 1), v(4, 1, 1), v(7, 0, 1), v(2, 1, 1), v(7, 5, 0), v(10, 0, 1),
      v(10, 0, 1), v(10, 1, 0), v(10, 0, 1), 1, 2}},
    // Renoir and Green Sardine: DF and UMC (and THM/SMUIO) come from discovery; 1.3 says a driver needs neither DF nor UMC.
    {Chip::kRenoir, "Renoir", "renoir", kFamilyRv, true, true, false, false, 0, DoorbellLayout::kVega10, Display::kDcn2_1,
     Video::kVcn2_2,
     {v(9, 3, 0), v(4, 1, 2), v(1, 5, 0), v(1, 5, 0), v(4, 3, 0), v(4, 1, 2), v(2, 5, 0), 0, 0, v(12, 0, 0), v(12, 0, 0), 0, 0, 1,
      0}},
    {Chip::kGreenSardine, "Green Sardine", "green_sardine", kFamilyRv, true, true, false, false, 0, DoorbellLayout::kVega10,
     Display::kDcn2_1, Video::kVcn2_2,
     {v(9, 3, 0), v(4, 1, 2), v(1, 5, 0), v(1, 5, 0), v(4, 3, 0), v(4, 1, 2), v(2, 5, 0), 0, 0, v(12, 0, 1), v(12, 0, 1), 0, 0, 1,
      0}},
    {Chip::kArcturus, "Arcturus", "arcturus", kFamilyAi, false, false, true, true, 8, DoorbellLayout::kVega20, Display::kNone,
     Video::kVcn2_5x2,
     {v(9, 4, 1), v(4, 2, 2), v(9, 4, 1), v(9, 4, 1), v(4, 2, 1), v(4, 2, 1), v(7, 4, 1), v(3, 6, 1), v(6, 1, 2), v(11, 0, 4),
      v(11, 0, 2), v(11, 0, 3), v(11, 0, 3), 8, 8}},
    {Chip::kAldebaran, "Aldebaran", "aldebaran", kFamilyAi, false, false, true, true, 16, DoorbellLayout::kVega20, Display::kNone,
     Video::kVcn2_6x2,
     {v(9, 4, 2), v(4, 4, 0), v(9, 4, 2), v(9, 4, 2), v(4, 4, 0), v(4, 4, 0), v(7, 4, 4), v(3, 6, 2), v(6, 7, 0), v(13, 0, 2),
      v(13, 0, 2), v(13, 0, 2), v(13, 0, 2), 5, 4}},
};

constexpr bool chips_in_order() {
  for (uint32_t i = 0; i < kChipCount; ++i) {
    if (static_cast<uint32_t>(kChips[i].chip) != i) return false;
  }
  return true;
}
static_assert(chips_in_order(), "kChips must be indexed by Chip");

constexpr bool is_raven_family(Chip chip) {
  return chip == Chip::kRaven || chip == Chip::kPicasso || chip == Chip::kRaven2;
}
constexpr bool is_renoir_family(Chip chip) { return chip == Chip::kRenoir || chip == Chip::kGreenSardine; }

}  // namespace

PciChip pci_chip(uint16_t device) {
  uint32_t low = 0, high = kDeviceCount;
  while (low < high) {
    const uint32_t mid = (low + high) / 2;
    const uint16_t at = kDevices[mid].device;
    if (at == device) return kDevices[mid].chip;
    if (at < device) {
      low = mid + 1;
    } else {
      high = mid;
    }
  }
  return PciChip::kNone;
}

ArrayView<const uint16_t> pci_device_ids() { return ArrayView<const uint16_t>(kPciDeviceIds, kPciDeviceIdCount); }

const ChipInfo& chip_info(Chip chip) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return kChips[index < kChipCount ? index : 0];
}

const char* chip_name(Chip chip) { return chip_info(chip).name; }

bool identify(uint16_t vendor, uint16_t device, uint8_t rev_id, uint8_t pci_revision, Identity* out) {
  if (vendor != kAmdVendorId) [[unlikely]] return false;
  const PciChip pci = pci_chip(device);
  Chip chip = Chip::kVega10;
  switch (pci) {
    case PciChip::kNone: return false;
    case PciChip::kVega10: chip = Chip::kVega10; break;
    case PciChip::kVega12: chip = Chip::kVega12; break;
    case PciChip::kVega20: chip = Chip::kVega20; break;
    // 1.1: either Raven ID becomes Raven2 with revision 8 or higher (Raven2 wins over both).
    case PciChip::kRaven: chip = rev_id >= 0x08 ? Chip::kRaven2 : Chip::kRaven; break;
    case PciChip::kPicasso: chip = rev_id >= 0x08 ? Chip::kRaven2 : Chip::kPicasso; break;
    case PciChip::kRenoir: chip = Chip::kRenoir; break;
    case PciChip::kGreenSardine: chip = Chip::kGreenSardine; break;
    case PciChip::kArcturus: chip = Chip::kArcturus; break;
    case PciChip::kAldebaran: chip = Chip::kAldebaran; break;
  }
  out->chip = chip;
  out->device = device;
  out->rev_id = rev_id;
  out->pci_revision = pci_revision;
  return true;
}

uint32_t strap0_index(Chip chip) {
  switch (chip) {
    case Chip::kVega20:
    case Chip::kArcturus: return 0x011;
    case Chip::kAldebaran: return 0x015;
    default: return 0x00F;   // NBIO 6.1/6.2 and the NBIO 7.0 family (7.0.x, 2.5.0)
  }
}

uint32_t external_revision(Chip chip, uint8_t rev_id) {
  switch (chip) {
    case Chip::kVega10: return 0x01;
    case Chip::kVega12: return rev_id + 0x14u;
    case Chip::kVega20: return rev_id + 0x28u;
    case Chip::kArcturus: return rev_id + 0x32u;
    case Chip::kAldebaran: return rev_id + 0x3Cu;
    case Chip::kRaven: return rev_id == 1 ? rev_id + 0x20u : rev_id + 0x01u;
    case Chip::kPicasso: return rev_id + 0x41u;
    case Chip::kRaven2: return rev_id + 0x79u;
    case Chip::kRenoir: return rev_id + 0x91u;
    case Chip::kGreenSardine: return rev_id + 0xA1u;
  }
  return 0xFF;
}

bool picasso_am4(const Identity& identity) {
  const uint8_t r = identity.pci_revision;
  const bool am4 = uint8_t(r - 0xC8) < 8 || uint8_t(r - 0xD8) < 8;
  return identity.device == 0x15D8 && identity.chip == Chip::kPicasso && am4;
}

bool vega10_acg(const Identity& identity) {
  const uint8_t r = identity.pci_revision;
  return identity.chip == Chip::kVega10 && identity.device == 0x687F && (r == 0xC0 || r == 0xC1 || r == 0xC3);
}

GbAddrConfigRule gb_addr_config_rule(Chip chip) {
  switch (chip) {
    case Chip::kVega10: return {true, 0x2A114042u};
    case Chip::kVega12: return {true, 0x24104041u};
    case Chip::kRaven:
    case Chip::kPicasso: return {true, 0x24000042u};
    case Chip::kRaven2: return {true, 0x26013041u};
    case Chip::kRenoir:
    case Chip::kGreenSardine: return {false, 0x22010042u};
    case Chip::kVega20:
    case Chip::kArcturus:
    case Chip::kAldebaran: return {false, 0x22014042u};
  }
  return {true, 0};
}

uint32_t gb_addr_config(Chip chip, uint32_t register_value) {
  const GbAddrConfigRule rule = gb_addr_config_rule(chip);
  return rule.fixed ? rule.value : (register_value & ~kGbAddrConfigKeepMask) | rule.value;
}

GbAddrConfigFields decode_gb_addr_config(uint32_t value) {
  GbAddrConfigFields f{};
  f.log2_pipes = value & 0x7;
  f.pipes = 1u << f.log2_pipes;
  f.pipe_interleave_bytes = 256u << ((value >> 3) & 0x7);
  f.log2_max_compressed_frags = (value >> 6) & 0x3;
  f.max_compressed_frags = 1u << f.log2_max_compressed_frags;
  f.bank_interleave_size = (value >> 8) & 0x7;
  f.log2_banks = (value >> 12) & 0x7;
  f.banks = 1u << f.log2_banks;
  f.shader_engine_tile_size = (value >> 16) & 0x7;
  f.log2_shader_engines = (value >> 19) & 0x3;
  f.shader_engines = 1u << f.log2_shader_engines;
  f.num_gpus = (value >> 21) & 0x7;
  f.multi_gpu_tile_size = (value >> 24) & 0x3;
  f.log2_rbs_per_se = (value >> 26) & 0x3;
  f.rbs_per_se = 1u << f.log2_rbs_per_se;
  f.row_size = (value >> 28) & 0x3;
  f.num_lower_pipes = (value >> 30) & 0x1;
  f.se_enable = value >> 31;
  return f;
}

GoldenOrder golden_order(Chip chip, GoldenStep step, uint32_t die_id, bool virtual_function) {
  GoldenOrder o{{nullptr, nullptr, nullptr}, 0};
  auto set = [&o](const char* a, const char* b = nullptr, const char* c = nullptr) {
    o.tables[0] = a;
    o.tables[1] = b;
    o.tables[2] = c;
    o.count = c ? 3 : (b ? 2 : 1);
  };
  switch (step) {
    case GoldenStep::kGc:
      if (virtual_function) return o;   // 7.5 step 2: skipped on a VF
      switch (chip) {
        case Chip::kVega10: set("gc_9_0", "gc_9_0_vg10", "gc_9_x_common"); break;
        case Chip::kVega12: set("gc_9_2_1", "gc_9_2_1_vg12", "gc_9_x_common"); break;
        case Chip::kVega20: set("gc_9_0", "gc_9_0_vg20", "gc_9_x_common"); break;
        case Chip::kArcturus: set("gc_9_4_1_arct"); break;
        case Chip::kRaven:
        case Chip::kPicasso: set("gc_9_1", "gc_9_1_rv1", "gc_9_x_common"); break;
        case Chip::kRaven2: set("gc_9_1", "gc_9_1_rv2", "gc_9_x_common"); break;
        case Chip::kRenoir:
        case Chip::kGreenSardine: set("gc_9_1_rn"); break;
        case Chip::kAldebaran:
          set("gc_9_4_2_alde", (die_id & 1) ? "gc_9_4_2_alde_die_1" : "gc_9_4_2_alde_die_0");
          break;
      }
      return o;
    case GoldenStep::kSdma:
      switch (chip) {
        case Chip::kVega10: set("sdma_4", "sdma_vg10"); break;
        case Chip::kVega12: set("sdma_4", "sdma_vg12"); break;
        case Chip::kVega20: set("sdma0_4_2_init", "sdma0_4_2", "sdma1_4_2"); break;
        case Chip::kArcturus: set("sdma_arct"); break;
        case Chip::kRaven:
        case Chip::kPicasso: set("sdma_4_1", "sdma_rv1"); break;
        case Chip::kRaven2: set("sdma_4_1", "sdma_rv2"); break;
        case Chip::kRenoir:
        case Chip::kGreenSardine: set("sdma_4_3"); break;
        case Chip::kAldebaran: set("sdma_aldebaran"); break;
      }
      return o;
    case GoldenStep::kMmhubAthub:
      switch (chip) {
        case Chip::kVega10:
          if (!virtual_function) set("mmhub_1_0_0", "athub_1_0_0");
          break;
        case Chip::kVega20: set("mmhub_1_0_0", "athub_1_0_0"); break;
        case Chip::kRaven:
        case Chip::kPicasso:
        case Chip::kRaven2: set("athub_1_0_0"); break;
        default: break;
      }
      return o;
  }
  return o;
}

Bases bases(Chip chip) {
  Bases b{};
  b.gc[0] = 0x2000;
  b.gc[1] = 0xA000;
  b.sdma[0] = 0x1260;
  b.mmhub[0] = 0x1A000;
  b.athub = 0x0C20;
  b.hdp = 0x0F20;
  b.osssys = 0x10A0;
  b.nbio[0] = 0x0000;
  b.nbio[1] = 0x0014;
  b.nbio[2] = 0x0D20;
  b.nbio[3] = 0x10400;
  b.mp0 = 0x16000;
  b.mp1 = 0x16000;   // 4.2 MP1 note: 0x16000 on every chip here
  b.smuio[0] = 0x16800;
  b.pwr = 0x16A00;
  b.thm = 0x16600;
  b.df = 0x7000;
  switch (chip) {
    case Chip::kVega10:
    case Chip::kVega12: b.sdma[1] = 0x1460; break;
    case Chip::kVega20:
      b.sdma[1] = 0x1860;
      b.smuio[1] = 0x16A00;
      break;
    case Chip::kArcturus:
      b.sdma[1] = 0x1860;
      for (uint32_t n = 0; n < 6; ++n) b.sdma[2 + n] = 0x1E000 + 0x400 * n;
      // The mmhub_9_4_1 registers use segment 1 (0x1A000); segments 0 and 2 are 0x12440 and 0x408800.
      b.mmhub[0] = 0x12440;
      b.mmhub[1] = 0x1A000;
      b.mmhub[2] = 0x408800;
      b.smuio[1] = 0x16A00;
      break;
    case Chip::kAldebaran:
      b.sdma[1] = 0x1860;
      b.sdma[2] = 0x1E000;
      b.sdma[3] = 0x1E400;
      b.sdma[4] = 0x1E800;
      b.smuio[1] = 0x16A00;
      b.pwr = 0;
      break;
    case Chip::kRenoir:
    case Chip::kGreenSardine:
      b.gc[2] = 0x02402C00;
      b.mmhub[1] = 0x02408800;
      b.smuio[1] = 0x16A00;
      break;
    case Chip::kRaven:
    case Chip::kPicasso:
    case Chip::kRaven2: break;
  }
  return b;
}

bool register_byte(ArrayView<const uint32_t> segment_bases, uint8_t segment, uint32_t index, uint64_t* out) {
  if (segment >= segment_bases.size()) [[unlikely]] return false;
  const uint32_t base = segment_bases[segment];
  if (base == 0 && segment != 0) [[unlikely]] return false;
  *out = 4 * (uint64_t{base} + index);
  return true;
}

DoorbellIndices doorbell_indices(Chip chip) {
  DoorbellIndices d{};
  d.kiq = 0x00;
  d.hiq = 0x01;
  d.diq = 0x02;
  d.mec_ring0 = 0x03;
  d.mec_ring_count = 8;
  d.user_queue_start = 0x0B;
  d.user_queue_end = 0x8A;
  d.gfx_ring0 = 0x8B;
  const ChipInfo& info = chip_info(chip);
  d.sdma_count = info.ip.sdma_count;
  if (info.doorbells == DoorbellLayout::kVega10) {
    d.sdma_engine[0] = 0xF0;
    d.sdma_engine[1] = 0xF2;
    d.sdma_high_priority[0] = 0xF1;
    d.sdma_high_priority[1] = 0xF3;
    d.ih = 0xF4;
    d.uvd_vcn_ring0_1 = 0xF8;
    d.vce_ring0_1 = 0xFC;
    d.vcn_vce_first = 0xF8;
    d.vcn_vce_last = 0xFF;
    d.max_assignment = 0xFF;
    d.sdma_range_size = 4;
  } else {
    for (uint32_t i = 0; i < 8; ++i) d.sdma_engine[i] = 0x100 + 10 * i;
    d.ih = 0x178;
    d.uvd_vcn_ring0_1 = 0x188;
    d.vce_ring0_1 = 0x18C;
    d.vcn_vce_first = 0x188;
    d.vcn_vce_last = 0x18F;
    d.max_assignment = 0x1F7;
    d.sdma_range_size = 20;
  }
  return d;
}

uint32_t sdma_page_doorbell_dword(Chip chip, uint32_t engine) {
  const DoorbellIndices d = doorbell_indices(chip);
  if (engine >= d.sdma_count) [[unlikely]] return 0;
  const uint32_t index = d.sdma_engine[engine];
  const uint32_t sdma_major_minor = chip_info(chip).ip.sdma >> 16;   // 0x0400 = 4.0, 0x0401 = 4.1, ...
  // 10.12: SDMA 4.0.x and 4.1.x use the second doorbell page; SDMA 4.2.x and 4.4.0 the slot after the engine's own.
  return sdma_major_minor <= 0x0401 ? (index << 1) + 0x400 : (index + 1) << 1;
}

uint32_t ih_doorbell_range_size(Chip chip) {
  const uint32_t nbio = chip_info(chip).ip.nbio;
  if (nbio >> 24 == 6) return 6;     // NBIO 6.1 / 6.2
  if (nbio >> 16 == 0x0704) return 8;
  return 2;                          // NBIO 7.0 family (7.0.x, 2.5.0)
}

VmGeometry vm_geometry(Chip chip, uint8_t rev_id) {
  constexpr uint64_t k256TiB = uint64_t{1} << 48;
  switch (chip) {
    case Chip::kRaven:
    case Chip::kPicasso:
    case Chip::kRaven2:
      if (rev_id <= 1) return {k256TiB, 4, 9, false};
      return {(uint64_t{1} << 47) + (uint64_t{1} << 39), 3, 9, true};
    case Chip::kArcturus:
    case Chip::kAldebaran: return {k256TiB, 4, 9, true};
    default: return {k256TiB, 4, 9, false};
  }
}

uint64_t gart_bytes(Chip chip) {
  return is_raven_family(chip) || is_renoir_family(chip) ? uint64_t{1} << 30 : uint64_t{512} << 20;
}

uint32_t dma_mask_bits(Chip chip) { return chip == Chip::kAldebaran ? 48 : 44; }

uint32_t first_kfd_vmid(Chip chip) { return chip == Chip::kArcturus || chip == Chip::kAldebaran ? 3 : 8; }

GdsInfo gds_info(Chip chip) {
  switch (chip) {
    case Chip::kVega10:
    case Chip::kVega20: return {64 * 1024, 0x7FF, 64, 16};
    case Chip::kVega12: return {64 * 1024, 0x27F, 64, 16};
    case Chip::kRaven:
    case Chip::kPicasso: return {4 * 1024, 0x15F, 64, 16};
    case Chip::kRaven2: return {4 * 1024, 0x77, 64, 16};
    case Chip::kArcturus: return {4 * 1024, 0xFFF, 64, 16};
    case Chip::kAldebaran: return {0, 0, 64, 16};
    // GC 9.3.0 is missing from the table of 11.8; the reference driver falls through to its default (64 KiB, 0x7FF). Status file,
    // open gap G-GDS.
    case Chip::kRenoir:
    case Chip::kGreenSardine: return {64 * 1024, 0x7FF, 64, 16};
  }
  return {0, 0, 64, 16};
}

UserModeLimits user_mode_limits(Chip chip) {
  UserModeLimits l{};
  switch (chip) {
    case Chip::kVega10:
    case Chip::kVega12:
    case Chip::kVega20: l.parameter_cache_lines = 2048; break;
    case Chip::kArcturus:
    case Chip::kAldebaran: l.parameter_cache_lines = 0; break;   // no graphics pipe; 11.9 gives no value
    default: l.parameter_cache_lines = 1024; break;
  }
  l.tess_workgroups_per_se = chip == Chip::kVega12 || chip == Chip::kVega20 ? 128 : 127;
  l.max_hw_contexts = 8;
  l.prim_fifo = 0x20;
  l.backend_fifo = 0x100;
  l.hiz_tile_fifo = is_renoir_family(chip) ? 0x80 : 0x30;
  l.earlyz_tile_fifo = 0x4C0;
  return l;
}

uint32_t pbb_max_alloc_count(uint32_t pc_lines, uint32_t shader_engines) {
  if (shader_engines == 0) [[unlikely]] return 0;
  const uint32_t n = pc_lines / (4 * shader_engines);
  return n < 128 ? n : 128;
}

uint32_t user_mode_flags(Chip chip) {
  // Mesa treats Picasso as Raven and Green Sardine as Renoir (1.2), so the flags follow the Mesa chip.
  const bool vega10_or_raven = chip == Chip::kVega10 || chip == Chip::kRaven || chip == Chip::kPicasso;
  const bool renoir = is_renoir_family(chip);
  uint32_t f = kHtileTcZClearStencilBug | kSdmaSparse;
  if (vega10_or_raven) f |= kLsVgprInitBug | kScissorBug | kSmallPrimFilterSampleLocBug | kPopsMissedOverlapBug;
  if (!(chip == Chip::kRaven2 || renoir)) f |= kSmemPartialOobBug;
  if (chip == Chip::kVega20 || chip == Chip::kArcturus || chip == Chip::kAldebaran) f |= kSramEcc;
  if (chip == Chip::kVega12 || chip == Chip::kVega20 || chip == Chip::kArcturus) f |= kFmaMix;
  if (chip == Chip::kRaven2 || renoir) f |= kDccConstantEncode;
  if (vega10_or_raven || chip == Chip::kRaven2) f |= kEtc2;
  if (chip == Chip::kVega12 || chip == Chip::kRaven || chip == Chip::kPicasso || chip == Chip::kRaven2 || renoir) f |= kRbPlus;
  return f;
}

bool has_mec2_image(Chip chip) { return !(is_renoir_family(chip) || chip == Chip::kArcturus || chip == Chip::kAldebaran); }

uint32_t cp_jump_table_count(Chip chip) { return has_mec2_image(chip) ? 5 : 4; }

uint32_t cp_table_bytes(Chip chip) {
  (void)chip;
  // 8.4: (96 x 5 x 4 bytes rounded up to 2 KiB) + 64 KiB of GDS backup.
  constexpr uint32_t jump = ((96u * 5u * 4u) + 2047u) & ~2047u;
  return jump + 64u * 1024u;
}

Optional<FirmwareName> firmware_name(const Identity& identity, Firmware firmware, const FirmwareOptions& options) {
  const Chip chip = identity.chip;
  const ChipInfo& info = chip_info(chip);
  const char* file = nullptr;     // the part after "<prefix>_"
  const char* prefix = info.prefix;
  switch (firmware) {
    case Firmware::kPfp: file = info.graphics ? "pfp" : nullptr; break;
    case Firmware::kMe: file = info.graphics ? "me" : nullptr; break;
    case Firmware::kCe: file = info.graphics ? "ce" : nullptr; break;
    case Firmware::kMec:
      file = chip == Chip::kAldebaran && options.virtual_function ? "sjt_mec" : "mec";
      break;
    case Firmware::kMec2: file = has_mec2_image(chip) ? "mec2" : nullptr; break;
    case Firmware::kRlc:
      file = "rlc";
      if (picasso_am4(identity)) {
        file = "rlc_am4";
      } else if (raven_kicker(chip, options.smu_version)) {
        file = "kicker_rlc";
      }
      break;
    case Firmware::kSdma0: file = "sdma"; break;
    case Firmware::kSdma1:
      file = chip == Chip::kVega10 || chip == Chip::kVega12 || chip == Chip::kVega20 ? "sdma1" : nullptr;
      break;
    case Firmware::kSos:
      file = info.apu ? nullptr : "sos";
      break;
    case Firmware::kAsd: file = chip == Chip::kAldebaran ? nullptr : "asd"; break;
    case Firmware::kTa:
      file = chip == Chip::kVega10 || chip == Chip::kVega12 ? nullptr : "ta";
      break;
    case Firmware::kCap: file = chip == Chip::kVega10 || chip == Chip::kAldebaran ? "cap" : nullptr; break;
    case Firmware::kSmc:
      if (info.apu) break;
      file = "smc";
      if (vega10_acg(identity)) file = "acg_smc";
      break;
    case Firmware::kUvd:
    case Firmware::kVce:
      if (chip == Chip::kVega10 || chip == Chip::kVega12 || chip == Chip::kVega20) file = firmware == Firmware::kUvd ? "uvd" : "vce";
      break;
    case Firmware::kVcn:
      if (info.apu || chip == Chip::kArcturus || chip == Chip::kAldebaran) file = "vcn";
      break;
    case Firmware::kDmcu:
      // 8.1: raven_dmcu.bin on Picasso and Raven2 only.
      if (chip == Chip::kPicasso || chip == Chip::kRaven2) {
        prefix = "raven";
        file = "dmcu";
      }
      break;
    case Firmware::kDmcub: file = is_renoir_family(chip) ? "dmcub" : nullptr; break;
    case Firmware::kGpuInfo:
      file = chip == Chip::kVega10 || chip == Chip::kVega12 || is_raven_family(chip) || chip == Chip::kArcturus ? "gpu_info" : nullptr;
      break;
  }
  if (!file) return {};
  FirmwareName name;
  if (!name.assign("amdgpu/") || !name.append(prefix) || !name.push_back('_') || !name.append(file) || !name.append(".bin"))
      [[unlikely]] {
    return {};
  }
  return name;
}

bool cp_firmware_too_old(Chip chip, const CpVersions& v) {
  if (chip == Chip::kArcturus || chip == Chip::kAldebaran) return false;
  return v.mec < 0x1A5 || v.mec_feature < 46 || v.pfp < 0xB7 || v.pfp_feature < 46;
}

bool me_write_wait_supported(Chip chip, const CpVersions& v) {
  switch (chip) {
    case Chip::kVega10:
    case Chip::kRaven:
    case Chip::kPicasso:
    case Chip::kRaven2: return v.me >= 0x9C && v.me_feature >= 42 && v.pfp >= 0xB1 && v.pfp_feature >= 42;
    case Chip::kVega12:
    case Chip::kVega20: return v.me >= 0x9C && v.me_feature >= 44 && v.pfp >= 0xB2 && v.pfp_feature >= 44;
    default: return true;
  }
}

bool mec_write_wait_supported(Chip chip, const CpVersions& v) {
  switch (chip) {
    case Chip::kVega10: return v.mec >= 0x193 && v.mec_feature >= 42;
    case Chip::kVega12: return v.mec >= 0x196 && v.mec_feature >= 44;
    case Chip::kVega20: return v.mec >= 0x197 && v.mec_feature >= 44;
    case Chip::kRaven:
    case Chip::kPicasso:
    case Chip::kRaven2: return v.mec >= 0x192 && v.mec_feature >= 42;
    default: return true;
  }
}

bool cleaner_shader_supported(Chip chip, const CpVersions& v) {
  if (chip == Chip::kArcturus) return false;
  if (chip == Chip::kAldebaran) return v.mec >= 88;
  return v.me >= 167 && v.pfp >= 196 && v.mec >= 474;
}

bool enlarged_mec_doorbell_range(Chip chip, const CpVersions& v) {
  return is_renoir_family(chip) && v.me >= 0xA5 && v.me_feature >= 52;
}

bool sdma_page_queue_supported(Chip chip, uint32_t sdma_firmware, bool virtual_function) {
  if (chip == Chip::kVega10) return !virtual_function && sdma_firmware >= 430;
  if (chip == Chip::kVega20) return sdma_firmware >= 123;
  return false;
}

bool sdma_context_switch_flag(Chip chip, uint32_t sdma_firmware) { return chip == Chip::kArcturus && sdma_firmware >= 14; }

bool predication32_supported(const CpVersions& v) { return v.me_feature >= 52; }

bool aldebaran_xnack_chaining(Chip chip, const CpVersions& v) { return chip == Chip::kAldebaran && v.mec >= 98; }

bool gfxoff_used(Chip chip) { return is_raven_family(chip) || is_renoir_family(chip); }

bool gfxoff_board_quirk(const Identity& id) {
  struct Board {
    uint16_t device, sub_vendor, sub_device;
    int16_t revision;   // -1: any
  };
  constexpr Board kBoards[] = {
      {0x15DD, 0x1002, 0x15DD, 0xC8}, {0x15DD, 0x103C, 0x83E7, 0xD3}, {0x15DD, 0x1002, 0x15DD, 0xC6},
      {0x69AF, 0x106B, 0x019A, 0xC0}, {0x15D8, 0x17AA, 0x318F, -1},   {0x15D8, 0x19E5, 0x3E14, 0xC2},
      {0x15DD, 0x103C, 0x8464, 0xD6},
  };
  for (const Board& b : kBoards) {
    const bool revision = b.revision < 0 || b.revision == id.pci_revision;
    if (b.device == id.device && b.sub_vendor == id.subsystem_vendor && b.sub_device == id.subsystem_device && revision) return true;
  }
  return false;
}

bool raven_kicker(Chip chip, uint32_t smu_version) { return chip == Chip::kRaven && smu_version >= 0x41E2B; }

bool gfxoff_rlc_ok(const Identity& identity, const CpVersions& v, bool kicker) {
  if (identity.chip != Chip::kRaven) return true;
  return (v.rlc >= 531 || kicker) && v.rlc_feature >= 1 && v.rlc_v2_1;
}

uint32_t timestamp_clock_10khz(Chip chip, uint32_t vbios_reference_10khz) {
  const uint32_t mp1_major = chip_info(chip).ip.mp1 >> 24;
  if (mp1_major == 10) return vbios_reference_10khz / 4;
  if (mp1_major == 12) return 10000;
  return vbios_reference_10khz;
}

uint32_t clock_gating_flags(Chip chip) {
  switch (chip) {
    case Chip::kVega10:
      return kCgGfxMgcg | kCgGfxMgls | kCgGfxRlcLs | kCgGfxCpLs | kCgGfx3dCgcg | kCgGfx3dCgls | kCgGfxCgcg | kCgGfxCgls | kCgBifMgcg |
             kCgBifLs | kCgHdpLs | kCgDrmMgcg | kCgDrmLs | kCgRomMgcg | kCgDfMgcg | kCgSdmaMgcg | kCgSdmaLs | kCgMcMgcg | kCgMcLs;
    case Chip::kVega12:
    case Chip::kVega20:
      return kCgGfxMgcg | kCgGfxMgls | kCgGfxCgcg | kCgGfxCgls | kCgGfx3dCgcg | kCgGfx3dCgls | kCgGfxCpLs | kCgMcLs | kCgMcMgcg |
             kCgSdmaMgcg | kCgSdmaLs | kCgBifMgcg | kCgBifLs | kCgHdpMgcg | kCgHdpLs | kCgRomMgcg | kCgVceMgcg | kCgUvdMgcg;
    case Chip::kRaven:
      return kCgGfxMgcg | kCgGfxMgls | kCgGfxRlcLs | kCgGfxCpLs | kCgGfx3dCgls | kCgGfxCgcg | kCgGfxCgls | kCgBifMgcg | kCgBifLs |
             kCgHdpMgcg | kCgHdpLs | kCgDrmMgcg | kCgDrmLs | kCgMcMgcg | kCgMcLs | kCgSdmaMgcg | kCgSdmaLs | kCgVcnMgcg;
    case Chip::kPicasso:
      return kCgGfxMgcg | kCgGfxMgls | kCgGfxCpLs | kCgGfx3dCgls | kCgGfxCgcg | kCgGfxCgls | kCgBifLs | kCgHdpLs | kCgMcMgcg |
             kCgMcLs | kCgSdmaMgcg | kCgSdmaLs | kCgVcnMgcg;
    case Chip::kRaven2:
      return kCgGfxMgcg | kCgGfxMgls | kCgGfxCpLs | kCgGfx3dCgcg | kCgGfx3dCgls | kCgGfxCgcg | kCgGfxCgls | kCgBifLs | kCgHdpLs |
             kCgMcMgcg | kCgMcLs | kCgSdmaMgcg | kCgSdmaLs | kCgVcnMgcg;
    case Chip::kRenoir:
    case Chip::kGreenSardine:
      return kCgGfxMgcg | kCgGfxMgls | kCgGfx3dCgcg | kCgGfx3dCgls | kCgGfxCgcg | kCgGfxCgls | kCgGfxCpLs | kCgMcMgcg | kCgMcLs |
             kCgSdmaMgcg | kCgSdmaLs | kCgBifLs | kCgHdpLs | kCgVcnMgcg | kCgJpegMgcg | kCgIhCg | kCgAthubLs | kCgAthubMgcg | kCgDfMgcg;
    case Chip::kArcturus:
      return kCgGfxMgcg | kCgGfxMgls | kCgGfxCgcg | kCgGfxCgls | kCgGfxCpLs | kCgHdpMgcg | kCgHdpLs | kCgSdmaMgcg | kCgSdmaLs |
             kCgMcMgcg | kCgMcLs | kCgIhCg | kCgVcnMgcg | kCgJpegMgcg;
    case Chip::kAldebaran:
      return kCgGfxMgcg | kCgGfxMgls | kCgGfxCpLs | kCgHdpLs | kCgSdmaMgcg | kCgSdmaLs | kCgIhCg | kCgVcnMgcg | kCgJpegMgcg;
  }
  return 0;
}

uint32_t power_gating_flags(Chip chip, bool gfxoff_enabled) {
  constexpr uint32_t kGfxoffSet = kPgGfx | kPgCp | kPgRlcSmuHandshake;
  if (is_raven_family(chip)) return kPgSdma | kPgVcn | (gfxoff_enabled ? kGfxoffSet : 0);
  if (is_renoir_family(chip)) return kPgSdma | kPgVcn | kPgJpeg | kPgVcnDpg | (gfxoff_enabled ? kGfxoffSet : 0);
  if (chip == Chip::kArcturus) return kPgVcn | kPgVcnDpg;
  if (chip == Chip::kAldebaran) return kPgVcnDpg;
  return 0;
}

ResetMethod reset_method(Chip chip, const ResetInputs& in) {
  if (in.cpu_attached_xgmi) return ResetMethod::kMode2;
  const uint32_t mp1_major = chip_info(chip).ip.mp1 >> 24;
  if (mp1_major == 10 || mp1_major == 12) return ResetMethod::kMode2;
  if (chip == Chip::kAldebaran) return ResetMethod::kMode1;   // mode 2 only when attached to the CPU (handled above)
  if (chip == Chip::kVega10 || chip == Chip::kVega12 || chip == Chip::kVega20 || chip == Chip::kArcturus) {
    bool baco = in.smu_supports_baco;
    if (chip == Chip::kVega20) {
      baco = baco && in.psp_sos_version >= 0x80067 && !(in.ras_enabled && in.smu_version <= 0x283400);
    }
    return baco ? ResetMethod::kBaco : ResetMethod::kMode1;
  }
  return ResetMethod::kMode1;
}

bool asic_reset_performed(const Identity& identity, bool aborted_s3_resume) {
  if (identity.device == 0x15DD) return false;
  if (identity.device == 0x15D8) return identity.rev_id < 0x08 || aborted_s3_resume;
  return true;
}

bool system_aperture_last_256k_bug(Chip chip) { return chip == Chip::kRaven2 || is_renoir_family(chip); }

bool hdp_invalidate_needed(Chip chip) { return chip_info(chip).ip.hdp != v(4, 4, 0); }

bool mmhub_power_gating(Chip chip) { return chip == Chip::kRaven || chip == Chip::kRaven2; }

}  // namespace hardware::amd_gfx9
