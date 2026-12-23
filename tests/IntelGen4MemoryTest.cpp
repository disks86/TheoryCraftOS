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

// The memory facts of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 4, 5.6, 7.2, 7.6, 9.1, 9.4, 9.5) and its PCI configuration
// space: GTT cache types per group, the stolen range and the reserved hole (every case of 5.6), the firmware's GTT mappings, every row of
// the swizzle table with 16-bit DRB reads, the Ironlake DISP_ARB_CTL bit, the XOR of 9.4 worked by hand, the kept PGTBL_CTL and the resume
// enable (with the 965 bit that does not stick), the state buffer's alignments and overflow, and the configuration space's narrow writes
// and the BAR probe.
#include <stdio.h>
#include "FakeIntelGen4Board.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4PciConfig.hpp"

using namespace hardware::intel_gen4;
using drivertest::IntelGen4Rig;
using drivertest::RegisterModel;
using hardware::intel_mem::CacheLevel;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kG965 = 0x29A2, kGm965 = 0x2A02, kG45 = 0x2E22, kGm45 = 0x2A42, kIlkD = 0x0042;

void test_cache_levels() {
  bool granted = true;
  CHECK(gtt_cache_level(Group::I965G, true, &granted) == CacheLevel::Uncached && !granted);
  CHECK(gtt_cache_level(Group::I965GM, true, &granted) == CacheLevel::Uncached && !granted);
  CHECK(gtt_cache_level(Group::G45, true, &granted) == CacheLevel::Cached && granted);
  CHECK(gtt_cache_level(Group::GM45, true, &granted) == CacheLevel::Cached && granted);
  CHECK(gtt_cache_level(Group::Ironlake, true, &granted) == CacheLevel::Cached && granted);
  CHECK(gtt_cache_level(Group::Ironlake, false, &granted) == CacheLevel::Uncached && !granted);
  // The library's encoding of those levels gives the type bits of 7.2: 0x6 for snooped, 0 otherwise.
  const hardware::intel_mem::IntelMemDevice g45 = drivertest::intel_gen4_device(kG45);
  hardware::intel_mem::GgttPage page;
  page.address = 0x912345000ull;   // above 4 GiB: bits 35:32 into 7:4
  page.cache = CacheLevel::Cached;
  uint64_t entry = 0;
  CHECK(hardware::intel_mem::ggtt_encode(g45, page, &entry) == MemStatus::Ok);
  CHECK(entry == (0x12345000u | 0x90u | 0x6u | 1u));
  CHECK(gtt_entry_address(static_cast<uint32_t>(entry)) == 0x912345000ull);
  page.cache = CacheLevel::Uncached;
  CHECK(hardware::intel_mem::ggtt_encode(g45, page, &entry) == MemStatus::Ok && entry == (0x12345000u | 0x90u | 1u));
}

