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

// Host test of the A3xx memory rules (AdrenoA3xxMemory, AdrenoA3xxLayout) against docs/Hardware/Qualcomm/AdrenoA3xx.md 9.1, 9.2, 9.3 and the limits
// of 11.8: the kernel GPU range (16 MB floor, 4 GiB ceiling), the object alignments, the address space over it, GPU buffers (alignment, the bypass
// range, refusals), and surface layouts: pitches with the 32-pixel alignment per level, PITCHALIGN, 2D mip chains, arrays and cubes (4 KB layer size
// kept on every level), 3D textures (the 0xf000 rule), compressed 4x4 blocks, tiled heights (aligned to 4, power of two except cubes), the limits,
// and the refusals; every level of every layout lies inside the total and does not overlap the next.
#include <stdio.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxMemory.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MB = 1024 * 1024;

void test_range() {
  Optional<GpuRange> r = kernel_gpu_range(0, uint64_t{1} << 32);
  CHECK(r.has_value() && r.value().start == 16 * MB && r.value().end == uint64_t{1} << 32);
  r = kernel_gpu_range(0x40000000, 0x80000000);
  CHECK(r.has_value() && r.value().start == 0x40000000 && r.value().end == 0x80000000);
  r = kernel_gpu_range(0x1000, uint64_t{1} << 40);   // cut at 4 GiB
  CHECK(r.has_value() && r.value().start == 16 * MB && r.value().end == uint64_t{1} << 32);
  CHECK(!kernel_gpu_range(0, 16 * MB).has_value() && !kernel_gpu_range(0x80000000, 0x40000000).has_value());
  const GpuRange range{16 * MB, 32 * MB};
  CHECK(range.contains(16 * MB, 16 * MB) && !range.contains(16 * MB, 16 * MB + 1) && !range.contains(15 * MB, 4096));
  CHECK(!range.contains(31 * MB, ~uint64_t{0}));
}

void test_alignment() {
  CHECK(gpu_object_alignment(GpuObject::ShaderCode) == 32 && gpu_object_alignment(GpuObject::ColourBuffer) == 32);
  CHECK(gpu_object_alignment(GpuObject::IndirectBuffer) == 4 && gpu_object_alignment(GpuObject::IndirectConstants) == 4);
  CHECK(gpu_object_alignment(GpuObject::VscSizeBuffer) == 4096 && gpu_object_alignment(GpuObject::PrivateMemory) == 4096);
  CHECK(gpu_object_alignment(GpuObject::BorderColour) == 64 && gpu_object_alignment(GpuObject::Ring) == 32768);
  CHECK(gpu_aligned(GpuObject::ShaderCode, 0x1020) && !gpu_aligned(GpuObject::ShaderCode, 0x1010));
  CHECK(gpu_aligned(GpuObject::IndirectBuffer, 0x1004) && !gpu_aligned(GpuObject::IndirectBuffer, 0x1002));
  CHECK(gpu_object_alignment(GpuObject::Count) == 4096);
  for (uint32_t i = 0; i < static_cast<uint32_t>(GpuObject::Count); ++i) {
    const uint32_t a = gpu_object_alignment(static_cast<GpuObject>(i));
    CHECK(a != 0 && (a & (a - 1)) == 0);
  }
}

void test_address_space() {
  AdrenoA3xxAddressSpace space;
  CHECK(!space.allocate(4096, GpuObject::Texture).has_value());   // not reset
  CHECK(!space.reset(0, 4 * MB));
  CHECK(space.reset(0, 64 * MB) && space.range().start == 16 * MB);
  const Optional<uint64_t> a = space.allocate(100, GpuObject::IndirectBuffer);
  const Optional<uint64_t> ring = space.allocate(32768, GpuObject::Ring);
  CHECK(a.has_value() && a.value() == 16 * MB);
  CHECK(ring.has_value() && ring.value() % 32768 == 0 && ring.value() >= 16 * MB + 4096);
  CHECK(!space.allocate(0, GpuObject::Texture).has_value());
  CHECK(!space.allocate(64 * MB, GpuObject::Texture).has_value());   // larger than the range
  CHECK(space.release(a.value()) && !space.release(a.value()));
  const Optional<uint64_t> again = space.allocate(4096, GpuObject::Texture);
  CHECK(again.has_value() && again.value() == 16 * MB);
}

