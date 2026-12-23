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

// Draws, inline-to-memory, copies, barriers, reports and fences (docs/Hardware/Nvidia/TuringAndLater.md 10.10, 10.11, 11.7, 11.8,
// 11.11, 11.12): every builder's methods decoded with MemoryAndFifo's pushbuffer reader and compared with method offsets and field
// values written here as literals from TuringAndLater.Commands.md (not taken from the generated header), every refusal, and that a
// refused or short-buffer call leaves the stream as it was.
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCommands.hpp"

using namespace hardware::nv_turing;
using hardware::nv_memfifo::NvMemFifoChip;
using hardware::nv_memfifo::NvMemFifoPushCommand;
using hardware::nv_memfifo::NvMemFifoPushKind;
using hardware::nv_memfifo::NvMemFifoPushReader;
using hardware::nv_memfifo::NvMemFifoPushWriter;

namespace {

struct Delivered {
  uint32_t subc, method, value;
  bool operator==(const Delivered& o) const { return subc == o.subc && method == o.method && value == o.value; }
};

// The (subchannel, method, value) triples as the PBDMA delivers them.
uint32_t decode(const NvMemFifoChip& chip, ArrayView<const uint32_t> words, Delivered* out, uint32_t max) {
  NvMemFifoPushReader reader(chip, words);
  NvMemFifoPushCommand cmd;
  uint32_t n = 0;
  while (reader.next(&cmd)) {
    if (cmd.kind == NvMemFifoPushKind::Immediate) {
      if (n < max) out[n] = {cmd.subchannel, cmd.method, cmd.value};
      ++n;
      continue;
    }
    for (uint64_t i = 0; i < cmd.data.size(); ++i) {
      const uint32_t m = cmd.kind == NvMemFifoPushKind::Increasing      ? cmd.method + 4 * static_cast<uint32_t>(i)
                         : cmd.kind == NvMemFifoPushKind::NonIncreasing ? cmd.method
                                                                        : (i == 0 ? cmd.method : cmd.method + 4);
      if (n < max) out[n] = {cmd.subchannel, m, cmd.data[i]};
      ++n;
    }
  }
  CHECK(reader.error() == hardware::nv_memfifo::NvMemFifoPushError::None);
  return n;
}

NvMemFifoChip chip_of(uint16_t chipset) {
  NvMemFifoChip chip;
  CHECK(hardware::nv_memfifo::nvmf_describe_chip(chipset, &chip));
  return chip;
}

template <uint64_t N>
void expect(const NvMemFifoChip& chip, const NvMemFifoPushWriter& push, const Delivered (&want)[N]) {
  Delivered got[128];
  const uint32_t n = decode(chip, push.words(), got, 128);
  CHECK(n == N);
  for (uint64_t i = 0; i < N && i < n; ++i) {
    if (!(got[i] == want[i])) {
      printf("  word %llu: got subc %u method 0x%x value 0x%x, want subc %u method 0x%x value 0x%x\n",
              static_cast<unsigned long long>(i), got[i].subc, got[i].method, got[i].value, want[i].subc, want[i].method,
              want[i].value);
    }
    CHECK(got[i] == want[i]);
  }
}

void classes() {
  CHECK(nv_turing_is_3d_class(0xc597) && nv_turing_is_3d_class(0xce97) && !nv_turing_is_3d_class(0xc5c0));
  CHECK(nv_turing_is_compute_class(0xc5c0) && nv_turing_is_compute_class(0xcec0) && !nv_turing_is_compute_class(0xc597));
  CHECK(nv_turing_is_copy_class(0xc5b5) && nv_turing_is_copy_class(0xcab5) && !nv_turing_is_copy_class(0xc3b5));
  CHECK(nv_turing_is_host_class(0xc46f) && nv_turing_is_host_class(0xca6f) && !nv_turing_is_host_class(0xc36f));
}

void draws() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t buffer[128];
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_bind_index_buffer(push, 0xc597, 0x12'3456'7000ull, 0x2'0000'0040ull, NvTuringIndexSize::TwoBytes));
  {
    const Delivered want_[] = {
                         {0, 0x17c8, 0x12}, {0, 0x17cc, 0x34567000},   // SET_INDEX_BUFFER_A/B
                         {0, 0x0238, 0x2}, {0, 0x023c, 0x40},          // SET_INDEX_BUFFER_SIZE_A/B
                         {0, 0x17d8, 1},                               // SET_INDEX_BUFFER_E INDEX_SIZE TWO_BYTES
                     };
    expect(chip, push, want_);
  }
  // Refusals: misaligned, above 2^40, not a 3D class, bad size.
  NvMemFifoPushWriter p2(chip, ArrayView<uint32_t>(buffer));
  CHECK(!nv_turing_bind_index_buffer(p2, 0xc597, 0x1001, 16, NvTuringIndexSize::TwoBytes));
  CHECK(!nv_turing_bind_index_buffer(p2, 0xc597, uint64_t{1} << 40, 16, NvTuringIndexSize::OneByte));
  CHECK(!nv_turing_bind_index_buffer(p2, 0xc597, 0, uint64_t{1} << 40, NvTuringIndexSize::OneByte));
  CHECK(!nv_turing_bind_index_buffer(p2, 0xc5c0, 0x1000, 16, NvTuringIndexSize::OneByte));
  CHECK(!nv_turing_bind_index_buffer(p2, 0xc597, 0x1000, 16, static_cast<NvTuringIndexSize>(3)));

  NvMemFifoPushWriter p3(chip, ArrayView<uint32_t>(buffer));
  NvTuringVertexStream vs;
  vs.index = 5;
  vs.address = 0x45'0000'0100ull;
  vs.bytes = 0x10000;
  vs.stride = 24;
  vs.instanced = true;
  vs.frequency = 3;
  CHECK(nv_turing_bind_vertex_stream(p3, 0xc797, vs));
  {
    const Delivered want_[] = {
                       {0, 0x1c50, 24 | 1u << 12},                   // SET_VERTEX_STREAM_A_FORMAT(5): STRIDE 24, ENABLE
                       {0, 0x1c54, 0x45}, {0, 0x1c58, 0x100},        // LOCATION_A/B
                       {0, 0x1c5c, 3},                               // FREQUENCY
                       {0, 0x0628, 0}, {0, 0x062c, 0x10000},         // SET_VERTEX_STREAM_SIZE_A/B(5)
                       {0, 0x1894, 1},                               // SET_VERTEX_STREAM_INSTANCE_A(5) IS_INSTANCED
                   };
    expect(chip, p3, want_);
  }
  NvMemFifoPushWriter p4(chip, ArrayView<uint32_t>(buffer));
  vs.index = 32;
  CHECK(!nv_turing_bind_vertex_stream(p4, 0xc597, vs));
  vs.index = 0;
  vs.stride = 4096;
  CHECK(!nv_turing_bind_vertex_stream(p4, 0xc597, vs));
  vs.stride = 0;
  vs.address = uint64_t{1} << 40;
  CHECK(!nv_turing_bind_vertex_stream(p4, 0xc597, vs));
  CHECK(p4.size() == 0);

  // Indexed: topology TRIANGLES (4), INSTANCE_ITERATE_ENABLE (bit 9).
  NvMemFifoPushWriter p5(chip, ArrayView<uint32_t>(buffer));
  NvTuringDraw d;
  d.topology = 4;
  d.indexed = true;
  d.first = 6;
  d.count = 36;
  d.instance_count = 2;
  d.vertex_offset = -3;
  d.first_instance = 1;
  CHECK(nv_turing_draw(p5, 0xc597, d));
  {
    const Delivered want_[] = {
                       {0, 0x1434, 0xfffffffdu}, {0, 0x1438, 1},     // SET_GLOBAL_BASE_VERTEX_INDEX, _INSTANCE_INDEX
                       {0, 0x0260, 4 | 1u << 9}, {0, 0x0264, 2},     // SET_DRAW_CONTROL_A/B
                       {0, 0x0268, 6}, {0, 0x026c, 36},              // DRAW_INDEX_BUFFER_BEGIN_END_A/B
                   };
    expect(chip, p5, want_);
  }
  NvMemFifoPushWriter p6(chip, ArrayView<uint32_t>(buffer));
  d.indexed = false;
  d.vertex_offset = 0;
  d.topology = 0xe;   // PATCH
  CHECK(nv_turing_draw(p6, 0xc597, d));
  {
    const Delivered want_[] = {
                       {0, 0x1434, 0}, {0, 0x1438, 1},
                       {0, 0x0260, 0xe | 1u << 9}, {0, 0x0264, 2},
                       {0, 0x0270, 6}, {0, 0x0274, 36},              // DRAW_VERTEX_ARRAY_BEGIN_END_A/B
                   };
    expect(chip, p6, want_);
  }
  NvMemFifoPushWriter p7(chip, ArrayView<uint32_t>(buffer));
  d.topology = 0xf;
  CHECK(!nv_turing_draw(p7, 0xc597, d));
  d.topology = 4;
  d.vertex_offset = 1;   // non-indexed with a vertex offset
  CHECK(!nv_turing_draw(p7, 0xc597, d));
  d.vertex_offset = 0;
  CHECK(!nv_turing_draw(p7, 0xc5c0, d));
  d.count = 0;
  CHECK(nv_turing_draw(p7, 0xc597, d));   // nothing to draw
  d.count = 3;
  d.instance_count = 0;
  CHECK(nv_turing_draw(p7, 0xc597, d));
  CHECK(p7.size() == 0);

  // Too small a buffer: nothing is left behind.
  uint32_t small[5];
  NvMemFifoPushWriter p8(chip, ArrayView<uint32_t>(small));
  d.instance_count = 1;
  CHECK(!nv_turing_draw(p8, 0xc597, d));
  CHECK(p8.size() == 0 && !p8.failed());
}