void test_stolen() {
  drivertest::IntelGen4Board board(kG45);
  StolenRange range;
  CHECK(firmware_stolen_range(board.rig.device, board.bridge_space, board.gpu_space, &range) == MemStatus::Ok);
  CHECK(range.base == 0x7F000000u && range.bytes == (8u << 20));
  CHECK(range.contains(0x7F000000u) && range.contains(0x7F7FFFFFu) && !range.contains(0x7F800000u) && !range.contains(0x7EFFFFFFu));
  // A size code the table does not list (0xE), and a dead bridge.
  board.bridge.poke(0x50, uint64_t{0xE0} << 16);
  CHECK(firmware_stolen_range(board.rig.device, board.bridge_space, board.gpu_space, &range) == MemStatus::Invalid);
  board.bridge.set_dead(true);
  CHECK(firmware_stolen_range(board.rig.device, board.bridge_space, board.gpu_space, &range) == MemStatus::Dead);

  // 5.6: bit 0 and a nonzero "address 2" field.
  uint64_t hole = 0;
  CHECK(!decode_stolen_reserved(0, &hole));
  CHECK(!decode_stolen_reserved(0x7F600000u, &hole));                 // not enabled
  CHECK(!decode_stolen_reserved(0x7F600001u, &hole));                 // enabled but address 2 is 0
  CHECK(decode_stolen_reserved(0x00007F61u, &hole) && hole == 0x7F600000ull);
  CHECK(decode_stolen_reserved(0x7F807F61u, &hole) && hole == 0x7F600000ull);   // address 1 does not move the base

  // Ironlake: the hole comes out of the layout; G4X is the library's; a hole outside makes stolen memory unusable.
  IntelGen4Rig ilk(kIlkD);
  hardware::intel_mem::StolenLayout layout;
  layout.stolen_base = 0x7F000000;
  layout.stolen_bytes = 8u << 20;
  layout.stolen_usable = true;
  CHECK(apply_ironlake_stolen_hole(ilk.mmio, Group::Ironlake, &layout) == MemStatus::Ok && layout.reserved_bytes == 0);   // reads disabled
  ilk.regs.poke(0x10048, 0x7F61);
  CHECK(apply_ironlake_stolen_hole(ilk.mmio, Group::Ironlake, &layout) == MemStatus::Ok);
  CHECK(layout.reserved_base == 0x7F600000u && layout.reserved_bytes == (2u << 20) && layout.allocatable_bytes() == (6u << 20));
  ilk.regs.poke(0x10048, 0x9001);   // 0x90000000: not inside
  CHECK(apply_ironlake_stolen_hole(ilk.mmio, Group::Ironlake, &layout) == MemStatus::Ok && !layout.stolen_usable);
  IntelGen4Rig g45(kG45);
  g45.regs.poke(0x10048, 0x7F61);
  hardware::intel_mem::StolenLayout other = {};
  other.stolen_base = 0x7F000000;
  other.stolen_bytes = 8u << 20;
  CHECK(apply_ironlake_stolen_hole(g45.mmio, Group::G45, &other) == MemStatus::Ok && other.reserved_bytes == 0);
  CHECK(g45.regs.read_count(0x10048) == 0);
  ilk.regs.set_dead(true);
  CHECK(apply_ironlake_stolen_hole(ilk.mmio, Group::Ironlake, &layout) == MemStatus::Dead);
}

void test_firmware_mappings() {
  drivertest::IntelGen4Board board(kG45);
  hardware::driver::RegisterWindow gtt(board.rig.regs, board.layout.gtt_offset, 1u << 20);
  StolenRange stolen{drivertest::IntelGen4Board::kStolenBase, 8u << 20};
  uint64_t start = 1, bytes = 1;
  find_firmware_mappings(gtt, 4096, stolen, &start, &bytes);
  CHECK(start == 0 && bytes == 0);
  board.firmware_framebuffer(0x10000, 8);
  // An entry into stolen memory without the valid bit, and a valid one elsewhere, are not the firmware's.
  board.rig.regs.poke(board.layout.gtt_offset + 30 * 4, drivertest::IntelGen4Board::kStolenBase);
  board.rig.regs.poke(board.layout.gtt_offset + 31 * 4, 0x12345001u);
  find_firmware_mappings(gtt, 4096, stolen, &start, &bytes);
  CHECK(start == 0x10000 && bytes == 8 * 4096);
  // Only the first `entries` are looked at.
  find_firmware_mappings(gtt, 16, stolen, &start, &bytes);
  CHECK(start == 0 && bytes == 0);
}

