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

// Identification, configuration-space access and BAR sizing of the Gen3 unit (docs/Hardware/Intel/Gen3.md sections 1, 4.1, 5.1, 9.3,
// 16), and the generated command tables (Gen3.Commands.md, Gen3.Gen2Commands.md).
#include <stdio.h>
#include "FakeIntelGen3Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gen2Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_gen3;
using drivertest::FakeIntelGen3Pci;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Chip chip_of(uint16_t id) {
  Chip c;
  if (!identify(id, &c)) printf("no chip %04x\n", id);
  return c;
}

void test_device_table() {
  CHECK(chip_ids().size() == 16);
  struct Row { uint16_t id; ChipClass c; uint8_t gen; bool mobile; };
  const Row rows[] = {
      {0x3577, ChipClass::I830, 2, true},  {0x2562, ChipClass::I845, 2, false}, {0x3582, ChipClass::I85x, 2, true},
      {0x358e, ChipClass::I85x, 2, true},  {0x2572, ChipClass::I865, 2, false}, {0x2582, ChipClass::I915, 3, false},
      {0x258a, ChipClass::I915, 3, false}, {0x2592, ChipClass::I915, 3, true},  {0x2772, ChipClass::I945, 3, false},
      {0x27a2, ChipClass::I945, 3, true},  {0x27ae, ChipClass::I945, 3, true},  {0x29c2, ChipClass::G33, 3, false},
      {0x29b2, ChipClass::G33, 3, false},  {0x29d2, ChipClass::G33, 3, false},  {0xa001, ChipClass::Pineview, 3, false},
      {0xa011, ChipClass::Pineview, 3, true},
  };
  for (const Row& r : rows) {
    Chip c;
    CHECK(identify(r.id, &c));
    CHECK(c.id.chip_class == r.c);
    CHECK(c.gen == r.gen);
    CHECK(c.id.mobile == r.mobile);
  }
  Chip c;
  CHECK(!identify(0x2a02, &c));   // GM965 is Gen4, not in this document
  CHECK(!identify(0x0000, &c));
  CHECK(!identify(0xffff, &c));
  CHECK(find_chip(0x1234) == nullptr);
}

void test_bridge_ids() {
  CHECK(bridge_matches(chip_of(0x258a), 0x2588));
  CHECK(!bridge_matches(chip_of(0x258a), 0x2580));
  CHECK(bridge_matches(chip_of(0x27ae), 0x27ac));
  CHECK(bridge_matches(chip_of(0x29c2), 0x29c0));
  CHECK(bridge_matches(chip_of(0x29b2), 0x29b0));
  CHECK(bridge_matches(chip_of(0x29d2), 0x29d0));
  CHECK(bridge_matches(chip_of(0xa001), 0xa000));
  CHECK(bridge_matches(chip_of(0xa011), 0xa010));
  CHECK(!bridge_matches(chip_of(0xa011), 0xa000));
  CHECK(bridge_matches(chip_of(0x2582), 0x1234));   // no bridge listed: anything confirms
}

void test_features() {
  const Chip i830 = chip_of(0x3577), i845 = chip_of(0x2562), i85x = chip_of(0x3582), i865 = chip_of(0x2572);
  const Chip i915g = chip_of(0x2582), i915gm = chip_of(0x2592), e7221 = chip_of(0x258a), i945g = chip_of(0x2772), i945gm = chip_of(0x27a2);
  const Chip i945gme = chip_of(0x27ae), g33 = chip_of(0x29c2), pnv = chip_of(0xa011);
  // Fences (5.1): 8 on Gen2 and 915, 16 on 945, G33, Pineview.
  CHECK(i830.fence_count() == 8 && i865.fence_count() == 8 && i915g.fence_count() == 8 && i915gm.fence_count() == 8);
  CHECK(i945g.fence_count() == 16 && g33.fence_count() == 16 && pnv.fence_count() == 16);
  // Y tile width (9.3).
  CHECK(i915g.y_tile_width() == 512 && e7221.y_tile_width() == 512 && i945g.y_tile_width() == 128 && i830.y_tile_width() == 128);
  // Status page (9.6).
  CHECK(i830.physical_status_page() && i945gm.physical_status_page() && !g33.physical_status_page() && !pnv.physical_status_page());
  CHECK(g33.dma_address_bits() == 36 && i945g.dma_address_bits() == 32 && i830.dma_address_bits() == 32);
  CHECK(!i865.has_gdrst() && i915g.has_gdrst() && pnv.has_gdrst());
  CHECK(!i945g.gdrst_self_clearing() && g33.gdrst_self_clearing() && pnv.gdrst_self_clearing());
  CHECK(!i915g.class945() && !i915gm.class945() && i945g.class945() && g33.class945() && pnv.class945() && !i865.class945());
  CHECK(i945g.has_mpeg_mc() && !i915g.has_mpeg_mc() && !i830.has_mpeg_mc());
  CHECK(i915g.pgtbl_enable_bit() && i830.pgtbl_enable_bit() && !g33.pgtbl_enable_bit());
  // FBC spurious page-table errors (14.1, 16).
  CHECK(i85x.fbc_spurious_page_table_errors() && i865.fbc_spurious_page_table_errors() && i915gm.fbc_spurious_page_table_errors());
  CHECK(i945gm.fbc_spurious_page_table_errors() && i945gme.fbc_spurious_page_table_errors());
  CHECK(!i915g.fbc_spurious_page_table_errors() && !i945g.fbc_spurious_page_table_errors() && !i830.fbc_spurious_page_table_errors());
  CHECK(!g33.fbc_spurious_page_table_errors() && !pnv.fbc_spurious_page_table_errors());
  // GGTT not coherent (9.2): all Gen2 and the 915G.
  CHECK(i830.ggtt_not_coherent() && i865.ggtt_not_coherent() && i915g.ggtt_not_coherent());
  CHECK(!i915gm.ggtt_not_coherent() && !i945g.ggtt_not_coherent() && !g33.ggtt_not_coherent() && !pnv.ggtt_not_coherent());
  // Quirks (16).
  CHECK(i830.tlb_workaround() && i845.tlb_workaround() && !i85x.tlb_workaround() && !i915g.tlb_workaround());
  CHECK(i830.ring_tail_short() && i845.ring_tail_short() && !i865.ring_tail_short());
  CHECK(i865.batch_single_page() && !i85x.batch_single_page());
  CHECK(i85x.cannot_render_y() && chip_of(0x358e).cannot_render_y() && !i865.cannot_render_y());
  CHECK(i915g.mchbar_through_deven() && i915gm.mchbar_through_deven() && !i945g.mchbar_through_deven());
  CHECK(i830.tile_bytes() == 2048 && i915g.tile_bytes() == 4096);
  CHECK(i830.min_fence_bytes() == 512 * 1024 && i915g.min_fence_bytes() == 1024 * 1024);
}

