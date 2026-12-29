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

// The fragment side of a Mali CSF render pass (MaliValhallCsf/MaliCsfFramebuffer) against docs/Hardware/Arm/MaliValhallCsf.md 10.10 and 11, the
// Descriptors and Commands companions and MaliValhallJm.md 11.8: the tile-size rule worked out by hand, the sample-position tables, the framebuffer
// descriptor of v10..v13 (Parameters, ZS CRC Extension, Render Targets) and the v14 staging-register image read back word by word at the companion's
// bit positions, the fragment job run through the stream model (tests/FakeMaliCsfStream.hpp: the registers RUN_FRAGMENT / RUN_FRAGMENT2 see, the
// completed chunk range FINISH_FRAGMENT names); every arena size below the needed one and every refused description.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeMaliCsfStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfFramebuffer.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using fake_mali_csf::Memory;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kArenaVa = 0x0000'0040'0010'0000ull;
constexpr uint64_t kTilerVa = 0x0000'0040'0800'0000ull;
constexpr uint64_t kSamplesVa = 0x0000'0040'0900'0000ull;
constexpr uint64_t kColor0 = 0x0000'0050'0000'0000ull, kColor1 = 0x0000'0051'0000'0000ull, kDepth = 0x0000'0052'0000'0000ull;
constexpr uint32_t kWidth = 640, kHeight = 480;

void test_tile_size() {
  TileSize t;
  const TileBudget half{8192, 4096};   // G310v1, halved
  CHECK(select_tile_size(half, 4, 0, 1, &t) == Status::Ok && t.tile_pixels == 256 && t.color_buffer_allocation == 1024);
  CHECK(select_tile_size(half, 32, 4, 1, &t) == Status::Ok && t.tile_pixels == 256 && t.color_buffer_allocation == 8192);
  CHECK(select_tile_size(half, 64, 0, 1, &t) == Status::Ok && t.tile_pixels == 128 && t.color_buffer_allocation == 8192);
  // 12 bytes per pixel: ceil(log2(12)) = 4, 8192 >> 4 = 512 -> 256; allocation 12 x 256 = 3072.
  CHECK(select_tile_size(half, 12, 0, 1, &t) == Status::Ok && t.tile_pixels == 256 && t.color_buffer_allocation == 3072);
  // The depth budget limits: 512 >> 2 = 128.
  CHECK(select_tile_size(TileBudget{8192, 512}, 4, 4, 1, &t) == Status::Ok && t.tile_pixels == 128 && t.color_buffer_allocation == 1024);
  // Below 16 pixels: doubled once (256 >> 5 = 8 -> 16); still below: refused.
  CHECK(select_tile_size(TileBudget{256, 4096}, 32, 0, 1, &t) == Status::Ok && t.tile_pixels == 16 && t.color_buffer_allocation == 1024);
  CHECK(select_tile_size(TileBudget{128, 4096}, 32, 0, 1, &t) == Status::Unsupported && t.tile_pixels == 0);
  // Samples multiply the bytes.
  CHECK(select_tile_size(half, 4, 4, 4, &t) == Status::Ok && t.tile_pixels == 256 && t.color_buffer_allocation == 4096);
  CHECK(select_tile_size(half, 4, 0, 0, &t) == Status::InvalidArgument);
  CHECK(select_tile_size(TileBudget{0, 4096}, 4, 0, 1, &t) == Status::InvalidArgument);
  // The budgets: Mesa's rows halved, and the G310v1 row for a model Mesa has no row for (section 19).
  GpuId id;
  GpuInfo info;
  const TileBudget unknown = tile_budget(id, info);
  CHECK(unknown.color_bytes == 8192 && unknown.depth_bytes == 4096);
  id.arch_major = 10;
  id.arch_minor = 8;
  id.prod_major = 7;   // G610
  const TileBudget g610 = tile_budget(id, info);
  CHECK(g610.color_bytes == 16384 && g610.depth_bytes == 8192);
}