void test_swizzle_detection() {
  SwizzleModes m;
  // Ironlake: always X 9,10 / Y 9, nothing read.
  {
    IntelGen4Rig r(kIlkD);
    CHECK(detect_swizzle(r.mmio, Group::Ironlake, false, &m) == MemStatus::Ok && m.x == Swizzle::Bit9_10 && m.y == Swizzle::Bit9);
    CHECK(r.regs.accesses().size() == 0);
  }
  // Desktop: C0DRB3 == C1DRB3 with 16-bit reads, else unknown.
  for (uint16_t id : {kG965, kG45}) {
    IntelGen4Rig r(id);
    r.regs.define(0x10206).width(2);   // the 16-bit rank boundaries
    r.regs.define(0x10606).width(2);
    r.regs.poke(0x10206, 0x40);
    r.regs.poke(0x10606, 0x40);
    const Group g = r.row.group;
    CHECK(detect_swizzle(r.mmio, g, false, &m) == MemStatus::Ok && m.x == Swizzle::Bit9_10 && m.y == Swizzle::Bit9);
    bool narrow = false;
    for (const auto& a : r.regs.accesses())
      if (a.offset == 0x10206) narrow = a.bytes == 2;
    CHECK(narrow);
    r.regs.poke(0x10606, 0x20);
    CHECK(detect_swizzle(r.mmio, g, false, &m) == MemStatus::Ok && m.x == Swizzle::Unknown && m.y == Swizzle::Unknown);
    r.regs.set_dead(true);
    CHECK(detect_swizzle(r.mmio, g, false, &m) == MemStatus::Dead);
  }
  // Mobile: every DCC row, and DCC2 bit 20.
  struct Row {
    uint32_t dcc;
    Swizzle x, y;
  };
  const Row rows[] = {
      {0x0, Swizzle::None, Swizzle::None},                           // single channel
      {0x1, Swizzle::None, Swizzle::None},                           // dual asymmetric
      {0x2 | (1u << 10), Swizzle::Bit9_10, Swizzle::Bit9},           // interleaved, XOR disabled
      {0x2, Swizzle::Bit9_10_11, Swizzle::Bit9_11},                  // interleaved, bit 9 clear
      {0x2 | (1u << 9), Swizzle::Bit9_10_17, Swizzle::Bit9_17},      // interleaved, XOR on bit 17
      {0x3, Swizzle::Unknown, Swizzle::Unknown},                     // a mode the table does not list
      {0xFFFFFFFFu, Swizzle::Unknown, Swizzle::Unknown},             // MCHBAR not readable
  };
  for (uint16_t id : {kGm965, kGm45}) {
    for (const Row& row : rows) {
      IntelGen4Rig r(id);
      r.regs.poke(0x10200, row.dcc);
      r.regs.poke(0x10204, 1u << 20);
      CHECK(detect_swizzle(r.mmio, r.row.group, true, &m) == MemStatus::Ok && m.x == row.x && m.y == row.y);
    }
    IntelGen4Rig r(id);
    r.regs.poke(0x10200, 0x2 | (1u << 10));
    r.regs.poke(0x10204, 0);   // L-shaped memory: unknown whatever DCC said
    CHECK(detect_swizzle(r.mmio, r.row.group, true, &m) == MemStatus::Ok && m.x == Swizzle::Unknown && m.y == Swizzle::Unknown);
  }
  CHECK(swizzle_needs_pinning({Swizzle::Unknown, Swizzle::Unknown}));
  CHECK(swizzle_needs_pinning({Swizzle::Bit9_10_17, Swizzle::Bit9_17}));
  CHECK(!swizzle_needs_pinning({Swizzle::Bit9_10_11, Swizzle::Bit9_11}));
  CHECK(!swizzle_needs_pinning({Swizzle::None, Swizzle::None}));
}

void test_swizzle_bit_and_offsets() {
  IntelGen4Rig ilk(kIlkD);
  ilk.regs.poke(0x45000, 1u << 15);   // DISP_FBC_WM_DIS left by the display: kept
  CHECK(program_swizzle_bit(ilk.mmio, Group::Ironlake) == MemStatus::Ok);
  CHECK(ilk.regs.peek(0x45000) == ((1u << 15) | (1u << 13)));
  const size_t writes = ilk.regs.writes_to(0x45000).size();
  CHECK(program_swizzle_bit(ilk.mmio, Group::Ironlake) == MemStatus::Ok && ilk.regs.writes_to(0x45000).size() == writes);   // set already
  ilk.regs.set_dead(true);
  CHECK(program_swizzle_bit(ilk.mmio, Group::Ironlake) == MemStatus::Dead);
  IntelGen4Rig g45(kG45);
  CHECK(program_swizzle_bit(g45.mmio, Group::G45) == MemStatus::Ok && g45.regs.accesses().empty());

  // 9.4 by hand: bit 6 flips with the XOR of the listed bits.
  CHECK(swizzle_offset(Swizzle::None, 0x240, 0) == 0x240);
  CHECK(swizzle_offset(Swizzle::Unknown, 0x240, 0) == 0x240);
  CHECK(swizzle_offset(Swizzle::Bit9, 0x200, 0) == 0x240);
  CHECK(swizzle_offset(Swizzle::Bit9, 0x240, 0) == 0x200);
  CHECK(swizzle_offset(Swizzle::Bit9_10, 0x600, 0) == 0x600);          // 9 and 10 cancel
  CHECK(swizzle_offset(Swizzle::Bit9_10, 0x400, 0) == 0x440);
  CHECK(swizzle_offset(Swizzle::Bit9_11, 0x800, 0) == 0x840);
  CHECK(swizzle_offset(Swizzle::Bit9_10_11, 0xE00, 0) == 0xE40);        // three set: odd
  CHECK(swizzle_offset(Swizzle::Bit9_17, 0x000, 0x20000) == 0x040);     // physical bit 17
  CHECK(swizzle_offset(Swizzle::Bit9_17, 0x200, 0x20000) == 0x200);
  CHECK(swizzle_offset(Swizzle::Bit9_10_17, 0x400, 0x20000) == 0x400);
  CHECK(swizzle_offset(Swizzle::Bit9_10_17, 0x1013, 0) == 0x1013);      // bits 9, 10 clear, other bits untouched
}

