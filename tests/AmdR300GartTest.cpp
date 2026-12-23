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

// The GART forms of R300-R500 and RS4xx-RS7xx (AMD/R300/AmdR300Gart) against docs/Hardware/AMD/R300.md 9.3-9.5: entry encodings,
// table stores, enable/disable sequences of the PCI, PCIE, chipset and RS600 forms, the TLB flushes (one that never finishes), the
// RadeonKmsCore shadow bound to this hardware half, and the PCIE link-width change.
#include <stdint.h>
#include <initializer_list>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Gart.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
namespace gart_flag = hardware::amd_radeon::gart_flag;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id, bool pcie = true) {
  BusFacts bus;
  bus.pcie_capability = pcie;
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, bus, &chip)) CHECK(false);
  return chip;
}

FakeMc fake_mc(const AmdR300Chip& chip) {
  switch (chip.mc_space()) {
    case McSpace::R420: return FakeMc::R420;
    case McSpace::Rv515: return FakeMc::Rv515;
    case McSpace::Rs600: return FakeMc::Rs600;
    case McSpace::Rs400: return FakeMc::Rs400;
    case McSpace::Rs690: return FakeMc::Rs690;
    case McSpace::Mmio: return FakeMc::None;
  }
  return FakeMc::None;
}

struct Rig {
  explicit Rig(uint16_t id, bool pcie = true)
      : chip(make(id, pcie)), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time) {
    model.poke(0x00E0, 1u << 16);
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
};

AddressLayout layout_of(uint64_t vram_start, uint64_t gtt_start, uint64_t gtt_size) {
  AddressLayout layout;
  layout.vram_start = vram_start, layout.vram_end = vram_start + 128 * kMiB - 1;
  layout.gtt_start = gtt_start, layout.gtt_size = gtt_size, layout.gtt_end = gtt_start + gtt_size - 1;
  return layout;
}

constexpr uint32_t kRw = gart_flag::kValid | gart_flag::kReadable | gart_flag::kWritable;

void test_encoding() {
  alignas(8) static uint8_t table[64 * 1024];
  const AddressLayout layout = layout_of(0, 0x10000000, 32 * kMiB);
  Rig rig(0x7140);
  AmdR300Gart pcie(rig.access, GartKind::Pcie, ByteView(table, sizeof(table)), 0x100000, layout);
  CHECK(pcie.valid() && pcie.entry_count() == 8192);
  CHECK(pcie.encode(0x1234567000ull, kRw) == 0x1234567Du);
  CHECK(pcie.encode(0x1234567000ull, kRw | gart_flag::kSnooped) == 0x1234567Cu);
  CHECK(pcie.encode(0x1234567000ull, gart_flag::kValid | gart_flag::kReadable) == 0x12345679u);
  AmdR300Gart chipset(rig.access, GartKind::Chipset, ByteView(table, sizeof(table)), 0x100000, layout);
  CHECK(chipset.encode(0x1234567000ull, kRw) == 0x3456712Du);
  AmdR300Gart rs600(rig.access, GartKind::Rs600, ByteView(table, sizeof(table)), 0x100000, layout);
  CHECK(rs600.entry_count() == 8192);
  CHECK(rs600.encode(0x123456000ull, kRw | gart_flag::kSnooped) == 0x123456067ull);
  CHECK(rs600.encode(0x123456000ull, gart_flag::kReadable) == 0x123456022ull);   // bit 1 always, bit 0 only for a mapped page
  AmdR300Gart pci(rig.access, GartKind::Pci, ByteView(table, sizeof(table)), 0x100000, layout);
  CHECK(pci.encode(0x89ABC000ull, kRw) == 0x89ABC000u);

  // Stores: little-endian, one entry each, nothing outside the table.
  memset(table, 0, sizeof(table));
  pcie.write_entry(1, 0x1234567D);
  CHECK(table[4] == 0x7D && table[5] == 0x56 && table[6] == 0x34 && table[7] == 0x12 && table[3] == 0 && table[8] == 0);
  CHECK(pcie.read_entry(1) == 0x1234567D);
  pcie.write_entry(8192, 1);   // past the end: ignored
  CHECK(pcie.read_entry(8192) == 0);
  rs600.write_entry(2, 0x123456067ull);
  CHECK(table[16] == 0x67 && table[20] == 0x01 && rs600.read_entry(2) == 0x123456067ull);

  // A table too small, misaligned, or a window that is no whole number of pages: not valid, enable refused, nothing stored.
  AmdR300Gart small(rig.access, GartKind::Pcie, ByteView(table, 1024), 0x100000, layout);
  CHECK(!small.valid() && small.enable() == Wait::Timeout && small.entry_count() == 0);
  AmdR300Gart odd(rig.access, GartKind::Rs600, ByteView(table + 4, 4096), 0x100000, layout_of(0, 0x10000000, 2 * 1024 * 1024));
  CHECK(!odd.valid());
  AmdR300Gart ragged(rig.access, GartKind::Pci, ByteView(table, sizeof(table)), 0x100000, layout_of(0, 0x10000000, 4096 * 3 + 100));
  CHECK(!ragged.valid());
  CHECK(gart_table_bytes(GartKind::Rs600, 512 * kMiB) == 1024 * 1024 && gart_table_bytes(GartKind::Pci, 512 * kMiB) == 512 * 1024);
  CHECK(gart_table_bytes(GartKind::Agp, 512 * kMiB) == 0 && gart_table_in_vram(GartKind::Pcie) && !gart_table_in_vram(GartKind::Chipset));
}