void test_sample_positions() {
  std::vector<uint8_t> buffer(kSamplePositionBytes, 0xEE);
  CHECK(write_sample_positions(ByteView(buffer.data(), buffer.size())));
  auto u16 = [&](uint32_t at) { return uint32_t{buffer[at]} | uint32_t{buffer[at + 1]} << 8; };
  // Single: the centre (128, 128); every table has the origin at pair 32.
  CHECK(u16(0) == 128 && u16(2) == 128 && u16(4) == 0);
  for (uint32_t p = 0; p < kSamplePatterns; ++p) CHECK(u16(p * 256 + 128) == 128 && u16(p * 256 + 130) == 128 && u16(p * 256 + 132) == 0);
  // Rotated 4x (pattern 2): (-2, -6) -> (96, 32), (6, -2) -> (224, 96).
  CHECK(u16(512) == 96 && u16(514) == 32 && u16(516) == 224 && u16(518) == 96 && u16(512 + 16) == 0);
  // D3D 16x (pattern 4), sample 15: (-7, -8) -> (16, 0).
  CHECK(u16(1024 + 60) == 16 && u16(1024 + 62) == 0);
  CHECK(sample_pattern_for(1) == 0 && sample_pattern_for(4) == 2 && sample_pattern_for(8) == 3 && sample_pattern_for(16) == 4 && sample_pattern_for(2) == -1);
  std::vector<uint8_t> small(kSamplePositionBytes - 1);
  CHECK(!write_sample_positions(ByteView(small.data(), small.size())));
}

struct Pass {
  std::vector<ColorTarget> colors;
  FramebufferDesc desc;
  Pass() {
    ColorTarget c0;
    c0.format = ColorFormat::R8G8B8A8Unorm;
    c0.va = kColor0;
    c0.row_stride = kWidth * 4;
    c0.clear = true;
    c0.clear_rgba8 = 0x11223344u;
    ColorTarget c1;
    c1.format = ColorFormat::B8G8R8A8Srgb;
    c1.va = kColor1;
    c1.row_stride = kWidth * 4 + 64;
    colors = {c0, c1};
    desc.width = kWidth;
    desc.height = kHeight;
    desc.colors = ArrayView<const ColorTarget>(colors.data(), colors.size());
    desc.depth.format = DepthFormat::D32Float;
    desc.depth.va = kDepth;
    desc.depth.row_stride = kWidth * 4;
    desc.depth.clear = true;
    desc.depth.clear_depth_bits = 0x3F80'0000u;
    desc.depth.store = false;
    CHECK(select_tile_size(TileBudget{8192, 4096}, 8, 4, 1, &desc.tile) == Status::Ok);
    desc.tiler_context_va = kTilerVa;
    desc.sample_positions_va = kSamplesVa;
    desc.frame_argument = 0x1234'5678'9ABCull;
  }
};

