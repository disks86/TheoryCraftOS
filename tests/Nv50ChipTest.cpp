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

// The NV50 chip tables and identification against docs/Hardware/Nvidia/NV50Tesla.md sections 1, 4, 5 and 7: the generated tables (chips,
// DATA_ERROR codes, PCI ids and ranges), every per-chip value worked out by hand from the document, the identification sequence of 1.2
// on register models (endian switch cases, dead device, foreign and unknown chipsets, crystal straps, unit fuses), the engine fuses of
// 7.1 step 4, the MSI rules and the PCIe link controls of section 4.
#include <string.h>
#include <initializer_list>
#include "FakeNv50Check.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_nv50;
using drivertest::RegisterModel;
using S = Nv50IdentifyStatus;
using E = Nv50Engine;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

Nv50EngineSet set_of(std::initializer_list<E> engines) {
  Nv50EngineSet s = 0;
  for (E e : engines) s |= nv50_engine_bit(e);
  return s;
}

void tables() {
  CHECK(kNv50ChipCount == 14);
  CHECK(kNv50Chips[0].chipset == 0x50 && kNv50Chips[0].class_3d == 0x5097 && strcmp(kNv50Chips[0].code_name, "G80") == 0);
  CHECK(kNv50Chips[13].chipset == 0xaf && kNv50Chips[13].class_3d == 0x8697 && kNv50Chips[13].gr == Nv50GrVariant::Mcp89 &&
        kNv50Chips[13].fb == Nv50FbVariant::Mcp89 && kNv50Chips[13].fifo == Nv50FifoVariant::G98);
  // The 3D class of every chip (1.1).
  const uint16_t classes[] = {0x5097, 0x8297, 0x8297, 0x8297, 0x8297, 0x8297, 0x8297, 0x8397, 0x8597, 0x8597, 0x8597, 0x8397, 0x8397, 0x8697};
  for (uint32_t i = 0; i < 14; ++i) CHECK(kNv50Chips[i].chipset == nv50test::kChipsets[i] && kNv50Chips[i].class_3d == classes[i]);
  // GR and FIFO variants of some rows.
  CHECK(kNv50Chips[7].gr == Nv50GrVariant::Gt200 && kNv50Chips[7].fifo == Nv50FifoVariant::G84);   // GT200
  CHECK(kNv50Chips[6].fifo == Nv50FifoVariant::G98 && kNv50Chips[6].gr == Nv50GrVariant::G84);     // G98
  CHECK(kNv50Chips[12].gr == Nv50GrVariant::Mcp79 && kNv50Chips[12].fb == Nv50FbVariant::Mcp77);   // MCP79
  // DATA_ERROR codes: 42 in the table, ascending.
  CHECK(kNv50DataErrorCount == 42);
  CHECK(kNv50DataErrors[0].code == 0x03 && strcmp(kNv50DataErrors[0].name, "INVALID_OPERATION") == 0);
  CHECK(kNv50DataErrors[41].code == 0x48 && strcmp(kNv50DataErrors[41].name, "SEMANTIC_PTSZ_OVER_LIMIT") == 0);
  for (uint32_t i = 1; i < kNv50DataErrorCount; ++i) CHECK(kNv50DataErrors[i - 1].code < kNv50DataErrors[i].code);
  // PCI ids: 248 rows, 16 ranges, every row inside its chip's range.
  CHECK(kNv50PciDeviceCount == 248 && kNv50PciRangeCount == 16);
  for (const Nv50PciDevice& d : kNv50PciDevices) {
    const Nv50PciRange* r = nv50_pci_range(d.device);
    CHECK(r && r->chipset == d.chipset);
    CHECK(nv50_pci_device(d.device) == &d);
  }
  const Nv50PciDevice* gtx = nv50_pci_device(0x0191);
  CHECK(gtx && gtx->chipset == 0x50 && strcmp(gtx->name, "GeForce 8800 GTX") == 0);
  const Nv50PciDevice* gt240 = nv50_pci_device(0x0ca3);
  CHECK(gt240 && gt240->chipset == 0xa3 && strcmp(gt240->name, "GeForce GT 240") == 0);
  CHECK(nv50_pci_device(0x0190) == nullptr);   // in G80's range, not a listed device
  CHECK(nv50_pci_range(0x0190) && nv50_pci_range(0x0190)->chipset == 0x50);
  CHECK(nv50_pci_range(0x018f) == nullptr && nv50_pci_range(0x01a0) == nullptr && nv50_pci_range(0x0000) == nullptr &&
        nv50_pci_range(0xffff) == nullptr);
  CHECK(nv50_pci_range(0x10df) && nv50_pci_range(0x10df)->chipset == 0xa8 && nv50_pci_range(0x10e0) == nullptr);
  CHECK(nv50_pci_range(0x0415) && nv50_pci_range(0x0415)->chipset == 0x92);   // the G92 extra ids
}