void render_targets() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t buffer[64];
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
  NvTuringColorTarget ct;
  ct.index = 2;
  ct.address = 0x33'0000'4000ull;
  ct.width = 1920;
  ct.height = 1080;
  ct.format = 0xd5;
  ct.tiling.block_linear = true;
  ct.tiling.y_log2 = 4;
  ct.third_dimension = 6;
  ct.array_pitch_bytes = 0x80'0000;
  ct.layer = 1;
  CHECK(nv_turing_bind_color_target(push, 0xc597, ct));
  {
    // 0x0800 + 64 * 2: A, B, WIDTH, HEIGHT, FORMAT, MEMORY {HEIGHT 4 (7:4), BLOCKLINEAR, ARRAY_SIZE}, THIRD_DIMENSION, ARRAY_PITCH / 4,
    // LAYER.
    const Delivered want_[] = {{0, 0x0880, 0x33}, {0, 0x0884, 0x4000}, {0, 0x0888, 1920}, {0, 0x088c, 1080}, {0, 0x0890, 0xd5},
                               {0, 0x0894, 4u << 4}, {0, 0x0898, 6}, {0, 0x089c, 0x20'0000}, {0, 0x08a0, 1}};
    expect(chip, push, want_);
  }
  NvMemFifoPushWriter p2(chip, ArrayView<uint32_t>(buffer));
  ct.index = 0;
  ct.block_linear = false;
  ct.address = 0x10000;
  ct.width = 7680;
  ct.third_dimension = 1;
  ct.array_pitch_bytes = 0;
  ct.layer = 0;
  CHECK(nv_turing_bind_color_target(p2, 0xc597, ct));
  NvTuringColorTarget off;
  off.index = 7;
  off.disabled = true;
  CHECK(nv_turing_bind_color_target(p2, 0xc597, off));
  {
    const Delivered want_[] = {{0, 0x0800, 0}, {0, 0x0804, 0x10000}, {0, 0x0808, 7680}, {0, 0x080c, 1080}, {0, 0x0810, 0xd5},
                               {0, 0x0814, 1u << 12}, {0, 0x0818, 1}, {0, 0x081c, 0}, {0, 0x0820, 0},
                               {0, 0x09c0, 0}, {0, 0x09c4, 0}, {0, 0x09c8, 64}, {0, 0x09cc, 0}, {0, 0x09d0, 0},
                               {0, 0x09d4, 0}, {0, 0x09d8, 1}, {0, 0x09dc, 0}, {0, 0x09e0, 0}};
    expect(chip, p2, want_);
  }
  NvMemFifoPushWriter p3(chip, ArrayView<uint32_t>(buffer));
  ct.address = 0x10040;   // pitch: 128-byte aligned
  CHECK(!nv_turing_bind_color_target(p3, 0xc597, ct));
  ct.address = 0x10000;
  ct.layer = 1;
  CHECK(!nv_turing_bind_color_target(p3, 0xc597, ct));
  ct.layer = 0;
  ct.block_linear = true;
  ct.tiling.y_log2 = 6;
  CHECK(!nv_turing_bind_color_target(p3, 0xc597, ct));
  ct.tiling.y_log2 = 0;
  ct.array_pitch_bytes = 2;
  CHECK(!nv_turing_bind_color_target(p3, 0xc597, ct));
  ct.array_pitch_bytes = 0;
  ct.height = 1u << 17;
  CHECK(!nv_turing_bind_color_target(p3, 0xc597, ct));
  ct.height = 1;
  ct.format = 0;
  CHECK(!nv_turing_bind_color_target(p3, 0xc597, ct));
  ct.format = 0xd5;
  ct.index = 8;
  CHECK(!nv_turing_bind_color_target(p3, 0xc597, ct));
  ct.index = 0;
  CHECK(!nv_turing_bind_color_target(p3, 0xc5c0, ct));
  CHECK(p3.size() == 0);

  NvMemFifoPushWriter p4(chip, ArrayView<uint32_t>(buffer));
  const uint8_t slots[8] = {0, 1, 2, 3, 4, 5, 6, 7};
  CHECK(nv_turing_select_color_targets(p4, 0xc597, 3, slots));
  {
    uint32_t v = 3;
    for (uint32_t i = 0; i < 8; ++i) v |= i << (4 + 3 * i);
    const Delivered want_[] = {{0, 0x121c, v}};
    expect(chip, p4, want_);
  }
  const uint8_t bad[8] = {8, 0, 0, 0, 0, 0, 0, 0};
  NvMemFifoPushWriter p5(chip, ArrayView<uint32_t>(buffer));
  CHECK(!nv_turing_select_color_targets(p5, 0xc597, 1, bad));
  CHECK(!nv_turing_select_color_targets(p5, 0xc597, 9, slots));
  CHECK(p5.size() == 0);

  NvMemFifoPushWriter p6(chip, ArrayView<uint32_t>(buffer));
  NvTuringDepthTarget zt;
  zt.address = 0x44'0000'8000ull;
  zt.format = 0x13;
  zt.tiling.block_linear = true;
  zt.tiling.y_log2 = 3;
  zt.array_pitch_bytes = 0x40'0000;
  zt.width = 2048;
  zt.height = 1024;
  zt.layers = 4;
  zt.first_layer = 2;
  CHECK(nv_turing_bind_depth_target(p6, 0xc797, zt));
  NvTuringDepthTarget none;
  none.enable = false;
  CHECK(nv_turing_bind_depth_target(p6, 0xc797, none));
  {
    const Delivered want_[] = {{0, 0x0fe0, 0x44}, {0, 0x0fe4, 0x8000}, {0, 0x0fe8, 0x13}, {0, 0x0fec, 3u << 4},
                               {0, 0x0ff0, 0x10'0000}, {0, 0x1538, 1}, {0, 0x1228, 2048}, {0, 0x122c, 1024}, {0, 0x1230, 4},
                               {0, 0x179c, 2}, {0, 0x1538, 0}};
    expect(chip, p6, want_);
  }
  NvMemFifoPushWriter p7(chip, ArrayView<uint32_t>(buffer));
  zt.tiling.z_log2 = 1;
  CHECK(!nv_turing_bind_depth_target(p7, 0xc797, zt));
  zt.tiling.z_log2 = 0;
  zt.first_layer = 4;
  CHECK(!nv_turing_bind_depth_target(p7, 0xc797, zt));
  zt.first_layer = 0;
  zt.format = 0x20;
  CHECK(!nv_turing_bind_depth_target(p7, 0xc797, zt));
  zt.format = 0x13;
  zt.tiling.block_linear = false;
  CHECK(!nv_turing_bind_depth_target(p7, 0xc797, zt));
  CHECK(p7.size() == 0);
}

void inline_to_memory() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t buffer[64];
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
  const uint32_t data[3] = {0xa, 0xb, 0xc};
  CHECK(nv_turing_inline_to_memory(push, 0xa140, 0x3'0000'1000ull, ArrayView<const uint32_t>(data)));
  {
    const Delivered want_[] = {
                         {2, 0x0180, 12}, {2, 0x0184, 1},             // LINE_LENGTH_IN, LINE_COUNT
                         {2, 0x0188, 3}, {2, 0x018c, 0x1000},         // OFFSET_OUT_UPPER, OFFSET_OUT
                         {2, 0x0190, 12},                             // PITCH_OUT
                         {2, 0x01b0, 0x41},                           // LAUNCH_DMA: PITCH (bit 0), SYSMEMBAR_DISABLE (bit 6)
                         {2, 0x01b4, 0xa}, {2, 0x01b4, 0xb}, {2, 0x01b4, 0xc},
                     };
    expect(chip, push, want_);
  }
  NvMemFifoPushWriter p2(chip, ArrayView<uint32_t>(buffer));
  CHECK(!nv_turing_inline_to_memory(p2, 0xa140, 0x1002, ArrayView<const uint32_t>(data)));
  CHECK(!nv_turing_inline_to_memory(p2, 0xa140, uint64_t{1} << 57, ArrayView<const uint32_t>(data)));
  CHECK(!nv_turing_inline_to_memory(p2, 0xa140, 0x1000, ArrayView<const uint32_t>()));
  CHECK(!nv_turing_inline_to_memory(p2, 0xc597, 0x1000, ArrayView<const uint32_t>(data)));   // no I2M methods listed
  CHECK(!nv_turing_inline_to_memory(p2, 0xc5c0, 0x1000, ArrayView<const uint32_t>(data)));   // no LOAD_INLINE_DATA listed
  CHECK(!nv_turing_inline_to_memory(p2, 0xcd40, 0x1000, ArrayView<const uint32_t>(data)));   // no methods listed
  CHECK(p2.size() == 0);
}

void remaps() {
  NvTuringRemap r;
  uint32_t w = 0;
  CHECK(nv_turing_remap_components(r, &w));
  CHECK(w == (0u | 1u << 4 | 2u << 8 | 3u << 12 | 3u << 16 | 3u << 20 | 3u << 24));
  r.component_bytes = 0;
  CHECK(!nv_turing_remap_components(r, &w));
  r.component_bytes = 5;
  CHECK(!nv_turing_remap_components(r, &w));
  r.component_bytes = 1;
  r.dst_components = 0;
  CHECK(!nv_turing_remap_components(r, &w));
  r.dst_components = 1;
  r.dst[1] = static_cast<NvTuringRemapSource>(7);
  CHECK(!nv_turing_remap_components(r, &w));

  using S = NvTuringRemapSource;
  NvTuringRemap out;
  CHECK(nv_turing_zs_aspect_copies(NvTuringZsClass::Z24S8, NvTuringAspect::Stencil) == 1);
  CHECK(nv_turing_zs_aspect_copies(NvTuringZsClass::ZF32X24S8, NvTuringAspect::Stencil) == 2);
  CHECK(nv_turing_zs_aspect_copies(NvTuringZsClass::S8Z24, NvTuringAspect::Depth) == 0);
  CHECK(nv_turing_zs_aspect_remap(NvTuringZsClass::Z24S8, NvTuringAspect::Depth, true, 0, &out));
  CHECK(out.component_bytes == 1 && out.dst[0] == S::SrcX && out.dst[1] == S::SrcY && out.dst[2] == S::SrcZ && out.dst[3] == S::NoWrite);
  CHECK(nv_turing_zs_aspect_remap(NvTuringZsClass::Z24S8, NvTuringAspect::Stencil, false, 0, &out));
  CHECK(out.component_bytes == 1 && out.dst[0] == S::NoWrite && out.dst[3] == S::SrcX);
  CHECK(!nv_turing_zs_aspect_remap(NvTuringZsClass::Z24S8, NvTuringAspect::Stencil, false, 1, &out));
  CHECK(nv_turing_zs_aspect_remap(NvTuringZsClass::ZF32X24S8, NvTuringAspect::Depth, true, 0, &out));
  CHECK(out.component_bytes == 4 && out.dst[0] == S::SrcX && out.dst[1] == S::NoWrite);
  // Buffer to image: widen (1-byte, X = X), then place (2-byte, Z = X).
  CHECK(nv_turing_zs_aspect_remap(NvTuringZsClass::ZF32X24S8, NvTuringAspect::Stencil, true, 0, &out));
  CHECK(out.component_bytes == 1 && out.dst[0] == S::SrcX && out.dst[2] == S::NoWrite);
  CHECK(nv_turing_zs_aspect_remap(NvTuringZsClass::ZF32X24S8, NvTuringAspect::Stencil, true, 1, &out));
  CHECK(out.component_bytes == 2 && out.dst[0] == S::NoWrite && out.dst[2] == S::SrcX);
  // Image to buffer: take out (2-byte, X = Z), then narrow (1-byte, X = X).
  CHECK(nv_turing_zs_aspect_remap(NvTuringZsClass::ZF32X24S8, NvTuringAspect::Stencil, false, 0, &out));
  CHECK(out.component_bytes == 2 && out.dst[0] == S::SrcZ && out.dst[2] == S::NoWrite);
  CHECK(nv_turing_zs_aspect_remap(NvTuringZsClass::ZF32X24S8, NvTuringAspect::Stencil, false, 1, &out));
  CHECK(out.component_bytes == 1 && out.dst[0] == S::SrcX);
  CHECK(!nv_turing_zs_aspect_remap(NvTuringZsClass::ZF32X24S8, NvTuringAspect::Stencil, false, 2, &out));
  CHECK(!nv_turing_zs_aspect_remap(NvTuringZsClass::S8Z24, NvTuringAspect::Stencil, false, 0, &out));
}

void copies() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t buffer[128];
  // Pitch to block linear with a remap and a semaphore.
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
  NvTuringCopy c;
  c.src.address = 0x1'0000'0000ull;
  c.src.pitch = 256;
  c.dst.address = 0x2'0000'0000ull;
  c.dst.block_linear = true;
  c.dst.tiling.block_linear = true;
  c.dst.tiling.y_log2 = 4;
  c.dst.tiling.z_log2 = 1;
  c.dst.width_bytes = 1024;
  c.dst.height = 64;
  c.dst.depth = 2;
  c.dst.layer = 0;
  c.dst.origin_x = 16;
  c.dst.origin_y = 8;
  c.line_length = 64;
  c.line_count = 32;
  c.remap_enable = true;
  c.remap.const_a = 0x11;
  c.remap.const_b = 0x22;
  c.semaphore = true;
  c.semaphore_address = 0x5'0000'0010ull;
  c.semaphore_payload = 7;
  CHECK(nv_turing_copy(push, 0xc5b5, c));
  const uint32_t remap = 0u | 1u << 4 | 2u << 8 | 3u << 12 | 3u << 16 | 3u << 20 | 3u << 24;
  // LAUNCH_DMA: NON_PIPELINED (2), FLUSH_ENABLE (bit 2), FOUR_WORD semaphore (2 << 3), SRC PITCH (bit 7), DST BLOCKLINEAR,
  // MULTI_LINE (bit 9), REMAP (bit 10).
  const uint32_t launch = 2 | 1u << 2 | 2u << 3 | 1u << 7 | 1u << 9 | 1u << 10;
  {
    const Delivered want_[] = {
                         {4, 0x0240, 5}, {4, 0x0244, 0x10}, {4, 0x0248, 7},           // SET_SEMAPHORE_A/B, PAYLOAD
                         {4, 0x0400, 1}, {4, 0x0404, 0}, {4, 0x0408, 2}, {4, 0x040c, 0},   // OFFSET_IN/OUT
                         {4, 0x0410, 256}, {4, 0x0414, 0}, {4, 0x0418, 64}, {4, 0x041c, 32},
                         {4, 0x0700, 0x11}, {4, 0x0704, 0x22}, {4, 0x0708, remap},     // SET_REMAP_CONST_A/B, COMPONENTS
                         // SET_DST_BLOCK_SIZE {WIDTH ONE_GOB, HEIGHT 4, DEPTH 1, GOB_HEIGHT FERMI_8 (1 << 12)}, WIDTH..LAYER
                         {4, 0x070c, 4u << 4 | 1u << 8 | 1u << 12}, {4, 0x0710, 1024}, {4, 0x0714, 64}, {4, 0x0718, 2},
                         {4, 0x071c, 0},
                         {4, 0x0744, 0}, {4, 0x0748, 0}, {4, 0x074c, 16}, {4, 0x0750, 8},   // SRC/DST_ORIGIN_X/Y
                         {4, 0x0300, launch},
                     };
    expect(chip, push, want_);
  }
  // KIND_BPP only on 0xcab5.
  NvMemFifoPushWriter p2(chip, ArrayView<uint32_t>(buffer));
  c.dst.gob = NvTuringGobType::Blackwell16Bit;
  CHECK(!nv_turing_copy(p2, 0xc9b5, c));
  CHECK(nv_turing_copy(p2, 0xcab5, c));
  Delivered got[64];
  const uint32_t n = decode(chip, p2.words(), got, 64);
  bool found = false;
  for (uint32_t i = 0; i < n; ++i) {
    if (got[i].method == 0x070c) found = got[i].value == (4u << 4 | 1u << 8 | 1u << 12 | 2u << 16);   // KIND_BPP BL_16
  }
  CHECK(found);
  NvMemFifoPushWriter p3(chip, ArrayView<uint32_t>(buffer));
  c.dst.gob = NvTuringGobType::FermiZS;
  CHECK(!nv_turing_copy(p3, 0xcab5, c));
  c.dst.gob = NvTuringGobType::TuringColor2D;
  c.dst.tiling.y_log2 = 6;
  CHECK(!nv_turing_copy(p3, 0xc5b5, c));
  c.dst.tiling.y_log2 = 4;
  c.dst.tiling.x_log2 = 1;
  CHECK(!nv_turing_copy(p3, 0xc5b5, c));
  c.dst.tiling.x_log2 = 0;
  c.semaphore_address = 0x18;
  CHECK(!nv_turing_copy(p3, 0xc5b5, c));
  c.semaphore_address = 0x10;
  c.src.address = uint64_t{1} << 49;
  CHECK(!nv_turing_copy(p3, 0xc5b5, c));
  c.src.address = 0;
  c.line_count = 0;
  CHECK(!nv_turing_copy(p3, 0xc5b5, c));
  c.line_count = 1;
  c.dst.height = 0;
  CHECK(!nv_turing_copy(p3, 0xc5b5, c));
  c.dst.height = 1;
  CHECK(!nv_turing_copy(p3, 0xc597, c));
  CHECK(p3.size() == 0);

  // 3 x 128 KiB + 100: one multi-line launch, then a pipelined line that flushes.
  NvMemFifoPushWriter p4(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_copy_buffer(p4, 0xc7b5, 0x10000, 0x9'0000'0000ull, 3 * 0x20000 + 100));
  {
    const Delivered want_[] = {
                       {4, 0x0400, 0}, {4, 0x0404, 0x10000}, {4, 0x0408, 9}, {4, 0x040c, 0},
                       {4, 0x0410, 0x20000}, {4, 0x0414, 0x20000}, {4, 0x0418, 0x20000}, {4, 0x041c, 3},
                       {4, 0x0300, 2 | 1u << 7 | 1u << 8 | 1u << 9},
                       {4, 0x0400, 0}, {4, 0x0404, 0x70000}, {4, 0x0408, 9}, {4, 0x040c, 0x60000},
                       {4, 0x0410, 100}, {4, 0x0414, 100}, {4, 0x0418, 100}, {4, 0x041c, 1},
                       {4, 0x0300, 1 | 1u << 2 | 1u << 7 | 1u << 8},
                   };
    expect(chip, p4, want_);
  }
  NvMemFifoPushWriter p5(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_copy_buffer(p5, 0xc7b5, 0, 0, 0));
  CHECK(!nv_turing_copy_buffer(p5, 0xc7b5, (uint64_t{1} << 49) - 4, 0, 8));
  CHECK(p5.size() == 0);
  // A short buffer stops after the first launch: the whole copy is taken back.
  uint32_t small[12];
  NvMemFifoPushWriter p6(chip, ArrayView<uint32_t>(small));
  CHECK(!nv_turing_copy_buffer(p6, 0xc7b5, 0, 0x100000, 0x20000 + 4));
  CHECK(p6.size() == 0 && !p6.failed());

  NvMemFifoPushWriter p7(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_copy_wait(p7, 0xc5b5));
  {
    const Delivered want_[] = {{4, 0x0418, 0}, {4, 0x041c, 0}, {4, 0x0300, 2 | 1u << 7 | 1u << 8}};
    expect(chip, p7, want_);
  }
}

