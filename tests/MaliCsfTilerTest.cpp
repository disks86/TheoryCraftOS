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

// The tiler state of the Mali CSF driver (MaliValhallCsf/MaliCsfTiler) against docs/Hardware/Arm/MaliValhallCsf.md 11 and MaliValhallJm.md 11.9:
// hierarchy masks worked out by hand from the document's rule (the spread masks, the shift for large frames, the tile-size cut, trimming to the
// budget, 8 and 16 bytes per bin, 0 on v12+ when everything fits), and the Tiler Heap and Tiler Context descriptors on v10, v12 and v14 read back
// word by word from the Descriptors companion's positions; every arena size below what they take; every refused frame.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfTiler.hpp"

using namespace hardware;
using namespace hardware::mali_csf;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kTwoMiB = 2u << 20;

void test_bins() {
  // 1920 x 1080: level 0 120 x 68 = 8160 bins, then 2040, 510, 135, 40, 12, 4, 1: 10902 in all, 10904 rounded.
  CHECK(bin_pointer_bytes(10, 0xFF, 1920, 1080) == 10904ull * 8);
  CHECK(bin_pointer_bytes(12, 0xFF, 1920, 1080) == 10904ull * 16);
  CHECK(bin_pointer_bytes(10, 0x1, 1920, 1080) == 8160ull * 8 && bin_pointer_bytes(10, 0x80, 1920, 1080) == 8 * 8);
  CHECK(bin_pointer_bytes(10, 0, 1920, 1080) == 0 && bin_pointer_bytes(10, 0x1, 1, 1) == 64);
}

void test_masks() {
  uint32_t m = 99;
  // All 8 levels fit 2 MiB - 64.
  CHECK(hierarchy_mask(10, 8, 1920, 1080, 256, kTwoMiB - 64, &m) == Status::Ok && m == 0xFF);
  // v12+: everything fits, the hardware chooses.
  CHECK(hierarchy_mask(12, 8, 1920, 1080, 256, kTwoMiB - 64, &m) == Status::Ok && m == 0);
  CHECK(hierarchy_mask(14, 8, 1920, 1080, 256, kTwoMiB - 64, &m) == Status::Ok && m == 0);
  // A budget of 1000 bytes: levels 0..3 go (21952, 5632, 1536 bytes are too many), 57 bins -> 64 -> 512 bytes fit.
  CHECK(hierarchy_mask(10, 8, 1920, 1080, 256, 1000, &m) == Status::Ok && m == 0xF0);
  // v12 with the same budget: does not fit with every level, so the v10 rule runs with 16 bytes per bin: 64 x 16 = 1024 > 1000, level 4 goes too
  // (17 bins -> 24 -> 384 bytes).
  CHECK(hierarchy_mask(12, 8, 1920, 1080, 256, 1000, &m) == Status::Ok && m == 0xE0);
  // Fewer levels: the spread masks.
  const uint32_t spread[8] = {0, 0x80, 0x82, 0xA2, 0xAA, 0xEA, 0xEE, 0xFE};
  for (uint32_t l = 1; l < 8; ++l) CHECK(hierarchy_mask(10, l, 1920, 1080, 256, kTwoMiB - 64, &m) == Status::Ok && m == spread[l]);
  // A large frame: 8192 / 16 = 512, 10 significant bits > 8: shifted by 2.
  CHECK(hierarchy_mask(10, 4, 8192, 8192, 256, 64ull << 20, &m) == Status::Ok && m == (0xAAu << 2));
  // 13 levels: (1 << 13) - 1, no shift (n = 10 <= 13).
  CHECK(hierarchy_mask(10, 13, 8192, 8192, 256, 64ull << 20, &m) == Status::Ok && m == 0x1FFF);
  // 32 x 32 tiles: level 0 (16 x 16 bins) is finer than a tile.
  CHECK(hierarchy_mask(10, 8, 1920, 1080, 1024, kTwoMiB - 64, &m) == Status::Ok && m == 0xFE);
  CHECK(hierarchy_mask(10, 8, 1920, 1080, 512, kTwoMiB - 64, &m) == Status::Ok && m == 0xFE);   // 32 x 16: still more than one level-0 bin
  // Nothing fits: OutOfMemory, and the mask is left 0.
  CHECK(hierarchy_mask(10, 8, 1920, 1080, 256, 63, &m) == Status::OutOfMemory && m == 0);
  CHECK(hierarchy_mask(10, 8, 1920, 1080, 256, 64, &m) == Status::Ok && m == 0xC0);   // levels 6 and 7: 4 + 1 bins -> 8 -> 64 bytes
  // Refused.
  CHECK(hierarchy_mask(10, 8, 0, 1080, 256, kTwoMiB, &m) == Status::InvalidArgument);
  CHECK(hierarchy_mask(10, 8, 65537, 1080, 256, kTwoMiB, &m) == Status::InvalidArgument);
  CHECK(hierarchy_mask(10, 0, 1920, 1080, 256, kTwoMiB, &m) == Status::InvalidArgument);
  CHECK(hierarchy_mask(10, 14, 1920, 1080, 256, kTwoMiB, &m) == Status::InvalidArgument);
  CHECK(hierarchy_mask(10, 8, 1920, 1080, 300, kTwoMiB, &m) == Status::InvalidArgument);
  CHECK(hierarchy_mask(10, 8, 1920, 1080, 0, kTwoMiB, &m) == Status::InvalidArgument);
}