void family_test() {
  for (uint16_t c : {0x50, 0x84, 0x92, 0x98, 0xa0, 0xaf, 0x5f, 0x8f, 0xa1}) CHECK(nv50_family_chipset(c));
  for (uint16_t c : {0x4e, 0x40, 0x60, 0xb0, 0xc0, 0x150, 0x0}) CHECK(!nv50_family_chipset(c));
  Nv50Chip c;
  for (uint16_t chipset : {0x40, 0x51, 0x58, 0xa1, 0xc0, 0x0}) CHECK(!nv50_describe_chip(chipset, &c));
  CHECK(!nv50_describe_chip(0x50, nullptr));
}

void per_chip() {
  // Classes and engines (1.1, 13.1).
  const Nv50Chip g80 = nv50test::chip(0x50);
  CHECK(g80.channel_class == 0x506f && g80.mpeg_class == 0x3174 && g80.vp_class == 0 && g80.compute_class == 0x50c0 &&
        g80.compute_class_gt214 == 0 && !g80.g84_or_later && !g80.integrated);
  CHECK(g80.engines == set_of({E::Pgraph, E::Pfifo, E::Display, E::Pmpeg}));
  CHECK(g80.video == Nv50VideoGeneration::MpegOnly);
  const Nv50Chip g84 = nv50test::chip(0x84);
  CHECK(g84.channel_class == 0x826f && g84.mpeg_class == 0x8274 && g84.vp_class == 0x7476 && g84.bsp_class == 0x74b0 &&
        g84.crypt_class == 0x74c1 && g84.msvld_class == 0 && g84.video == Nv50VideoGeneration::Vp2);
  CHECK(g84.engines == set_of({E::Pgraph, E::Pfifo, E::Display, E::Pmpeg, E::Pvp, E::Pbsp, E::Pcrypt}));
  const Nv50Chip g98 = nv50test::chip(0x98);
  CHECK(g98.msvld_class == 0x88b1 && g98.mspdec_class == 0x88b2 && g98.msppp_class == 0x88b3 && g98.sec_class == 0x88b4 &&
        g98.mpeg_class == 0 && g98.video == Nv50VideoGeneration::Vp3);
  CHECK(g98.engines == set_of({E::Pgraph, E::Pfifo, E::Display, E::Msvld, E::Mspdec, E::Msppp, E::Sec}));
  const Nv50Chip gt215 = nv50test::chip(0xa3);
  CHECK(gt215.mpeg_class == 0x8274 && gt215.msvld_class == 0x85b1 && gt215.mspdec_class == 0x85b2 && gt215.msppp_class == 0x85b3 &&
        gt215.ce_class == 0x85b5 && gt215.sec_class == 0 && gt215.compute_class_gt214 == 0x85c0 && gt215.gt215_family);
  CHECK(gt215.engines == set_of({E::Pgraph, E::Pfifo, E::Display, E::Pmpeg, E::Msvld, E::Mspdec, E::Msppp, E::Ce0, E::Pmu}));
  const Nv50Chip gt216 = nv50test::chip(0xa5);
  CHECK(gt216.mpeg_class == 0 && !nv50_has(gt216.engines, E::Pmpeg) && nv50_has(gt216.engines, E::Ce0));
  const Nv50Chip mcp89 = nv50test::chip(0xaf);
  CHECK(mcp89.msvld_class == 0x86b1 && mcp89.mspdec_class == 0x85b2 && mcp89.compute_class_gt214 == 0x85c0 && mcp89.integrated &&
        mcp89.disabled_by_default == nv50_engine_bit(E::Ce0));
  const Nv50Chip g92 = nv50test::chip(0x92);
  CHECK(g92.disabled_by_default == nv50_engine_bit(E::Pbsp));
  const Nv50Chip mcp77 = nv50test::chip(0xaa), mcp79 = nv50test::chip(0xac), gt200 = nv50test::chip(0xa0);
  CHECK(mcp77.integrated && mcp79.integrated && !gt200.integrated && gt200.video == Nv50VideoGeneration::Vp2);
  CHECK(mcp77.class_of(E::Pgraph) == 0x8397 && mcp77.class_of(E::Sec) == 0x88b4 && mcp77.class_of(E::Pmu) == 0);

  // PGRAPH TP layout (5.4, 7.4, 14.3).
  for (uint16_t chipset : nv50test::kChipsets) {
    const Nv50Chip c = nv50test::chip(chipset);
    const bool gt200_layout = chipset >= 0xa0;
    CHECK(c.tp_stride == (gt200_layout ? 0x800u : 0x1000u) && c.tp_slots == (gt200_layout ? 16 : 8));
    CHECK(c.tex_trap == (gt200_layout ? 0x408600u : 0x408900u) && c.mp_trap == (gt200_layout ? 0x40831cu : 0x408314u) &&
          c.prop_trap == (gt200_layout ? 0x408708u : 0x408e08u) && c.mp_block == (gt200_layout ? 0x408100u : 0x408200u));
    CHECK(c.gr_tlb_idle_wait == (chipset != 0x50 && chipset != 0xac));
    CHECK(c.mpeg_ctxsw_ack == (chipset == 0x50));
    CHECK(c.pcie_control == (chipset != 0x50));
  }
  // Zcull (7.4 step 8).
  for (uint16_t chipset : {0x50, 0x84, 0x86, 0x92, 0x94, 0x96, 0x98}) CHECK(nv50test::chip(chipset).zcull == Nv50Zcull::Ca8_0800);
  for (uint16_t chipset : {0xa0, 0xaa, 0xac}) CHECK(nv50test::chip(chipset).zcull == Nv50Zcull::Ca8_0802);
  for (uint16_t chipset : {0xa3, 0xa5, 0xa8, 0xaf}) CHECK(nv50test::chip(chipset).zcull == Nv50Zcull::Cc0ThenCa8_2);
  // PFB trap enable (7.2 step 1) and the FB fault mask (5.1).
  CHECK(g80.pfb_trap_enable == 0x000707ff && g80.fb_fault_mask == 0x00001101);
  for (uint16_t chipset : {0x84, 0x86, 0x92, 0x94, 0x96, 0x98, 0xa0, 0xaa, 0xac}) {
    CHECK(nv50test::chip(chipset).pfb_trap_enable == 0x001d07ff);
    CHECK(nv50test::chip(chipset).fb_fault_mask == 0x0002d101);
  }
  for (uint16_t chipset : {0xa3, 0xa5, 0xa8}) CHECK(nv50test::chip(chipset).pfb_trap_enable == 0x000d0fff);
  CHECK(mcp89.pfb_trap_enable == 0x089d1fff);
  for (uint16_t chipset : {0xa3, 0xa5, 0xa8, 0xaf}) CHECK(nv50test::chip(chipset).fb_fault_mask == 0x00429101);
  // MSI (section 4).
  CHECK(!mcp77.msi_supported);
  for (uint16_t chipset : {0x50, 0x84, 0x86, 0x92, 0xac}) CHECK(nv50test::chip(chipset).msi_rearm == Nv50MsiRearm::PciConfig);
  for (uint16_t chipset : {0x94, 0x96, 0x98, 0xa0, 0xaa, 0xa3, 0xa5, 0xa8, 0xaf}) CHECK(nv50test::chip(chipset).msi_rearm == Nv50MsiRearm::Bar0Mirror);
  // HWSQ and GPIO (15.2, 15.4).
  for (uint16_t chipset : {0x50, 0x84, 0x86, 0x92}) {
    const Nv50Chip c = nv50test::chip(chipset);
    CHECK(c.hwsq_code == 0x1400 && c.hwsq_max_words == 64 && c.hwsq_trigger == 3 && !c.hwsq_entry_high && c.gpio_lines == 16);
  }
  for (uint16_t chipset : {0x94, 0x96, 0x98, 0xa0, 0xa3, 0xaa, 0xac, 0xaf}) {
    const Nv50Chip c = nv50test::chip(chipset);
    CHECK(c.hwsq_code == 0x080000 && c.hwsq_max_words == 128 && c.hwsq_trigger == 1 && c.hwsq_entry_high && c.gpio_lines == 32);
  }
  // Clocks and thermal (15.1, 15.3, 15.4).
  for (uint16_t chipset : {0x50, 0x84, 0x86, 0x92, 0x94, 0x96, 0x98, 0xa0}) CHECK(nv50test::chip(chipset).clocks == Nv50ClockFamily::Nv50);
  CHECK(mcp77.clocks == Nv50ClockFamily::Mcp77 && mcp79.clocks == Nv50ClockFamily::Mcp77 && mcp89.clocks == Nv50ClockFamily::Gt215);
  for (uint16_t chipset : {0x50, 0x84, 0x86, 0x92}) CHECK(!nv50test::chip(chipset).reclock_by_default);
  for (uint16_t chipset : {0x94, 0x96, 0x98, 0xa0}) CHECK(nv50test::chip(chipset).reclock_by_default);
  CHECK(!mcp77.reclock_by_default && !gt215.reclock_by_default);
  for (uint16_t chipset : {0x92, 0x94, 0x96}) CHECK(nv50test::chip(chipset).clk_divs == 0x4800);
  for (uint16_t chipset : {0x50, 0x84, 0x86, 0x98, 0xa0}) CHECK(nv50test::chip(chipset).clk_divs == 0x4700);
  CHECK(g80.thermal == Nv50Thermal::G80 && g84.thermal == Nv50Thermal::G84 && mcp79.thermal == Nv50Thermal::G84 &&
        gt215.thermal == Nv50Thermal::Gt215 && mcp89.thermal == Nv50Thermal::Gt215);
  CHECK(gt215.fan_tachometer && !gt200.fan_tachometer && gt215.falcon_caps_register && !g98.falcon_caps_register);
  // PCIe version 2 support (section 4): G84/G86 1.x only.
  CHECK(!g84.pcie_v2_possible && !nv50test::chip(0x86).pcie_v2_possible && g92.pcie_v2_possible && mcp79.pcie_v2_possible &&
        gt215.pcie_v2_possible && !g80.pcie_v2_possible);
}