void test_bars_and_unused_rings() {
  const Chip i830 = chip_of(0x3577), i85x = chip_of(0x3582), i945 = chip_of(0x2772);
  const BarLayout g2 = i85x.bars();
  CHECK(g2.registers == 1 && g2.aperture == 0 && g2.gtt == -1 && g2.gtt_offset == 0x10000);
  const BarLayout g3 = i945.bars();
  CHECK(g3.registers == 0 && g3.aperture == 2 && g3.gtt == 3 && g3.register_bytes == 512 * 1024);
  uint32_t bases[kMaxUnusedRings] = {};
  CHECK(i830.unused_rings(bases) == 5);
  CHECK(bases[0] == 0x2010 && bases[1] == 0x20d0 && bases[2] == 0x20e0 && bases[3] == 0x20f0 && bases[4] == 0x2100);
  CHECK(i85x.unused_rings(bases) == 2);
  CHECK(bases[0] == 0x20d0 && bases[1] == 0x20e0);
  CHECK(i945.unused_rings(bases) == 2);
  CHECK(bases[0] == 0x2010 && bases[1] == 0x2020);
}

void test_mem_device_mapping() {
  using hardware::intel_mem::Platform;
  CHECK(chip_of(0x3577).mem_device().platform == Platform::I830);
  CHECK(chip_of(0x2562).mem_device().platform == Platform::I845G);
  CHECK(chip_of(0x358e).mem_device().platform == Platform::I85x);
  CHECK(chip_of(0x2572).mem_device().platform == Platform::I865G);
  CHECK(chip_of(0x2582).mem_device().platform == Platform::I915G);
  CHECK(chip_of(0x258a).mem_device().platform == Platform::I915G);
  CHECK(chip_of(0x2592).mem_device().platform == Platform::I915GM);
  CHECK(chip_of(0x27ae).mem_device().platform == Platform::I945GM);
  CHECK(chip_of(0x29d2).mem_device().platform == Platform::G33);
  CHECK(chip_of(0xa001).mem_device().platform == Platform::Pineview);
  CHECK(chip_of(0xa011).mem_device().mobile);
}

void test_generated_tables() {
  // A few rows of each part of the companions, by value.
  CHECK(mesa::k3dstateAaCmd == 0x66000000);
  CHECK(mesa::kPrim3dInline == 0x7f000000);
  CHECK(mesa::kA0Mov == 0x02000000);
  CHECK(mi::kMiFlush == 0x02000000);
  CHECK(ring::kRingValid == 1 && ring::kRingWait == 0x800 && ring::kHeadAddr == 0x001ffffc);
  CHECK(mesa::kGeneratedCount > 500 && mi::kGeneratedCount > 50 && ring::kGeneratedCount == 17);
  CHECK(uxa::kGeneratedCount > 500 && xvmc::kGeneratedCount > 100);
}

void test_masked_and_fences() {
  CHECK(reg::masked_set(1u << 8) == 0x01000100u);
  CHECK(reg::masked_clear(1u << 8) == 0x01000000u);
  CHECK(reg::fence(0) == 0x2000 && reg::fence(7) == 0x201c && reg::fence(8) == 0x3000 && reg::fence(15) == 0x301c);
}

// --- configuration space through IPciBus