void check_render_targets(uint32_t arch, const Memory& m, const FramebufferEncoded& out) {
  const uint64_t rt0 = out.render_targets_va, rt1 = rt0 + 64;
  CHECK(rt0 % 64 == 0);
  // RT 0: internal format R8G8B8A8 (1) [31:26], buffer offset 0; write enable, writeback R8G8B8A8 (19) [7:3], Linear (2) [11:8], identity swizzle
  // (R 0, G 1, B 2, A 3) [27:16], clean tile write (cleared and stored) [31].
  CHECK(m.word(rt0, 0) == (1u << 26));
  CHECK(m.word(rt0, 1) == (1u | 19u << 3 | 2u << 8 | 0x688u << 16 | 1u << 31));
  CHECK(m.word64(rt0, 8) == kColor0 && m.word(rt0, 10) == kWidth * 4 && m.word(rt0, 11) == kWidth * 4 * kHeight);
  for (uint32_t w = 12; w < 16; ++w) CHECK(m.word(rt0, w) == 0x11223344u);
  // RT 1: buffer offset 4 x 256 = 1024 (stored >> 4 at [15:4]); sRGB [14]; B and R swapped; not cleared.
  CHECK(m.word(rt1, 0) == (1u << 26 | (1024u >> 4) << 4));
  CHECK(m.word(rt1, 1) == (1u | 19u << 3 | 2u << 8 | 1u << 14 | 0x60Au << 16));
  CHECK(m.word64(rt1, 8) == kColor1 && m.word(rt1, 10) == kWidth * 4 + 64 && m.word(rt1, 11) == (kWidth * 4 + 64) * kHeight);
  for (uint32_t w = 12; w < 16; ++w) CHECK(m.word(rt1, w) == 0);
  // ZS: D32 (14) [3:0], Linear [7:4], single; not stored, so no clean-tile write.
  CHECK(out.zs_va % 64 == 0 && m.word(out.zs_va, 0) == (14u | 2u << 4));
  CHECK(m.word64(out.zs_va, 8) == kDepth && m.word(out.zs_va, 10) == kWidth * 4 && m.word(out.zs_va, 11) == kWidth * 4 * kHeight);
  (void)arch;
}