void test_pci() {
  alignas(8) static uint8_t table[8 * 1024];
  Rig rig(0x4E44, false);
  AmdR300Gart gart(rig.access, GartKind::Pci, ByteView(table, sizeof(table)), 0x00ABC000, layout_of(0xE0000000, 0xC0000000, 8 * kMiB));
  CHECK(gart.enable() == Wait::Ok && gart.enabled());
  CHECK(rig.model.wrote_in_order({{0x01D0, 2}, {0x01DC, 0xC0000000u}, {0x01E0, 0xC07FFFFFu}, {0x01D8, 0x00ABC000u}, {0x01D0, 3}}));
  gart.flush_tlb();   // no TLB: nothing
  CHECK(rig.model.peek(0x01D0) == 3);
  gart.disable();
  CHECK(rig.model.peek(0x01D0) == 2 && rig.model.peek(0x01DC) == 0 && rig.model.peek(0x01E0) == 0 && !gart.enabled());
}

void test_pcie() {
  alignas(8) static uint8_t table[8 * 1024];
  Rig rig(0x7140);
  rig.spaces.set_pcie(0x10, 0x8);   // whatever the BIOS left: step 1 overwrites it
  AmdR300Gart gart(rig.access, GartKind::Pcie, ByteView(table, sizeof(table)), 0x0FF00000, layout_of(0, 0x10000000, 8 * kMiB));
  CHECK(gart.enable() == Wait::Ok);
  CHECK(rig.spaces.pcie(0x14) == 0x10000000u && rig.spaces.pcie(0x16) == 0x107FF000u && rig.spaces.pcie(0x15) == 0 && rig.spaces.pcie(0x17) == 0);
  CHECK(rig.spaces.pcie(0x13) == 0x0FF00000u && rig.spaces.pcie(0x11) == 0 && rig.spaces.pcie(0x18) == 0);
  CHECK(rig.spaces.pcie(0x10) == 0x7);
  const std::vector<uint32_t> cntl = rig.spaces.pcie_writes_to(0x10);
  CHECK(cntl == (std::vector<uint32_t>{0x6, 0x7, 0x107, 0x7, 0x107, 0x7}));   // enable, then the TLB flush twice
  rig.spaces.clear_logs();
  gart.flush_tlb();
  CHECK(rig.spaces.pcie_writes_to(0x10) == (std::vector<uint32_t>{0x107, 0x7, 0x107, 0x7}));
  gart.disable();
  CHECK(rig.spaces.pcie(0x10) == 0x6 && rig.spaces.pcie(0x14) == 0 && rig.spaces.pcie(0x16) == 0);
  CHECK(rig.spaces.protocol_errors() == 0);
}