void test_pgtbl() {
  CHECK(kept_pgtbl_ctl(Group::I965G, 0x7E000004u) == 0x7E000005u);
  CHECK(kept_pgtbl_ctl(Group::I965GM, 0x7E000005u) == 0x7E000005u);
  CHECK(kept_pgtbl_ctl(Group::G45, 0x00000007u) == 0x00000006u);
  CHECK(kept_pgtbl_ctl(Group::Ironlake, 0x00000006u) == 0x00000006u);
  // 7.6 step 1, exact order.
  IntelGen4Rig r(kG965);
  CHECK(resume_gtt_enable(r.mmio, Group::I965G, 0x7E000005u) == MemStatus::Ok);
  CHECK(r.regs.wrote_exactly({{0x2170, 0}, {0x2020, 0x7E000005u}, {0x2170, 0}}));
  CHECK(r.regs.read_count(0x2020) == 1);
  // The enable bit does not stick: the resume fails; dead device.
  IntelGen4Rig s(kGm965);
  s.regs.define(0x2020).on_write([&](uint64_t v) { s.regs.poke(0x2020, v & ~uint64_t{1}); });
  CHECK(resume_gtt_enable(s.mmio, Group::I965GM, 0x7E000005u) == MemStatus::Invalid);
  IntelGen4Rig d(kG965);
  d.regs.set_dead(true);
  CHECK(resume_gtt_enable(d.mmio, Group::I965G, 0x7E000005u) == MemStatus::Dead);
  // G4X: no read-back.
  IntelGen4Rig g(kG45);
  CHECK(resume_gtt_enable(g.mmio, Group::G45, 0x6u) == MemStatus::Ok && g.regs.read_count(0x2020) == 0);
  CHECK(g.regs.wrote_exactly({{0x2170, 0}, {0x2020, 0x6u}, {0x2170, 0}}));
}

void test_state_buffer() {
  CHECK(state_alignment(StateKind::UnitState) == 32 && state_alignment(StateKind::ColorCalcState) == 64 &&
        state_alignment(StateKind::SurfaceState) == 32 && state_alignment(StateKind::BindingTable) == 32 &&
        state_alignment(StateKind::SamplerState) == 32 && state_alignment(StateKind::BorderColor) == 32 &&
        state_alignment(StateKind::ConstantBuffer) == 64 && state_alignment(StateKind::Viewport) == 32);
  alignas(64) static uint8_t memory[256];
  for (uint8_t& b : memory) b = 0xAA;
  IntelGen4StateBuffer buffer;
  uint32_t offset = 0;
  ArrayView<uint8_t> view;
  CHECK(buffer.allocate(StateKind::UnitState, 4, &offset, &view) == MemStatus::BadArgument);   // before init
  CHECK(buffer.init(ArrayView<uint8_t>(memory, 256), 0x10020) == MemStatus::BadArgument);       // base not 64-byte aligned
  CHECK(buffer.init(ArrayView<uint8_t>(memory, 256), 0x10040) == MemStatus::Ok);
  CHECK(buffer.allocate(StateKind::UnitState, 20, &offset, &view) == MemStatus::Ok && offset == 0 && view.size() == 20 && view[19] == 0);
  CHECK(buffer.allocate(StateKind::ColorCalcState, 8, &offset, &view) == MemStatus::Ok && offset == 64);
  CHECK(buffer.allocate(StateKind::SamplerState, 16, &offset, &view) == MemStatus::Ok && offset == 96);
  CHECK(buffer.allocate(StateKind::ConstantBuffer, 64, &offset, &view) == MemStatus::Ok && offset == 128);
  CHECK(buffer.allocate(StateKind::Viewport, 64, &offset, &view) == MemStatus::Ok && offset == 192 && buffer.used() == 256);
  CHECK(buffer.allocate(StateKind::Viewport, 1, &offset, &view) == MemStatus::NoSpace && view.size() == 0);
  CHECK(buffer.allocate(StateKind::Viewport, 0, &offset, &view) == MemStatus::BadArgument);
  CHECK(memory[200] == 0 && buffer.gpu_base() == 0x10040);
  buffer.reset();
  CHECK(buffer.allocate(StateKind::UnitState, 0xFFFFFFFFu, &offset, &view) == MemStatus::NoSpace);   // no wrap
  CHECK(buffer.allocate(StateKind::BorderColor, 256, &offset, &view) == MemStatus::Ok && offset == 0);
}