void test_buffers() {
  drivertest::DmaArena arena;
  GpuBuffer buffer;
  CHECK(!buffer.valid());
  CHECK(buffer.allocate(arena, 100, GpuObject::ShaderCode) == GpuBuffer::Error::None);
  CHECK(buffer.valid() && buffer.size() == 4096 && gpu_aligned(GpuObject::ShaderCode, buffer.gpu_address()));
  CHECK(bypass_gpu_range().contains(buffer.gpu_address(), buffer.size()));
  bool zero = true;
  for (const uint8_t byte : buffer.view()) zero &= byte == 0;
  CHECK(zero);
  GpuBuffer ring;
  CHECK(ring.allocate(arena, 32768, GpuObject::Ring) == GpuBuffer::Error::None && ring.gpu_address() % 32768 == 0);
  CHECK(buffer.allocate(arena, 0, GpuObject::Texture) == GpuBuffer::Error::BadArgument && !buffer.valid());
  CHECK(buffer.allocate(arena, 64, GpuObject::Count) == GpuBuffer::Error::BadArgument);
  CHECK(buffer.allocate(arena, (uint64_t{1} << 32) + 1, GpuObject::Texture) == GpuBuffer::Error::BadArgument);
  // A range the arena's memory does not lie in: given back and refused.
  const GpuRange nowhere{0x1000, 0x2000};
  CHECK(buffer.allocate(arena, 4096, GpuObject::Texture, &nowhere) == GpuBuffer::Error::OutOfRange && !buffer.valid());
  // Moved buffers keep their memory.
  GpuBuffer a;
  CHECK(a.allocate(arena, 4096, GpuObject::VertexBuffer) == GpuBuffer::Error::None);
  const uint32_t address = a.gpu_address();
  GpuBuffer b = static_cast<GpuBuffer&&>(a);
  CHECK(!a.valid() && b.valid() && b.gpu_address() == address && b.object() == GpuObject::VertexBuffer);
  b.release();
  CHECK(!b.valid());
}

// Every level inside the total, in order, without overlap.
bool consistent(const SurfaceLayout& l) {
  uint64_t end = 0;
  for (uint32_t i = 0; i < l.level_count; ++i) {
    if (l.levels[i].offset != end) return false;
    end += uint64_t{l.levels[i].size0} * l.levels[i].layer_count;
    if (uint64_t{l.levels[i].pitch} * l.levels[i].height_blocks > l.levels[i].size0) return false;
  }
  return end == l.total_bytes;
}

void test_layout_2d() {
  SurfaceDesc d;
  d.width = 100;
  d.height = 50;
  d.levels = 7;
  d.cpp = 4;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::None && consistent(l));
  CHECK(l.pitch_align.has_value() && l.pitch_align.value() == 3);   // log2(128) - 4
  CHECK(l.levels[0].pitch == 512 && l.levels[0].size0 == 512 * 50);   // 100 px -> 128 px
  CHECK(l.levels[1].pitch == 256 && l.levels[1].height == 25 && l.levels[1].size0 == 256 * 25);
  CHECK(l.levels[2].pitch == 128 && l.levels[3].pitch == 128 && l.levels[6].pitch == 128);   // never below 32 pixels
  CHECK(l.levels[6].width == 1 && l.levels[6].height == 1);
  CHECK(!l.array && l.levels[1].offset == 512 * 50);
  CHECK(l.layer_size_1() == (512 * 50) >> 12);
  // 1-byte texels: 32-byte alignment; PITCHALIGN 1.
  d.cpp = 1;
  d.levels = 1;
  CHECK(compute_layout(d, &l) == LayoutError::None && l.levels[0].pitch == 128 && l.pitch_align.value() == 1);
  // 3-byte blocks: no PITCHALIGN; 96-byte alignment.
  d.cpp = 3;
  CHECK(compute_layout(d, &l) == LayoutError::None && !l.pitch_align.has_value() && l.levels[0].pitch == 384);
  // 16-byte texels, PITCHALIGN 5.
  d.cpp = 16;
  CHECK(compute_layout(d, &l) == LayoutError::None && l.pitch_align.value() == 5 && l.levels[0].pitch == 2048);
}

