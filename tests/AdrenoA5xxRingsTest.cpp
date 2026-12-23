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

// Host test of the A5xx rings (docs/Hardware/Qualcomm/AdrenoA5xx.md 7 probe steps 5 and 6, init steps 26 and 31, 10 "Preemption"): ring counts
// per chip and microcode, the buffers and their mapping flags, the preemption-record header, the per-init reset, the CP_WHERE_AM_I shadow, and
// the fallback to one ring when any allocation or mapping fails, with nothing left behind.
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRings.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA5xxGpuMap;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

uint32_t le32(ConstByteView v, uint32_t at) {
  uint32_t x = 0;
  memcpy(&x, v.data() + at, 4);
  return x;
}
uint64_t le64(ConstByteView v, uint32_t at) {
  uint64_t x = 0;
  memcpy(&x, v.data() + at, 8);
  return x;
}

void test_four_rings() {
  DmaArena arena;
  FakeAdrenoA5xxGpuMap map;
  AdrenoA5xxRings rings;
  CHECK(rings.create(arena, map, chip(ChipKind::A530), true) == RingsStatus::Ok);
  CHECK_EQ(rings.count(), 4);
  CHECK(rings.preemption());
  CHECK(rings.has_shadow());
  CHECK(rings.create(arena, map, chip(ChipKind::A530), true) == RingsStatus::BadRing);
  // 4 x (ring, memptrs, record, counter) + the shadow.
  CHECK_EQ(map.live(), 4 * 4 + 1);
  for (uint32_t i = 0; i < 4; ++i) {
    const auto* ring = map.mapping_at(rings.ring(i).gpu_address());
    CHECK(ring && ring->bytes == 32 * 1024 && ring->flags == kMapReadWrite);
    CHECK_EQ(rings.ring(i).size_dwords(), 8192);
    CHECK(map.mapping_at(rings.memptrs(i).gpu_address()) != nullptr);
    const auto* rec = map.mapping_at(rings.record_address(i));
    CHECK(rec && rec->bytes >= 64 * 1024 + 64 && rec->flags == kMapPrivileged);
    const auto* counter = map.mapping_at(rings.counter_address(i));
    CHECK(counter && counter->bytes >= 64 && counter->flags == kMapReadWrite);
    CHECK_EQ(rings.shadow_address(i), rings.shadow_address(0) + 4 * i);
    // The header of section 10.
    const ConstByteView h = rings.record_header(i);
    CHECK_EQ(h.size(), 48);
    CHECK_EQ(le32(h, record::kMagic), 0x27C4BAFC);
    CHECK_EQ(le32(h, record::kInfo), 0);
    CHECK_EQ(le32(h, record::kData), 0);
    CHECK_EQ(le32(h, record::kCntl), 0x0800020C);
    CHECK_EQ(le32(h, record::kRptr), 0);
    CHECK_EQ(le32(h, record::kWptr), 0);
    CHECK_EQ(le64(h, record::kRptrAddr), rings.shadow_address(i));
    CHECK_EQ(le64(h, record::kRbase), rings.ring(i).gpu_address());
    CHECK_EQ(le64(h, record::kCounter), rings.counter_address(i));
  }
  CHECK(map.mapping_at(rings.shadow_address(0)) && map.mapping_at(rings.shadow_address(0))->bytes >= 16);

  // The shadow reader sees what CP_WHERE_AM_I wrote.
  uint8_t* shadow = map.translate(rings.shadow_address(2), 4);
  CHECK(shadow != nullptr);
  const uint32_t rptr = 0x123;
  memcpy(shadow, &rptr, 4);
  CHECK_EQ(rings.shadow_reader(2).read_rptr(), 0x123);
  CHECK_EQ(rings.shadow_reader(1).read_rptr(), 0);

  // Trigger step 4, then the per-init reset (steps 26 and 31) puts the CPU fields back; magic, cntl and counter stay.
  rings.set_record_wptr(3, 0x40);
  CHECK_EQ(le32(rings.record_header(3), record::kWptr), 0x40);
  uint8_t* rec3 = map.translate(rings.record_address(3), 48);
  const uint32_t junk = 0xdeadbeef;
  for (uint32_t off : {record::kInfo, record::kData, record::kRptr}) memcpy(rec3 + off, &junk, 4);
  uint64_t bad = 0x1111;
  memcpy(rec3 + record::kRbase, &bad, 8);
  rings.memptrs(0).set_rptr(77);
  uint32_t ring_dword = 0;
  CHECK(rings.ring(0).write_position() == 0);
  rings.reset_for_init();
  for (uint32_t off : {record::kInfo, record::kData, record::kRptr, record::kWptr}) CHECK_EQ(le32(rings.record_header(3), off), 0);
  CHECK_EQ(le64(rings.record_header(3), record::kRbase), rings.ring(3).gpu_address());
  CHECK_EQ(le32(rings.record_header(3), record::kMagic), 0x27C4BAFC);
  CHECK_EQ(rings.memptrs(0).rptr(), 0);
  CHECK_EQ(rings.shadow_reader(2).read_rptr(), 0);
  (void)ring_dword;
  // Suspend step 4.
  memcpy(shadow, &rptr, 4);
  rings.zero_shadows();
  CHECK_EQ(rings.shadow_reader(2).read_rptr(), 0);
  CHECK(rings.release(map));
  CHECK_EQ(map.live(), 0);
  CHECK_EQ(arena.live_device_allocations(), 0);
}