void enable_bits() {
  // 5.1 ENABLE table.
  const Nv50Chip g80 = nv50test::chip(0x50);
  CHECK(g80.enable_bits(E::Pfifo) == 0x100 && g80.enable_bits(E::Pgraph) == 0x1000 && g80.enable_bits(E::Pmpeg) == 0x2);
  CHECK(g80.enable_bits(E::Pvp) == 0 && g80.enable_bits(E::Pbsp) == 0 && g80.enable_bits(E::Pcrypt) == 0 && g80.enable_bits(E::Ce0) == 0);
  for (uint16_t chipset : {0x84, 0x92, 0xa0, 0x98, 0xaa, 0xac}) {
    const Nv50Chip c = nv50test::chip(chipset);
    CHECK(c.enable_bits(E::Pfifo) == 0x100 && c.enable_bits(E::Pgraph) == 0x00201000);
    CHECK(c.enable_bits(E::Pmpeg) == 0x00400002 && c.enable_bits(E::Msppp) == 0x00400002);
    CHECK(c.enable_bits(E::Pvp) == 0x01020000 && c.enable_bits(E::Mspdec) == 0x01020000);
    CHECK(c.enable_bits(E::Pbsp) == 0x04008000 && c.enable_bits(E::Msvld) == 0x04008000);
    CHECK(c.enable_bits(E::Pcrypt) == 0x02004000 && c.enable_bits(E::Sec) == 0x02004000);
    CHECK(c.enable_bits(E::Ce0) == 0);
  }
  for (uint16_t chipset : {0xa3, 0xa5, 0xa8, 0xaf}) {
    const Nv50Chip c = nv50test::chip(chipset);
    CHECK(c.enable_bits(E::Pgraph) == 0x00201000 && c.enable_bits(E::Msppp) == 0x00400002 && c.enable_bits(E::Mspdec) == 0x01020000 &&
          c.enable_bits(E::Msvld) == 0x04008000 && c.enable_bits(E::Ce0) == 0x00802000 && c.enable_bits(E::Sec) == 0);
    CHECK(c.enable_bits(E::Pmu) == 0 && c.enable_bits(E::Display) == 0);
  }
}

