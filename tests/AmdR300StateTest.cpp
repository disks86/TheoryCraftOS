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

// Fixed-function 3D state and HyperZ of R300-R500 (AMD/R300/AmdR300State, AmdR300HyperZ) against docs/Hardware/AMD/R300.md 11.1,
// 11.5-11.7 and 11.13-11.17: register words worked out by hand from the field tables (cache flush, invariant values, render targets,
// viewport and guard band, scissor with the 1440 offset, rasterizer and provoking vertex, depth/stencil/alpha, blending with the
// pre-R500 masked-write rule, sample positions, resolve, occlusion queries per pipe topology, ZMASK/HiZ/CMASK sizes and limits, clear
// values, the HiZ direction rules), every rejection, relocations in the kernel stream form, and allocation failure in the writer.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR300Stream.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300HyperZ.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR300Chip chip(uint16_t id) {
  AmdR300Chip c;
  if (!AmdR300Chip::identify(id, BusFacts{}, &c)) CHECK(false);
  return c;
}
constexpr uint16_t kR300 = 0x4144, kRv350 = 0x4150, kR420 = 0x4A48, kRs480 = 0x5954, kRs690 = 0x791E, kRv515 = 0x7140;
constexpr uint16_t kR520 = 0x7100, kRv530 = 0x71C0;

uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }

// Builds a stream with the unit's writer into a host vector.
struct Out {
  DmaArena arena;
  List<uint32_t> list{arena};
  AmdR300CommandWriter writer{list};
  std::vector<uint32_t> words() const {
    std::vector<uint32_t> w;
    for (uint64_t i = 0; i < list.count(); ++i) w.push_back(list[i]);
    return w;
  }
  R300Stream stream() const { return R300Stream::parse(words()); }
};

void check_words(const Out& out, std::initializer_list<uint32_t> want, int line) {
  const std::vector<uint32_t> got = out.words();
  bool same = got.size() == want.size();
  size_t i = 0;
  for (uint32_t w : want) {
    if (i < got.size() && got[i] != w) same = false;
    ++i;
  }
  if (!same) {
    printf("FAILED line %d: stream differs (%zu words, want %zu)\n", line, got.size(), want.size());
    for (size_t k = 0; k < got.size(); ++k) printf("  %zu: %08x\n", k, got[k]);
    ++g_failed;
  }
}
#define CHECK_WORDS(out, ...) check_words(out, __VA_ARGS__, __LINE__)