void test_layout_compressed() {
  SurfaceDesc d;
  d.width = 64;
  d.height = 30;
  d.levels = 3;
  d.cpp = 8;   // ETC1 / DXT1: 8 bytes per 4x4 block
  d.block_width = d.block_height = 4;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::None && consistent(l));
  CHECK(l.levels[0].pitch == 256 && l.levels[0].height_blocks == 8 && l.levels[0].size0 == 256 * 8);   // 16 blocks -> 32-block alignment
  CHECK(l.levels[2].height == 7 && l.levels[2].height_blocks == 2);
  d.tiled = true;   // tiled compressed: refused
  CHECK(compute_layout(d, &l) == LayoutError::BadBlock);
}

void test_layout_arrays() {
  SurfaceDesc d;
  d.width = 64;
  d.height = 64;
  d.layers = 4;
  d.levels = 4;
  d.cpp = 4;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::None && consistent(l) && l.array);
  CHECK(l.levels[0].size0 == 16384 && l.levels[1].size0 == 16384 && l.levels[3].size0 == 16384);   // the level-0 size everywhere
  CHECK(l.levels[1].offset == 4 * 16384 && l.levels[0].layer_count == 4);
  CHECK(l.address(0x10000000, 1, 2) == 0x10000000 + 4 * 16384 + 2 * 16384);
  CHECK(l.layer_size_1() == 4 && l.layer_size_2() == 4);
  // A small array: the layer size is aligned to 4 KB.
  d.width = d.height = 8;
  d.levels = 1;
  CHECK(compute_layout(d, &l) == LayoutError::None && l.levels[0].size0 == 4096);
  // Cubes: 6 layers, square.
  d.type = SurfaceType::Cube;
  d.width = d.height = 32;
  d.layers = 6;
  d.levels = 6;
  CHECK(compute_layout(d, &l) == LayoutError::None && consistent(l) && l.array && l.levels[0].layer_count == 6);
  d.layers = 7;
  CHECK(compute_layout(d, &l) == LayoutError::BadSize);
  d.layers = 6;
  d.height = 16;
  CHECK(compute_layout(d, &l) == LayoutError::BadSize);
  // Tiled cube: heights aligned to 4 but not rounded to a power of two.
  d.height = d.width = 24;
  d.levels = 1;
  d.tiled = true;
  CHECK(compute_layout(d, &l) == LayoutError::None && l.levels[0].height_blocks == 24);
}

void test_layout_3d() {
  SurfaceDesc d;
  d.type = SurfaceType::Tex3D;
  d.width = 256;
  d.height = 256;
  d.depth = 8;
  d.levels = 9;
  d.cpp = 4;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::None && consistent(l));
  CHECK(l.levels[0].size0 == 1024 * 256 && l.levels[0].layer_count == 8);
  CHECK(l.levels[1].size0 == 512 * 128);                       // level 1 computes its own
  CHECK(l.levels[2].size0 == 256 * 64);                        // 0x10000 > 0xf000: computed again
  CHECK(l.levels[3].size0 == 256 * 64 && l.levels[8].size0 == 256 * 64);   // 0x4000 <= 0xf000: kept from then on
  CHECK(l.levels[3].layer_count == 1 && l.levels[2].layer_count == 2);
  CHECK(l.layer_size_1() == 64 && l.layer_size_2() == 4);
  d.levels = 12;
  CHECK(compute_layout(d, &l) == LayoutError::TooManyLevels);   // at most 11 for 3D
  d.levels = 1;
  d.depth = 2048;
  CHECK(compute_layout(d, &l) == LayoutError::BadSize);
  d.depth = 4;
  d.layers = 2;
  CHECK(compute_layout(d, &l) == LayoutError::BadSize);
}