void barriers() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t buffer[64];
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_barrier(push, 0xc597, 0xc46f, kNvTuringBarrierAll & ~kNvTuringBarrierQmdRewritten));
  {
    const Delivered want_[] = {
                         {0, 0x0110, 0},                         // WAIT_FOR_IDLE
                         {0, 0x021c, 1u << 4 | 1u << 2},         // INVALIDATE_SHADER_CACHES DATA (bit 4), FLUSH_DATA (bit 2)
                         {0, 0x1288, 0},                         // INVALIDATE_TEXTURE_DATA_CACHE_NO_WFI LINES ALL
                         {0, 0x027c, 0},                         // INVALIDATE_RASTER_CACHE_NO_WFI
                         {0, 0x0da4, 1u << 4 | 1u << 12},        // INVALIDATE_SHADER_CACHES_NO_WFI GLOBAL_DATA, CONSTANT
                         {0, 0x1428, 0},                         // INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI
                         {0, 0x1424, 0},                         // INVALIDATE_SAMPLER_CACHE_NO_WFI
                         {0, 0x0050, 0},                         // host SET_REFERENCE
                         {0, 0x056c, 0},                         // MME_DMA_SYSMEMBAR
                     };
    expect(chip, push, want_);
  }
  NvMemFifoPushWriter p2(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_barrier(p2, 0xc5c0, 0, kNvTuringBarrierShaderGlobalAndConstants | kNvTuringBarrierTextureHeaders |
                                             kNvTuringBarrierQmdRewritten));
  {
    const Delivered want_[] = {
                       {1, 0x1698, 1u << 4 | 1u << 12},          // compute INVALIDATE_SHADER_CACHES_NO_WFI
                       {1, 0x0244, 0},                           // compute INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI
                       {1, 0x0298, 0},                           // INVALIDATE_SKED_CACHES
                   };
    expect(chip, p2, want_);
  }
  NvMemFifoPushWriter p3(chip, ArrayView<uint32_t>(buffer));
  CHECK(!nv_turing_barrier(p3, 0xc5c0, 0, kNvTuringBarrierRenderTargetAsTexture));
  CHECK(!nv_turing_barrier(p3, 0xc5c0, 0xc46f, kNvTuringBarrierMacroReadsMemory));
  CHECK(!nv_turing_barrier(p3, 0xc597, 0, kNvTuringBarrierQmdRewritten));
  CHECK(!nv_turing_barrier(p3, 0xc597, 0xc96f, kNvTuringBarrierMacroReadsMemory));   // no SET_REFERENCE on Blackwell
  CHECK(!nv_turing_barrier(p3, 0xc597, 0, 0));
  CHECK(!nv_turing_barrier(p3, 0xc597, 0, 1u << 9));
  CHECK(!nv_turing_barrier(p3, 0xc5b5, 0, kNvTuringBarrierWaitForIdle));
  CHECK(p3.size() == 0);

  // CPU writes: before Hopper SET_REFERENCE 0 + MEM_OP_D L2_SYSMEM_INVALIDATE (0xe << 27).
  NvMemFifoPushWriter p4(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_cpu_writes_barrier(p4, 0xc46f));
  {
    const Delivered want_[] = {{0, 0x0050, 0}, {0, 0x0028, 0}, {0, 0x002c, 0}, {0, 0x0030, 0}, {0, 0x0034, 0xeu << 27}};
    expect(chip, p4, want_);
  }
  const NvMemFifoChip hopper = chip_of(0x180);
  NvMemFifoPushWriter p5(hopper, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_cpu_writes_barrier(p5, 0xc86f));
  // WFI, MEM_OP_C MEMBAR_TYPE SYS_MEMBAR, MEM_OP_D MEMBAR (5 << 27), then the invalidate.
  {
    const Delivered want_[] = {{0, 0x0078, 0},
                                         {0, 0x0028, 0}, {0, 0x002c, 0}, {0, 0x0030, 0}, {0, 0x0034, 5u << 27},
                                         {0, 0x0028, 0}, {0, 0x002c, 0}, {0, 0x0030, 0}, {0, 0x0034, 0xeu << 27}};
    expect(hopper, p5, want_);
  }
  NvMemFifoPushWriter p6(chip, ArrayView<uint32_t>(buffer));
  CHECK(!nv_turing_cpu_writes_barrier(p6, 0xc96f));
  CHECK(!nv_turing_cpu_writes_barrier(p6, 0xca6f));
  CHECK(!nv_turing_cpu_writes_barrier(p6, 0xc597));
  CHECK(p6.size() == 0);
}