void test_chipset() {
  alignas(8) static uint8_t table[64 * 1024];   // 64 MiB of window at 4 bytes a page
  {
    Rig rig(0x791E);   // RS690: AGP base in MC 0x102/0x103, window in MC 0x101, BUS_CNTL bit 14
    rig.model.poke(0x0030, (1u << 14) | (1u << 6));
    rig.spaces.on_mc_read([](uint32_t reg, uint32_t value) { return reg == 0x2E ? value & ~1u : value; });   // invalidate finishes
    AmdR300Gart gart(rig.access, GartKind::Chipset, ByteView(table, sizeof(table)), 0x12'3456'7000ull, layout_of(0x78000000, 0x80000000, 32 * kMiB));
    CHECK(gart.enable() == Wait::Ok && !gart.flush_timed_out());
    CHECK((rig.spaces.mc(0x3A) & 2) != 0 && rig.spaces.mc(0x102) == 0xFFFFFFFFu && rig.spaces.mc(0x103) == 0);
    CHECK(rig.spaces.mc(0x101) == 0x81FF8000u);
    CHECK(rig.model.peek(0x0030) == (1u << 6));
    CHECK(rig.spaces.mc(0x2C) == (0x34567000u | (0x12u << 4)));
    CHECK(rig.spaces.mc(0x2B) == ((1u << 18) | (1u << 25) | (1u << 30)) && rig.spaces.mc(0x39) == ((1u << 22) | (1u << 24)));
    CHECK(rig.spaces.mc(0x18) == ((1u << 12) | (1u << 14)) && rig.spaces.mc(0x38) == 1);
    CHECK(rig.spaces.mc_writes_to(0x2E) == (std::vector<uint32_t>{1, 0}));
    gart.disable();
    CHECK(rig.spaces.mc(0x38) == 0 && (rig.spaces.mc(0x3A) & 2) != 0);
    CHECK(rig.spaces.protocol_errors() == 0);
  }
  {
    Rig rig(0x5A41);   // RS400: AGP base and window in MMIO, BUS_CNTL bit 6, 64 MiB window (code 1)
    rig.model.poke(0x0030, 1u << 6);
    rig.spaces.on_mc_read([](uint32_t reg, uint32_t value) { return reg == 0x2E ? value & ~1u : value; });
    AmdR300Gart gart(rig.access, GartKind::Chipset, ByteView(table, sizeof(table)), 0x00ABC000, layout_of(0x30000000, 0x40000000, 64 * kMiB));
    CHECK(gart.enable() == Wait::Ok);
    CHECK(rig.model.peek(0x0170) == 0xFFFFFFFFu && rig.model.peek(0x0164) == 0 && rig.model.peek(0x014C) == 0x43FF4000u);
    CHECK(rig.model.peek(0x0030) == 0 && rig.spaces.mc(0x18) == (1u << 12) && rig.spaces.mc(0x38) == (1u | (1u << 1)));
  }
  {
    Rig rig(0x791E);   // the invalidate never finishes: reported, the bit is still written back to 0
    AmdR300Gart gart(rig.access, GartKind::Chipset, ByteView(table, sizeof(table)), 0x00ABC000, layout_of(0x78000000, 0x80000000, 32 * kMiB));
    CHECK(gart.enable() == Wait::Timeout && gart.flush_timed_out() && !gart.enabled());
    CHECK(rig.spaces.mc(0x2E) == 0 && rig.time.total_delay_us() >= AmdR300Access::kStandardPolls);
  }
}

void test_rs600() {
  alignas(8) static uint8_t table[16 * 1024];
  Rig rig(0x7941);
  rig.model.poke(0x0030, 1u << 14);
  rig.spaces.set_mc(0x009, 0x1);
  AmdR300Gart gart(rig.access, GartKind::Rs600, ByteView(table, sizeof(table)), 0x0FF00000, layout_of(0x30000000, 0x40000000, 8 * kMiB));
  CHECK(gart.enable() == Wait::Ok);
  CHECK(rig.model.peek(0x0030) == 0);
  const uint32_t client = 1u | (3u << 8) | (3u << 11) | (1u << 14) | (3u << 15);
  for (uint32_t i = 0; i < 19; ++i) CHECK(rig.spaces.mc(0x16C + i) == client);
  CHECK(rig.spaces.mc(0x16C + 19) == 0);
  CHECK(rig.spaces.mc(0x102) == 1);
  for (uint32_t i = 0x103; i <= 0x109; ++i) CHECK(rig.spaces.mc_writes_to(i) == (std::vector<uint32_t>{0}));
  CHECK(rig.spaces.mc(0x12C) == 0x0FF00000u && rig.spaces.mc(0x13C) == 0x40000000u && rig.spaces.mc(0x14C) == 0x407FFFFFu);
  CHECK(rig.spaces.mc(0x112) == 0x30000000u && rig.spaces.mc(0x114) == 0x37FFFFFFu && rig.spaces.mc(0x11C) == 0);
  const uint32_t pt0 = (6u << 15) | (6u << 21) | 1u;
  CHECK(rig.spaces.mc(0x100) == pt0 && rig.spaces.mc(0x009) == (1u | (1u << 26)));
  CHECK(rig.spaces.mc_writes_to(0x100) == (std::vector<uint32_t>{(6u << 15) | (6u << 21), pt0, pt0, pt0 | (3u << 28), pt0}));
  gart.disable();
  CHECK(rig.spaces.mc(0x100) == 0 && rig.spaces.mc(0x009) == 1 && rig.spaces.protocol_errors() == 0);
}