void crystal() {
  CHECK(nv50_crystal_khz(0) == 13500);
  CHECK(nv50_crystal_khz(0x40) == 14318);
  CHECK(nv50_crystal_khz(0x00400000) == 27000);
  CHECK(nv50_crystal_khz(0x00400040) == 25000);
  CHECK(nv50_crystal_khz(0xffbfffbf) == 13500);   // only the two strap bits count
  CHECK(nv50_crystal_khz(0xffffffff) == 25000);
}

void fuses() {
  // 7.1 step 4.
  const Nv50Chip g84 = nv50test::chip(0x84);
  const uint32_t all_units = 1u << 30, all_fuses = (1u << 2) | (1u << 5) | (1u << 6) | (1u << 9);
  CHECK(nv50_present_engines(g84, all_units, all_fuses) == g84.engines);
  CHECK(nv50_present_engines(g84, 0, all_fuses) == set_of({E::Pgraph, E::Pfifo, E::Display}));
  CHECK(nv50_present_engines(g84, all_units, all_fuses & ~(1u << 5)) == (g84.engines & ~nv50_engine_bit(E::Pbsp)));
  CHECK(nv50_present_engines(g84, all_units, all_fuses & ~(1u << 6)) == (g84.engines & ~nv50_engine_bit(E::Pcrypt)));
  CHECK(nv50_present_engines(g84, all_units, all_fuses & ~(1u << 2)) == (g84.engines & ~nv50_engine_bit(E::Display)));
  const Nv50Chip g92 = nv50test::chip(0x92);
  CHECK(!nv50_has(nv50_present_engines(g92, all_units, all_fuses), E::Pbsp));   // BSP disabled by default on G92
  const Nv50Chip g98 = nv50test::chip(0x98);
  CHECK(nv50_present_engines(g98, 0, all_fuses) == set_of({E::Pgraph, E::Pfifo, E::Display, E::Sec}));   // G98: MSVLD goes too
  CHECK(nv50_present_engines(g98, all_units, all_fuses & ~(1u << 6)) == (g98.engines & ~nv50_engine_bit(E::Sec)));
  const Nv50Chip gt216 = nv50test::chip(0xa5);
  // GT215+: bit 30 drops MSPDEC and MSPPP but keeps MSVLD; bit 9 is the copy engine.
  CHECK(nv50_present_engines(gt216, 0, all_fuses) == set_of({E::Pgraph, E::Pfifo, E::Display, E::Msvld, E::Ce0, E::Pmu}));
  CHECK(!nv50_has(nv50_present_engines(gt216, all_units, all_fuses & ~(1u << 9)), E::Ce0));
  CHECK(!nv50_has(nv50_present_engines(gt216, all_units, all_fuses & ~(1u << 5)), E::Msvld));
  // Bit 9 means nothing before GT215.
  CHECK(nv50_present_engines(g98, all_units, all_fuses & ~(1u << 9)) == g98.engines);
  const Nv50Chip mcp89 = nv50test::chip(0xaf);
  CHECK(!nv50_has(nv50_present_engines(mcp89, all_units, all_fuses), E::Ce0));   // CE disabled by default on MCP89
  const Nv50Chip gt215 = nv50test::chip(0xa3);
  CHECK(!nv50_has(nv50_present_engines(gt215, 0, all_fuses), E::Pmpeg));
}