void reports() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t buffer[64];
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
  NvTuringReport r;
  r.address = 0x12'0000'0004ull;
  r.payload = 1;
  CHECK(nv_turing_report(push, 0xc597, r));
  r.kind = NvTuringReportKind::Timestamp;
  r.address = 0x12'0000'0010ull;
  r.pipeline_location = 0x2;
  CHECK(nv_turing_report(push, 0xc597, r));
  {
    const Delivered want_[] = {
                         // RELEASE, AFTER_ALL_PRECEEDING_WRITES (bit 4), PIPELINE_LOCATION ALL (0xf << 12), ONE_WORD (bit 28)
                         {0, 0x1b00, 0x12}, {0, 0x1b04, 4}, {0, 0x1b08, 1}, {0, 0x1b0c, 0x1000f010u},
                         {0, 0x1b00, 0x12}, {0, 0x1b04, 0x10}, {0, 0x1b08, 1}, {0, 0x1b0c, 0x10u | 2u << 12},
                     };
    expect(chip, push, want_);
  }
  NvMemFifoPushWriter p2(chip, ArrayView<uint32_t>(buffer));
  const uint32_t counters[2] = {0x15, 0x1};
  CHECK(nv_turing_query_counters(p2, 0xc597, 0x4000, ArrayView<const uint32_t>(counters)));
  // REPORT_ONLY (2), FLUSH_DISABLE (bit 2), REPORT << 23, FOUR_WORDS.
  {
    const Delivered want_[] = {
                       {0, 0x1b00, 0}, {0, 0x1b04, 0x4000}, {0, 0x1b08, 0}, {0, 0x1b0c, 2u | 1u << 2 | 0x15u << 23},
                       {0, 0x1b00, 0}, {0, 0x1b04, 0x4010}, {0, 0x1b08, 0}, {0, 0x1b0c, 2u | 1u << 2 | 0x1u << 23},
                   };
    expect(chip, p2, want_);
  }
  NvMemFifoPushWriter p3(chip, ArrayView<uint32_t>(buffer));
  r.kind = NvTuringReportKind::Availability;
  r.address = 0x8000;
  CHECK(nv_turing_report(p3, 0xc5c0, r));
  r.kind = NvTuringReportKind::Timestamp;
  CHECK(nv_turing_report(p3, 0xc5c0, r));
  {
    const Delivered want_[] = {
                       {1, 0x0110, 0}, {1, 0x1b00, 0}, {1, 0x1b04, 0x8000}, {1, 0x1b08, 1}, {1, 0x1b0c, 1u << 28},
                       {1, 0x0110, 0}, {1, 0x1b00, 0}, {1, 0x1b04, 0x8000}, {1, 0x1b08, 1}, {1, 0x1b0c, 0},
                   };
    expect(chip, p3, want_);
  }
  NvMemFifoPushWriter p4(chip, ArrayView<uint32_t>(buffer));
  r.kind = NvTuringReportKind::Counter;
  CHECK(!nv_turing_report(p4, 0xc5c0, r));     // no REPORT_ONLY on compute
  r.kind = NvTuringReportKind::Timestamp;
  r.address = 0x8004;                           // four words need 16-byte alignment
  CHECK(!nv_turing_report(p4, 0xc597, r));
  r.address = uint64_t{1} << 40;
  CHECK(!nv_turing_report(p4, 0xc597, r));
  r.address = 0x8000;
  r.pipeline_location = 0x10;
  CHECK(!nv_turing_report(p4, 0xc597, r));
  r.pipeline_location = 0;
  CHECK(!nv_turing_report(p4, 0xc5b5, r));
  CHECK(!nv_turing_query_counters(p4, 0xc597, 0x4000, ArrayView<const uint32_t>()));
  CHECK(!nv_turing_query_counters(p4, 0xc597, (uint64_t{1} << 40) - 16, ArrayView<const uint32_t>(counters)));
  const uint32_t too_big[1] = {32};
  CHECK(!nv_turing_query_counters(p4, 0xc597, 0x4000, ArrayView<const uint32_t>(too_big)));
  CHECK(p4.size() == 0);

  NvMemFifoPushWriter p5(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_copy_release(p5, 0xc5b5, 0x3'0000'0020ull, 9, false));
  CHECK(nv_turing_copy_release(p5, 0xc5b5, 0x3'0000'0020ull, 10, true));
  {
    const Delivered want_[] = {
                       {4, 0x0240, 3}, {4, 0x0244, 0x20}, {4, 0x0248, 9}, {4, 0x0300, 1u << 2 | 2u << 3},
                       {4, 0x0240, 3}, {4, 0x0244, 0x20}, {4, 0x0248, 10}, {4, 0x0418, 0}, {4, 0x041c, 0},
                       {4, 0x0300, 2 | 1u << 2 | 2u << 3 | 1u << 7 | 1u << 8},
                   };
    expect(chip, p5, want_);
  }
  NvMemFifoPushWriter p6(chip, ArrayView<uint32_t>(buffer));
  CHECK(!nv_turing_copy_release(p6, 0xc5b5, 0x28, 0, false));
  CHECK(!nv_turing_copy_release(p6, 0xc5b5, uint64_t{1} << 49, 0, false));
  CHECK(!nv_turing_copy_release(p6, 0xc5c0, 0x20, 0, false));
  CHECK(p6.size() == 0);
}