void test_config_space() {
  RegisterModel bridge("bridge", 256), gpu("gpu", 256);
  drivertest::IntelGen4FakePciBus pci(bridge, gpu);
  IntelGen4PciConfigSpace cfg(pci, {0, 2, 0});
  gpu.poke(0x04, 0xFFFF0007u);   // status all set (write-one-to-clear), command 7
  gpu.poke(0x60, 0x00060000u);   // MSAC 6
  gpu.poke(0xC0, 0x44332211u);
  CHECK(cfg.read16(0x04) == 0x0007 && cfg.read16(0x06) == 0xFFFF && cfg.read8(0x62) == 0x06 && cfg.read8(0xC1) == 0x22);
  CHECK(cfg.read32(0xC0) == 0x44332211u && cfg.read64(0xC0) == 0x44332211u);
  cfg.write16(0x04, 0x0006);
  CHECK(gpu.writes_to(0x04).back() == 0x00000006u);   // the status half written as zeros
  cfg.write8(0xC0, 0x0D);
  CHECK(gpu.writes_to(0xC0).back() == 0x4433220Du);
  cfg.write8(0xC3, 0x00);
  CHECK(gpu.peek(0xC0) == 0x0033220Du);
  // Out of range or misaligned: all-ones and dropped.
  CHECK(cfg.read32(0xFE) == 0xFFFFFFFFu && cfg.read16(0x101) == 0xFFFF && cfg.read32(0x100) == 0xFFFFFFFFu);
  const size_t before = gpu.writes().size();
  cfg.write32(0x102, 1);
  cfg.write8(0x100, 1);
  CHECK(gpu.writes().size() == before && cfg.length() == 256);

  // BAR probe: a 64-bit prefetchable 128 MiB BAR, then a 32-bit one, an I/O BAR, nothing decoded, and a dead device.
  drivertest::IntelGen4Board board(kG45);
  PciMemoryBar bar;
  board.gpu.poke(0x04, 0x0007);
  CHECK(probe_memory_bar(board.gpu_space, 0x18, &bar));
  CHECK(bar.base == drivertest::IntelGen4Board::kBar2Base && bar.bytes == (128u << 20) && bar.is64 && bar.prefetchable);
  CHECK(probe_memory_bar(board.gpu_space, 0x10, &bar) && bar.bytes == (4u << 20) && !bar.prefetchable);
  CHECK(board.gpu.peek(0x10) == (drivertest::IntelGen4Board::kBar0Base | 0x4u) && board.gpu.peek(0x14) == 0);   // put back
  // Memory decoding was off while the ones were written, and is back on.
  const auto commands = board.gpu.writes_to(0x04);
  CHECK(commands.size() >= 2 && (commands[commands.size() - 2] & kPciCommandMemory) == 0 && (commands.back() & 0xFFFF) == 0x0007);
  board.gpu.poke(0x20, 0xE001);   // I/O
  CHECK(!probe_memory_bar(board.gpu_space, 0x20, &bar));
  board.gpu.define(0x24).on_write([&](uint64_t) { board.gpu.poke(0x24, 0); });   // a 32-bit BAR that keeps 0: decodes nothing
  board.gpu.poke(0x24, 0);
  CHECK(!probe_memory_bar(board.gpu_space, 0x24, &bar));
  board.gpu.define(0x24).on_write([&](uint64_t v) { board.gpu.poke(0x24, v == 0xFFFFFFFFu ? 0xFFF00000u : v); });
  board.gpu.poke(0x24, 0xC0000000u);
  CHECK(probe_memory_bar(board.gpu_space, 0x24, &bar) && bar.bytes == (1u << 20) && !bar.is64 && bar.base == 0xC0000000u);
  CHECK(!probe_memory_bar(board.gpu_space, 0x0C, &bar) && !probe_memory_bar(board.gpu_space, 0x22, &bar));
  board.gpu.set_dead(true);
  CHECK(!probe_memory_bar(board.gpu_space, 0x10, &bar));
}

}  // namespace

int main() {
  test_cache_levels();
  test_stolen();
  test_firmware_mappings();
  test_swizzle_detection();
  test_swizzle_bit_and_offsets();
  test_pgtbl();
  test_state_buffer();
  test_config_space();
  if (g_failed != 0) {
    printf("IntelGen4MemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4MemoryTest: all passed\n");
  return 0;
}
