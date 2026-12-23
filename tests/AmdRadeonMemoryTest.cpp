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

// Radeon GPU memory (RadeonKmsCore/AmdRadeonMemory) against docs/Hardware/AMD/RadeonKmsCore.md 9.1 and 9.2: VRAM and GTT placement with
// the AGP and mask cases, the R600 entry bits, and the GART shadow, dummy page, bind/unbind order with its flush, resume rewrite and the
// refused requests, recorded through a fake family table.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonMemory.hpp"

using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = 1ull << 20;
constexpr uint64_t GiB = 1ull << 30;

void placement() {
  AddressLayout l;
  // 1 GiB VRAM at 0 in a 40-bit space: the GTT goes after it (nothing before).
  place_vram(0, GiB, 256 * MiB, (1ull << 40) - 1, nullptr, &l);
  CHECK(l.vram_start == 0 && l.vram_end == GiB - 1 && l.vram_size == GiB && !l.vram_limited);
  CHECK(place_gtt(1 * GiB, 4 * MiB, (1ull << 40) - 1, nullptr, &l));
  CHECK(l.gtt_start == GiB && l.gtt_size == GiB && l.gtt_end == 2 * GiB - 1 && !l.gtt_shrunk);
  // Alignment of the GTT start after VRAM.
  place_vram(0, GiB - 4096, 256 * MiB, (1ull << 40) - 1, nullptr, &l);
  CHECK(place_gtt(512 * MiB, 4 * MiB, (1ull << 40) - 1, nullptr, &l) && l.gtt_start == GiB);
  // VRAM near the top of a 32-bit space: the GTT goes before it ("before" strictly larger), ending at the aligned VRAM start.
  place_vram(0xC0000000ull, 512 * MiB, 256 * MiB, 0xFFFFFFFFull, nullptr, &l);
  CHECK(l.vram_end == 0xDFFFFFFFull && !l.vram_limited);
  CHECK(place_gtt(512 * MiB, 1, 0xFFFFFFFFull, nullptr, &l));
  CHECK(l.gtt_start == 0xC0000000ull - 512 * MiB && l.gtt_end == 0xBFFFFFFFull);
  // Equal space on both sides: after wins.
  place_vram(0x40000000ull, 0x80000000ull, 256 * MiB, 0xFFFFFFFFull, nullptr, &l);
  CHECK(place_gtt(256 * MiB, 1, 0xFFFFFFFFull, nullptr, &l) && l.gtt_start == 0xC0000000ull);
  // The GTT shrunk to the free space.
  place_vram(0, 0xF0000000ull, 256 * MiB, 0xFFFFFFFFull, nullptr, &l);
  CHECK(place_gtt(1 * GiB, 1, 0xFFFFFFFFull, nullptr, &l) && l.gtt_shrunk && l.gtt_size == 256 * MiB && l.gtt_start == 0xF0000000ull &&
        l.gtt_end == 0xFFFFFFFFull);
  // VRAM passing the mask: limited to the visible aperture.
  place_vram(0, 8 * GiB, 256 * MiB, 0xFFFFFFFFull, nullptr, &l);
  CHECK(l.vram_limited && l.vram_size == 256 * MiB && l.vram_end == 256 * MiB - 1);
  place_vram(0, 4 * GiB, 256 * MiB, 0xFFFFFFFFull, nullptr, &l);   // exactly the space: fits
  CHECK(!l.vram_limited && l.vram_end == 0xFFFFFFFFull);
  CHECK(!place_gtt(256 * MiB, 1, 0xFFFFFFFFull, nullptr, &l));     // no room on either side
  // AGP: overlap limits VRAM, and the GTT is the aperture.
  const AgpAperture agp{0xE0000000ull, 256 * MiB};
  place_vram(0xD0000000ull, 512 * MiB, 128 * MiB, 0xFFFFFFFFull, &agp, &l);
  CHECK(l.vram_limited && l.vram_size == 128 * MiB);
  place_vram(0, 256 * MiB, 128 * MiB, 0xFFFFFFFFull, &agp, &l);
  CHECK(!l.vram_limited);
  CHECK(place_gtt(64 * MiB, 4 * MiB, 0xFFFFFFFFull, &agp, &l) && l.gtt_start == 0xE0000000ull && l.gtt_size == 256 * MiB);
  // Bad alignment or size.
  CHECK(!place_gtt(64 * MiB, 3, 0xFFFFFFFFull, nullptr, &l) && !place_gtt(0, 1, 0xFFFFFFFFull, nullptr, &l) && !place_gtt(1, 0, 0xFFFFFFFFull, nullptr, &l));
}

void entries() {
  CHECK(r600_pte(0x123456789000ull, gart_flag::kValid | gart_flag::kReadable | gart_flag::kWritable | gart_flag::kSnooped, true, 0) ==
        (0x123456789000ull | 1 | 2 | 4 | 0x20 | 0x40));
  CHECK(r600_pte(0x1000fff, gart_flag::kValid, false, pte::kFragment64K) == (0x1000000ull | 1 | (4u << 7)));
  CHECK(r600_pte(0, 0, false, pte::kFragment256K) == (6u << 7));
  CHECK(r600_pte(0, 0, false, 0xff) == pte::kFragmentMask);
}