void fences() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t buffer[64];
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_fence_release(push, 0xc46f, 0, 0x7'0000'0040ull, 42));
  // SEM_ADDR_LO/HI, PAYLOAD_LO/HI, SEM_EXECUTE RELEASE (1) | RELEASE_WFI (bit 20); MEM_OP system membar; NON_STALL_INTERRUPT.
  {
    const Delivered want_[] = {
                         {0, 0x005c, 0x40}, {0, 0x0060, 7}, {0, 0x0064, 42}, {0, 0x0068, 0}, {0, 0x006c, 1u | 1u << 20},
                         {0, 0x0028, 0}, {0, 0x002c, 0}, {0, 0x0030, 0}, {0, 0x0034, 5u << 27},
                         {0, 0x0020, 0},
                     };
    expect(chip, push, want_);
  }
  NvMemFifoPushWriter p2(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_fence_acquire(p2, 0xc56f, 0, 0x7'0000'0040ull, 41));
  // ACQ_CIRC_GEQ (3) | ACQUIRE_SWITCH_TSG (bit 12).
  {
    const Delivered want_[] = {
                       {0, 0x005c, 0x40}, {0, 0x0060, 7}, {0, 0x0064, 41}, {0, 0x0068, 0}, {0, 0x006c, 3u | 1u << 12},
                   };
    expect(chip, p2, want_);
  }
  NvMemFifoPushWriter p3(chip, ArrayView<uint32_t>(buffer));
  CHECK(!nv_turing_fence_release(p3, 0xc46f, 0, 0x42, 1));            // misaligned: MemoryAndFifo refuses
  CHECK(!nv_turing_fence_release(p3, 0xc46f, 0, uint64_t{1} << 40, 1));
  CHECK(!nv_turing_fence_release(p3, 0xc46f, 8, 0x40, 1));
  CHECK(!nv_turing_fence_release(p3, 0xc597, 0, 0x40, 1));
  CHECK(!nv_turing_fence_acquire(p3, 0xc96f, 0, 0x40, 1));             // no ACQUIRE_SWITCH_TSG on Blackwell
  CHECK(p3.size() == 0 && !p3.failed());
  // A buffer that holds the semaphore but not the membar: nothing is left.
  uint32_t small[8];
  NvMemFifoPushWriter p4(chip, ArrayView<uint32_t>(small));
  CHECK(!nv_turing_fence_release(p4, 0xc46f, 0, 0x40, 1));
  CHECK(p4.size() == 0 && !p4.failed());
}

}  // namespace

int main() {
  classes();
  draws();
  render_targets();
  inline_to_memory();
  remaps();
  copies();
  barriers();
  reports();
  fences();
  return nvturingtest::report("NvTuringCommandsTest");
}
