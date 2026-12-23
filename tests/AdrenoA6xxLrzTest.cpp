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

// Host test of LRZ (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.6): the layout for every sample count and layer count with the fast-clear flag
// cover, the buffer registers, fast, partial and 2D-engine clears decoded back on parts with and without the fast-clear buffer, the per-draw
// GRAS_LRZ_CNTL and Z_MODE rules over draw sequences, and every refusal.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxLrz.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using adreno_cs::Generation;
using drivertest::DmaArena;
namespace op = hardware::adreno_cs::op;
namespace fmt6 = hardware::adreno_a6xx::formats::fmt6;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena g_arena;
const EventTarget kTarget{0x10000, 1};

StreamDevice device(uint16_t revn) {
  const Optional<StreamDevice> d = stream_device(revn, 0);
  if (!d) {
    printf("FAILED: no stream device for %u\n", revn);
    ++g_failed;
    return StreamDevice{};
  }
  return *d;
}

template <typename F>
void expect_refused(int line, F emit) {
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit(w);
  if (w.ok() || list.count() != 0) {
    printf("FAILED line %d: not refused (ok %d, %llu dwords)\n", line, w.ok(), (unsigned long long)list.count());
    ++g_failed;
  }
}

void test_layout() {
  const StreamDevice gen4 = device(660), gen1 = device(630);
  CHECK(gen4.properties->enable_lrz_fast_clear && gen4.properties->has_lrz_dir_tracking);
  CHECK(!gen1.properties->enable_lrz_fast_clear && !gen1.properties->has_lrz_dir_tracking);

  Optional<LrzLayout> l = lrz_layout(*gen4.properties, 1920, 1080, 1, 1);
  CHECK(l.has_value());
  CHECK_EQ(l->pitch_blocks, 256);
  CHECK_EQ(l->height_blocks, 160);
  CHECK_EQ(l->layer_bytes, 256 * 160 * 2);
  CHECK_EQ(l->data_bytes, 81920);
  CHECK(l->has_fast_clear);
  CHECK_EQ(l->fc_offset, 81920);
  CHECK_EQ(l->fc_layer_pitch, 128);   // align(640, 512) / 8
  CHECK(l->fc_fully_covered());
  CHECK_EQ(l->metadata_offset(), 81920 + 512);
  CHECK_EQ(l->total_bytes, 81920 + 512 + 64);
  CHECK_EQ(lrz_first_uncovered(*l, 0), l->layer_bytes);

  // MSAA scaling: 2x doubles the height, 4x both, 8x the width twice and the height four times.
  struct Ms { uint32_t samples, pitch, height; };
  for (const Ms m : {Ms{2, 256, 288}, Ms{4, 480, 288}, Ms{8, 480, 544}}) {
    l = lrz_layout(*gen4.properties, 1920, 1080, m.samples, 1);
    CHECK(l.has_value() && l->pitch_blocks == m.pitch && l->height_blocks == m.height);
  }
  // Small sizes round up to whole 32-block units.
  l = lrz_layout(*gen4.properties, 1, 1, 1, 1);
  CHECK(l.has_value() && l->pitch_blocks == 32 && l->height_blocks == 32 && l->layer_bytes == 2048);

  // Six layers of 1920x1080: 768 flag bytes; layers 0-3 are covered, 4 and 5 not at all.
  l = lrz_layout(*gen4.properties, 1920, 1080, 1, 6);
  CHECK(l.has_value() && !l->fc_fully_covered());
  CHECK_EQ(l->fc_full_bytes, 768);
  for (uint32_t layer = 0; layer < 4; ++layer) CHECK_EQ(lrz_first_uncovered(*l, layer), l->layer_bytes);
  CHECK_EQ(lrz_first_uncovered(*l, 4), 0);
  CHECK_EQ(lrz_first_uncovered(*l, 5), 0);
  // 4096x4096: 512 KiB layers need exactly the 512 flag bytes. 8192x8192: 2 MiB layers need 2048, so layer 0 is covered for its first
  // 512 KiB only.
  l = lrz_layout(*gen4.properties, 4096, 4096, 1, 1);
  CHECK(l.has_value());
  CHECK_EQ(l->layer_bytes, 512 * 512 * 2);
  CHECK_EQ(l->fc_layer_pitch, 512);
  CHECK(l->fc_fully_covered());
  CHECK_EQ(lrz_first_uncovered(*l, 0), l->layer_bytes);
  l = lrz_layout(*gen4.properties, 8192, 8192, 1, 1);
  CHECK(l.has_value());
  CHECK_EQ(l->fc_layer_pitch, 2048);
  CHECK(!l->fc_fully_covered());
  CHECK_EQ(lrz_first_uncovered(*l, 0), 512 * 1024);

  // Without the fast-clear buffer.
  l = lrz_layout(*gen1.properties, 1920, 1080, 1, 1);
  CHECK(l.has_value() && !l->has_fast_clear && l->total_bytes == l->data_bytes);
  CHECK_EQ(lrz_first_uncovered(*l, 0), 0);

  // Refusals.
  CHECK(!lrz_layout(*gen4.properties, 0, 1, 1, 1).has_value());
  CHECK(!lrz_layout(*gen4.properties, 1, 0, 1, 1).has_value());
  CHECK(!lrz_layout(*gen4.properties, 1, 1, 1, 0).has_value());
  CHECK(!lrz_layout(*gen4.properties, 1, 1, 3, 1).has_value());
  CHECK(!lrz_layout(*gen4.properties, 1, 1, 16, 1).has_value());
  CHECK(lrz_layout(*gen4.properties, 64, 8192, 1, 16).has_value());    // 1024 x 16 = 16384 rows: the limit
  CHECK(!lrz_layout(*gen4.properties, 64, 8192, 1, 17).has_value());
  CHECK(!lrz_layout(*gen4.properties, 70000, 64, 1, 1).has_value());  // the row pitch field
  CHECK(!lrz_layout(*gen4.properties, 0xffffffffu, 64, 8, 1).has_value());
}