// ---------------------------------------------------------------------------------------------------------------------------- 11.1
void test_flush_and_invariants() {
  {
    Out o;
    append_cache_flush(o.writer, chip(kR300), 640, 480);
    CHECK(o.writer.ok());
    CHECK_WORDS(o, {packet::type0(0x43E0, 2), 1440u | 1440u << 13, (639u + 1440) | (479u + 1440) << 13, packet::type0(0x4E4C, 1), 0xA,
                    packet::type0(0x4F18, 1), 3, packet::type0(0x1720, 1), 1u << 17});
    CHECK(o.words().size() == 9);
  }
  {
    Out o;
    append_cache_flush(o.writer, chip(kR520), 4096, 4096);
    CHECK(o.stream().last(0x43E0) == 0 && o.stream().last(0x43E4) == (4095u | 4095u << 13));
    append_cache_flush(o.writer, chip(kR520), 0, 10);
    CHECK(!o.writer.ok());
  }
  {
    Out o;
    append_invariant_state(o.writer, chip(kR300));
    const R300Stream s = o.stream();
    CHECK(s.ok && o.writer.ok());
    CHECK(s.last(0x401C) == 0 && s.last(0x4BC0) == 0 && s.last(0x4290) == 0 && s.last(0x42A0) == 0);
    CHECK(s.last(0x42C0) == 0x4B7FFFFF && s.last(0x42C4) == 0 && s.last(0x43A8) == 0x2DA49525);
    CHECK(s.last(0x2288) == 0xFFFF && s.last(0x21DC) == 0xAAAAAAAA && s.last(0x2180) == 0x5555 && s.last(0x43D0) == 0xAAAA);
    for (uint32_t r = 0x2220; r <= 0x222C; r += 4) CHECK(s.last(r) == 0x3F800000);
    CHECK(!s.wrote(0x4EA0) && !s.wrote(0x4EA4));     // R300: before RV350
    CHECK(!s.wrote(0x4258) && !s.wrote(0x4114) && !s.wrote(0x2218));   // R500 only
    CHECK(!s.wrote(0x2080));                          // R300 has a vertex engine
  }
  {
    Out o;
    append_invariant_state(o.writer, chip(kRv350), 0x1234);
    const R300Stream s = o.stream();
    CHECK(s.last(0x4EA0) == 0x01010101 && s.last(0x4EA4) == 0xFEFEFEFE && s.last(0x43D0) == 0x1234);
  }
  {
    Out o;
    append_invariant_state(o.writer, chip(kRs690));   // no vertex engine
    CHECK(o.stream().last(0x2080) == (10u | 5u << 4 | 2u << 8 | 5u << 18));
    CHECK(vap_cntl_without_vertex_engine() == 0x14025A);
  }
  {
    Out o;
    append_invariant_state(o.writer, chip(kR520));
    const R300Stream s = o.stream();
    CHECK(s.last(0x4258) == 0 && s.last(0x4114) == 0 && s.last(0x2218) == 0 && !s.wrote(0x2080));
  }
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.13
FramebufferState two_targets() {
  FramebufferState f;
  f.width = 640, f.height = 480, f.color_count = 2;
  for (uint32_t i = 0; i < 2; ++i) {
    f.color[i].buffer = BufferRef{0x100000u * (i + 1), -1};
    f.color[i].pitch_pixels = 640, f.color[i].format = 6, f.color[i].macro = true, f.color[i].micro = MicroTile::Tiled;
  }
  f.has_depth = true;
  f.depth.buffer = BufferRef{0x400000, -1};
  f.depth.pitch_pixels = 640, f.depth.micro = MicroTile::Tiled;
  return f;
}

void test_out_format() {
  uint32_t v = 0;
  CHECK(encode_out_format(OutputFormat{}, &v) && v == (0u | 3u << 8 | 2u << 10 | 1u << 12 | 0u << 14));
  OutputFormat f;
  f.packing = 21, f.source[0] = 1, f.source[1] = 2, f.source[2] = 3, f.source[3] = 0, f.signed_mask = 0xA, f.round_adjust = true;
  CHECK(encode_out_format(f, &v) && v == (21u | 1u << 8 | 2u << 10 | 3u << 12 | 0xAu << 16 | 1u << 20));
  f.packing = 14;
  CHECK(!encode_out_format(f, &v));
  f.packing = 22;
  CHECK(!encode_out_format(f, &v));
  f.packing = 0, f.source[2] = 4;
  CHECK(!encode_out_format(f, &v));
  f.source[2] = 0, f.signed_mask = 0x10;
  CHECK(!encode_out_format(f, &v));
}

void test_framebuffer() {
  const AmdR300Chip r300 = chip(kR300);
  FramebufferRegisters regs;
  FramebufferState f = two_targets();
  CHECK(encode_framebuffer(r300, f, &regs) == StateStatus::Ok);
  const uint32_t pitch = 640u | 1u << 16 | 1u << 17 | 6u << 21;
  CHECK(regs.cctl == 1u << 5 && regs.color_count == 2 && regs.color_pitch[0] == pitch && regs.color_pitch[1] == pitch);
  CHECK(regs.out_fmt[0] == 0x1B00 && regs.out_fmt[1] == 0x1B00 && regs.out_fmt[2] == 15 && regs.out_fmt[3] == 15);
  CHECK(regs.has_depth && regs.zb_format == 2 && regs.zb_pitch == (640u | 1u << 17));
  {
    Out o;
    append_framebuffer(o.writer, f, regs, StreamForm{});
    CHECK_WORDS(o, {packet::type0(0x4E00, 1), 1u << 5, packet::type0(0x4E28, 1), 0x100000, packet::type0(0x4E38, 1), pitch,
                    packet::type0(0x4E2C, 1), 0x200000, packet::type0(0x4E3C, 1), pitch, packet::type0(0x46A4, 4), 0x1B00, 0x1B00, 15, 15,
                    packet::type0(0x4F10, 1), 2, packet::type0(0x4F20, 1), 0x400000, packet::type0(0x4F24, 1), 640u | 1u << 17});
  }
  // Kernel form: each offset and (without keep-tiling) each pitch followed by its relocation.
  f.color[0].buffer = BufferRef{0, 3}, f.color[1].buffer = BufferRef{0x40, 1}, f.depth.buffer = BufferRef{0, 2};
  CHECK(encode_framebuffer(r300, f, &regs) == StateStatus::Ok);
  {
    Out o;
    append_framebuffer(o.writer, f, regs, StreamForm{});
    CHECK_WORDS(o, {packet::type0(0x4E00, 1), 1u << 5, packet::type0(0x4E28, 1), 0, 0xC0001000, 12, packet::type0(0x4E38, 1), pitch,
                    0xC0001000, 12, packet::type0(0x4E2C, 1), 0x40, 0xC0001000, 4, packet::type0(0x4E3C, 1), pitch, 0xC0001000, 4,
                    packet::type0(0x46A4, 4), 0x1B00, 0x1B00, 15, 15, packet::type0(0x4F10, 1), 2, packet::type0(0x4F20, 1), 0,
                    0xC0001000, 8, packet::type0(0x4F24, 1), 640u | 1u << 17, 0xC0001000, 8});
  }
  {
    Out o;
    StreamForm keep;
    keep.keep_tiling = true;
    append_framebuffer(o.writer, f, regs, keep);
    const std::vector<uint32_t> w = o.words();
    CHECK(w.size() == 2 + 6 * 2 + 5 + 2 + 4 + 2);   // no relocation after the pitches
  }
  // Rejections.
  FramebufferState bad = two_targets();
  bad.color_count = 5;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  bad = two_targets(), bad.width = 0;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  bad = two_targets(), bad.width = 2561, bad.color[0].pitch_pixels = bad.color[1].pitch_pixels = 2562;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  CHECK(encode_framebuffer(chip(kR420), bad, &regs) == StateStatus::Ok);   // 4021 on the R400 group
  bad = two_targets(), bad.color[1].pitch_pixels = 641;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  bad = two_targets(), bad.color[1].pitch_pixels = 638;   // smaller than the width
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  bad = two_targets(), bad.color[0].format = bad.color[1].format = 5;   // ARGB2101010: R500 only
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  CHECK(encode_framebuffer(chip(kR520), bad, &regs) == StateStatus::Ok);
  bad = two_targets(), bad.color[1].format = 4;   // different formats
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  CHECK(encode_framebuffer(chip(kRv515), bad, &regs) == StateStatus::Ok && (regs.cctl & (1u << 14)) != 0);
  bad = two_targets(), bad.color[0].format = 8;   // no size
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  bad = two_targets(), bad.color[0].buffer.address = 0x100010;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  bad = two_targets(), bad.color[0].buffer.address = 0x100000000ull;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  bad = two_targets(), bad.color[0].endian_swap = 4;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  bad = two_targets(), bad.cmask = true;
  CHECK(encode_framebuffer(chip(kRv350), bad, &regs) == StateStatus::BadTarget);   // RV350 has no CMASK
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::Ok && (regs.cctl & (1u << 10)) != 0);
  bad = two_targets(), bad.depth.pitch_pixels = 642;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  bad = two_targets(), bad.depth.format = static_cast<DepthFormat>(3);
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  bad = two_targets(), bad.depth.buffer.address = 0x400002;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadTarget);
  bad = two_targets(), bad.output[1].packing = 14;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadValue);
  bad = two_targets(), bad.samples = 3;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadSamples);
  bad = two_targets(), bad.samples = 4, bad.fp16_targets = true;
  CHECK(encode_framebuffer(r300, bad, &regs) == StateStatus::BadSamples);   // FP16 multisampling needs R500
  bad = two_targets(), bad.width = 1361, bad.samples = 6, bad.fp16_targets = true;
  bad.color[0].pitch_pixels = bad.color[1].pitch_pixels = 1362;
  bad.color[0].format = bad.color[1].format = 10;
  CHECK(encode_framebuffer(chip(kR520), bad, &regs) == StateStatus::BadSamples);
  bad.width = 1360;
  CHECK(encode_framebuffer(chip(kR520), bad, &regs) == StateStatus::Ok);
  // No colour target (depth-only pass).
  FramebufferState depth_only = two_targets();
  depth_only.color_count = 0;
  CHECK(encode_framebuffer(r300, depth_only, &regs) == StateStatus::Ok && regs.cctl == 0 && regs.out_fmt[0] == 15);
  // The dummy depth buffer for queries.
  const DepthTarget dummy = dummy_depth_target(BufferRef{0x8000, -1});
  CHECK(dummy.format == DepthFormat::Z16 && dummy.pitch_pixels == 4 && dummy.micro == MicroTile::Square && dummy.buffer.address == 0x8000);
  for (uint32_t i = 0; i <= static_cast<uint32_t>(StateStatus::NoMemory); ++i) CHECK(state_status_name(static_cast<StateStatus>(i))[0] != '?');
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.5
void test_viewport() {
  const AmdR300Chip c = chip(kRv350);
  ViewportState v;
  v.scale[0] = fb(320.f), v.scale[1] = fb(-240.f), v.scale[2] = fb(0.5f);
  v.offset[0] = fb(320.f), v.offset[1] = fb(240.f), v.offset[2] = fb(0.5f);
  ViewportRegisters regs;
  CHECK(encode_viewport(c, v, &regs) == StateStatus::Ok);
  CHECK(regs.vport[0] == fb(320.f) && regs.vport[1] == fb(320.f) && regs.vport[2] == fb(-240.f) && regs.vport[3] == fb(240.f));
  CHECK(regs.vport[4] == fb(0.5f) && regs.vport[5] == fb(0.5f));
  CHECK(regs.vte_cntl == (0x3Fu | 1u << 10));
  const float vert_clip = (16383.f - 240.f) / 240.f, horz_clip = (16383.f - 320.f) / 320.f;
  CHECK(regs.guard_band[0] == fb(vert_clip) && regs.guard_band[1] == fb(1.f));
  CHECK(regs.guard_band[2] == fb(horz_clip) && regs.guard_band[3] == fb(1.f));
  CHECK(regs.clip_cntl == 3u << 14);
  // Points of 4 pixels: discard at 1 + 4 / (2 s).
  v.largest_point_or_line = fb(4.f);
  CHECK(encode_viewport(c, v, &regs) == StateStatus::Ok);
  CHECK(regs.guard_band[1] == fb(1.f + 4.f / 480.f) && regs.guard_band[3] == fb(1.f + 4.f / 640.f));
  // Capped at 6.
  v.largest_point_or_line = fb(64.f);
  CHECK(encode_viewport(c, v, &regs) == StateStatus::Ok && regs.guard_band[3] == fb(1.f + 6.f / 640.f));
  // A zero scale counts as 0.5; a negative offset takes the other side.
  uint32_t clip = 0, disc = 0;
  guard_band_axis(fb(0.f), fb(0.f), fb(0.f), &clip, &disc);
  CHECK(clip == fb(16383.f / 0.5f) && disc == fb(1.f));
  guard_band_axis(fb(100.f), fb(-50.f), fb(0.f), &clip, &disc);
  CHECK(clip == fb((16383.f - 50.f) / 100.f));
  // Discard is never beyond clip.
  guard_band_axis(fb(16000.f), fb(16000.f), fb(6.f), &clip, &disc);
  CHECK(clip == fb((16383.f - 16000.f) / 16000.f) && disc == clip);
  // Window-space vertices and a disabled guard band.
  v.window_space = true, v.clipping_disabled = true;
  CHECK(encode_viewport(c, v, &regs) == StateStatus::Ok && regs.vte_cntl == (1u << 8 | 1u << 9));
  for (uint32_t g : regs.guard_band) CHECK(g == fb(1.f));
  CHECK(regs.clip_cntl == (3u << 14 | 1u << 16));
  v.window_space = false, v.guard_band = false;
  CHECK(encode_viewport(c, v, &regs) == StateStatus::Ok && regs.guard_band[0] == fb(1.f) && regs.guard_band[2] == fb(1.f));
  v.user_clip_planes = 0x21, v.user_planes_cull_only = true, v.boundary_edge_flags = true, v.clipping_disabled = false;
  CHECK(encode_viewport(c, v, &regs) == StateStatus::Ok && regs.clip_cntl == (0x21u | 3u << 14 | 1u << 17 | 1u << 18));
  // R500 colour-as-texcoord bits.
  v.r500_color2_as_texcoord = true;
  CHECK(encode_viewport(c, v, &regs) == StateStatus::BadValue);
  CHECK(encode_viewport(chip(kR520), v, &regs) == StateStatus::Ok && (regs.clip_cntl & (1u << 20)) != 0);
  v.r500_color2_as_texcoord = false;
  // Rejections.
  ViewportState bad = v;
  bad.user_clip_planes = 0x40;
  CHECK(encode_viewport(c, bad, &regs) == StateStatus::BadValue);
  bad = v, bad.scale[1] = 0x7FC00000;   // NaN
  CHECK(encode_viewport(c, bad, &regs) == StateStatus::BadValue);
  bad = v, bad.offset[2] = 0x7F800000;  // infinity
  CHECK(encode_viewport(c, bad, &regs) == StateStatus::BadValue);
  bad = v, bad.largest_point_or_line = 0xFF800000;
  CHECK(encode_viewport(c, bad, &regs) == StateStatus::BadValue);
  // Emission: viewport, VTE, PVS flush, guard band, clip control.
  v = ViewportState{};
  CHECK(encode_viewport(c, v, &regs) == StateStatus::Ok);
  Out o;
  append_viewport(o.writer, regs);
  const std::vector<uint32_t> w = o.words();
  CHECK(w.size() == 7 + 2 + 2 + 5 + 2 && w[0] == packet::type0(0x1D98, 6) && w[7] == packet::type0(0x20B0, 1));
  CHECK(w[9] == packet::type0(0x2284, 1) && w[10] == 0 && w[11] == packet::type0(0x2220, 4) && w[16] == packet::type0(0x221C, 1));
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.6
void test_scissor() {
  const AmdR300Chip r300 = chip(kR300), r520 = chip(kR520), rs690 = chip(kRs690);
  uint32_t tl = 0, br = 0;
  CHECK(encode_scissor(r300, ScissorRect{10, 20, 110, 220}, &tl, &br));
  CHECK(tl == (1450u | 1460u << 13) && br == ((109u + 1440) | (219u + 1440) << 13));
  CHECK(encode_scissor(rs690, ScissorRect{0, 0, 1, 1}, &tl, &br) && tl == (1440u | 1440u << 13));   // RS690: still the offset
  CHECK(encode_scissor(r520, ScissorRect{10, 20, 110, 220}, &tl, &br) && tl == (10u | 20u << 13) && br == (109u | 219u << 13));
  CHECK(!encode_scissor(r300, ScissorRect{5, 5, 5, 10}, &tl, &br));   // empty
  CHECK(!encode_scissor(r300, ScissorRect{5, 9, 6, 9}, &tl, &br));
  CHECK(encode_scissor(r300, ScissorRect{0, 0, 6752, 6752}, &tl, &br) && br == (8191u | 8191u << 13));
  CHECK(!encode_scissor(r300, ScissorRect{0, 0, 6753, 1}, &tl, &br));
  CHECK(encode_scissor(r520, ScissorRect{0, 0, 8192, 8192}, &tl, &br));
  CHECK(!encode_scissor(r520, ScissorRect{0, 0, 1, 8193}, &tl, &br));
  {
    Out o;
    CHECK(append_scissor(o.writer, r520, ScissorRect{1, 2, 3, 4}) == StateStatus::Ok);
    CHECK_WORDS(o, {packet::type0(0x43E0, 2), 1u | 2u << 13, 2u | 3u << 13});
    CHECK(append_scissor(o.writer, r520, ScissorRect{3, 2, 3, 4}) == StateStatus::BadValue);
  }
  {
    Out o;
    const ScissorRect rects[] = {{0, 0, 10, 10}, {20, 20, 30, 30}};
    CHECK(append_clip_rects(o.writer, r520, ArrayView<const ScissorRect>(rects, 2), 0xEEEE) == StateStatus::Ok);
    CHECK_WORDS(o, {packet::type0(0x43B0, 4), 0, 9u | 9u << 13, 20u | 20u << 13, 29u | 29u << 13, packet::type0(0x43D0, 1), 0xEEEE});
    CHECK(append_clip_rects(o.writer, r520, ArrayView<const ScissorRect>(), 0xAAAA) == StateStatus::BadValue);
    const ScissorRect five[] = {{0, 0, 1, 1}, {0, 0, 1, 1}, {0, 0, 1, 1}, {0, 0, 1, 1}, {0, 0, 1, 1}};
    CHECK(append_clip_rects(o.writer, r520, ArrayView<const ScissorRect>(five, 5), 0xAAAA) == StateStatus::BadValue);
    CHECK(append_clip_rects(o.writer, r520, ArrayView<const ScissorRect>(rects, 2), 0x10000) == StateStatus::BadValue);
    const ScissorRect empty[] = {{0, 0, 0, 1}};
    CHECK(append_clip_rects(o.writer, r520, ArrayView<const ScissorRect>(empty, 1), 0xAAAA) == StateStatus::BadValue);
  }
  CHECK(screendoor_of(0x3) == 0x0C30C3u && screendoor_of(0x3F) == 0xFFFFFFu && screendoor_of(0xFF) == 0xFFFFFFu);
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.7
void test_rasterizer() {
  const AmdR300Chip c = chip(kR420);
  RasterizerState s;
  s.point_size = fb(2.f), s.point_min = fb(1.f), s.point_max = fb(64.f), s.line_width = fb(1.5f), s.line_end_type = 2;
  s.line_stipple = true, s.stipple_factor = 3, s.stipple_pattern = 0xF0F0;
  s.two_sided_poly_mode = true, s.front_fill = PolyFill::Line, s.back_fill = PolyFill::Point;
  s.clamp_rgb_fp20 = true;
  s.shading = Shading::Flat, s.flatshade_first = true;
  s.cull_back = true, s.front_clockwise = true;
  s.offset_front = true, s.offset_back = true, s.offset_scale = fb(2.f), s.offset_units = fb(3.f);
  s.point_sprite_flip_t = true, s.point_stuffing = true, s.texcoord_stuffing = 0x2 | 0x1 << 4;
  RasterizerRegisters r;
  CHECK(encode_rasterizer(c, s, &r) == StateStatus::Ok);
  CHECK(r.point_size == (12u | 12u << 16) && r.point_minmax == (6u | 384u << 16) && r.line_cntl == (9u | 2u << 16));
  CHECK(r.stipple_config == (1u | fb(2.f)) && r.stipple_value == 0xF0F0);
  CHECK(r.poly_mode == (1u | 1u << 4 | 0u << 7) && r.round_mode == (1u | 4u | 16u));
  CHECK(r.color_control_base == 0x5555 && r.cull_mode == (2u | 4u) && r.poly_offset_enable == 3);
  CHECK(r.poly_offset[0] == fb(24.f) && r.poly_offset[1] == fb(6.f) && r.poly_offset[2] == fb(24.f) && r.poly_offset[3] == fb(6.f));
  CHECK(r.point_coords[0] == fb(0.f) && r.point_coords[1] == fb(1.f) && r.point_coords[2] == fb(1.f) && r.point_coords[3] == fb(0.f));
  CHECK(r.gb_enable == (1u | (0x2u | 0x1u << 4) << 16));
  // 16-bit depth offsets.
  s.depth_16bit = true;
  CHECK(encode_rasterizer(c, s, &r) == StateStatus::Ok && r.poly_offset[0] == fb(384.f) && r.poly_offset[1] == fb(1536.f));
  // Stipple factor 1 programs 0.0; stipple off writes both registers 0.
  s.stipple_factor = 1;
  CHECK(encode_rasterizer(c, s, &r) == StateStatus::Ok && r.stipple_config == 1);
  s.line_stipple = false;
  CHECK(encode_rasterizer(c, s, &r) == StateStatus::Ok && r.stipple_config == 0 && r.stipple_value == 0);
  // Defaults.
  CHECK(encode_rasterizer(c, RasterizerState{}, &r) == StateStatus::Ok && r.poly_mode == 0 && r.color_control_base == 0xAAAA &&
        r.point_size == (6u | 6u << 16) && r.point_coords[1] == fb(0.f) && r.point_coords[3] == fb(1.f) && r.gb_enable == 0);
  // Provoking vertex rules.
  CHECK(provoking_vertex(Primitive::Triangles, true) == 0 && provoking_vertex(Primitive::TriangleStrip, true) == 0);
  CHECK(provoking_vertex(Primitive::TriangleFan, true) == 1);
  CHECK(provoking_vertex(Primitive::Quads, true) == 3 && provoking_vertex(Primitive::QuadStrip, true) == 3);
  CHECK(provoking_vertex(Primitive::Polygon, true) == 3);
  for (uint32_t p = 1; p <= 15; ++p) CHECK(provoking_vertex(static_cast<Primitive>(p), false) == 3);
  RasterizerRegisters flat;
  s = RasterizerState{}, s.shading = Shading::Flat, s.flatshade_first = true;
  CHECK(encode_rasterizer(c, s, &flat) == StateStatus::Ok);
  CHECK(color_control_for(flat, Primitive::TriangleFan) == (0x5555u | 1u << 16));
  CHECK(color_control_for(flat, Primitive::Lines) == 0x5555u);
  // Saturating sizes.
  CHECK(sixths_of_pixel(fb(20000.f)) == 0xFFFF && sixths_of_pixel(fb(-1.f)) == 0 && sixths_of_pixel(0x7FC00000) == 0);
  CHECK(sixths_of_pixel(fb(0.5f)) == 3);
  // Rejections.
  RasterizerState bad;
  bad.line_end_type = 4;
  CHECK(encode_rasterizer(c, bad, &r) == StateStatus::BadValue);
  bad = RasterizerState{}, bad.front_fill = static_cast<PolyFill>(3);
  CHECK(encode_rasterizer(c, bad, &r) == StateStatus::BadValue);
  bad = RasterizerState{}, bad.shading = static_cast<Shading>(3);
  CHECK(encode_rasterizer(c, bad, &r) == StateStatus::BadValue);
  bad = RasterizerState{}, bad.texcoord_stuffing = 3u << 6;
  CHECK(encode_rasterizer(c, bad, &r) == StateStatus::BadValue);
  bad = RasterizerState{}, bad.texcoord_stuffing = 0x10000;
  CHECK(encode_rasterizer(c, bad, &r) == StateStatus::BadValue);
  bad = RasterizerState{}, bad.line_stipple = true, bad.stipple_factor = 0;
  CHECK(encode_rasterizer(c, bad, &r) == StateStatus::BadValue);
  bad.stipple_factor = 257;
  CHECK(encode_rasterizer(c, bad, &r) == StateStatus::BadValue);
  bad.stipple_factor = 2, bad.stipple_pattern = 0x10000;
  CHECK(encode_rasterizer(c, bad, &r) == StateStatus::BadValue);
  bad = RasterizerState{}, bad.point_size = 0x7F800000;
  CHECK(encode_rasterizer(c, bad, &r) == StateStatus::BadValue);
  bad = RasterizerState{}, bad.offset_units = 0x7FC00001;
  CHECK(encode_rasterizer(c, bad, &r) == StateStatus::BadValue);
  // Emission order and words.
  CHECK(encode_rasterizer(c, RasterizerState{}, &r) == StateStatus::Ok);
  Out o;
  append_rasterizer(o.writer, r);
  const R300Stream st = o.stream();
  CHECK(st.ok && st.last(0x4200) == 0 && st.last(0x4204) == 0 && st.last(0x4208) == fb(1.f) && st.last(0x420C) == fb(1.f));
  CHECK(st.last(0x421C) == r.point_size && st.last(0x4230) == r.point_minmax && st.last(0x4234) == r.line_cntl);
  CHECK(st.last(0x4238) == 0 && st.last(0x4260) == 0 && st.last(0x4288) == 0 && st.last(0x428C) == 5);
  CHECK(st.last(0x42B4) == 0 && st.last(0x42B8) == 0 && st.last(0x4008) == 0 && st.last(0x42A4) == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.14
void test_depth_stencil_alpha() {
  // The two function tables.
  CHECK(depth_function_code(CompareFunc::Never) == 0 && depth_function_code(CompareFunc::Less) == 1);
  CHECK(depth_function_code(CompareFunc::LessEqual) == 2 && depth_function_code(CompareFunc::Equal) == 3);
  CHECK(depth_function_code(CompareFunc::GreaterEqual) == 4 && depth_function_code(CompareFunc::Greater) == 5);
  CHECK(depth_function_code(CompareFunc::NotEqual) == 6 && depth_function_code(CompareFunc::Always) == 7);
  CHECK(alpha_function_code(CompareFunc::Never) == 0 && alpha_function_code(CompareFunc::Less) == 1);
  CHECK(alpha_function_code(CompareFunc::Equal) == 2 && alpha_function_code(CompareFunc::LessEqual) == 3);
  CHECK(alpha_function_code(CompareFunc::Greater) == 4 && alpha_function_code(CompareFunc::NotEqual) == 5);
  CHECK(alpha_function_code(CompareFunc::GreaterEqual) == 6 && alpha_function_code(CompareFunc::Always) == 7);

  DepthStencilAlphaState s;
  s.depth_test = true, s.depth_write = true, s.depth_func = CompareFunc::Less;
  s.stencil = true, s.two_sided = true;
  s.front = StencilFace{CompareFunc::Always, StencilOp::Keep, StencilOp::Replace, StencilOp::IncrWrap, 0x12, 0xF0, 0x0F};
  s.back = StencilFace{CompareFunc::Equal, StencilOp::Zero, StencilOp::Invert, StencilOp::DecrClamp, 0x34, 0xFF, 0xFF};
  s.alpha_test = true, s.alpha_func = CompareFunc::Greater, s.alpha_ref = fb(0.5f);
  DepthStencilAlphaRegisters r;
  CHECK(encode_depth_stencil_alpha(chip(kR520), s, &r) == StateStatus::Ok);
  CHECK(r.zb_cntl == (1u | 2u | 4u | 16u | 64u));
  const uint32_t front = 7u | 0u << 3 | 2u << 6 | 6u << 9, back = 3u | 1u << 3 | 5u << 6 | 4u << 9;
  CHECK(r.zstencil_cntl == (1u | front << 3 | back << 15));
  CHECK(r.stencil_ref_mask == (0x12u | 0xF0u << 8 | 0x0Fu << 16) && r.stencil_ref_mask_bf == (0x34u | 0xFFu << 8 | 0xFFu << 16));
  CHECK(r.alpha_func == (128u | 4u << 8 | 1u << 11 | 1u << 12) && r.alpha_value == 0);
  {
    Out o;
    append_depth_stencil_alpha(o.writer, r);
    CHECK_WORDS(o, {packet::type0(0x4F00, 3), r.zb_cntl, r.zstencil_cntl, r.stencil_ref_mask, packet::type0(0x4FD4, 1),
                    r.stencil_ref_mask_bf, packet::type0(0x4BD4, 1), r.alpha_func, packet::type0(0x4BE0, 1), 0});
  }
  // Before R500: one reference register; different back values cannot be expressed.
  CHECK(encode_depth_stencil_alpha(chip(kR300), s, &r) == StateStatus::BadValue);
  s.back.ref = 0x12, s.back.value_mask = 0xF0, s.back.write_mask = 0x0F;
  CHECK(encode_depth_stencil_alpha(chip(kR300), s, &r) == StateStatus::Ok);
  CHECK(r.zb_cntl == (1u | 2u | 4u | 16u) && r.alpha_func == (128u | 4u << 8 | 1u << 11));
  {
    Out o;
    append_depth_stencil_alpha(o.writer, r);
    const R300Stream st = o.stream();
    CHECK(!st.wrote(0x4FD4) && !st.wrote(0x4BE0) && st.last(0x4BD4) == r.alpha_func);
  }
  // One-sided stencil: the back fields copy the front.
  s.two_sided = false;
  CHECK(encode_depth_stencil_alpha(chip(kR300), s, &r) == StateStatus::Ok && (r.zb_cntl & 16u) == 0);
  CHECK(r.zstencil_cntl == (1u | front << 3 | front << 15));
  // Depth writes without the test are not enabled.
  DepthStencilAlphaState w;
  w.depth_write = true;
  CHECK(encode_depth_stencil_alpha(chip(kR300), w, &r) == StateStatus::Ok && r.zb_cntl == 0 && r.alpha_func == 0);
  // Alpha to coverage, dither, the FP16 compare (R500).
  w.alpha_to_coverage = true, w.alpha_to_coverage_3of6 = true, w.alpha_dither = true;
  CHECK(encode_depth_stencil_alpha(chip(kR300), w, &r) == StateStatus::Ok && r.alpha_func == (1u << 16 | 1u << 17 | 1u << 20));
  w = DepthStencilAlphaState{}, w.alpha_test = true, w.alpha_func = CompareFunc::Less, w.alpha_ref = fb(0.5f), w.fp16_target = true;
  CHECK(encode_depth_stencil_alpha(chip(kR300), w, &r) == StateStatus::BadValue);
  CHECK(encode_depth_stencil_alpha(chip(kRv515), w, &r) == StateStatus::Ok && (r.alpha_func & (1u << 28)) != 0 && r.alpha_value == 0x3800);
  w.alpha_ref = fb(2.f);   // clamped
  CHECK(encode_depth_stencil_alpha(chip(kRv515), w, &r) == StateStatus::Ok && (r.alpha_func & 0xFF) == 255 && r.alpha_value == 0x3C00);
  // Rejections.
  DepthStencilAlphaState bad;
  bad.depth_func = static_cast<CompareFunc>(8);
  CHECK(encode_depth_stencil_alpha(chip(kR300), bad, &r) == StateStatus::BadValue);
  bad = DepthStencilAlphaState{}, bad.front.zfail = static_cast<StencilOp>(8);
  CHECK(encode_depth_stencil_alpha(chip(kR300), bad, &r) == StateStatus::BadValue);
  bad = DepthStencilAlphaState{}, bad.alpha_ref = 0x7FC00000;
  CHECK(encode_depth_stencil_alpha(chip(kR300), bad, &r) == StateStatus::BadValue);
  // Z-top.
  CHECK(ztop_allowed(ZTopInputs{}));
  CHECK(!ztop_allowed(ZTopInputs{true, false, false, false}));
  CHECK(!ztop_allowed(ZTopInputs{false, true, false, false}));
  CHECK(!ztop_allowed(ZTopInputs{false, false, true, true}));
  CHECK(ztop_allowed(ZTopInputs{false, false, true, false}) && ztop_allowed(ZTopInputs{false, false, false, true}));
  Out o;
  append_ztop(o.writer, true);
  append_ztop(o.writer, false);
  CHECK_WORDS(o, {packet::type0(0x4F14, 1), 1, packet::type0(0x4F14, 1), 0});
}

void test_blend() {
  const AmdR300Chip r300 = chip(kR300), r520 = chip(kR520);
  BlendState s;
  s.enable = true;
  s.color = BlendChannel{BlendOp::Add, BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha};
  s.alpha = s.color;
  BlendRegisters r;
  CHECK(encode_blend(r300, s, &r) == StateStatus::Ok);
  CHECK(r.cblend == (1u | 1u << 2 | 0u << 12 | 38u << 16 | 39u << 24) && r.ablend == (38u << 16 | 39u << 24));
  // Source x 1 + destination x 0 never reads the destination; a separate alpha function sets bit 1.
  s.color = BlendChannel{BlendOp::Add, BlendFactor::One, BlendFactor::Zero};
  s.alpha = BlendChannel{BlendOp::Subtract, BlendFactor::ConstAlpha, BlendFactor::Zero};
  CHECK(encode_blend(r300, s, &r) == StateStatus::Ok && r.cblend == (1u | 2u | 33u << 16 | 32u << 24));
  CHECK(r.ablend == (2u << 12 | 45u << 16 | 32u << 24));
  // Min and max read the destination; the saturate factor does too.
  s.alpha = s.color, s.color.op = BlendOp::Max;
  CHECK(encode_blend(r300, s, &r) == StateStatus::Ok && (r.cblend & 4u) != 0 && ((r.cblend >> 12) & 7u) == 5);
  s.color = BlendChannel{BlendOp::Add, BlendFactor::SrcAlphaSaturate, BlendFactor::Zero};
  CHECK(encode_blend(r300, s, &r) == StateStatus::Ok && (r.cblend & 4u) != 0);
  // FP16 targets (R500): unclamped combines.
  s.color = BlendChannel{BlendOp::ReverseSubtract, BlendFactor::One, BlendFactor::One}, s.alpha = s.color, s.fp16_target = true;
  CHECK(encode_blend(r520, s, &r) == StateStatus::Ok && ((r.cblend >> 12) & 7u) == 7);
  CHECK(encode_blend(r300, s, &r) == StateStatus::BadValue);
  s.fp16_target = false;
  CHECK(encode_blend(r520, s, &r) == StateStatus::Ok && ((r.cblend >> 12) & 7u) == 6);
  // The pre-R500 masked write to a micro-tiled target.
  BlendState masked;
  masked.micro_tiled_target = true, masked.color_mask[0] = 0x7;
  CHECK(encode_blend(r300, masked, &r) == StateStatus::Ok && r.cblend == (1u | 4u | 33u << 16 | 32u << 24) &&
        r.ablend == (33u << 16 | 32u << 24) && r.channel_mask == 0x7);
  CHECK(encode_blend(r520, masked, &r) == StateStatus::Ok && r.cblend == 0 && r.ablend == 0);
  masked.color_mask[0] = 0xF;
  CHECK(encode_blend(r300, masked, &r) == StateStatus::Ok && r.cblend == 0);
  // Channel masks, logic op, dither.
  BlendState m;
  m.color_mask[0] = 0x1, m.color_mask[1] = 0x2, m.color_mask[2] = 0x4, m.color_mask[3] = 0x8;
  CHECK(encode_blend(r300, m, &r) == StateStatus::Ok && r.channel_mask == 0x1);
  m.independent_masks = true, m.logic_op = true, m.rop = 0xC, m.color_dither = 1, m.alpha_dither = 2;
  CHECK(encode_blend(r300, m, &r) == StateStatus::Ok && r.channel_mask == 0x8421 && r.rop_cntl == (4u | 0xCu << 8) && r.dither_ctl == 9);
  // Constant colour: ARGB8888 before R500, 10-bit fixed point or half floats on R500.
  BlendState k;
  k.constant[0] = fb(1.f), k.constant[1] = fb(0.5f), k.constant[2] = fb(0.25f), k.constant[3] = fb(1.f);
  CHECK(encode_blend(r300, k, &r) == StateStatus::Ok && r.blend_color == 0xFFFF8040u);
  CHECK(encode_blend(r520, k, &r) == StateStatus::Ok && r.constant_ar == (1023u | 1023u << 16) && r.constant_gb == (255u | 511u << 16));
  k.fp16_target = true;
  CHECK(encode_blend(r520, k, &r) == StateStatus::Ok && r.constant_ar == (0x3C00u | 0x3C00u << 16) && r.constant_gb == (0x3400u | 0x3800u << 16));
  CHECK(constant_10bit(fb(-1.f)) == 0 && constant_10bit(fb(3.f)) == 1023 && channel_8bit(fb(0.002f)) == 1 && channel_8bit(fb(0.001f)) == 0);
  {
    Out o;
    k.fp16_target = false;
    CHECK(encode_blend(r300, k, &r) == StateStatus::Ok);
    append_blend(o.writer, r);
    CHECK_WORDS(o, {packet::type0(0x4E04, 3), r.cblend, r.ablend, r.channel_mask, packet::type0(0x4E18, 1), 0, packet::type0(0x4E50, 1), 0,
                    packet::type0(0x4E10, 1), 0xFFFF8040u});
  }
  {
    Out o;
    CHECK(encode_blend(r520, k, &r) == StateStatus::Ok);
    append_blend(o.writer, r);
    const R300Stream st = o.stream();
    CHECK(!st.wrote(0x4E10) && st.last(0x4EF8) == r.constant_ar && st.last(0x4EFC) == r.constant_gb);
  }
  // Rejections.
  BlendState bad;
  bad.rop = 16;
  CHECK(encode_blend(r300, bad, &r) == StateStatus::BadValue);
  bad = BlendState{}, bad.color_dither = 3;
  CHECK(encode_blend(r300, bad, &r) == StateStatus::BadValue);
  bad = BlendState{}, bad.discard_src = 7;
  CHECK(encode_blend(r300, bad, &r) == StateStatus::BadValue);
  bad = BlendState{}, bad.color.src = static_cast<BlendFactor>(31);
  CHECK(encode_blend(r300, bad, &r) == StateStatus::BadValue);
  bad = BlendState{}, bad.alpha.dst = static_cast<BlendFactor>(47);
  CHECK(encode_blend(r300, bad, &r) == StateStatus::BadValue);
  bad = BlendState{}, bad.alpha.op = static_cast<BlendOp>(9);
  CHECK(encode_blend(r300, bad, &r) == StateStatus::BadValue);
  bad = BlendState{}, bad.constant[2] = 0x7FC00000;
  CHECK(encode_blend(r300, bad, &r) == StateStatus::BadValue);
  bad = BlendState{}, bad.r500_no_dst_read_alpha0 = true;
  CHECK(encode_blend(r300, bad, &r) == StateStatus::BadValue);
  CHECK(encode_blend(r520, bad, &r) == StateStatus::Ok);
  bad = BlendState{}, bad.color_mask[3] = 0x10;
  CHECK(encode_blend(r300, bad, &r) == StateStatus::BadValue);
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.15
void test_multisample() {
  MultisampleRegisters r;
  CHECK(encode_multisample(1, &r) == StateStatus::Ok && r.aa_config == 0 && r.mspos0 == 0x66666666u && r.mspos1 == 0x06666666u);
  CHECK(encode_multisample(2, &r) == StateStatus::Ok && r.aa_config == 1);
  CHECK(r.mspos0 == (3u | 9u << 4 | 9u << 8 | 3u << 12 | 3u << 16 | 9u << 20 | 3u << 24 | 3u << 28));
  CHECK(r.mspos1 == (9u | 3u << 4 | 3u << 8 | 9u << 12 | 9u << 16 | 3u << 20 | 3u << 24));
  CHECK(encode_multisample(4, &r) == StateStatus::Ok && r.aa_config == 5);
  CHECK(r.mspos0 == (4u | 4u << 4 | 8u << 8 | 8u << 12 | 2u << 16 | 10u << 20 | 2u << 24 | 2u << 28));
  CHECK(r.mspos1 == (10u | 2u << 4 | 4u << 8 | 4u << 12 | 8u << 16 | 8u << 20 | 2u << 24));
  CHECK(encode_multisample(6, &r) == StateStatus::Ok && r.aa_config == 7);
  CHECK(r.mspos0 == (3u | 1u << 4 | 7u << 8 | 3u << 12 | 11u << 16 | 5u << 20 | 1u << 24 | 1u << 28));
  CHECK(r.mspos1 == (1u | 7u << 4 | 5u << 8 | 9u << 12 | 9u << 16 | 10u << 20 | 1u << 24));
  for (uint32_t bad : {0u, 3u, 5u, 8u}) CHECK(encode_multisample(bad, &r) == StateStatus::BadSamples);
  Out o;
  CHECK(encode_multisample(4, &r) == StateStatus::Ok);
  append_multisample(o.writer, r);
  CHECK_WORDS(o, {packet::type0(0x4010, 2), r.mspos0, r.mspos1, packet::type0(0x4020, 1), 5});
  // Width limits.
  const AmdR300Chip r520 = chip(kR520), r420 = chip(kR420);
  CHECK(multisample_width_ok(r520, 1360, 6, true) && !multisample_width_ok(r520, 1361, 6, true));
  CHECK(multisample_width_ok(r520, 2048, 4, true) && !multisample_width_ok(r520, 2049, 4, true));
  CHECK(multisample_width_ok(r520, 2720, 6, false) && !multisample_width_ok(r520, 2721, 6, false));
  CHECK(multisample_width_ok(r520, 4096, 2, true) && multisample_width_ok(r520, 4096, 4, false));
  CHECK(multisample_width_ok(r420, 4000, 6, false) && !multisample_width_ok(r420, 64, 2, true) && multisample_width_ok(r420, 64, 1, true));
}

void test_resolve() {
  Out o;
  ResolveTarget t;
  t.buffer = BufferRef{0x40, 5}, t.pitch_pixels = 640, t.gamma_22 = true;
  CHECK(append_resolve_begin(o.writer, t) == StateStatus::Ok);
  append_resolve_end(o.writer);
  CHECK_WORDS(o, {packet::type0(0x4E80, 1), 0x40, 0xC0001000, 20, packet::type0(0x4E84, 1), 640, packet::type0(0x4E88, 1), 7,
                  packet::type0(0x4E88, 1), 0});
  ResolveTarget bad = t;
  bad.buffer.address = 0x44;
  CHECK(append_resolve_begin(o.writer, bad) == StateStatus::BadTarget);
  bad = t, bad.pitch_pixels = 641;
  CHECK(append_resolve_begin(o.writer, bad) == StateStatus::BadTarget);
  bad = t, bad.pitch_pixels = 0x4000;
  CHECK(append_resolve_begin(o.writer, bad) == StateStatus::BadTarget);
  bad = t, bad.gamma_22 = false, bad.buffer = BufferRef{0x10000, -1};
  Out n;
  CHECK(append_resolve_begin(n.writer, bad) == StateStatus::Ok && n.stream().last(0x4E88) == 5 && n.stream().last(0x4E80) == 0x10000);
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.17
void test_queries() {
  const AmdR300Chip r300 = chip(kR300), r420 = chip(kR420), rv530 = chip(kRv530);
  CHECK(pipe_select_bit(r300, 0) == 1 && pipe_select_bit(r300, 1) == 8 && pipe_select_bit(r300, 2) == 4 && pipe_select_bit(r300, 3) == 8);
  CHECK(pipe_select_bit(r420, 1) == 2);
  {
    Out o;
    CHECK(append_query_begin(o.writer, r300, QueryPipes{2, 1}) == StateStatus::Ok);
    CHECK(append_query_end(o.writer, r300, QueryPipes{2, 1}, BufferRef{0x1000, -1}) == StateStatus::Ok);
    CHECK_WORDS(o, {packet::type0(0x42C8, 1), 9, packet::type0(0x4F58, 1), 0, packet::type0(0x42C8, 1), 1, packet::type0(0x4F5C, 1),
                    0x1000, packet::type0(0x42C8, 1), 8, packet::type0(0x4F5C, 1), 0x1004, packet::type0(0x42C8, 1), 0xF});
  }
  {
    Out o;
    CHECK(append_query_begin(o.writer, r420, QueryPipes{4, 1}) == StateStatus::Ok);
    CHECK(append_query_end(o.writer, r420, QueryPipes{4, 1}, BufferRef{0x20, 6}) == StateStatus::Ok);
    const R300Stream s = o.stream();
    CHECK(s.items[0].value == 0xF && s.count_writes(0x4F5C) == 4 && s.count_packets(packet::kNop) == 4);
    CHECK(query_result_dwords(r420, QueryPipes{4, 1}) == 4);
    const std::vector<uint32_t> w = o.words();
    // Pipe 3: select bit 3, result at offset 0x2C, record 6.
    CHECK(w[w.size() - 7] == 8 && w[w.size() - 5] == 0x2C && w[w.size() - 3] == 24);
  }
  {
    Out o;   // RV530: FG_ZBREG_DEST with one bit per Z pipe
    CHECK(append_query_begin(o.writer, rv530, QueryPipes{1, 2}) == StateStatus::Ok);
    CHECK(append_query_end(o.writer, rv530, QueryPipes{1, 2}, BufferRef{0x1000, -1}) == StateStatus::Ok);
    CHECK_WORDS(o, {packet::type0(0x4BE8, 1), 3, packet::type0(0x4F58, 1), 0, packet::type0(0x4BE8, 1), 1, packet::type0(0x4F5C, 1),
                    0x1000, packet::type0(0x4BE8, 1), 2, packet::type0(0x4F5C, 1), 0x1004, packet::type0(0x4BE8, 1), 0xF});
    CHECK(query_result_dwords(rv530, QueryPipes{1, 2}) == 2);
  }
  Out o;
  CHECK(append_query_begin(o.writer, r420, QueryPipes{0, 1}) == StateStatus::BadValue);
  CHECK(append_query_begin(o.writer, r420, QueryPipes{5, 1}) == StateStatus::BadValue);
  CHECK(append_query_begin(o.writer, rv530, QueryPipes{1, 3}) == StateStatus::BadValue);
  CHECK(append_query_end(o.writer, r420, QueryPipes{2, 1}, BufferRef{0x1002, -1}) == StateStatus::BadValue);
  CHECK(append_query_end(o.writer, r420, QueryPipes{2, 1}, BufferRef{0xFFFFFFFCull, -1}) == StateStatus::BadValue);
  CHECK(o.words().empty());
  const uint32_t results[] = {0xFFFFFFFFu, 2, 3};
  CHECK(query_result_sum(ArrayView<const uint32_t>(results, 3)) == 0x100000004ull);
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.16
void test_hyperz_layouts() {
  const AmdR300Chip r420 = chip(kR420), r300 = chip(kR300), rs480 = chip(kRs480), rs690 = chip(kRs690), r520 = chip(kR520);
  HyperZTarget t;
  t.pipes = 2, t.width = 1024, t.height = 768, t.pitch_pixels = 1024, t.macro = true, t.micro = MicroTile::Tiled;
  ZmaskLayout z;
  CHECK(zmask_layout(r420, t, &z) && z.compression_8x8 && z.tile == 8 && z.block_width == 64 && z.block_height == 32);
  CHECK(z.aligned_width == 1024 && z.aligned_height == 768 && z.dwords == 16 * 24);
  // Without macro tiling (or multisampled, or on R300): 4x4 tiles.
  t.macro = false;
  CHECK(zmask_layout(r420, t, &z) && !z.compression_8x8 && z.block_width == 32 && z.block_height == 16 && z.dwords == 32 * 48);
  t.macro = true, t.samples = 4;
  CHECK(zmask_layout(r420, t, &z) && !z.compression_8x8);
  t.samples = 1;
  CHECK(zmask_layout(r300, t, &z) && !z.compression_8x8);
  // Three pipes: 12 tiles wide; unaligned sizes round up.
  t.pipes = 3, t.width = 100, t.height = 50;
  CHECK(zmask_layout(r420, t, &z) && z.block_width == 96 && z.block_height == 32 && z.aligned_width == 192 && z.aligned_height == 64 &&
        z.dwords == 4);
  t.pipes = 4;
  CHECK(zmask_layout(r420, t, &z) && z.block_width == 64 && z.block_height == 64 && z.dwords == 2);
  t.pipes = 1;
  CHECK(zmask_layout(rs480, t, &z) && z.block_width == 32 && z.block_height == 32);   // RS480: ZMASK, 8x8
  // The RAM limit: 4096 dwords per pipe on R420.
  t.pipes = 1, t.width = 4096, t.height = 4096, t.macro = true;   // 128 x 128 blocks of 32 x 32 > 4096
  CHECK(!zmask_layout(r420, t, &z));
  t.width = 2048, t.height = 2048;                                // 64 x 64 = 4096
  CHECK(zmask_layout(r420, t, &z) && z.dwords == 4096);
  // Requirements.
  HyperZTarget bad = t;
  bad.format = DepthFormat::Z16;
  CHECK(!zmask_layout(r420, bad, &z));
  bad = t, bad.micro = MicroTile::Linear;
  CHECK(!zmask_layout(r420, bad, &z));
  bad = t, bad.pipes = 0;
  CHECK(!zmask_layout(r420, bad, &z));
  bad.pipes = 5;
  CHECK(!zmask_layout(r420, bad, &z));
  CHECK(!zmask_layout(rs690, t, &z));   // no ZMASK RAM
  bad = t, bad.width = 0;
  CHECK(!zmask_layout(r420, bad, &z));

  HizLayout h;
  HyperZTarget ht;
  ht.pipes = 2, ht.width = 640, ht.height = 480, ht.pitch_pixels = 640;
  CHECK(hiz_layout(r420, ht, &h) && h.aligned_stride == 640 && h.aligned_height == 480 && h.dwords == 640 * 480 / 128);
  ht.pipes = 3, ht.pitch_pixels = 650, ht.height = 481;
  CHECK(hiz_layout(r420, ht, &h) && h.aligned_stride == 672 && h.aligned_height == 488 && h.dwords == 672 * 488 / 192);
  ht.pipes = 4, ht.pitch_pixels = 33, ht.height = 33;
  CHECK(hiz_layout(r420, ht, &h) && h.aligned_stride == 64 && h.aligned_height == 64 && h.dwords == 16);
  ht.pipes = 1, ht.pitch_pixels = 1024, ht.height = 768;   // 12288 > 10240
  CHECK(!hiz_layout(r420, ht, &h));
  CHECK(hiz_layout(chip(kRv530), ht, &h) && h.dwords == 12288);   // 15360 on RV530
  ht.pitch_pixels = 0, ht.width = 8, ht.height = 8;               // the width when no pitch is given
  CHECK(hiz_layout(r420, ht, &h) && h.aligned_stride == 8 && h.dwords == 1);
  CHECK(!hiz_layout(chip(kRv350), ht, &h));                       // no HiZ RAM
  ht.pipes = 0;
  CHECK(!hiz_layout(r420, ht, &h));

  CmaskLayout cm;
  CmaskTarget ct;
  ct.pipes = 1, ct.width = 640, ct.height = 480, ct.samples = 2;
  CHECK(cmask_layout(r520, ct, &cm) && cm.block_width == 16 && cm.block_height == 16 && cm.dwords == 40 * 30);
  ct.pipes = 3, ct.width = 100, ct.height = 17;
  CHECK(cmask_layout(r520, ct, &cm) && cm.block_width == 48 && cm.aligned_width == 144 && cm.aligned_height == 32 && cm.dwords == 6);
  CHECK(cmask_dword_limit(1) == 5120 && cmask_dword_limit(2) == 8192 && cmask_dword_limit(4) == 16384);
  ct.pipes = 1, ct.width = 1280, ct.height = 1024;   // 80 x 64 = 5120
  CHECK(cmask_layout(r520, ct, &cm) && cm.dwords == 5120);
  ct.height = 1040;
  CHECK(!cmask_layout(r520, ct, &cm));
  ct.pipes = 2, ct.width = 4096, ct.height = 4096;
  CHECK(!cmask_layout(r520, ct, &cm));
  CmaskTarget bc;
  bc.width = 64, bc.height = 64, bc.samples = 1;
  CHECK(!cmask_layout(r520, bc, &cm));   // not multisampled
  bc.samples = 4, bc.levels = 2;
  CHECK(!cmask_layout(r520, bc, &cm));   // mip levels
  bc.levels = 1;
  CHECK(!cmask_layout(chip(kRv350), bc, &cm) && !cmask_layout(rs690, bc, &cm) && cmask_layout(r300, bc, &cm));
}

void test_hyperz_state_and_clears() {
  const AmdR300Chip r520 = chip(kR520), r300 = chip(kR300), rv350 = chip(kRv350);
  HyperZState s;
  s.zmask = true, s.hiz = true, s.hiz_mode = HizMode::Max, s.compression_8x8 = true, s.zmask_pitch = 1024, s.hiz_pitch = 1024;
  HyperZRegisters r;
  CHECK(encode_hyperz(r520, s, &r) == StateStatus::Ok);
  CHECK(r.zb_bw_cntl == (1u | 4u | 8u | 16u | 1u << 18 | 1u << 19) && r.sc_hyperz == (1u | 2u | 7u << 2) && r.gb_z_peq_config == 1);
  CHECK(r.has_peq && r.zmask_pitch == 1024 && r.hiz_pitch == 1024);
  {
    Out o;
    append_hyperz(o.writer, r);
    CHECK_WORDS(o, {packet::type0(0x4F1C, 1), r.zb_bw_cntl, packet::type0(0x43A4, 1), r.sc_hyperz, packet::type0(0x4028, 1), 1,
                    packet::type0(0x4F30, 2), 0, 1024, packet::type0(0x4F44, 1), 0, packet::type0(0x4F54, 1), 1024});
  }
  s.hiz_mode = HizMode::Min, s.hiz_reject_equal = true, s.clear_whole_lines = true;
  CHECK(encode_hyperz(r520, s, &r) == StateStatus::Ok && (r.zb_bw_cntl & 3u) == 3u && (r.zb_bw_cntl & (1u << 11)) != 0 &&
        (r.zb_bw_cntl & 32u) != 0 && r.sc_hyperz == (1u | 7u << 2));
  CHECK(encode_hyperz(r300, s, &r) == StateStatus::BadValue);   // reject-equal and 8x8 are not on R300
  s.hiz_reject_equal = false, s.compression_8x8 = false;
  CHECK(encode_hyperz(r300, s, &r) == StateStatus::Ok && !r.has_peq && (r.zb_bw_cntl & (1u << 18)) == 0);
  {
    Out o;
    append_hyperz(o.writer, r);
    CHECK(!o.stream().wrote(0x4028));
  }
  // HiZ present but off for this draw: the pitch stays, nothing is enabled.
  s.hiz_mode = HizMode::Off;
  CHECK(encode_hyperz(r300, s, &r) == StateStatus::Ok && (r.zb_bw_cntl & 3u) == 0 && r.sc_hyperz == 7u << 2 && r.hiz_pitch == 1024);
  // No HyperZ: every value a non-owner may write.
  CHECK(encode_hyperz(rv350, HyperZState{}, &r) == StateStatus::Ok && r.zb_bw_cntl == 0 && r.zmask_pitch == 0 && r.hiz_pitch == 0 &&
        r.gb_z_peq_config == 0 && r.sc_hyperz == 7u << 2 && r.has_peq);
  HyperZState bad;
  bad.hiz = true;
  CHECK(encode_hyperz(rv350, bad, &r) == StateStatus::BadValue);            // no HiZ RAM
  bad = HyperZState{}, bad.zmask = true;
  CHECK(encode_hyperz(chip(kRs690), bad, &r) == StateStatus::BadValue);     // no ZMASK RAM
  bad = HyperZState{}, bad.compression_8x8 = true;
  CHECK(encode_hyperz(r520, bad, &r) == StateStatus::BadValue);             // 8x8 without ZMASK
  bad = HyperZState{}, bad.zmask = true, bad.zmask_pitch = 0x4000;
  CHECK(encode_hyperz(r520, bad, &r) == StateStatus::BadValue);
  bad = HyperZState{}, bad.hiz_mode = static_cast<HizMode>(3);
  CHECK(encode_hyperz(r520, bad, &r) == StateStatus::BadValue);
  {
    Out o;
    append_zmask_decompress(o.writer);
    CHECK_WORDS(o, {packet::type0(0x4F1C, 1), 4u | 8u});
  }
  // Clear values.
  uint32_t v = 0;
  CHECK(depth_clear_value(DepthFormat::Z24S8, fb(1.f), 0x5A, &v) && v == 0xFFFFFF5Au);
  CHECK(depth_clear_value(DepthFormat::Z24S8, fb(0.5f), 0x01, &v) && v == 0x80000001u);
  CHECK(depth_clear_value(DepthFormat::Z24S8, fb(0.f), 0, &v) && v == 0);
  CHECK(depth_clear_value(DepthFormat::Z24S8, fb(7.f), 0, &v) && v == 0xFFFFFF00u);
  CHECK(depth_clear_value(DepthFormat::Z16, fb(0.5f), 0, &v) && v == 32768);
  CHECK(depth_clear_value(DepthFormat::Z16, fb(1.f), 0, &v) && v == 0xFFFF);
  CHECK(!depth_clear_value(DepthFormat::Z16Float13E3, fb(1.f), 0, &v));
  CHECK(combined_clear_value(0x12345678, 4) == 0x12345678 && combined_clear_value(0x12345678, 2) == 0x56785678);
  CHECK(hiz_clear_value(fb(0.5f)) == 0x7F7F7F7Fu && hiz_clear_value(fb(1.f)) == 0xFFFFFFFFu && hiz_clear_value(fb(0.f)) == 0);
  // Clear packets.
  {
    Out o;
    ZmaskLayout z;
    z.dwords = 384;
    CHECK(append_zmask_clear(o.writer, z, 0xFFFFFF00u) == StateStatus::Ok);
    CHECK_WORDS(o, {packet::type0(0x4F28, 1), 0xFFFFFF00u, packet::type3(0x32, 3), 0, 384, 0});
    CHECK(append_zmask_clear(o.writer, ZmaskLayout{}, 0) == StateStatus::BadValue);
  }
  {
    Out o;
    HizLayout h;
    h.dwords = 0x5000;
    CHECK(append_hiz_clear(o.writer, h, fb(1.f)) == StateStatus::Ok);
    CHECK_WORDS(o, {packet::type3(0x37, 3), 0, 0x3FFF, 0xFFFFFFFFu, packet::type3(0x37, 3), 0x3FFF, 0x1001, 0xFFFFFFFFu});
    CHECK(append_hiz_clear(o.writer, HizLayout{}, fb(1.f)) == StateStatus::BadValue);
  }
  {
    Out o;
    CmaskLayout c;
    c.dwords = 1200, c.aligned_width = 640;
    append_cmask(o.writer, c);
    CHECK(append_cmask_clear(o.writer, c, 0xFF102030u) == StateStatus::Ok);
    CHECK_WORDS(o, {packet::type0(0x4E54, 1), 0, packet::type0(0x4E64, 1), 640, packet::type0(0x4E14, 1), 0xFF102030u,
                    packet::type3(0x38, 3), 0, 1200, 0});
    const uint32_t rgba[4] = {fb(1.f), fb(0.5f), fb(0.25f), fb(1.f)};
    Out f;
    CHECK(append_cmask_clear_fp16(f.writer, r520, c, rgba) == StateStatus::Ok);
    CHECK_WORDS(f, {packet::type0(0x46C0, 2), 0x3C00u | 0x3C00u << 16, 0x3400u | 0x3800u << 16, packet::type3(0x38, 3), 0, 1200, 0});
    CHECK(append_cmask_clear_fp16(f.writer, r300, c, rgba) == StateStatus::BadValue);
    CHECK(append_cmask_clear(f.writer, CmaskLayout{}, 0) == StateStatus::BadValue);
  }
}

void test_hiz_tracker() {
  AmdR300HizTracker t(false);
  HizInputs less;
  less.depth_test = true, less.depth_write = true, less.func = CompareFunc::Less;
  CHECK(t.evaluate(less) == HizMode::Off);   // nothing known before a clear
  t.cleared();
  CHECK(t.evaluate(less) == HizMode::Max && t.direction() == HizMode::Max);
  HizInputs lequal = less;
  lequal.func = CompareFunc::LessEqual;
  CHECK(t.evaluate(lequal) == HizMode::Max);
  HizInputs greater = less;
  greater.func = CompareFunc::GreaterEqual;
  CHECK(t.evaluate(greater) == HizMode::Off && !t.usable());   // the other direction
  CHECK(t.evaluate(less) == HizMode::Off);                     // until the next clear
  t.cleared();
  CHECK(t.evaluate(greater) == HizMode::Min);
  // No depth test: off for the draw, still usable.
  HizInputs off;
  CHECK(t.evaluate(off) == HizMode::Off && t.usable());
  // A disabling condition without depth writes: off for the draw only.
  HizInputs sw = greater;
  sw.shader_writes_depth = true, sw.depth_write = false;
  CHECK(t.evaluate(sw) == HizMode::Off && t.usable());
  // With depth writes: unusable until the next clear.
  sw.depth_write = true;
  CHECK(t.evaluate(sw) == HizMode::Off && !t.usable());
  t.cleared();
  HizInputs st = less;
  st.stencil_may_change = true;
  CHECK(t.evaluate(st) == HizMode::Off && !t.usable());
  t.cleared();
  HizInputs q = less;
  q.exact_query = true, q.depth_write = false;
  CHECK(t.evaluate(q) == HizMode::Off && t.usable());
  HizInputs always = less;
  always.func = CompareFunc::Always;
  CHECK(t.evaluate(always) == HizMode::Off && !t.usable());
  t.cleared();
  always.depth_write = false;
  CHECK(t.evaluate(always) == HizMode::Off && t.usable());
  HizInputs ne = less;
  ne.func = CompareFunc::NotEqual;
  CHECK(t.evaluate(ne) == HizMode::Off && !t.usable());
  // Equal: disabled before R500; on R500 it keeps the direction.
  t.cleared();
  HizInputs eq = less;
  eq.func = CompareFunc::Equal;
  CHECK(t.evaluate(eq) == HizMode::Off && !t.usable());
  AmdR300HizTracker r500(true);
  r500.cleared();
  CHECK(r500.evaluate(greater) == HizMode::Min && r500.evaluate(eq) == HizMode::Min && r500.usable());
  r500.cleared();
  CHECK(r500.evaluate(eq) == HizMode::Max && r500.evaluate(less) == HizMode::Max);
  HizInputs never = less;
  never.func = CompareFunc::Never;
  CHECK(r500.evaluate(never) == HizMode::Off && r500.usable());
}

void test_allocation_failure() {
  // Every state block reports an allocation failure at any point through the writer.
  const AmdR300Chip c = chip(kR520);
  FramebufferRegisters regs;
  const FramebufferState f = two_targets();
  CHECK(encode_framebuffer(c, f, &regs) == StateStatus::Ok);
  for (uint32_t n = 0; n < 12; ++n) {
    DmaArena arena;
    List<uint32_t> words(arena);
    AmdR300CommandWriter writer(words);
    arena.fail_after(n);
    append_invariant_state(writer, c);
    append_cache_flush(writer, c, 640, 480);
    append_framebuffer(writer, f, regs, StreamForm{});
    const StateStatus q = append_query_begin(writer, c, QueryPipes{2, 1});
    arena.clear_failures();
    CHECK(writer.ok() == (q == StateStatus::Ok));
    if (n == 0) CHECK(!writer.ok());
  }
  {
    // The relocation of an address above 4 GiB fails the writer.
    DmaArena arena;
    List<uint32_t> words(arena);
    AmdR300CommandWriter writer(words);
    writer.reg_address(0x4E28, BufferRef{0x100000000ull, -1});
    CHECK(!writer.ok() && words.count() == 0);
  }
}

}  // namespace

int main() {
  test_flush_and_invariants();
  test_out_format();
  test_framebuffer();
  test_viewport();
  test_scissor();
  test_rasterizer();
  test_depth_stencil_alpha();
  test_blend();
  test_multisample();
  test_resolve();
  test_queries();
  test_hyperz_layouts();
  test_hyperz_state_and_clears();
  test_hiz_tracker();
  test_allocation_failure();
  if (g_failed) {
    printf("AmdR300StateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300StateTest: all passed\n");
  return 0;
}