void test_shadow() {
  // RadeonKmsCore's shadow over this hardware half: init points everything at the dummy page, bind and unbind write and flush.
  alignas(8) static uint8_t table[8 * 1024];
  DmaArena arena(1ull << 20);
  Rig rig(0x7140);
  AmdR300Gart hardware(rig.access, GartKind::Pcie, ByteView(table, sizeof(table)), 0x0FF00000, layout_of(0, 0x10000000, 8 * kMiB));
  amd_radeon::AmdRadeonGart gart(arena, hardware);
  CHECK(gart.init(8 * kMiB, 0x5000) == amd_radeon::GartStatus::Ok);
  gart.restore();
  CHECK(hardware.read_entry(0) == hardware.encode(0x5000, kRw) && hardware.read_entry(2047) == hardware.encode(0x5000, kRw));
  const uint64_t pages[2] = {0x200000, 0x7000};
  rig.spaces.clear_logs();
  CHECK(gart.bind(4096 * 10, ArrayView<const uint64_t>(pages, 2), 4096, kRw) == amd_radeon::GartStatus::Ok);
  CHECK(hardware.read_entry(10) == hardware.encode(0x200000, kRw) && hardware.read_entry(11) == hardware.encode(0x7000, kRw));
  CHECK(rig.spaces.pcie_writes_to(0x10).size() == 4);   // one double flush
  CHECK(gart.unbind(4096 * 10, 2, 4096) == amd_radeon::GartStatus::Ok);
  CHECK(hardware.read_entry(11) == hardware.encode(0x5000, kRw));
  CHECK(gart.bind(8 * kMiB, ArrayView<const uint64_t>(pages, 2), 4096, kRw) != amd_radeon::GartStatus::Ok);
}

void test_pcie_lanes() {
  uint32_t code = 0;
  CHECK(pcie_lanes_code(8, &code) && code == 4 && pcie_lanes_code(16, &code) && code == 6 && !pcie_lanes_code(3, &code));
  CHECK(pcie_lanes_from_code(5) == 12 && pcie_lanes_from_code(7) == 0);
  {
    Rig rig(0x5B60);
    rig.spaces.set_pcie(0xA2, 0x0666);   // x16 now, bits 9 and 10 set
    int busy = 3;
    rig.spaces.on_pcie_read([&](uint32_t reg, uint32_t value) {
      if (reg == 0xA2 && (value & (1u << 8)) != 0 && busy > 0) { --busy; return 0xFFFFFFFFu; }
      return value;
    });
    CHECK(pcie_current_lanes(rig.access) == 16);
    Wait wait;
    CHECK(pcie_set_lanes(rig.access, 8, &wait) && wait == Wait::Ok);
    CHECK(rig.spaces.pcie_writes_to(0xA2) == (std::vector<uint32_t>{0x0064, 0x0164}));
    CHECK(busy == 0);
  }
  {
    Rig rig(0x5B60);
    rig.spaces.on_pcie_read([](uint32_t reg, uint32_t value) { return reg == 0xA2 && (value & (1u << 8)) ? 0xFFFFFFFFu : value; });
    Wait wait;
    CHECK(!pcie_set_lanes(rig.access, 4, &wait) && wait == Wait::Timeout);
  }
  {
    Rig rig(0x5B60);
    Wait wait;
    CHECK(!pcie_set_lanes(rig.access, 5, &wait) && rig.spaces.pcie_writes().empty());
    Rig pci(0x4E44, false);
    CHECK(!pcie_set_lanes(pci.access, 4, &wait) && pci.spaces.pcie_writes().empty());
    Rig igp(0x791E);
    CHECK(!pcie_set_lanes(igp.access, 4, &wait));
  }
}

}  // namespace

int main() {
  test_encoding();
  test_pci();
  test_pcie();
  test_chipset();
  test_rs600();
  test_shadow();
  test_pcie_lanes();
  if (g_failed) {
    printf("AmdR300GartTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300GartTest: all passed\n");
  return 0;
}