uint32_t word(const std::vector<uint8_t>& m, uint64_t at) {
  return uint32_t{m[at]} | uint32_t{m[at + 1]} << 8 | uint32_t{m[at + 2]} << 16 | uint32_t{m[at + 3]} << 24;
}
uint64_t word64(const std::vector<uint8_t>& m, uint64_t at) { return uint64_t{word(m, at)} | uint64_t{word(m, at + 4)} << 32; }

constexpr uint64_t kArenaVa = 0x0000'0040'0000'0000ull;

TilerFrame frame_of() {
  TilerFrame f;
  f.width = 1920;
  f.height = 1080;
  f.layers = 2;
  f.layer_offset = -1;
  f.sample_pattern = 2;
  f.first_provoking_vertex = true;
  f.first_chunk_va = 0x0000'0041'0020'0000ull;
  f.chunk_size = 2u << 20;
  f.geometry_buffer_va = 0x0000'0042'0000'0000ull;
  f.geometry_buffer_bytes = 0x20000;
  return f;
}

void check_encode(uint32_t arch) {
  std::vector<uint8_t> host(4096, 0xCD);
  DescriptorArena arena(ByteView(host.data(), host.size()), kArenaVa);
  TilerFrame f = frame_of();
  if (arch >= 14) f.layer_offset = 0;
  TilerEncoded out;
  CHECK(encode_tiler(arch, f, arena, &out) == Status::Ok);
  // Tiler Heap: Buffer (9), Tiler heap buffer type (Descriptors companion), size, base, bottom = base + 64, top = base + chunk size.
  const uint64_t h = out.heap_va - kArenaVa;
  const int64_t tiler_heap = descriptor_enum("Buffer Type", "Tiler heap", arch);
  CHECK(out.heap_va % 32 == 0 && tiler_heap >= 0 && word(host, h) == (9u | static_cast<uint32_t>(tiler_heap) << 4));
  CHECK(word(host, h + 4) == (2u << 20) && word64(host, h + 8) == f.first_chunk_va && word64(host, h + 16) == f.first_chunk_va + 64 &&
        word64(host, h + 24) == f.first_chunk_va + (2u << 20));
  // Tiler Context.
  const uint64_t c = out.context_va - kArenaVa;
  const uint32_t mask = arch >= 12 ? 0 : 0xFF;
  CHECK(out.context_va % 64 == 0 && out.hierarchy_mask == mask);
  CHECK(word64(host, c) == 0);   // polygon list: none (the tiler uses the heap)
  const uint32_t w2 = mask | 2u << 13 | 1u << 18 | (arch >= 12 ? 8u << 20 : 0u);   // effective tile size log2(256)
  CHECK(word(host, c + 8) == w2);
  CHECK(word(host, c + 12) == (1919u | 1079u << 16));
  CHECK(word(host, c + 16) == (arch >= 14 ? 1u : (1u | 0x1FFu << 8)));   // layers 2 - 1; layer offset -1 (9 bits) before v14
  CHECK(word64(host, c + 24) == out.heap_va);
  CHECK(word64(host, c + 32) == (f.geometry_buffer_va | 0x20));   // size 0x20000 >> 12
  for (uint32_t w = 10; w < 32; ++w) CHECK(word(host, c + 4 * w) == 0);   // completed top/bottom and the private state zeroed
  // Every arena below what it takes: OutOfMemory.
  const uint64_t needed = arena.used();
  for (uint64_t size = 0; size < needed; size += 8) {
    std::vector<uint8_t> small(size + 1);
    DescriptorArena a(ByteView(small.data(), size), kArenaVa);
    TilerEncoded o;
    CHECK(encode_tiler(arch, f, a, &o) == Status::OutOfMemory);
  }
}

void test_refusals() {
  std::vector<uint8_t> host(4096);
  DescriptorArena arena(ByteView(host.data(), host.size()), kArenaVa);
  TilerEncoded out;
  TilerFrame f = frame_of();
  CHECK(encode_tiler(10, f, arena, &out) == Status::Ok);
  f.first_chunk_va = 0;
  CHECK(encode_tiler(10, f, arena, &out) == Status::InvalidArgument);
  f = frame_of();
  f.first_chunk_va += 0x800;
  CHECK(encode_tiler(10, f, arena, &out) == Status::InvalidArgument);
  f = frame_of();
  f.chunk_size = 64;
  CHECK(encode_tiler(10, f, arena, &out) == Status::InvalidArgument);
  f = frame_of();
  f.layers = 0;
  CHECK(encode_tiler(10, f, arena, &out) == Status::InvalidArgument);
  f.layers = 257;
  CHECK(encode_tiler(10, f, arena, &out) == Status::InvalidArgument);
  f = frame_of();
  f.geometry_buffer_va += 8;
  CHECK(encode_tiler(10, f, arena, &out) == Status::InvalidArgument);
  f = frame_of();
  f.layer_offset = 300;   // 9-bit signed field
  CHECK(encode_tiler(10, f, arena, &out) == Status::InvalidArgument);
  f = frame_of();
  CHECK(encode_tiler(14, f, arena, &out) == Status::InvalidArgument);   // a layer offset on v14
  f = frame_of();
  f.width = 0;
  CHECK(encode_tiler(10, f, arena, &out) == Status::InvalidArgument);
  CHECK(encode_tiler(9, frame_of(), arena, &out) == Status::Unsupported || encode_tiler(9, frame_of(), arena, &out) == Status::InvalidArgument);
}

}  // namespace

int main() {
  test_bins();
  test_masks();
  check_encode(10);
  check_encode(11);
  check_encode(12);
  check_encode(14);
  test_refusals();
  if (g_failed) {
    printf("MaliCsfTilerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfTilerTest: all passed\n");
  return 0;
}
