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

// Tiling, fences and swizzling of the Gen3 unit (docs/Hardware/Intel/Gen3.md 5.1, 9.3, 9.4, 9.5).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Tiling.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_gen3;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = 1024 * 1024, KiB = 1024;

Chip chip_of(uint16_t id) {
  Chip c;
  if (!identify(id, &c)) printf("no chip %04x\n", id);
  return c;
}

void test_tile_shapes() {
  const Chip i945 = chip_of(0x2772), i915 = chip_of(0x2592), e7221 = chip_of(0x258a), i855 = chip_of(0x3582), pnv = chip_of(0xa011);
  auto same = [](TileShape a, uint32_t w, uint32_t h, uint32_t b) { return a.width == w && a.height == h && a.bytes == b; };
  CHECK(same(tile_shape(i945, Tiling::X), 512, 8, 4096));
  CHECK(same(tile_shape(i945, Tiling::Y), 128, 32, 4096));
  CHECK(same(tile_shape(pnv, Tiling::Y), 128, 32, 4096));
  CHECK(same(tile_shape(i915, Tiling::Y), 512, 8, 4096));
  CHECK(same(tile_shape(e7221, Tiling::Y), 512, 8, 4096));
  CHECK(same(tile_shape(i855, Tiling::X), 128, 16, 2048));
  CHECK(same(tile_shape(i855, Tiling::Y), 128, 16, 2048));
  CHECK(same(tile_shape(i945, Tiling::None), 64, 2, 0));
}

void test_surface_layout() {
  const Chip i945 = chip_of(0x2772), i855 = chip_of(0x3582), i915 = chip_of(0x2582);
  SurfaceLayout l;
  // 1024x768 32 bpp, X tiled on 945: pitch 4096, height 768, 3 MiB -> 4 MiB object without relaxed fencing.
  CHECK(surface_layout(i945, Tiling::X, 4096, 768, false, &l));
  CHECK(l.tiling == Tiling::X && l.pitch == 4096 && l.height == 768 && l.bytes == 4 * MiB && l.fence_bytes == 4 * MiB);
  // With relaxed fencing: rounded to a page only; the fence still covers a power of two.
  CHECK(surface_layout(i945, Tiling::X, 4096, 768, true, &l));
  CHECK(l.bytes == 3 * MiB && l.fence_bytes == 4 * MiB);
  // Pitch 3000 -> 4096 (power of two); height rounded to 8.
  CHECK(surface_layout(i945, Tiling::X, 3000, 13, true, &l));
  CHECK(l.pitch == 4096 && l.height == 16 && l.bytes == 64 * KiB && l.fence_bytes == MiB);
  // Small pitch: at least the tile width.
  CHECK(surface_layout(i945, Tiling::Y, 100, 10, true, &l));
  CHECK(l.pitch == 128 && l.height == 32);
  CHECK(surface_layout(i915, Tiling::Y, 100, 10, true, &l));
  CHECK(l.pitch == 512 && l.height == 16);
  // Gen2: 16-row tiles, 512 KiB minimum fence.
  CHECK(surface_layout(i855, Tiling::X, 2048, 100, false, &l));
  CHECK(l.pitch == 2048 && l.height == 112 && l.bytes == 512 * KiB && l.fence_bytes == 512 * KiB);
  // Too wide: untiled, pitch 64-aligned, height to 2.
  CHECK(surface_layout(i945, Tiling::X, 9000, 101, false, &l));
  CHECK(l.tiling == Tiling::None && l.pitch == 9024 && l.height == 102 && l.fence_bytes == 0 && l.bytes == ((9024ull * 102 + 4095) & ~4095ull));
  // Too large: more than 128 MiB on Gen3, 64 MiB on Gen2.
  CHECK(surface_layout(i945, Tiling::X, 8192, 16385, false, &l) && l.tiling == Tiling::None);
  CHECK(surface_layout(i945, Tiling::X, 8192, 16384, false, &l) && l.tiling == Tiling::X && l.bytes == 128 * MiB);
  CHECK(surface_layout(i855, Tiling::X, 8192, 8192, false, &l) && l.tiling == Tiling::X && l.bytes == 64 * MiB);
  CHECK(surface_layout(i855, Tiling::X, 8192, 8193, false, &l) && l.tiling == Tiling::None);
  CHECK(!surface_layout(i945, Tiling::X, 0, 10, false, &l));
  CHECK(!surface_layout(i945, Tiling::None, 10, 0, false, &l));
  CHECK(!surface_layout(i945, Tiling::None, 0xFFFFFFF0u, 1, false, &l));
}