struct Op {
  char kind;   // 'w' entry, 'f' flush
  uint32_t index;
  uint64_t value;
};

class FakeGartTable final : public IAmdRadeonGartHardware {
 public:
  std::vector<Op> ops;
  uint64_t encode(uint64_t address, uint32_t flags) override { return address | flags; }
  void write_entry(uint32_t index, uint64_t entry) override { ops.push_back({'w', index, entry}); }
  void flush_tlb() override { ops.push_back({'f', 0, 0}); }
};

void gart() {
  drivertest::DmaArena arena(1ull << 20);
  FakeGartTable table;
  AmdRadeonGart gart(arena, table);
  const uint64_t pages[] = {0x100000, 0x200000};
  CHECK(gart.bind(0, ArrayView<const uint64_t>(pages, 2), 4096, 7) == GartStatus::NotReady);
  CHECK(gart.init(64 * 1024, 0x5000) == GartStatus::Ok && gart.entry_count() == 16);
  CHECK(gart.shadow_entry(0) == (0x5000 | 7) && gart.shadow_entry(15) == (0x5000 | 7) && gart.shadow_entry(16) == 0);
  CHECK(table.ops.empty());   // the table itself is the family's to fill at enable (restore)

  // 16 KiB CPU pages: four GPU entries each, then the flush.
  CHECK(gart.bind(8192, ArrayView<const uint64_t>(pages, 2), 16384, gart_flag::kValid | gart_flag::kReadable) == GartStatus::Ok);
  CHECK(table.ops.size() == 9);
  for (uint32_t i = 0; i < 8; ++i) {
    const uint64_t expected = pages[i / 4] + (i % 4) * 4096 + 3;
    CHECK(table.ops[i].kind == 'w' && table.ops[i].index == 2 + i && table.ops[i].value == expected);
    CHECK(gart.shadow_entry(2 + i) == expected);
  }
  CHECK(table.ops[8].kind == 'f');
  table.ops.clear();
  CHECK(gart.unbind(8192 + 16384, 1, 16384) == GartStatus::Ok);
  CHECK(table.ops.size() == 5 && table.ops[0].index == 6 && table.ops[0].value == (0x5000 | 7) && table.ops[4].kind == 'f');
  CHECK(gart.shadow_entry(5) == pages[0] + 3 * 4096 + 3 && gart.shadow_entry(6) == (0x5000 | 7));
  // Resume: every entry from the shadow, then one flush.
  table.ops.clear();
  gart.restore();
  CHECK(table.ops.size() == 17 && table.ops[2].value == pages[0] + 3 && table.ops[16].kind == 'f');
  // Refused: past the end, unaligned, odd page sizes, misaligned page addresses; nothing written then.
  table.ops.clear();
  CHECK(gart.bind(15 * 4096, ArrayView<const uint64_t>(pages, 2), 4096, 1) == GartStatus::OutOfRange);
  CHECK(gart.bind(64 * 1024, ArrayView<const uint64_t>(pages, 1), 4096, 1) == GartStatus::OutOfRange);
  CHECK(gart.bind(100, ArrayView<const uint64_t>(pages, 1), 4096, 1) == GartStatus::BadPageSize);
  CHECK(gart.bind(0, ArrayView<const uint64_t>(pages, 1), 2048, 1) == GartStatus::BadPageSize);
  CHECK(gart.bind(0, ArrayView<const uint64_t>(pages, 1), 6144, 1) == GartStatus::BadPageSize);
  const uint64_t odd[] = {0x100800};
  CHECK(gart.bind(0, ArrayView<const uint64_t>(odd, 1), 4096, 1) == GartStatus::BadPageSize);
  CHECK(gart.unbind(0, 17, 4096) == GartStatus::OutOfRange);
  CHECK(gart.unbind(0, UINT64_MAX, 4096) == GartStatus::OutOfRange);
  CHECK(table.ops.empty());
  CHECK(gart.bind(15 * 4096, ArrayView<const uint64_t>(pages, 1), 4096, 1) == GartStatus::Ok);   // the last entry
  // Bad init arguments, and the shadow allocation failing.
  CHECK(gart.init(4096 + 1, 0) == GartStatus::OutOfRange && gart.init(4096, 0x10) == GartStatus::OutOfRange && gart.init(0, 0) == GartStatus::OutOfRange);
  drivertest::DmaArena failing(1ull << 20);
  failing.fail_after(0);
  AmdRadeonGart broken(failing, table);
  CHECK(broken.init(64 * 1024, 0) == GartStatus::OutOfMemory);
  CHECK(broken.unbind(0, 1, 4096) == GartStatus::NotReady);
}

}  // namespace

int main() {
  placement();
  entries();
  gart();
  if (g_failed) {
    printf("AmdRadeonMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonMemoryTest: all passed\n");
  return 0;
}