void test_buffer() {
  const StreamDevice gen4 = device(660);
  const LrzLayout l = *lrz_layout(*gen4.properties, 1920, 1080, 1, 6);
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit_lrz_buffer(w, l, 0x1'0000'1000ull, LrzView{2, 3, 1});
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK_EQ(s.reg(kGrasLrzBufferBase), 0x1000);
  CHECK_EQ(s.reg(kGrasLrzBufferBase + 1), 1);
  CHECK_EQ(s.reg(kGrasLrzBufferPitch), kGrasLrzBufferPitch_Pitch.place(8) | kGrasLrzBufferPitch_ArrayPitch.place(81920 >> 8));
  CHECK_EQ(s.reg(kGrasLrzFastClearBufferBase), 0x1000 + 6 * 81920);
  CHECK_EQ(s.reg(kGrasLrzViewInfo), kGrasLrzViewInfo_BaseLayer.place(2) | kGrasLrzViewInfo_LayerCount.place(3) | kGrasLrzViewInfo_BaseMipLevel.place(1));

  const LrzLayout plain = *lrz_layout(*device(630).properties, 64, 64, 1, 1);
  List<uint32_t> l2(g_arena);
  StreamWriter w2(Generation::A6xx, l2);
  emit_lrz_buffer(w2, plain, 0x2000, LrzView{});
  CHECK_EQ(fakeadreno6::parse(l2).reg(kGrasLrzFastClearBufferBase), 0);

  expect_refused(__LINE__, [&](StreamWriter& o) { emit_lrz_buffer(o, l, 0, LrzView{}); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_lrz_buffer(o, l, 0x1080, LrzView{}); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_lrz_buffer(o, l, 0x1000, LrzView{6, 1, 0}); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_lrz_buffer(o, l, 0x1000, LrzView{4, 3, 0}); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_lrz_buffer(o, l, 0x1000, LrzView{0, 0, 0}); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_lrz_buffer(o, l, 0x1000, LrzView{0, 1, 16}); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_lrz_buffer(o, l, UINT64_MAX & ~0xffull, LrzView{}); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_lrz_buffer(o, LrzLayout{}, 0x1000, LrzView{}); });
}