void test_fence_values() {
  const Chip i945 = chip_of(0x2772), i915 = chip_of(0x2582), i855 = chip_of(0x3582);
  uint32_t v = 0;
  // Gen3 X: start 16 MiB, 4 MiB, pitch 4096 (4096/512 = 8: field 3).
  CHECK(fence_encode(i945, 16 * MiB, 4 * MiB, Tiling::X, 4096, &v) && v == (0x01000000u | (2u << 8) | (3u << 4) | 1u));
  // Gen3 Y on 945: tile width 128, pitch 2048 -> field 4 (the largest).
  CHECK(fence_encode(i945, 0, MiB, Tiling::Y, 2048, &v) && v == ((1u << 12) | (4u << 4) | 1u));
  CHECK(!fence_encode(i945, 0, MiB, Tiling::Y, 4096, &v) && v == 0);   // field 5 too large
  // 915 Y: tile width 512.
  CHECK(fence_encode(i915, 0, MiB, Tiling::Y, 8192, &v) && v == ((1u << 12) | (4u << 4) | 1u));
  CHECK(!fence_encode(i915, 0, MiB, Tiling::Y, 256, &v));
  // Gen2: start in 512 KiB units, size log2(size / 512 KiB), pitch log2(pitch / 128) up to 6.
  CHECK(fence_encode(i855, 3 * 512 * KiB, 512 * KiB, Tiling::X, 8192, &v) && v == ((0x180000u & 0x07f80000u) | (0u << 8) | (6u << 4) | 1u));
  CHECK(fence_encode(i855, 0, 128 * MiB, Tiling::Y, 128, &v) && v == ((1u << 12) | (8u << 8) | 1u));
  CHECK(!fence_encode(i855, 512 * KiB, 128 * MiB, Tiling::X, 128, &v));   // past 128 MiB
  // Alignment, sizes, pitches.
  CHECK(!fence_encode(i945, MiB, 2 * MiB, Tiling::X, 512, &v));   // start not aligned to size
  CHECK(!fence_encode(i945, 0, 512 * KiB, Tiling::X, 512, &v));   // below 1 MiB on Gen3
  CHECK(!fence_encode(i945, 0, 3 * MiB, Tiling::X, 512, &v));     // not a power of two
  CHECK(!fence_encode(i945, 0, MiB, Tiling::X, 768, &v));
  CHECK(!fence_encode(i945, 0, MiB, Tiling::X, 256, &v));
  CHECK(!fence_encode(i945, 0, MiB, Tiling::X, 16384, &v));
  CHECK(!fence_encode(i945, 0, MiB, Tiling::None, 512, &v));
  CHECK(!fence_encode(i945, 256 * MiB, MiB, Tiling::X, 512, &v));
  CHECK(fence_encode(i945, 255 * MiB, MiB, Tiling::X, 512, &v) && (v & 0x0ff00000u) == 0x0ff00000u);
  CHECK(fence_region_bytes(i945, 1) == MiB && fence_region_bytes(i945, 3 * MiB) == 4 * MiB && fence_region_bytes(i855, 1) == 512 * KiB);
  CHECK(fence_region_bytes(i945, 0) == 0 && fence_region_bytes(i945, 257 * MiB) == 0);
}