void board(RegisterModel& bar0, uint32_t boot0, uint32_t boot1 = 0, uint32_t strap = 0x00400000, uint32_t units = 0x4300ff03,
           uint32_t fuse2 = 0x264) {
  bar0.define(kBoot0).reset_value(boot0).read_only();
  bar0.define(kBoot1).reset_value(boot1);
  bar0.define(kStrap).reset_value(strap).read_only();
  bar0.define(kGraphUnits).reset_value(units).read_only();
  bar0.define(kUnitFuse2).reset_value(fuse2);
}

void identify() {
  {   // A GT200 (chipset 0xa0, revision 0xa2) on a little-endian CPU, registers already little-endian.
    RegisterModel bar0("bar0", kBar0);
    board(bar0, 0x0a0000a2, 0, 0x00400000, 0x4307ff03, 0x264);
    Nv50Identity id;
    Nv50Chip c;
    CHECK(nv50_identify(bar0, false, &id, &c) == S::Ok);
    CHECK(id.chipset == 0xa0 && id.revision == 0xa2 && id.boot0 == 0x0a0000a2 && !id.big_endian_registers && id.endian_switch_works);
    CHECK(id.crystal_khz == 27000);
    CHECK(id.tp_mask == 0xff03 && id.tps == 10 && id.rop_mask == 0x07 && id.partitions == 3 && id.mp_mask == 3 && id.mps_per_tp == 2);
    CHECK(id.graph_units == 0x4307ff03 && id.unit_fuse2 == 0x264);
    CHECK(c.chipset == 0xa0 && c.row && c.row->class_3d == 0x8397);
    CHECK(id.engines == c.engines);   // bit 30, display, BSP and CIPHER present
    CHECK(bar0.write_count() == 0);
  }
  {   // Registers big-endian on a little-endian CPU: the switch is written and works.
    RegisterModel bar0("bar0", kBar0);
    board(bar0, 0x084000a1, kBoot1BigEndian);
    bar0.define(kBoot1).reset_value(kBoot1BigEndian).on_write([&](uint64_t) { bar0.poke(kBoot1, 0); });
    Nv50Identity id;
    CHECK(nv50_identify(bar0, false, &id, nullptr) == S::Ok);
    CHECK(id.chipset == 0x84 && !id.big_endian_registers && id.endian_switch_works);
    CHECK(bar0.wrote_exactly({{kBoot1, kBoot1BigEndian}}));
    const auto a = bar0.accesses();
    CHECK(a.size() >= 4 && !a[0].write && a[0].offset == kBoot1 && a[1].write && !a[2].write && a[2].offset == kBoot0 &&
          !a[3].write && a[3].offset == kBoot1);
  }
  {   // The switch does not take: treated as little-endian.
    RegisterModel bar0("bar0", kBar0);
    board(bar0, 0x084000a1, kBoot1BigEndian);
    bar0.define(kBoot1).reset_value(kBoot1BigEndian).read_only();
    Nv50Identity id;
    CHECK(nv50_identify(bar0, false, &id, nullptr) == S::Ok);
    CHECK(!id.big_endian_registers && !id.endian_switch_works && bar0.write_count() == 1);
  }
  {   // A big-endian CPU with little-endian registers: the switch is set and reads back.
    RegisterModel bar0("bar0", kBar0);
    board(bar0, 0x050000a2, 0);
    Nv50Identity id;
    CHECK(nv50_identify(bar0, true, &id, nullptr) == S::Ok);
    CHECK(id.big_endian_registers && id.endian_switch_works && bar0.peek(kBoot1) == kBoot1BigEndian);
  }
  {   // Big-endian CPU, switch already set: nothing written.
    RegisterModel bar0("bar0", kBar0);
    board(bar0, 0x050000a2, kBoot1BigEndian);
    Nv50Identity id;
    CHECK(nv50_identify(bar0, true, &id, nullptr) == S::Ok && id.big_endian_registers && bar0.write_count() == 0);
  }
  {   // BOOT_1 reads something else: the switch does not work, little-endian, no write.
    RegisterModel bar0("bar0", kBar0);
    board(bar0, 0x050000a2, 0x00000100);
    Nv50Identity id;
    CHECK(nv50_identify(bar0, true, &id, nullptr) == S::Ok && !id.big_endian_registers && !id.endian_switch_works &&
          bar0.write_count() == 0);
  }
  {   // A dead device.
    RegisterModel bar0("bar0", kBar0);
    board(bar0, 0);
    bar0.set_dead(true);
    Nv50Identity id;
    Nv50Chip c;
    c.chipset = 0x1234;
    CHECK(nv50_identify(bar0, false, &id, &c) == S::NoDevice && c.chipset == 0x1234);
  }
  {   // NV40 and GF100 are not of this family; 0x58 is in the family ranges but not a chip.
    for (uint32_t boot0 : {0x040000a1u, 0x0c0000a1u, 0x0e4000a1u}) {
      RegisterModel bar0("bar0", kBar0);
    board(bar0, boot0);
      Nv50Identity id;
      CHECK(nv50_identify(bar0, false, &id, nullptr) == S::NotNv50);
    }
    RegisterModel bar0("bar0", kBar0);
    board(bar0, 0x058000a1);
    Nv50Identity id;
    CHECK(nv50_identify(bar0, false, &id, nullptr) == S::UnknownChip && id.chipset == 0x58);
  }
  {   // Straps and fuses: a GT218 at 25 MHz without video engines and without the copy engine.
    RegisterModel bar0("bar0", kBar0);
    board(bar0, 0x0a8000a2, 0, 0x00400040, 0x01010001, 0x024);
    Nv50Identity id;
    CHECK(nv50_identify(bar0, false, &id, nullptr) == S::Ok);
    CHECK(id.crystal_khz == 25000 && id.tps == 1 && id.partitions == 1 && id.mps_per_tp == 1);
    CHECK(id.engines == set_of({E::Pgraph, E::Pfifo, E::Display, E::Msvld, E::Pmu}));
  }
  CHECK(strcmp(nv50_identify_status_name(S::Ok), "ok") == 0 && strcmp(nv50_engine_name(E::Ce0), "PCE0") == 0);
  CHECK(strcmp(nv50_engine_name(E::Count), "?") == 0);
}