std::vector<uint32_t> values_of(const fakeadreno6::Stream& s, uint32_t reg) {
  std::vector<uint32_t> v;
  for (const auto& it : s.items) {
    if (it.is_reg && it.reg == reg) v.push_back(it.value);
  }
  return v;
}

void test_clear() {
  const StreamDevice gen4 = device(660), gen1 = device(630);
  const uint64_t base = 0x40000000;
  const uint32_t fc = kGrasLrzCntl_Enable.place(1) | kGrasLrzCntl_FcEnable.place(1) | kGrasLrzCntl_DisableOnWrongDir.place(1);
  {
    // A covered fast clear: GRAS_LRZ_CNTL, LRZ_CLEAR, LRZ_FLUSH and nothing else.
    const LrzLayout l = *lrz_layout(*gen4.properties, 1920, 1080, 1, 1);
    CHECK(lrz_fast_clear_possible(gen4, l, 0xffff) && lrz_fast_clear_possible(gen4, l, 0));
    CHECK(!lrz_fast_clear_possible(gen4, l, 0x8000));
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_lrz_clear(w, gen4, l, base, 0xffff, kTarget);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.items.size(), 3);
    CHECK(s.items[0].is_reg && s.items[0].reg == kGrasLrzCntl && s.items[0].value == fc);
    CHECK(s.events() == (std::vector<uint32_t>{0x25, 0x26}));
    CHECK_EQ(s.count_packets(op::kCpBlit), 0);
  }
  {
    // Six layers: LRZ_CLEAR, then layers 4 and 5 (40 rows of 2048 bytes each) through the 2D engine.
    const LrzLayout l = *lrz_layout(*gen4.properties, 1920, 1080, 1, 6);
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_lrz_clear(w, gen4, l, base, 0, kTarget);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.reg(kGrasLrzCntl), fc);
    const std::vector<uint32_t> ev = s.events();
    CHECK(ev.size() > 4 && ev[0] == 0x25 && ev[1] == 0x26 && ev[2] == 0x04 && ev.back() == 0x26);
    CHECK_EQ(s.count_packets(op::kCpBlit), 2);
    CHECK(values_of(s, kRbA2dDestBufferBase) == (std::vector<uint32_t>{uint32_t(base + 4 * 81920), uint32_t(base + 5 * 81920)}));
    CHECK(values_of(s, kRbA2dDestBufferPitch) == (std::vector<uint32_t>{2048 >> 6, 2048 >> 6}));
    CHECK(values_of(s, kGrasA2dDestBr) == (std::vector<uint32_t>{1023u | 39u << 16, 1023u | 39u << 16}));
    CHECK(values_of(s, kRbA2dClearColorDw0) == (std::vector<uint32_t>{0, 0}));
    CHECK_EQ(kRbA2dBltCntl_ColorFormat.take(s.reg(kRbA2dBltCntl)), fmt6::k16_UNORM);
    CHECK_EQ(kRbA2dBltCntl_Ifmt.take(s.reg(kRbA2dBltCntl)), uint32_t(Ifmt2d::Float32));
    // After the blits: CCU colour clean, UCHE invalidate, wait for idle, then the flush.
    const int last_blit = s.find_packet(op::kCpBlit, static_cast<size_t>(s.find_packet(op::kCpBlit)) + 1);
    CHECK(last_blit > 0);
    std::vector<uint32_t> after;
    for (size_t i = static_cast<size_t>(last_blit) + 1; i < s.items.size(); ++i) {
      if (!s.items[i].is_reg && s.items[i].opcode == op::kCpEventWrite) after.push_back(s.items[i].payload[0] & 0xff);
    }
    CHECK(after == (std::vector<uint32_t>{0x1d, 0x31, 0x26}));
  }
  {
    // A clear to a value the A6xx cannot fast-clear: direction reset only, the whole buffer and the flag area through the 2D engine.
    const LrzLayout l = *lrz_layout(*gen4.properties, 1920, 1080, 1, 1);
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_lrz_clear(w, gen4, l, base, 0x8000, kTarget);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.reg(kGrasLrzCntl), kGrasLrzCntl_Enable.place(1) | kGrasLrzCntl_DisableOnWrongDir.place(1));
    CHECK_EQ(s.events()[0], 0x25);
    CHECK_EQ(s.count_packets(op::kCpBlit), 2);
    CHECK(values_of(s, kRbA2dDestBufferBase) == (std::vector<uint32_t>{uint32_t(base), uint32_t(base + 81920)}));
    CHECK(values_of(s, kGrasA2dDestBr) == (std::vector<uint32_t>{255u | 159u << 16, 127u}));
    const std::vector<uint32_t> colors = values_of(s, kRbA2dClearColorDw0);
    CHECK_EQ(colors.size(), 2);
    CHECK_EQ(colors[0], ratio_to_f32_bits(0x8000, 0xffff));
    CHECK_EQ(colors[1], 0xffffffffu);
    const std::vector<uint32_t> cntls = values_of(s, kRbA2dBltCntl);
    CHECK_EQ(kRbA2dBltCntl_ColorFormat.take(cntls[1]), fmt6::k32_UINT);
    CHECK_EQ(s.events().back(), 0x26);
  }
  {
    // No fast-clear buffer (A630): the 2D engine with the A630 bracket, no GRAS_LRZ_CNTL, LRZ_FLUSH last.
    const LrzLayout l = *lrz_layout(*gen1.properties, 1920, 1080, 1, 2);
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_lrz_clear(w, gen1, l, base, 0xffff, kTarget);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK(!s.has_reg(kGrasLrzCntl));
    CHECK_EQ(s.count_packets(op::kCpBlit), 1);
    CHECK_EQ(s.count_packets(op::kCpRegRmw), 2);
    CHECK_EQ(s.reg(kGrasA2dDestBr), 255u | 319u << 16);
    CHECK_EQ(s.reg(kRbA2dClearColorDw0), 0x3f800000);
    CHECK_EQ(s.events().back(), 0x26);
  }
  {
    // 16384 rows: one blit of 0x4000 rows.
    const LrzLayout l = *lrz_layout(*gen1.properties, 64, 8192, 1, 16);
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_lrz_clear(w, gen1, l, base, 0, kTarget);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.count_packets(op::kCpBlit), 1);
    CHECK_EQ(s.reg(kGrasA2dDestBr), 31u | 0x3fffu << 16);
  }
  const LrzLayout l = *lrz_layout(*gen4.properties, 64, 64, 1, 1);
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_lrz_clear(o, gen4, l, 0, 0, kTarget); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_lrz_clear(o, gen4, l, 0x1040, 0, kTarget); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_lrz_clear(o, gen4, LrzLayout{}, 0x1000, 0, kTarget); });
}