struct FakeOwners final : IIntelGen3FenceOwner {
  std::vector<uint32_t> revoked;
  uint32_t refuse = 0;
  bool revoke_fence(uint32_t owner) override {
    revoked.push_back(owner);
    return owner != refuse;
  }
};

void test_fence_management() {
  RegisterModel m("mmio", 512 * 1024);
  FakeOwners owners;
  IntelGen3Fences fences(chip_of(0x2582), m, owners);   // 8 fences
  uint32_t idx = 0;
  for (uint32_t o = 1; o <= 8; ++o) {
    CHECK(fences.acquire(o, 0x100 * o | 1, &idx) == Status::Ok && idx == o - 1);
    CHECK(m.peek(reg::fence(idx)) == (0x100 * o | 1));
  }
  CHECK(owners.revoked.empty());
  // Re-acquire by an owner: the same fence, rewritten.
  CHECK(fences.acquire(3, 0x701, &idx) == Status::Ok && idx == 2 && m.peek(reg::fence(2)) == 0x701);
  // Steal: the least recently used (owner 1), unless pinned.
  fences.pin(0);
  fences.touch(2);
  CHECK(fences.acquire(9, 0x901, &idx) == Status::Ok && idx == 3);   // owner 4 is the oldest unpinned (owner 3 was just rewritten)
  CHECK(owners.revoked == std::vector<uint32_t>{4} && fences.owner_of(3) == 9);
  // An owner that cannot give its fence up is skipped.
  owners.refuse = 5;
  CHECK(fences.acquire(10, 0xa01, &idx) == Status::Ok && idx == 5);   // 5 refused, then 6
  CHECK(fences.owner_of(4) == 5 && fences.owner_of(5) == 10);
  // Everything pinned: Busy.
  for (uint32_t i = 0; i < 8; ++i) fences.pin(i);
  CHECK(fences.acquire(11, 0xb01, &idx) == Status::Busy);
  for (uint32_t i = 0; i < 8; ++i) fences.unpin(i);
  fences.unpin(0);
  // Release writes 0.
  m.clear_log();
  fences.release(10);
  CHECK(m.wrote_exactly({{reg::fence(5), 0}}) && fences.owner_of(5) == IntelGen3Fences::kNoOwner);
  fences.release(99);
  CHECK(m.write_count() == 1);
  // A free slot is taken before any steal.
  owners.revoked.clear();
  CHECK(fences.acquire(12, 0xc01, &idx) == Status::Ok && idx == 5 && owners.revoked.empty());
  // Restore after reset: every register from the copy.
  m.reset();
  m.clear_log();
  CHECK(fences.restore() == Status::Ok);
  CHECK(m.write_count() == 8 && m.peek(reg::fence(5)) == 0xc01 && m.peek(reg::fence(0)) == 0x101);
  // Bad arguments; a dead device.
  CHECK(fences.acquire(IntelGen3Fences::kNoOwner, 1, &idx) == Status::BadArgument);
  CHECK(fences.acquire(13, 0x200, &idx) == Status::BadArgument);   // not valid
  m.set_dead(true);
  CHECK(fences.acquire(12, 0xc01, &idx) == Status::Dead);
  CHECK(fences.restore() == Status::Dead);
  // 16 fences on 945, the upper eight at 0x3000.
  RegisterModel m2("mmio", 512 * 1024);
  IntelGen3Fences f16(chip_of(0x2772), m2, owners);
  for (uint32_t o = 1; o <= 16; ++o) CHECK(f16.acquire(o, 1, &idx) == Status::Ok && idx == o - 1);
  CHECK(m2.writes().back().offset == 0x301c);
}