void test_layout_tiled() {
  SurfaceDesc d;
  d.width = 64;
  d.height = 37;
  d.levels = 2;
  d.cpp = 4;
  d.tiled = true;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::None && consistent(l));
  CHECK(l.levels[0].height_blocks == 64 && l.levels[1].height_blocks == 32);   // 40 -> 64, 20 -> 32
  d.height = 3;
  d.levels = 1;
  CHECK(compute_layout(d, &l) == LayoutError::None && l.levels[0].height_blocks == 4);
}

void test_layout_refusals() {
  SurfaceLayout l;
  auto refuse = [&](SurfaceDesc d, LayoutError want) { CHECK(compute_layout(d, &l) == want); };
  SurfaceDesc d;
  d.width = 0;
  refuse(d, LayoutError::BadSize);
  d = SurfaceDesc();
  d.width = 8193;
  refuse(d, LayoutError::BadSize);
  d = SurfaceDesc();
  d.type = SurfaceType::Tex1D;
  d.height = 2;
  refuse(d, LayoutError::BadSize);
  d = SurfaceDesc();
  d.depth = 2;
  refuse(d, LayoutError::BadSize);
  d = SurfaceDesc();
  d.layers = 257;
  refuse(d, LayoutError::TooManyLayers);
  d = SurfaceDesc();
  d.width = d.height = 8;
  d.levels = 5;   // 8x8 has 4 levels
  refuse(d, LayoutError::TooManyLevels);
  d.levels = 0;
  refuse(d, LayoutError::BadSize);
  d = SurfaceDesc();
  d.cpp = 0;
  refuse(d, LayoutError::BadBlock);
  d.cpp = 17;
  refuse(d, LayoutError::BadBlock);
  d = SurfaceDesc();
  d.block_width = 0;
  refuse(d, LayoutError::BadBlock);
  // The largest allowed: 8192 x 8192 x 256 layers of 16 bytes overflows 4 GiB.
  d = SurfaceDesc();
  d.width = d.height = 8192;
  d.layers = 256;
  d.cpp = 16;
  refuse(d, LayoutError::Overflow);
  d.layers = 1;
  d.levels = 14;
  CHECK(compute_layout(d, &l) == LayoutError::None && consistent(l) && l.levels[13].width == 1);
  CHECK(layout_error_name(LayoutError::Overflow)[0] != '?');
  // Every combination of small sizes: consistent, never above the limits.
  for (uint32_t w = 1; w <= 40; w += 3)
    for (uint32_t h = 1; h <= 40; h += 5)
      for (uint32_t layers : {1u, 3u})
        for (uint32_t cpp : {1u, 2u, 4u, 8u, 16u}) {
          SurfaceDesc s;
          s.width = w;
          s.height = h;
          s.layers = layers;
          s.cpp = cpp;
          s.levels = 32u - static_cast<uint32_t>(__builtin_clz(w > h ? w : h));
          CHECK(compute_layout(s, &l) == LayoutError::None && consistent(l));
          for (uint32_t i = 0; i < l.level_count; ++i) CHECK(l.levels[i].pitch % (32 * cpp) == 0);
        }
}

}  // namespace

int main() {
  test_range();
  test_alignment();
  test_address_space();
  test_buffers();
  test_layout_2d();
  test_layout_compressed();
  test_layout_arrays();
  test_layout_3d();
  test_layout_tiled();
  test_layout_refusals();
  if (g_failed) {
    printf("AdrenoA3xxLayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxLayoutTest: all passed\n");
  return 0;
}