void test_pci_config_widths() {
  FakeIntelGen3Pci bus;
  FakeIntelGen3Pci::Function& f = bus.add(0, 0, 0x8086, 0x2770, 0x06);
  FakeIntelGen3Pci::set32(f, 0x50, 0x12345678);
  IntelGen3PciConfig config(bus, {0, 0, 0});
  CHECK(config.read32(0x00) == 0x27708086);
  CHECK(config.read16(0x02) == 0x2770);
  CHECK(config.read8(0x53) == 0x12);
  CHECK(config.read16(0x52) == 0x1234);
  CHECK(config.read8(0x51) == 0x56);
  config.write16(0x52, 0xabcd);
  CHECK(FakeIntelGen3Pci::get32(bus.functions[0], 0x50) == 0xabcd5678);
  config.write8(0x50, 0x11);
  CHECK(FakeIntelGen3Pci::get32(bus.functions[0], 0x50) == 0xabcd5611);
  // 64-bit access: two dwords, low first.
  FakeIntelGen3Pci::set32(bus.functions[0], 0x70, 0x1000);
  FakeIntelGen3Pci::set32(bus.functions[0], 0x74, 0x2);
  CHECK(config.read64(0x70) == 0x200001000ull);
  // Out of range and misaligned: all-ones reads, dropped writes.
  const size_t writes = bus.log.size();
  CHECK(config.read32(0x100) == 0xFFFFFFFFu);
  CHECK(config.read16(0x51) == 0xFFFF);
  config.write32(0xfe, 1);
  config.write32(0x101, 1);
  CHECK(bus.log.size() == writes);
  // A function that is not there.
  IntelGen3PciConfig missing(bus, {0, 5, 0});
  CHECK(missing.read32(0) == 0xFFFFFFFFu);
  IntelGen3PciConfig none;
  CHECK(!none.valid() && none.read8(0) == 0xFF);
}

void test_bar_sizing() {
  FakeIntelGen3Pci bus;
  FakeIntelGen3Pci::Function& f = bus.add(2, 0, 0x8086, 0x2772);
  FakeIntelGen3Pci::memory_bar(f, 0, 0xfeb00000, 512 * 1024);
  FakeIntelGen3Pci::io_bar(f, 1, 0xec00);
  FakeIntelGen3Pci::memory_bar(f, 2, 0xd0000000, 256ull << 20);
  FakeIntelGen3Pci::memory_bar(f, 3, 0xfea80000, 256 * 1024);
  FakeIntelGen3Pci::memory_bar(f, 4, 0x4'0000'0000ull, 1ull << 30, true);
  FakeIntelGen3Pci::set32(f, 4, 0x00000007);   // command: I/O, memory, bus master
  IntelGen3PciConfig config(bus, {0, 2, 0});
  uint64_t size = 0;
  CHECK(pci_memory_bar_size(config, 0, &size) && size == 512 * 1024);
  CHECK(pci_memory_bar_size(config, 2, &size) && size == 256ull << 20);
  CHECK(pci_memory_bar_size(config, 3, &size) && size == 256 * 1024);
  CHECK(pci_memory_bar_size(config, 4, &size) && size == 1ull << 30);
  CHECK(!pci_memory_bar_size(config, 1, &size) && size == 0);   // I/O
  CHECK(!pci_memory_bar_size(config, 6, &size));
  // Restored afterwards, and memory decode was off while all-ones were in the BAR.
  CHECK(FakeIntelGen3Pci::get32(bus.functions[0], 0x18) == 0xd0000000);
  CHECK(FakeIntelGen3Pci::get32(bus.functions[0], 0x20) == 0x4 && FakeIntelGen3Pci::get32(bus.functions[0], 0x24) == 0x4);
  CHECK((FakeIntelGen3Pci::get32(bus.functions[0], 4) & 0xFFFF) == 7);
  bool decode_off_during_sizing = true, saw_sizing = false;
  uint32_t command = 7;
  for (const auto& w : bus.log) {
    if (w.offset == 4) command = w.value & 0xFFFF;
    if (w.offset >= 0x10 && w.offset < 0x28 && w.value == 0xFFFFFFFFu) {
      saw_sizing = true;
      decode_off_during_sizing &= (command & 2u) == 0;
    }
  }
  CHECK(saw_sizing && decode_off_during_sizing);
  // An unimplemented BAR and a missing device.
  CHECK(!pci_memory_bar_size(config, 5, &size));
  bus.functions[0].present = false;
  CHECK(!pci_memory_bar_size(config, 0, &size));
}

void test_bar_sizing_on_dead_model() {
  RegisterModel config("config", 256);
  config.set_dead(true);
  uint64_t size = 1;
  CHECK(!pci_memory_bar_size(config, 0, &size) && size == 0);
  CHECK(config.write_count() == 0);
}

}  // namespace

int main() {
  test_device_table();
  test_bridge_ids();
  test_features();
  test_bars_and_unused_rings();
  test_mem_device_mapping();
  test_generated_tables();
  test_masked_and_fences();
  test_pci_config_widths();
  test_bar_sizing();
  test_bar_sizing_on_dead_model();
  if (g_failed) {
    printf("IntelGen3ChipTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3ChipTest: all checks passed\n");
  return 0;
}