void test_single_ring() {
  {
    // A510: one ring always; with CP_WHERE_AM_I it keeps a shadow, no records.
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    AdrenoA5xxRings rings;
    CHECK(rings.create(arena, map, chip(ChipKind::A510), true) == RingsStatus::Ok);
    CHECK_EQ(rings.count(), 1);
    CHECK(!rings.preemption());
    CHECK(rings.has_shadow());
    CHECK_EQ(rings.record_address(0), 0);
    CHECK(rings.record_header(0).empty());
    CHECK_EQ(map.live(), 3);
    CHECK(rings.release(map));
    CHECK_EQ(arena.live_device_allocations(), 0);
  }
  {
    // Old microcode: one ring, no shadow, no records.
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    AdrenoA5xxRings rings;
    CHECK(rings.create(arena, map, chip(ChipKind::A540), false) == RingsStatus::Ok);
    CHECK_EQ(rings.count(), 1);
    CHECK(!rings.has_shadow());
    CHECK_EQ(rings.shadow_address(0), 0);
    CHECK_EQ(rings.shadow_reader(0).read_rptr(), 0xFFFFFFFF);
    CHECK_EQ(map.live(), 2);
    rings.zero_shadows();
    rings.set_record_wptr(0, 1);   // no record: nothing
    CHECK(rings.release(map));
    CHECK_EQ(arena.live_device_allocations(), 0);
  }
}

void test_failures() {
  // Allocation failure at every index: ring 0 failing is OutOfMemory, anything later falls back to one ring; nothing leaks.
  bool saw_fallback = false, saw_oom = false;
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    arena.fail_after(n, true);
    AdrenoA5xxRings rings;
    const RingsStatus s = rings.create(arena, map, chip(ChipKind::A512), true);
    arena.clear_failures();
    if (s == RingsStatus::OutOfMemory) {
      saw_oom = true;
      CHECK_EQ(map.live(), 0);
      CHECK_EQ(arena.live_device_allocations(), 0);
      continue;
    }
    CHECK(s == RingsStatus::Ok);
    const bool full = rings.count() == 4;
    if (!full) {
      saw_fallback = true;
      CHECK_EQ(rings.count(), 1);
      CHECK(!rings.preemption());
      CHECK_EQ(rings.record_address(0), 0);
      CHECK(map.live() <= 3);
    }
    CHECK(rings.release(map));
    CHECK_EQ(map.live(), 0);
    CHECK_EQ(arena.live_device_allocations(), 0);
    if (full) break;
  }
  CHECK(saw_fallback);
  CHECK(saw_oom);
  // Mapping failure at every map call.
  for (int n = 0;; ++n) {
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    map.fail_map_after = n;
    AdrenoA5xxRings rings;
    const RingsStatus s = rings.create(arena, map, chip(ChipKind::A530), true);
    if (s == RingsStatus::OutOfMemory) {
      CHECK(n <= 1);   // ring 0 or its memptrs
      CHECK_EQ(arena.live_device_allocations(), 0);
      continue;
    }
    const bool full = rings.count() == 4;
    if (!full) CHECK_EQ(rings.count(), 1);
    CHECK(rings.release(map));
    CHECK_EQ(map.live(), 0);
    CHECK_EQ(arena.live_device_allocations(), 0);
    if (full) break;
  }
}

}  // namespace

int main() {
  test_four_rings();
  test_single_ring();
  test_failures();
  if (g_failed) {
    printf("AdrenoA5xxRingsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxRingsTest: all passed\n");
  return 0;
}