void test_swizzle() {
  const Chip i945 = chip_of(0x2772), g33 = chip_of(0x29c2), pnv = chip_of(0xa001), i855 = chip_of(0x3582);
  auto detect = [](const Chip& c, uint32_t dcc) {
    RegisterModel m("mmio", 512 * 1024);
    m.poke(reg::kDcc, dcc);
    return detect_swizzle(c, m);
  };
  auto is = [](SwizzleModes s, Swizzle x, Swizzle y) { return s.x == x && s.y == y; };
  CHECK(is(detect(i855, 2), Swizzle::None, Swizzle::None));
  CHECK(is(detect(i945, 0), Swizzle::None, Swizzle::None));
  CHECK(is(detect(i945, 1), Swizzle::None, Swizzle::None));
  CHECK(is(detect(i945, 2 | (1u << 10)), Swizzle::Bit9_10, Swizzle::Bit9));
  CHECK(is(detect(i945, 2 | (1u << 10) | (1u << 9)), Swizzle::Bit9_10, Swizzle::Bit9));
  CHECK(is(detect(i945, 2), Swizzle::Bit9_10_11, Swizzle::Bit9_11));
  CHECK(is(detect(pnv, 2 | (1u << 9)), Swizzle::Bit9_10_17, Swizzle::Bit9_17));
  CHECK(is(detect(i945, 3), Swizzle::Unknown, Swizzle::Unknown));
  CHECK(is(detect(i945, 0xffffffff), Swizzle::Unknown, Swizzle::Unknown));
  RegisterModel g("mmio", 512 * 1024);
  g.define(reg::kC0Drb3).width(2).reset_value(0x20);
  g.define(reg::kC1Drb3).width(2).reset_value(0x20);
  CHECK(is(detect_swizzle(g33, g), Swizzle::Bit9_10, Swizzle::Bit9));
  g.poke(reg::kC1Drb3, 0x10);
  CHECK(is(detect_swizzle(g33, g), Swizzle::Unknown, Swizzle::Unknown));
  CHECK(g.violations().empty());
  CHECK(reported_swizzle(Swizzle::Unknown) == Swizzle::None && reported_swizzle(Swizzle::Bit9_17) == Swizzle::Bit9_17);
  CHECK(swizzle_uses_bit17(Swizzle::Bit9_10_17) && !swizzle_uses_bit17(Swizzle::Bit9_10_11));
}

void test_bit17() {
  uint8_t page[4096];
  for (int i = 0; i < 4096; ++i) page[i] = static_cast<uint8_t>(i * 7);
  uint8_t original[4096];
  memcpy(original, page, sizeof(page));
  CHECK(swap_bit17_halves(ByteView(page)));
  CHECK(page[0] == original[64] && page[64] == original[0] && page[127] == original[63] && page[128] == original[192]);
  CHECK(swap_bit17_halves(ByteView(page)));
  CHECK(memcmp(page, original, sizeof(page)) == 0);
  CHECK(!swap_bit17_halves(ByteView(page, 100)));
  CHECK(!swap_bit17_halves(ByteView()));
  const uint64_t pages[] = {0x00000000, 0x00020000, 0x00021000, 0x00040000};
  uint64_t bits[1] = {};
  CHECK(record_bit17(ArrayView<const uint64_t>(pages), ArrayView<uint64_t>(bits)));
  CHECK(bits[0] == 0x6);
  CHECK(!bit17_changed(ArrayView<const uint64_t>(bits), 1, 0x00060000));
  CHECK(bit17_changed(ArrayView<const uint64_t>(bits), 1, 0x00040000));
  CHECK(bit17_changed(ArrayView<const uint64_t>(bits), 0, 0x00020000));
  CHECK(!bit17_changed(ArrayView<const uint64_t>(bits), 64, 0x00020000));   // out of range
  CHECK(!record_bit17(ArrayView<const uint64_t>(pages), ArrayView<uint64_t>()));
}

}  // namespace

int main() {
  test_tile_shapes();
  test_surface_layout();
  test_fence_values();
  test_fence_management();
  test_swizzle();
  test_bit17();
  if (g_failed) {
    printf("IntelGen3TilingTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3TilingTest: all checks passed\n");
  return 0;
}