void msi() {
  const Nv50Chip g94 = nv50test::chip(0x94), mcp77 = nv50test::chip(0xaa), g84 = nv50test::chip(0x84);
  CHECK(nv50_msi_allowed(g94, 0x0622, false));
  CHECK(!nv50_msi_allowed(g94, 0x0622, true));       // big-endian host
  CHECK(!nv50_msi_allowed(mcp77, 0x0849, false));    // MCP77/78
  CHECK(!nv50_msi_allowed(g84, 0x00f1, false));      // BR02: (id & 0x0ff0) == 0x00f0
  CHECK(!nv50_msi_allowed(g84, 0x02e3, false));      // BR02: 0x02e0
  CHECK(nv50_msi_allowed(g84, 0x0402, false));
  RegisterModel bar0("bar0", kBar0);
  bar0.define(kPciMirror + 0x68).width(1);
  CHECK(nv50_msi_rearm_through_mirror(g94, bar0) && bar0.wrote_exactly({{kPciMirror + 0x68, 0xff}}));
  CHECK(!nv50_msi_rearm_through_mirror(g84, bar0) && bar0.write_count() == 1);   // G84: through the real config space
  CHECK(bar0.violations().empty());
}

void pcie() {
  const Nv50Chip g80 = nv50test::chip(0x50), g84 = nv50test::chip(0x84), g96 = nv50test::chip(0x96);
  RegisterModel bar0("bar0", kBar0);
  bar0.define(kPciMirror + 0x88).reset_value(0x00020000);   // 5 GT/s
  bar0.define(kPciMirror + 0x460).reset_value(0x2200 | (1u << 9));
  bar0.define(kPciMirror + 0x7c).reset_value(1u << 5);
  bar0.define(kPciMirror + 0x80).reset_value(0);
  bar0.define(kPciMirror + 0x41c).reset_value(0x7f);
  bar0.define(kUnitFuse2).reset_value(0x264);
  Nv50PcieState s;
  CHECK(!nv50_pcie_read(g80, bar0, &s) && !nv50_pcie_init(g80, bar0) && !nv50_pcie_set_speed(g80, bar0, Nv50PcieSpeed::Gen1) &&
        !nv50_pcie_set_version(g80, bar0, 1));
  CHECK(bar0.write_count() == 0);
  CHECK(nv50_pcie_read(g96, bar0, &s));
  CHECK(s.current == Nv50PcieSpeed::Gen2 && s.gen2_capable && s.version == 1 && s.highest_version == 2);
  CHECK(nv50_pcie_read(g84, bar0, &s) && s.highest_version == 1);   // G84 reports wrong information: 1.x only
  // Init: 5 GT/s sets 0x154c bit 7; extended tags capable sets config 0x80 bit 8.
  CHECK(nv50_pcie_init(g96, bar0));
  CHECK((bar0.peek(kUnitFuse2) & 0x80) && bar0.peek(kPciMirror + 0x80) == 0x100 && bar0.peek(kPciMirror + 0x41c) == 0x7f);
  // Not capable of extended tags, 2.5 GT/s: bit 7 cleared, 0x41c bits 6:5 cleared.
  bar0.poke(kPciMirror + 0x7c, 0);
  bar0.poke(kPciMirror + 0x88, 0x00010000);
  CHECK(nv50_pcie_init(g96, bar0));
  CHECK((bar0.peek(kUnitFuse2) & 0x80) == 0 && bar0.peek(kPciMirror + 0x41c) == 0x1f);
  // Speed changes.
  bar0.clear_log();
  CHECK(nv50_pcie_set_speed(g96, bar0, Nv50PcieSpeed::Gen2));
  CHECK(bar0.writes_to(kPciMirror + 0x460).size() == 2 && bar0.writes_to(kPciMirror + 0x460)[0] == (0x2200u | (1u << 9) | 0x20) &&
        bar0.writes_to(kPciMirror + 0x460)[1] == (0x2200u | (1u << 9) | 0x21));
  CHECK(bar0.peek(kUnitFuse2) & 0x80);
  CHECK(nv50_pcie_set_speed(g96, bar0, Nv50PcieSpeed::Gen1));
  CHECK((bar0.peek(kPciMirror + 0x460) & 0x30) == 0x10 && (bar0.peek(kUnitFuse2) & 0x80) == 0);
  CHECK(!nv50_pcie_set_speed(g96, bar0, Nv50PcieSpeed::Gen3) && !nv50_pcie_set_speed(g96, bar0, Nv50PcieSpeed::Unknown));
  bar0.poke(kPciMirror + 0x460, 0x1100);   // not 5 GT/s capable
  const uint64_t before = bar0.write_count();
  CHECK(!nv50_pcie_set_speed(g96, bar0, Nv50PcieSpeed::Gen2) && bar0.write_count() == before);
  // Versions.
  CHECK(!nv50_pcie_set_version(g96, bar0, 2));   // config 0x460 bit 9 now clear
  bar0.poke(kPciMirror + 0x460, 0x2200 | (1u << 9));
  CHECK(nv50_pcie_set_version(g96, bar0, 2) && (bar0.peek(kUnitFuse2) & 1));
  CHECK(nv50_pcie_set_version(g96, bar0, 1) && (bar0.peek(kUnitFuse2) & 1) == 0);
  CHECK(!nv50_pcie_set_version(g84, bar0, 2) && !nv50_pcie_set_version(g96, bar0, 3) && !nv50_pcie_set_version(g96, bar0, 0));
  CHECK(bar0.violations().empty());
}

}  // namespace

int main() {
  tables();
  family_test();
  per_chip();
  enable_bits();
  crystal();
  fuses();
  identify();
  msi();
  pcie();
  return nv50test::report("Nv50ChipTest");
}
