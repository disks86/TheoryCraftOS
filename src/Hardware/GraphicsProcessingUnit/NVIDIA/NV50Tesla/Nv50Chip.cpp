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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"

namespace hardware::nv_nv50 {
namespace {

using E = Nv50Engine;

constexpr Nv50EngineSet bits(E a) { return nv50_engine_bit(a); }
template <typename... Rest>
constexpr Nv50EngineSet bits(E a, Rest... rest) { return nv50_engine_bit(a) | bits(rest...); }

constexpr Nv50EngineSet kCommon = bits(E::Pgraph, E::Pfifo, E::Display);
constexpr Nv50EngineSet kVp2 = bits(E::Pmpeg, E::Pvp, E::Pbsp, E::Pcrypt);
constexpr Nv50EngineSet kVp3 = bits(E::Msvld, E::Mspdec, E::Msppp, E::Sec);
constexpr Nv50EngineSet kVp4 = bits(E::Msvld, E::Mspdec, E::Msppp, E::Ce0, E::Pmu);

const Nv50ChipRow* find_row(uint16_t chipset) {
  for (const Nv50ChipRow& row : kNv50Chips)
    if (row.chipset == chipset) return &row;
  return nullptr;
}

uint8_t popcount(uint32_t v) { return static_cast<uint8_t>(__builtin_popcount(v)); }

// PCI configuration mirror accesses: 32-bit words at 0x088000 + offset.
uint32_t config_read(driver::IRegisterSpace& bar0, uint32_t offset) { return bar0.read32(kPciMirror + offset); }
void config_update(driver::IRegisterSpace& bar0, uint32_t offset, uint32_t mask, uint32_t value) {
  (void)bar0.update32(kPciMirror + offset, mask, value);
}

constexpr uint32_t kPcieLinkStatus = 0x88, kPcieLinkControl2 = 0x460, kPcieDevCap = 0x7c, kPcieDevCtl = 0x80, kPcieTags = 0x41c;
constexpr uint32_t kFuse2PcieVersion = 1u << 0, kFuse2FullSpeed = 1u << 7;

}  // namespace

const char* nv50_engine_name(Nv50Engine engine) {
  static constexpr const char* kNames[] = {"PGRAPH", "PFIFO", "PMPEG", "PVP", "PBSP", "PCRYPT", "PMSVLD", "PMSPDEC", "PMSPPP",
                                           "PSEC", "PCE0", "PMU", "PDISPLAY"};
  static_assert(sizeof(kNames) / sizeof(kNames[0]) == static_cast<uint32_t>(Nv50Engine::Count));
  const uint32_t i = static_cast<uint32_t>(engine);
  return i < static_cast<uint32_t>(Nv50Engine::Count) ? kNames[i] : "?";
}

const char* nv50_identify_status_name(Nv50IdentifyStatus status) {
  switch (status) {
    case Nv50IdentifyStatus::Ok: return "ok";
    case Nv50IdentifyStatus::NoDevice: return "no device (BOOT_0 reads all-ones)";
    case Nv50IdentifyStatus::NotNv50: return "not an NV50-family chip";
    case Nv50IdentifyStatus::UnknownChip: return "NV50-family chipset not in the chip table";
  }
  return "?";
}

uint32_t Nv50Chip::enable_bits(Nv50Engine engine) const {
  // 5.1 ENABLE table. G80 has no VP/BSP/CRYPT bits and only the low halves of PGRAPH and PMPEG.
  const bool g80 = !g84_or_later;
  switch (engine) {
    case E::Pfifo: return 0x00000100;
    case E::Pgraph: return g80 ? 0x00001000 : 0x00201000;
    case E::Pmpeg:
    case E::Msppp: return g80 ? 0x00000002 : 0x00400002;
    case E::Pvp:
    case E::Mspdec: return g80 ? 0 : 0x01020000;
    case E::Pbsp:
    case E::Msvld: return g80 ? 0 : 0x04008000;
    case E::Pcrypt:
    case E::Sec: return (g80 || gt215_family) ? 0 : 0x02004000;
    case E::Ce0: return gt215_family ? 0x00802000 : 0;
    default: return 0;   // PMU (reset through 0x022210, 15.3) and PDISPLAY have no bit in the table
  }
}

uint16_t Nv50Chip::class_of(Nv50Engine engine) const {
  switch (engine) {
    case E::Pgraph: return row ? row->class_3d : 0;
    case E::Pmpeg: return mpeg_class;
    case E::Pvp: return vp_class;
    case E::Pbsp: return bsp_class;
    case E::Pcrypt: return crypt_class;
    case E::Msvld: return msvld_class;
    case E::Mspdec: return mspdec_class;
    case E::Msppp: return msppp_class;
    case E::Sec: return sec_class;
    case E::Ce0: return ce_class;
    default: return 0;
  }
}

bool nv50_describe_chip(uint16_t chipset, Nv50Chip* out) {
  const Nv50ChipRow* row = find_row(chipset);
  if (!row || !out) [[unlikely]] return false;
  Nv50Chip c;
  c.chipset = chipset;
  c.row = row;
  c.g84_or_later = chipset != 0x50;
  c.gt200_layout = chipset >= 0xa0;
  c.gt215_family = chipset == 0xa3 || chipset == 0xa5 || chipset == 0xa8 || chipset == 0xaf;
  c.integrated = chipset == 0xaa || chipset == 0xac || chipset == 0xaf;
  c.channel_class = chipset == 0x50 ? 0x506f : 0x826f;
  c.compute_class_gt214 = c.gt215_family ? 0x85c0 : 0;

  // Engines and their classes (1.1 engine table, 13.1).
  switch (chipset) {
    case 0x50:
      c.video = Nv50VideoGeneration::MpegOnly;
      c.engines = kCommon | bits(E::Pmpeg);
      c.mpeg_class = 0x3174;
      break;
    case 0x84: case 0x86: case 0x92: case 0x94: case 0x96: case 0xa0:
      c.video = Nv50VideoGeneration::Vp2;
      c.engines = kCommon | kVp2;
      c.mpeg_class = 0x8274, c.vp_class = 0x7476, c.bsp_class = 0x74b0, c.crypt_class = 0x74c1;
      break;
    case 0x98: case 0xaa: case 0xac:
      c.video = Nv50VideoGeneration::Vp3;
      c.engines = kCommon | kVp3;
      c.msvld_class = 0x88b1, c.mspdec_class = 0x88b2, c.msppp_class = 0x88b3, c.sec_class = 0x88b4;
      break;
    default:   // 0xa3, 0xa5, 0xa8, 0xaf
      c.video = Nv50VideoGeneration::Vp4;
      c.engines = kCommon | kVp4 | (chipset == 0xa3 ? bits(E::Pmpeg) : 0);
      c.mpeg_class = chipset == 0xa3 ? 0x8274 : 0;
      c.msvld_class = chipset == 0xaf ? 0x86b1 : 0x85b1, c.mspdec_class = 0x85b2, c.msppp_class = 0x85b3, c.ce_class = 0x85b5;
      break;
  }
  if (chipset == 0x92) c.disabled_by_default = bits(E::Pbsp);
  if (chipset == 0xaf) c.disabled_by_default = bits(E::Ce0);

  // PGRAPH per-TP layout (5.4, 7.4, 14.3).
  c.tp_shift = c.gt200_layout ? 11 : 12;
  c.tp_stride = uint32_t{1} << c.tp_shift;
  c.tp_slots = c.gt200_layout ? 16 : 8;
  c.tex_trap = c.gt200_layout ? 0x408600 : 0x408900;
  c.mp_trap = c.gt200_layout ? 0x40831c : 0x408314;
  c.prop_trap = c.gt200_layout ? 0x408708 : 0x408e08;
  c.mp_block = c.gt200_layout ? 0x408100 : 0x408200;
  c.gr_tlb_idle_wait = c.g84_or_later && chipset != 0xac;
  if (c.gt215_family) c.zcull = Nv50Zcull::Cc0ThenCa8_2;
  else if (chipset == 0xa0 || chipset == 0xaa || chipset == 0xac) c.zcull = Nv50Zcull::Ca8_0802;
  else c.zcull = Nv50Zcull::Ca8_0800;

  // PFB (7.2 step 1) and the VM-client interrupt mask (5.1).
  if (chipset == 0x50) c.pfb_trap_enable = 0x000707ff;
  else if (chipset == 0xaf) c.pfb_trap_enable = 0x089d1fff;
  else if (c.gt215_family) c.pfb_trap_enable = 0x000d0fff;
  else c.pfb_trap_enable = 0x001d07ff;
  c.fb_fault_mask = chipset == 0x50 ? 0x00001101 : (c.gt215_family ? 0x00429101 : 0x0002d101);

  // MSI (section 4).
  c.msi_supported = chipset != 0xaa;
  const bool rearm_config = chipset == 0x50 || chipset == 0x84 || chipset == 0x86 || chipset == 0x92 || chipset == 0xac;
  c.msi_rearm = rearm_config ? Nv50MsiRearm::PciConfig : Nv50MsiRearm::Bar0Mirror;

  // HWSQ (15.2): G80-G92 have the 0x100-byte code RAM at 0x1400, G94 and later 0x200 bytes at 0x080000.
  const bool hwsq_small = chipset == 0x50 || chipset == 0x84 || chipset == 0x86 || chipset == 0x92;
  c.hwsq_code = hwsq_small ? 0x001400 : 0x080000;
  c.hwsq_max_words = hwsq_small ? 64 : 128;
  c.hwsq_trigger = hwsq_small ? 3 : 1;
  c.hwsq_entry_high = !hwsq_small;

  c.gpio_lines = hwsq_small ? 16 : 32;   // 15.4: G80-G92 16 lines, G94 and later 32
  if (c.gt215_family) c.clocks = Nv50ClockFamily::Gt215;
  else if (chipset == 0xaa || chipset == 0xac) c.clocks = Nv50ClockFamily::Mcp77;
  else c.clocks = Nv50ClockFamily::Nv50;
  c.reclock_by_default = c.clocks == Nv50ClockFamily::Nv50 && !hwsq_small;
  c.clk_divs = (chipset == 0x92 || chipset == 0x94 || chipset == 0x96) ? 0x4800 : 0x4700;
  c.thermal = chipset == 0x50 ? Nv50Thermal::G80 : (c.gt215_family ? Nv50Thermal::Gt215 : Nv50Thermal::G84);
  c.fan_tachometer = c.gt215_family;
  c.pcie_control = c.g84_or_later;
  c.pcie_v2_possible = c.g84_or_later && chipset != 0x84 && chipset != 0x86;
  c.falcon_caps_register = c.gt215_family;
  c.mpeg_ctxsw_ack = chipset == 0x50;
  *out = c;
  return true;
}

uint32_t nv50_crystal_khz(uint32_t strap) {
  switch (strap & 0x00400040) {
    case 0x00000000: return 13500;
    case 0x00000040: return 14318;
    case 0x00400000: return 27000;
    default: return 25000;   // 0x00400040
  }
}

Nv50EngineSet nv50_present_engines(const Nv50Chip& chip, uint32_t graph_units, uint32_t unit_fuse2) {
  Nv50EngineSet set = chip.engines & ~chip.disabled_by_default;
  if ((graph_units & (1u << 30)) == 0) {
    // 7.1 step 4: no video engines. G80-GT200: PMPEG, VP, BSP, CIPHER. G98 and later: MSPDEC, MSPPP, and MSVLD on G98/MCP7x. GT215's
    // PMPEG is taken to belong to the video engines too (1.2 step 5: "bit 30 set when the video engines are present").
    set &= ~bits(E::Pmpeg, E::Pvp, E::Pbsp, E::Pcrypt, E::Mspdec, E::Msppp);
    if (chip.video == Nv50VideoGeneration::Vp3) set &= ~bits(E::Msvld);
  }
  if ((unit_fuse2 & (1u << 2)) == 0) set &= ~bits(E::Display);
  if ((unit_fuse2 & (1u << 5)) == 0) set &= ~bits(E::Pbsp, E::Msvld);
  if ((unit_fuse2 & (1u << 6)) == 0) set &= ~bits(E::Pcrypt, E::Sec);
  if (chip.gt215_family && (unit_fuse2 & (1u << 9)) == 0) set &= ~bits(E::Ce0);
  return set;
}

Nv50IdentifyStatus nv50_identify(driver::IRegisterSpace& bar0, bool cpu_big_endian, Nv50Identity* out, Nv50Chip* chip) {
  Nv50Identity id;
  // Step 2: the endian switch.
  const uint32_t boot1 = bar0.read32(kBoot1);
  const bool works = boot1 == 0 || boot1 == kBoot1BigEndian;
  bool big = boot1 == kBoot1BigEndian;
  if (works && big != cpu_big_endian) {
    bar0.write32(kBoot1, kBoot1BigEndian);
    (void)bar0.read32(kBoot0);   // flushes the write
    const uint32_t after = bar0.read32(kBoot1);
    if (after == (cpu_big_endian ? kBoot1BigEndian : 0)) {
      big = cpu_big_endian;
    } else {
      id.endian_switch_works = false;
      big = false;
    }
  } else if (!works) {
    id.endian_switch_works = false;
    big = false;
  }
  id.big_endian_registers = big;

  // Step 3: BOOT_0.
  id.boot0 = bar0.read32(kBoot0);
  if (id.boot0 == 0xffffffff) [[unlikely]] {
    if (out) *out = id;
    return Nv50IdentifyStatus::NoDevice;
  }
  id.chipset = static_cast<uint16_t>((id.boot0 >> 20) & 0x1ff);
  id.revision = static_cast<uint8_t>(id.boot0 & 0xff);
  if (!nv50_family_chipset(id.chipset)) [[unlikely]] {
    if (out) *out = id;
    return Nv50IdentifyStatus::NotNv50;
  }
  Nv50Chip described;
  if (!nv50_describe_chip(id.chipset, &described)) [[unlikely]] {
    if (out) *out = id;
    return Nv50IdentifyStatus::UnknownChip;
  }
  // Steps 4-6.
  id.crystal_khz = nv50_crystal_khz(bar0.read32(kStrap));
  id.graph_units = bar0.read32(kGraphUnits);
  id.unit_fuse2 = bar0.read32(kUnitFuse2);
  id.tp_mask = static_cast<uint16_t>(id.graph_units & 0xffff);
  id.rop_mask = static_cast<uint8_t>((id.graph_units >> 16) & 0xff);
  id.mp_mask = static_cast<uint8_t>((id.graph_units >> 24) & 0xf);
  id.tps = popcount(id.tp_mask);
  id.partitions = popcount(id.rop_mask);
  id.mps_per_tp = popcount(id.mp_mask);
  id.engines = nv50_present_engines(described, id.graph_units, id.unit_fuse2);
  if (out) *out = id;
  if (chip) *chip = described;
  return Nv50IdentifyStatus::Ok;
}

const Nv50PciDevice* nv50_pci_device(uint16_t device_id) {
  uint32_t lo = 0, hi = kNv50PciDeviceCount;
  while (lo < hi) {   // the table is ascending (the generator checks it)
    const uint32_t mid = lo + (hi - lo) / 2;
    const uint16_t d = kNv50PciDevices[mid].device;
    if (d == device_id) return &kNv50PciDevices[mid];
    if (d < device_id) lo = mid + 1;
    else hi = mid;
  }
  return nullptr;
}

const Nv50PciRange* nv50_pci_range(uint16_t device_id) {
  for (const Nv50PciRange& r : kNv50PciRanges)
    if (uint32_t(device_id - r.first) <= uint32_t(r.last - r.first)) return &r;
  return nullptr;
}

bool nv50_msi_allowed(const Nv50Chip& chip, uint16_t pci_device_id, bool host_big_endian) {
  const uint16_t bridge = pci_device_id & 0x0ff0;
  return chip.msi_supported && !host_big_endian && bridge != 0x00f0 && bridge != 0x02e0;
}

bool nv50_msi_rearm_through_mirror(const Nv50Chip& chip, driver::IRegisterSpace& bar0) {
  if (chip.msi_rearm != Nv50MsiRearm::Bar0Mirror) return false;
  bar0.write8(kPciMirror + 0x68, 0xff);
  return true;
}

bool nv50_pcie_read(const Nv50Chip& chip, driver::IRegisterSpace& bar0, Nv50PcieState* out) {
  if (!chip.pcie_control || !out) [[unlikely]] return false;
  Nv50PcieState s;
  const uint32_t status = config_read(bar0, kPcieLinkStatus);
  switch ((status >> 16) & 3) {
    case 1: s.current = Nv50PcieSpeed::Gen1; break;
    case 2: s.current = Nv50PcieSpeed::Gen2; break;
    case 3: s.current = Nv50PcieSpeed::Gen3; break;
    default: s.current = Nv50PcieSpeed::Unknown; break;
  }
  const uint32_t control2 = config_read(bar0, kPcieLinkControl2);
  s.gen2_capable = (control2 & 0x3300) == 0x2200;
  s.version = (bar0.read32(kUnitFuse2) & kFuse2PcieVersion) ? 2 : 1;
  s.highest_version = (chip.pcie_v2_possible && (control2 & (1u << 9))) ? 2 : 1;
  *out = s;
  return true;
}

bool nv50_pcie_init(const Nv50Chip& chip, driver::IRegisterSpace& bar0) {
  if (!chip.pcie_control) [[unlikely]] return false;
  const bool gen2 = ((config_read(bar0, kPcieLinkStatus) >> 16) & 3) == 2;
  (void)bar0.update32(kUnitFuse2, kFuse2FullSpeed, gen2 ? kFuse2FullSpeed : 0);
  if (config_read(bar0, kPcieDevCap) & (1u << 5)) config_update(bar0, kPcieDevCtl, 1u << 8, 1u << 8);
  else config_update(bar0, kPcieTags, 3u << 5, 0);
  return true;
}

bool nv50_pcie_set_speed(const Nv50Chip& chip, driver::IRegisterSpace& bar0, Nv50PcieSpeed speed) {
  if (!chip.pcie_control) [[unlikely]] return false;
  if (speed != Nv50PcieSpeed::Gen1 && speed != Nv50PcieSpeed::Gen2) [[unlikely]] return false;
  const bool gen2 = speed == Nv50PcieSpeed::Gen2;
  if (gen2 && (config_read(bar0, kPcieLinkControl2) & 0x3300) != 0x2200) [[unlikely]] return false;
  config_update(bar0, kPcieLinkControl2, 3u << 4, (gen2 ? 2u : 1u) << 4);
  config_update(bar0, kPcieLinkControl2, 1u << 0, 1u << 0);
  (void)bar0.update32(kUnitFuse2, kFuse2FullSpeed, gen2 ? kFuse2FullSpeed : 0);
  return true;
}

bool nv50_pcie_set_version(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint8_t version) {
  if (!chip.pcie_control || version < 1 || version > 2) [[unlikely]] return false;
  if (version == 2) {
    const bool v2 = chip.pcie_v2_possible && (config_read(bar0, kPcieLinkControl2) & (1u << 9));
    if (!v2) [[unlikely]] return false;
  }
  (void)bar0.update32(kUnitFuse2, kFuse2PcieVersion, version == 2 ? kFuse2PcieVersion : 0);
  return true;
}

}  // namespace hardware::nv_nv50