void test_fbd(uint32_t arch) {
  Pass pass;
  Memory m(kArenaVa, 4096);
  DescriptorArena arena(ByteView(m.host.data(), m.host.size()), kArenaVa);
  FramebufferEncoded out;
  CHECK(encode_framebuffer(arch, pass.desc, arena, &out) == Status::Ok);
  CHECK(out.render_target_count == 2 && out.zs_extension && out.bbox_min == 0 && out.bbox_max == ((kHeight - 1) << 16 | (kWidth - 1)));
  check_render_targets(arch, m, out);
  const uint64_t fbd = out.fbd_va;
  if (arch < 14) {
    CHECK(fbd % 64 == 0 && out.zs_va == fbd + 128 && out.render_targets_va == fbd + 192);
    CHECK(m.word(fbd, 0) == 0);   // no frame shaders
    CHECK(m.word64(fbd, 2) == pass.desc.frame_argument && m.word64(fbd, 4) == kSamplesVa && m.word64(fbd, 6) == 0);
    CHECK(m.word(fbd, 8) == ((kHeight - 1) << 16 | (kWidth - 1)) && m.word(fbd, 9) == 0 && m.word(fbd, 10) == ((kHeight - 1) << 16 | (kWidth - 1)));
    // Sample count log2 0, pattern 0, tie-break 0, tile 256 (log2 8) [12:9], first provoking vertex [14], point sprite max Y [15] (default), RT count
    // - 1 [22:19], colour buffer allocation 2048 >> 10 [31:24].
    CHECK(m.word(fbd, 11) == (8u << 9 | 1u << 14 | 1u << 15 | 1u << 19 | 2u << 24));
    // Z internal D32 (2) [17:16], no write (not stored), no preload (cleared), has the ZS CRC extension [21].
    CHECK(m.word(fbd, 12) == (2u << 16 | 1u << 21));
    CHECK(m.word(fbd, 13) == 0x3F80'0000u && m.word64(fbd, 14) == kTilerVa);
    // The padding up to 128 bytes is zero (v11+ has the VRS words at 16..17: zero too).
    for (uint32_t w = 16; w < 32; ++w) CHECK(m.word(fbd, w) == 0);
    // The tagged pointer: type [0], ZS extension [1], RT count - 1 [5:2], the address above.
    CHECK(out.fbd_pointer == (fbd | 1u | 2u | 1u << 2));
  } else {
    // The image: one word per FRAGMENT staging register of v14.
    CHECK(fbd % 64 == 0 && out.fbd_pointer == fbd);
    CHECK(m.word64(fbd, 2) == 0 && m.word(fbd, 4) == 0 && m.word(fbd, 5) == 0);   // TEM pointer and stride, FLAGS_3 defaults
    CHECK(m.word(fbd, 28) == 0 && m.word(fbd, 29) == ((kHeight - 1) << 16 | (kWidth - 1)));   // bounding box
    CHECK(m.word(fbd, 30) == ((kHeight - 1) << 16 | (kWidth - 1)));                            // frame size
    CHECK(m.word(fbd, 32) == (3u << 16));                                                      // colour write enable: targets 0 and 1
    CHECK(m.word(fbd, 33) == (8u << 9 | 1u << 14 | 1u << 15 | 1u << 20 | 2u << 24));         // flags 1 (RT count at [23:20] on v14)
    CHECK(m.word(fbd, 34) == (1u << 8 | 2u << 16));                                            // clean tile write: target 0; Z D32, no write
    CHECK(m.word(fbd, 35) == 0x3F80'0000u && m.word64(fbd, 36) == kTilerVa && m.word64(fbd, 38) == out.render_targets_va && m.word64(fbd, 40) == out.zs_va);
    CHECK(m.word64(fbd, 42) == pass.desc.frame_argument && m.word64(fbd, 44) == kSamplesVa && m.word64(fbd, 46) == 0 && m.word64(fbd, 48) == 0);
    CHECK(m.word64(fbd, 54) == fbd);
    for (uint32_t w = 6; w < 28; ++w) CHECK(m.word(fbd, w) == 0);   // no IRD buffers
  }
}

void test_fbd_variants() {
  // A depth target that is kept: Z write and, not cleared, preload; frame shaders; a bounding box; no depth on another pass.
  for (uint32_t arch = 10; arch <= 13; ++arch) {
    Pass pass;
    pass.desc.depth.clear = false;
    pass.desc.depth.store = true;
    pass.desc.frame_shader_dcds_va = 0x0000'0060'0000'0040ull;
    pass.desc.pre_frame_0 = FrameShaderMode::Intersect;
    pass.desc.post_frame = FrameShaderMode::Always;
    pass.desc.bound_min_x = 16;
    pass.desc.bound_min_y = 32;
    pass.desc.bound_max_x = 63;
    pass.desc.bound_max_y = 95;
    pass.desc.first_provoking_vertex = false;
    Memory m(kArenaVa, 4096);
    DescriptorArena arena(ByteView(m.host.data(), m.host.size()), kArenaVa);
    FramebufferEncoded out;
    CHECK(encode_framebuffer(arch, pass.desc, arena, &out) == Status::Ok);
    CHECK(m.word(out.fbd_va, 0) == (2u | 1u << 6) && m.word64(out.fbd_va, 6) == pass.desc.frame_shader_dcds_va);
    CHECK(m.word(out.fbd_va, 9) == (32u << 16 | 16) && m.word(out.fbd_va, 10) == (95u << 16 | 63) && out.bbox_min == (32u << 16 | 16));
    CHECK(m.word(out.fbd_va, 11) == (8u << 9 | 1u << 15 | 1u << 19 | 2u << 24));
    CHECK(m.word(out.fbd_va, 12) == (2u << 16 | 1u << 18 | 1u << 19 | 1u << 21));
    CHECK(m.word(out.zs_va, 0) == (14u | 2u << 4));   // not cleared: no clean-tile write
    Pass plain;
    plain.desc.depth = DepthTarget();
    Memory m2(kArenaVa, 4096);
    DescriptorArena arena2(ByteView(m2.host.data(), m2.host.size()), kArenaVa);
    CHECK(encode_framebuffer(arch, plain.desc, arena2, &out) == Status::Ok);
    CHECK(!out.zs_extension && out.zs_va == 0 && out.render_targets_va == out.fbd_va + 128 && m2.word(out.fbd_va, 12) == 0);
    CHECK(out.fbd_pointer == (out.fbd_va | 1u | 1u << 2));
    // D24S8 with stencil: Z internal D24 (1), the stencil clear and write.
    Pass stencil;
    stencil.desc.depth.format = DepthFormat::D24UnormS8;
    stencil.desc.depth.clear_stencil = 0x5A;
    stencil.desc.depth.store = true;
    Memory m3(kArenaVa, 4096);
    DescriptorArena arena3(ByteView(m3.host.data(), m3.host.size()), kArenaVa);
    CHECK(encode_framebuffer(arch, stencil.desc, arena3, &out) == Status::Ok);
    CHECK(m3.word(out.fbd_va, 12) == (0x5Au | 1u << 8 | 1u << 16 | 1u << 18 | 1u << 21));
    CHECK(m3.word(out.zs_va, 0) == (5u | 2u << 4 | 1u << 31));
  }
}

void test_fbd_refused() {
  const uint32_t arches[] = {10, 12, 14};
  for (uint32_t arch : arches) {
    // Every arena size below the needed one.
    Pass pass;
    uint64_t needed = 0;
    {
      Memory m(kArenaVa, 4096);
      DescriptorArena arena(ByteView(m.host.data(), m.host.size()), kArenaVa);
      FramebufferEncoded out;
      CHECK(encode_framebuffer(arch, pass.desc, arena, &out) == Status::Ok);
      needed = arena.used();
    }
    for (uint64_t size = 0; size < needed; size += 4) {
      std::vector<uint8_t> host(size + 1, 0);
      DescriptorArena arena(ByteView(host.data(), size), kArenaVa);
      FramebufferEncoded out;
      CHECK(encode_framebuffer(arch, pass.desc, arena, &out) == Status::OutOfMemory);
    }
    auto refused = [&](auto change) {
      Pass p;
      change(p);
      Memory m(kArenaVa, 4096);
      DescriptorArena arena(ByteView(m.host.data(), m.host.size()), kArenaVa);
      FramebufferEncoded out;
      return encode_framebuffer(arch, p.desc, arena, &out) == Status::InvalidArgument && arena.used() == 0;
    };
    CHECK(refused([](Pass& p) { p.desc.width = 0; }));
    CHECK(refused([](Pass& p) { p.desc.height = 65537; }));
    CHECK(refused([](Pass& p) { p.desc.colors = ArrayView<const ColorTarget>(); }));
    CHECK(refused([](Pass& p) { p.desc.samples = 4; }));
    CHECK(refused([](Pass& p) { p.desc.tiler_context_va = 0; }));
    CHECK(refused([](Pass& p) { p.desc.tiler_context_va = kTilerVa + 32; }));
    CHECK(refused([](Pass& p) { p.desc.sample_positions_va = 0; }));
    CHECK(refused([](Pass& p) { p.colors[0].va = kColor0 + 4; }));
    CHECK(refused([](Pass& p) { p.colors[1].row_stride = kWidth * 4 - 16; }));
    CHECK(refused([](Pass& p) { p.colors[1].row_stride = kWidth * 4 + 4; }));
    CHECK(refused([](Pass& p) { p.desc.depth.va = 0; }));
    CHECK(refused([](Pass& p) { p.desc.tile.tile_pixels = 512; }));
    CHECK(refused([](Pass& p) { p.desc.tile.tile_pixels = 8; }));
    CHECK(refused([](Pass& p) { p.desc.tile.color_buffer_allocation = 1024; }));   // 8 bytes x 256 = 2048 needed
    CHECK(refused([](Pass& p) { p.desc.tile.color_buffer_allocation = 2048 + 512; }));
    CHECK(refused([](Pass& p) { p.desc.pre_frame_0 = FrameShaderMode::Always; }));   // no frame shader DCDs
    CHECK(refused([](Pass& p) { p.desc.bound_max_x = kWidth; p.desc.bound_max_y = 1; }));
    CHECK(refused([](Pass& p) { p.desc.bound_min_x = 10; p.desc.bound_max_x = 5; p.desc.bound_max_y = 1; }));
    CHECK(refused([](Pass& p) {
      static ColorTarget nine[9];
      for (ColorTarget& t : nine) t = p.colors[0];
      p.desc.colors = ArrayView<const ColorTarget>(nine, 9);
    }));
    Memory m(kArenaVa, 4096);
    DescriptorArena arena(ByteView(m.host.data(), m.host.size()), kArenaVa);
    FramebufferEncoded out;
    CHECK(encode_framebuffer(9, pass.desc, arena, &out) == Status::Unsupported && encode_framebuffer(15, pass.desc, arena, &out) == Status::Unsupported);
  }
}

void test_fragment_job(uint32_t arch) {
  Pass pass;
  Memory m(kArenaVa, 4096);
  Memory tiler(kTilerVa, 128);
  for (uint32_t w = 0; w < 32; ++w) tiler.put(kTilerVa + 4 * w, 0);
  const uint64_t top = 0x0000'0070'0000'1000ull | 0x20, bottom = 0x0000'0070'0004'0000ull | 0x20;
  tiler.put(kTilerVa + 40, static_cast<uint32_t>(top));
  tiler.put(kTilerVa + 44, static_cast<uint32_t>(top >> 32));
  tiler.put(kTilerVa + 48, static_cast<uint32_t>(bottom));
  tiler.put(kTilerVa + 52, static_cast<uint32_t>(bottom >> 32));
  DescriptorArena arena(ByteView(m.host.data(), m.host.size()), kArenaVa);
  FramebufferEncoded fb;
  CHECK(encode_framebuffer(arch, pass.desc, arena, &fb) == Status::Ok);
  CsEncoding e;
  CHECK(e.resolve(arch));
  std::vector<uint64_t> words(64);
  CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  FragmentJob job;
  job.tiler_context_va = kTilerVa;
  job.range_reg = 64;
  job.scratch_reg = 70;
  job.endpoint_slot = 1;
  job.other_slot = 2;
  job.finish_wait_mask = 0x6;
  job.finish_signal = 3;
  CHECK(encode_fragment_job(arch, fb, job, b) == Status::Ok);
  CHECK(b.finish());
  fake_mali_csf::Stream s;
  s.run(b.words(), {&m, &tiler});
  CHECK(!s.bad_load);
  const auto waits = s.find(3);
  CHECK(!waits.empty() && ((waits[0]->word >> 16) & 0xFFFF) == 0x6);   // the tiling and loads drained first
  if (arch < 14) {
    const auto runs = s.find(7);
    CHECK(runs.size() == 1);
    if (runs.size() == 1) {
      const fake_mali_csf::Event& r = *runs[0];
      CHECK(r.reg64(40) == fb.fbd_pointer && r.regs[42] == fb.bbox_min && r.regs[43] == fb.bbox_max && r.reg64(44) == 0 && r.regs[46] == 0);
      CHECK((r.word & 0xFF) == 0);   // no tile enable map, Z order
    }
  } else {
    const auto runs = s.find(14);
    CHECK(runs.size() == 1 && s.find(20).size() == 5);
    if (runs.size() == 1) {
      const fake_mali_csf::Event& r = *runs[0];
      // Every staging register came from the image.
      for (uint32_t reg = 0; reg < kFragmentImageRegisters; ++reg) CHECK(r.regs[reg] == m.word(fb.fbd_va, reg));
      CHECK(r.regs[30] == ((kHeight - 1) << 16 | (kWidth - 1)) && r.reg64(36) == kTilerVa && r.reg64(54) == fb.fbd_va);
      // RUN_FRAGMENT2: Ep Offset 28 [23:16], Staging Count 56 [31:24], Base Register 0 [55:48].
      CHECK(((r.word >> 16) & 0xFF) == 28 && ((r.word >> 24) & 0xFF) == 56 && ((r.word >> 48) & 0xFF) == 0 && (r.word & 0xFF) == 0);
    }
  }
  const auto finishes = s.find(11);
  CHECK(finishes.size() == 1);
  if (finishes.size() == 1) {
    const fake_mali_csf::Event& f = *finishes[0];
    CHECK(f.reg64(64) == top && f.reg64(66) == bottom);
    // Increment [0], wait mask [31:16], last heap chunk [39:32], first [47:40], signal [51:48].
    CHECK((f.word & 1) == 1 && ((f.word >> 16) & 0xFFFF) == 0x6 && ((f.word >> 32) & 0xFF) == 66 && ((f.word >> 40) & 0xFF) == 64 &&
          ((f.word >> 48) & 0xF) == 3);
  }
  // Refused jobs.
  auto refused = [&](auto change) {
    FragmentJob j = job;
    change(j);
    std::vector<uint64_t> w2(64);
    CsBuilder b2(e, ArrayView<uint64_t>(w2.data(), w2.size()), 96);
    return encode_fragment_job(arch, fb, j, b2) == Status::InvalidArgument;
  };
  CHECK(refused([](FragmentJob& j) { j.tiler_context_va = 0; }));
  CHECK(refused([](FragmentJob& j) { j.range_reg = 65; }));
  CHECK(refused([](FragmentJob& j) { j.scratch_reg = 66; }));
  CHECK(refused([](FragmentJob& j) { j.finish_wait_mask = 0x2; }));
  CHECK(refused([](FragmentJob& j) { j.other_slot = 1; }));
  CHECK(refused([](FragmentJob& j) { j.range_reg = 40; }));   // a staging register (v10..v13) / inside the image (v14)
  FramebufferEncoded empty;
  std::vector<uint64_t> w3(64);
  CsBuilder b3(e, ArrayView<uint64_t>(w3.data(), w3.size()), 96);
  CHECK(encode_fragment_job(arch, empty, job, b3) == Status::InvalidArgument);
  // A scoreboard the stream refuses (signal inside the wait mask) and a stream that is too short.
  FragmentJob bad = job;
  bad.finish_signal = 1;
  std::vector<uint64_t> w4(64);
  CsBuilder b4(e, ArrayView<uint64_t>(w4.data(), w4.size()), 96);
  CHECK(encode_fragment_job(arch, fb, bad, b4) == Status::Unsupported);
  std::vector<uint64_t> w5(4);
  CsBuilder b5(e, ArrayView<uint64_t>(w5.data(), w5.size()), 96);
  CHECK(encode_fragment_job(arch, fb, job, b5) == Status::Unsupported && b5.error() == CsError::Full);
}

void test_formats() {
  // RGBA8 UNORM is 187 (0xBB) in the Format enum; component orders RGBA 0, BGRA 4; sRGB bit 20.
  CHECK(color_pixel_format(ColorFormat::R8G8B8A8Unorm, 10) == (0xBB << 12));
  CHECK(color_pixel_format(ColorFormat::B8G8R8A8Unorm, 12) == (0xBB << 12 | 4));
  CHECK(color_pixel_format(ColorFormat::B8G8R8A8Srgb, 14) == (1 << 20 | 0xBB << 12 | 4));
  CHECK(color_pixel_format(ColorFormat::R8G8B8A8Unorm, 9) == -1);
  CHECK(color_swizzle(ColorFormat::R8G8B8A8Unorm) == 0x688 && color_swizzle(ColorFormat::B8G8R8A8Unorm) == 0x60A);
}

}  // namespace

int main() {
  test_tile_size();
  test_sample_positions();
  test_formats();
  for (uint32_t arch = 10; arch <= 14; ++arch) {
    test_fbd(arch);
    test_fragment_job(arch);
  }
  test_fbd_variants();
  test_fbd_refused();
  if (g_failed != 0) {
    printf("MaliCsfFramebufferTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfFramebufferTest: all checks passed\n");
  return 0;
}