LrzDrawInput draw(CompareFunc func, bool write) {
  LrzDrawInput in;
  in.depth_test = true;
  in.depth_write = write;
  in.depth_func = func;
  return in;
}

void test_draw_rules() {
  const StreamDevice gen4 = device(660), gen1 = device(630);
  const tables::DeviceProperties& p4 = *gen4.properties;
  const tables::DeviceProperties& p1 = *gen1.properties;
  {
    // Direction tracking, fast-cleared: LESS with writes, then GREATER with writes invalidates.
    LrzTracker t = lrz_pass_begin(p4, true, true);
    CHECK(t.valid && t.fast_clear && t.gpu_direction_tracking);
    LrzDrawState s = lrz_draw_state(t, draw(CompareFunc::Less, true), p4);
    CHECK_EQ(s.gras_lrz_cntl, kGrasLrzCntl_Enable.place(1) | kGrasLrzCntl_LrzWrite.place(1) | kGrasLrzCntl_ZWriteEnable.place(1) |
                                  kGrasLrzCntl_FcEnable.place(1) | kGrasLrzCntl_Dir.place(1) | kGrasLrzCntl_DirWrite.place(1) |
                                  kGrasLrzCntl_DisableOnWrongDir.place(1));
    CHECK_EQ(s.rb_lrz_cntl, 1);
    CHECK(s.z_mode == ZMode::EarlyZ);
    CHECK(t.direction == LrzDirection::Less);
    s = lrz_draw_state(t, draw(CompareFunc::GreaterEqual, false), p4);   // no writes: this draw skips LRZ
    CHECK_EQ(s.gras_lrz_cntl, 0);
    CHECK(t.valid);
    s = lrz_draw_state(t, draw(CompareFunc::Greater, true), p4);
    CHECK(!t.valid);
    CHECK_EQ(kGrasLrzCntl_Enable.take(s.gras_lrz_cntl), 1);
    CHECK_EQ(kGrasLrzCntl_LrzWrite.take(s.gras_lrz_cntl), 0);
    CHECK_EQ(kGrasLrzCntl_Dir.take(s.gras_lrz_cntl), 3);
  }
  {
    // Without direction tracking (A630): invalidation turns LRZ off for the rest of the pass.
    LrzTracker t = lrz_pass_begin(p1, true, false);
    CHECK(!t.gpu_direction_tracking && !t.fast_clear);
    LrzDrawState s = lrz_draw_state(t, draw(CompareFunc::Greater, true), p1);
    CHECK_EQ(s.gras_lrz_cntl, kGrasLrzCntl_Enable.place(1) | kGrasLrzCntl_LrzWrite.place(1) | kGrasLrzCntl_Greater.place(1) |
                                  kGrasLrzCntl_ZWriteEnable.place(1) | kGrasLrzCntl_Dir.place(2));
    s = lrz_draw_state(t, draw(CompareFunc::Always, true), p1);
    CHECK(!t.valid);
    CHECK_EQ(s.gras_lrz_cntl, 0);
    CHECK_EQ(s.rb_lrz_cntl, 0);
    s = lrz_draw_state(t, draw(CompareFunc::Greater, true), p1);
    CHECK_EQ(s.gras_lrz_cntl, 0);
  }
  {
    LrzTracker t = lrz_pass_begin(p1, true, false);
    // ALWAYS without writes, EQUAL and NEVER skip the test but keep LRZ valid.
    for (const CompareFunc f : {CompareFunc::Always, CompareFunc::NotEqual, CompareFunc::Equal, CompareFunc::Never}) {
      const LrzDrawState s = lrz_draw_state(t, draw(f, f == CompareFunc::Equal || f == CompareFunc::Never), p1);
      CHECK_EQ(s.gras_lrz_cntl, 0);
    }
    CHECK(t.valid);
    // Alpha to coverage and masked colour: no LRZ write, LRZ stays valid.
    LrzDrawInput in = draw(CompareFunc::Less, true);
    in.alpha_to_coverage = true;
    LrzDrawState s = lrz_draw_state(t, in, p1);
    CHECK(kGrasLrzCntl_Enable.take(s.gras_lrz_cntl) == 1 && kGrasLrzCntl_LrzWrite.take(s.gras_lrz_cntl) == 0);
    in = draw(CompareFunc::Less, true);
    in.color_masked = true;
    s = lrz_draw_state(t, in, p1);
    CHECK_EQ(kGrasLrzCntl_LrzWrite.take(s.gras_lrz_cntl), 0);
    CHECK(t.valid);
    // Stencil that may kill: writes off for the rest of the pass.
    in = draw(CompareFunc::Less, false);
    in.stencil_may_kill = true;
    s = lrz_draw_state(t, in, p1);
    CHECK(t.write_disabled);
    s = lrz_draw_state(t, draw(CompareFunc::Less, true), p1);
    CHECK(kGrasLrzCntl_Enable.take(s.gras_lrz_cntl) == 1 && kGrasLrzCntl_LrzWrite.take(s.gras_lrz_cntl) == 0);
    // Depth written with a blend that reads the destination: invalid.
    in = draw(CompareFunc::Less, true);
    in.blend_reads_dest = true;
    s = lrz_draw_state(t, in, p1);
    CHECK(!t.valid);
    CHECK_EQ(s.gras_lrz_cntl, 0);
  }
  {
    // Depth bounds, no LRZ buffer, and depth testing off.
    LrzTracker t = lrz_pass_begin(p1, true, false);
    LrzDrawInput in = draw(CompareFunc::LessEqual, false);
    in.depth_bounds = true;
    LrzDrawState s = lrz_draw_state(t, in, p1);
    CHECK_EQ(s.gras_lrz_cntl, kGrasLrzCntl_Enable.place(1) | kGrasLrzCntl_ZBoundsEnable.place(1) | kGrasLrzCntl_Dir.place(1));
    LrzTracker none = lrz_pass_begin(p1, false, true);
    CHECK(!none.valid && !none.fast_clear);
    CHECK_EQ(lrz_draw_state(none, draw(CompareFunc::Less, true), p1).gras_lrz_cntl, 0);
    LrzDrawInput off;
    s = lrz_draw_state(t, off, p1);
    CHECK_EQ(s.gras_lrz_cntl, 0);
    CHECK(s.z_mode == ZMode::LateZ);
  }
  {
    // Z modes.
    LrzTracker t = lrz_pass_begin(p4, true, false);
    LrzDrawInput in = draw(CompareFunc::Less, true);
    in.shader_discards = true;
    CHECK(lrz_draw_state(t, in, p4).z_mode == ZMode::EarlyZLateZ);
    in = draw(CompareFunc::Less, true);
    in.shader_writes_depth = true;
    LrzDrawState s = lrz_draw_state(t, in, p4);
    CHECK(s.z_mode == ZMode::LateZ);
    CHECK_EQ(s.gras_lrz_cntl, 0);   // the shader moves depth: no LRZ for this draw
    LrzTracker invalid = lrz_pass_begin(p4, false, false);
    in = draw(CompareFunc::Less, true);
    in.shader_discards = true;
    in.depth_or_occlusion_active = true;
    CHECK(lrz_draw_state(invalid, in, p4).z_mode == ZMode::LateZ);
    in.depth_or_occlusion_active = false;
    CHECK(lrz_draw_state(invalid, in, p4).z_mode == ZMode::EarlyZ);
    // QCTDD05884411: a Z32F_S8 attachment with stencil writes and a discarding shader goes LATE_Z.
    CHECK(p1.QCTDD05884411);
    LrzTracker t1 = lrz_pass_begin(p1, true, false);
    in = draw(CompareFunc::Less, true);
    in.shader_discards = true;
    in.z32f_s8_stencil_write = true;
    CHECK(lrz_draw_state(t1, in, p1).z_mode == ZMode::LateZ);
  }
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    LrzDrawState st;
    st.gras_lrz_cntl = 0x123;
    st.rb_lrz_cntl = 1;
    st.z_mode = ZMode::EarlyZLateZ;
    emit_lrz_draw_state(w, st);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.items.size(), 4);
    CHECK_EQ(s.reg(kGrasLrzCntl), 0x123);
    CHECK_EQ(s.reg(kRbLrzCntl), 1);
    CHECK_EQ(s.reg(kRbDepthPlaneCntl), 2);
    CHECK_EQ(s.reg(kGrasSuDepthPlaneCntl), 2);
  }
}

}  // namespace

int main() {
  test_layout();
  test_buffer();
  test_clear();
  test_draw_rules();
  if (g_failed != 0) {
    printf("AdrenoA6xxLrzTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxLrzTest: all passed\n");
  return 0;
}
