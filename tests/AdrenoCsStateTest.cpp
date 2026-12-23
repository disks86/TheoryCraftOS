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

// Host test of the Adreno rendering-state packets (AdrenoCsState) against docs/Hardware/Qualcomm/AdrenoCommandStream.md 11 and the Packets
// companion: draw-state groups with both GROUP_ID widths and every refusal, markers, the binning packets (CP_SET_BIN_DATA5 normal and
// absolute-mask, the offset form, the overflow check, decoding of the overflow word with stale and corrupt values, pitch growth), VSC sizing,
// draw initiators of both layouts (round trip), the draw/dispatch packets, load-state headers per generation, ambles. Every field position is
// written out by hand from the companion tables, not taken from the generated header. Also a fuzz pass over the decoders (random and bit-flipped
// payloads must decode without reading past the end).
#include <stdio.h>
#include <stdlib.h>
#include <tuple>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

using namespace hardware;
using namespace hardware::adreno_cs;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint32_t> to_vector(const List<uint32_t>& list) {
  std::vector<uint32_t> v;
  for (uint64_t i = 0; i < list.count(); ++i) v.push_back(list[i]);
  return v;
}

// Runs `emit` on a fresh writer of `generation` and returns the stream (empty and !ok on refusal).
template <typename F>
std::vector<uint32_t> run(Generation generation, F emit, bool* ok = nullptr, WriterError* error = nullptr) {
  DmaArena arena;
  List<uint32_t> s(arena);
  StreamWriter w(generation, s);
  emit(w);
  if (ok) *ok = w.ok();
  if (error) *error = w.error();
  return to_vector(s);
}

template <typename F>
bool refused(Generation generation, F emit, WriterError want = WriterError::BadArgument) {
  bool ok = true;
  WriterError error = WriterError::None;
  const auto v = run(generation, emit, &ok, &error);
  return !ok && error == want && v.empty();
}

void test_draw_state() {
  const DrawStateGroup groups[] = {{3, kDrawStateFlagGmem | kDrawStateFlagSysmem, 0x20, 0x1'2345'6780ull},
                                   {31, kDrawStateFlagDirty | kDrawStateFlagBinning, 5, 0x1000},
                                   {7, kDrawStateFlagDisable, 0, 0}};
  const auto v = run(Generation::A6xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(groups, 3), 32); });
  CHECK(v == std::vector<uint32_t>({pkt7(op::kCpSetDrawState, 9), 0x20 | (1u << 21) | (1u << 22) | (3u << 24), 0x23456780, 1,
                                    5 | (1u << 16) | (1u << 20) | (31u << 24), 0x1000, 0, (1u << 17) | (7u << 24), 0, 0}));
  // 64 groups: ID 63 uses bit 29.
  const DrawStateGroup wide[] = {{63, 0, 4, 0x2000}};
  CHECK(run(Generation::A7xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(wide, 1), 64); }) ==
        std::vector<uint32_t>({pkt7(op::kCpSetDrawState, 3), 4 | (63u << 24), 0x2000, 0}));
  CHECK(refused(Generation::A7xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(wide, 1), 32); }));
  // A4xx: 2 dwords, 32-bit address. A5xx: LOAD_IMMED.
  const DrawStateGroup a4[] = {{1, 0, 8, 0x3000}};
  CHECK(run(Generation::A4xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(a4, 1), 32); }) ==
        std::vector<uint32_t>({pkt3(op::kCpSetDrawState, 2), 8 | (1u << 24), 0x3000}));
  const DrawStateGroup immed[] = {{2, kDrawStateFlagLoadImmediate, 8, 0x3000}};
  CHECK(run(Generation::A5xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(immed, 1), 32); }).size() == 4);
  // Refusals.
  const DrawStateGroup bad[][1] = {
      {{2, kDrawStateFlagLoadImmediate, 8, 0x3000}},          // LOAD_IMMED on A6xx
      {{2, 0, 0x10000, 0x3000}},                              // size
      {{2, 0, 0, 0x3000}},                                    // enabled with no size
      {{2, 0, 4, 0x3002}},                                    // unaligned
      {{2, kDrawStateFlagDisable, 4, 0}},                     // disabled with a size
      {{2, kDrawStateFlagDisableAll, 0, 0x1000}},             // disable-all with an address
      {{2, 1u << 23, 4, 0x1000}},                             // unknown flag
      {{32, 0, 4, 0x1000}},                                   // ID past 32
  };
  for (const auto& g : bad) CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(g, 1), 32); }));
  const DrawStateGroup a6flags[] = {{1, kDrawStateFlagGmem, 8, 0x3000}};
  CHECK(refused(Generation::A5xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(a6flags, 1), 32); }));
  const DrawStateGroup high[] = {{1, 0, 8, 0x1'0000'0000ull}};
  CHECK(refused(Generation::A4xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(high, 1), 32); }));
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(), 32); }));
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(a4, 1), 48); }));
  CHECK(refused(Generation::A3xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(a4, 1), 32); }, WriterError::NotInGeneration));
  std::vector<DrawStateGroup> many(101, DrawStateGroup{1, 0, 4, 0x1000});
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { set_draw_state(w, ArrayView<const DrawStateGroup>(many.data(), many.size()), 32); }));
  CHECK(run(Generation::A6xx, [](StreamWriter& w) { disable_all_draw_state_groups(w); }) ==
        std::vector<uint32_t>({pkt7(op::kCpSetDrawState, 3), 1u << 18, 0, 0}));
  CHECK(run(Generation::A4xx, [](StreamWriter& w) { disable_all_draw_state_groups(w); }) == std::vector<uint32_t>({pkt3(op::kCpSetDrawState, 2), 1u << 18, 0}));
  CHECK(run(Generation::A5xx, [](StreamWriter& w) { set_draw_state_enable_mask(w, 0x6); }) == std::vector<uint32_t>({pkt7(op::kCpSetDrawStateEnableMask, 1), 6}));
  // Decoding.
  const ArrayView<const uint32_t> payload(v.data() + 1, v.size() - 1);
  const auto g1 = decode_draw_state_group(payload, 1, Generation::A6xx, 32);
  CHECK(g1.has_value() && g1->id == 31 && g1->dwords == 5 && g1->flags == (kDrawStateFlagDirty | kDrawStateFlagBinning) && g1->address == 0x1000);
  const auto g0 = decode_draw_state_group(payload, 0, Generation::A6xx, 32);
  CHECK(g0.has_value() && g0->address == 0x1'2345'6780ull);
  CHECK(!decode_draw_state_group(payload, 3, Generation::A6xx, 32).has_value());
  CHECK(!decode_draw_state_group(ArrayView<const uint32_t>(v.data() + 1, 8), 2, Generation::A6xx, 32).has_value());
  CHECK(draw_state_group_count(9, Generation::A6xx).value_or(0) == 3 && !draw_state_group_count(8, Generation::A6xx).has_value() &&
        draw_state_group_count(8, Generation::A4xx).value_or(0) == 4 && !draw_state_group_count(0, Generation::A6xx).has_value());
  // A 5-bit decode drops bit 29.
  const uint32_t word[3] = {4 | (63u << 24), 0, 0};
  CHECK(decode_draw_state_group(ArrayView<const uint32_t>(word, 3), 0, Generation::A6xx, 32)->id == 31 &&
        decode_draw_state_group(ArrayView<const uint32_t>(word, 3), 0, Generation::A7xx, 64)->id == 63);
}

void test_markers() {
  CHECK(marker_render_mode(Generation::A6xx, 4, true).value_or(0) == (4u | 1u << 4));
  CHECK(marker_render_mode(Generation::A8xx, 4, true).value_or(0) == (4u | 1u << 7));
  CHECK(marker_render_mode(Generation::A7xx, 15, false).value_or(0) == 15 && !marker_render_mode(Generation::A6xx, 15, false).has_value());
  CHECK(marker_render_mode(Generation::A8xx, 0x24, false).value_or(0) == 0x24 && !marker_render_mode(Generation::A7xx, 0x20, false).has_value());
  for (uint32_t bad : {0u, 9u, 10u, 11u, 16u, 31u, 37u, 0x7Fu}) CHECK(!marker_render_mode(Generation::A8xx, bad, false).has_value());
  CHECK(!marker_render_mode(Generation::A5xx, 1, false).has_value());
  CHECK(marker_ifpc(true) == 0x101 && marker_ifpc(false) == 0x100);
  CHECK(marker_ray_tracing(Generation::A7xx, 0x101, true, false, true).value_or(0) == (0x101u | 1u << 9 | 1u << 11));
  CHECK(!marker_ray_tracing(Generation::A8xx, 0x101, true, false, false).has_value());
  const DecodedMarker m = decode_marker(Generation::A6xx, 0x14);
  CHECK(!m.ifpc && m.mode == 4 && m.uses_gmem);
  const DecodedMarker m8 = decode_marker(Generation::A8xx, 0xa2);
  CHECK(!m8.ifpc && m8.mode == 0x22 && m8.uses_gmem);
  const DecodedMarker f = decode_marker(Generation::A7xx, 0x101);
  CHECK(f.ifpc && f.forbid_ifpc);
  CHECK(run(Generation::A6xx, [](StreamWriter& w) { set_render_mode(w, 1, false); }) == std::vector<uint32_t>({pkt7(op::kCpSetMarker, 1), 1}));
  CHECK(refused(Generation::A6xx, [](StreamWriter& w) { set_render_mode(w, 15, false); }));
  CHECK(refused(Generation::A5xx, [](StreamWriter& w) { set_render_mode(w, 1, false); }, WriterError::NotInGeneration));
}

void test_binning() {
  const auto layout = vsc_layout(4);
  CHECK(layout.has_value() && layout->draw_pitch == 0x440 && layout->prim_pitch == 0x1040);
  CHECK(layout->draw_bytes() == 4 * 0x440 + 16 && layout->size_area_offset() == 4 * 0x440 && layout->prim_bytes() == 4 * 0x1040);
  CHECK(layout->draw_limit() == 0x400 && layout->prim_limit() == 0x1000);
  CHECK(layout->size_dword(0x10000, 2) == 0x10000 + 4 * 0x440 + 8 && layout->draw_stream(0x10000, 3) == 0x10000 + 3 * 0x440);
  const auto sized = vsc_layout(32, 0x4001, 1);
  CHECK(sized.has_value() && sized->draw_pitch == 0x8000 && sized->prim_pitch == 0x4000);
  CHECK(!vsc_layout(0).has_value() && !vsc_layout(33).has_value() && !vsc_layout(1, 0xFFFFF000ull).has_value() &&
        !vsc_layout(1, 0, 0x1'0000'0000ull).has_value());
  // CP_SET_BIN_DATA5.
  BinData5 bin;
  bin.vsc_mask = 0x00F0;
  bin.tiles_in_pipe = 12;
  bin.tile = 5;
  bin.draw_stream = 0x1'0000'1000ull;
  bin.size_dword = 0x1'0000'2000ull;
  bin.prim_stream = 0x1'0000'3000ull;
  CHECK(run(Generation::A6xx, [&](StreamWriter& w) { set_bin_data5(w, bin); }) ==
        std::vector<uint32_t>({pkt7(op::kCpSetBinData5, 7), 0xF0 | (12u << 16) | (5u << 22), 0x1000, 1, 0x2000, 1, 0x3000, 1}));
  BinData5 absolute = bin;
  absolute.absolute_mask = true;
  absolute.vsc_mask = 0x8000'0001u;
  CHECK(run(Generation::A7xx, [&](StreamWriter& w) { set_bin_data5(w, absolute); }) ==
        std::vector<uint32_t>({pkt7(op::kCpSetBinData5, 8), (12u << 16) | (5u << 22) | (1u << 28), 0x8000'0001u, 0x1000, 1, 0x2000, 1, 0x3000, 1}));
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { set_bin_data5(w, absolute); }));
  BinData5 b2 = bin;
  b2.tile = 12;
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { set_bin_data5(w, b2); }));
  b2 = bin;
  b2.tiles_in_pipe = 33;
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { set_bin_data5(w, b2); }));
  b2 = bin;
  b2.vsc_mask = 0x10000;
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { set_bin_data5(w, b2); }));
  b2 = bin;
  b2.size_dword |= 2;
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { set_bin_data5(w, b2); }));
  CHECK(run(Generation::A7xx, [&](StreamWriter& w) { set_bin_data5_offset(w, bin, 0x440, 0x1100, 0x1040); }) ==
        std::vector<uint32_t>({pkt7(op::kCpSetBinData5Offset, 4), 0xF0 | (12u << 16) | (5u << 22), 0x440, 0x1100, 0x1040}));
  CHECK(refused(Generation::A7xx, [&](StreamWriter& w) { set_bin_data5_offset(w, bin, 0x441, 0, 0); }));
  CHECK(refused(Generation::A5xx, [&](StreamWriter& w) { set_bin_data5_offset(w, bin, 0, 0, 0); }, WriterError::NotInGeneration));
  // Overflow check: two pipes.
  const auto two = vsc_layout(2);
  const uint64_t word = 0x2'0000'0040ull;
  const auto check = run(Generation::A7xx, [&](StreamWriter& w) { emit_vsc_overflow_check(w, *two, 0xc08, 0xc10, word); });
  std::vector<uint32_t> want;
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    for (auto [reg, ref, value] : {std::tuple<uint32_t, uint32_t, uint32_t>{0xc08 + pipe, 0x400, 0x441}, {0xc10 + pipe, 0x1000, 0x1043}}) {
      want.insert(want.end(), {pkt7(op::kCpCondWrite5, 8), 5u | (1u << 8), reg, 0, ref, 0xFFFFFFFFu, 0x40, 2, value});
    }
  }
  want.insert(want.end(), {pkt7(op::kCpWaitMemWrites, 0), pkt7(op::kCpSetVisibilityOverride, 1), 0, pkt7(op::kCpSetMode, 1), 0, pkt7(op::kCpSetMarker, 1), 15});
  CHECK(check == want);
  const auto a6 = run(Generation::A6xx, [&](StreamWriter& w) { emit_vsc_overflow_check(w, *two, 0xc08, 0xc10, word); });
  CHECK(a6.size() == want.size() - 2);
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { emit_vsc_overflow_check(w, *two, 0x3FFFF, 0xc10, word); }));
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { emit_vsc_overflow_check(w, *two, 0xc08, 0xc10, word + 2); }));
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { emit_vsc_overflow_check(w, VscLayout{}, 0xc08, 0xc10, word); }));
  // Overflow word.
  CHECK(decode_vsc_overflow(0, *two).kind == VscOverflow::None);
  const auto draw = decode_vsc_overflow(0x441, *two);
  CHECK(draw.kind == VscOverflow::Draw && draw.pitch_at_overflow == 0x440);
  const auto grown = grow_vsc_layout(*two, draw);
  CHECK(grown.has_value() && grown->draw_pitch == 0x880 && grown->prim_pitch == 0x1040);
  CHECK(decode_vsc_overflow(0x441, *grown).kind == VscOverflow::Stale);
  CHECK(decode_vsc_overflow(0x1043, *two).kind == VscOverflow::Prim && grow_vsc_layout(*two, decode_vsc_overflow(0x1043, *two))->prim_pitch == 0x2080);
  CHECK(decode_vsc_overflow(0x442, *two).kind == VscOverflow::Corrupt && decode_vsc_overflow(0x881, *two).kind == VscOverflow::Corrupt &&
        decode_vsc_overflow(1, *two).kind == VscOverflow::Corrupt);
  VscLayout huge = *two;
  huge.draw_pitch = 0x8000'0000u;
  CHECK(!grow_vsc_layout(huge, VscOverflowResult{VscOverflow::Draw, 0x8000'0000u}).has_value());
  CHECK(grow_vsc_layout(*two, VscOverflowResult{VscOverflow::Stale, 0x440})->draw_pitch == 0x440);
  // Mode packets.
  CHECK(run(Generation::A5xx, [](StreamWriter& w) {
          set_visibility_override(w, true);
          skip_ib2_enable(w, true, false);
          skip_ib2_enable(w, false, true);
        }) == std::vector<uint32_t>({pkt7(op::kCpSetVisibilityOverride, 1), 1, pkt7(op::kCpSkipIb2EnableGlobal, 1), 0, pkt7(op::kCpSkipIb2EnableLocal, 1), 1}));
  CHECK(refused(Generation::A5xx, [](StreamWriter& w) { set_mode(w, 1); }, WriterError::NotInGeneration));
}

void test_draws() {
  DrawInitiator d;
  d.prim_type = 4;   // triangle list
  d.source = enums::pc_di_src_sel::kDiSrcSelDma;
  d.vis_cull = enums::pc_di_vis_cull_mode::kUseVisibility;
  d.index_size = enums::a4xx_index_size::kIndex4Size32Bit;
  d.patch_type = 1;
  d.tess_enable = true;
  CHECK(draw_initiator(Generation::A6xx, d).value_or(0) == (4u | (0u << 6) | (1u << 8) | (2u << 10) | (1u << 12) | (1u << 17)));
  const DrawInitiator back = decode_draw_initiator(Generation::A6xx, *draw_initiator(Generation::A6xx, d));
  CHECK(back.prim_type == 4 && back.vis_cull == 1 && back.index_size == 2 && back.patch_type == 1 && back.tess_enable && !back.gs_enable);
  DrawInitiator old;
  old.prim_type = 4;
  old.source = enums::pc_di_src_sel::kDiSrcSelAutoIndex;
  old.vis_cull = 1;
  old.index_size = 1;
  old.small_index = true;
  old.num_instances = 3;
  CHECK(draw_initiator(Generation::A3xx, old).value_or(0) == (4u | (2u << 6) | (1u << 9) | (1u << 11) | (1u << 13) | (3u << 24)));
  const DrawInitiator old_back = decode_draw_initiator(Generation::A3xx, *draw_initiator(Generation::A3xx, old));
  CHECK(old_back.source == 2 && old_back.small_index && old_back.num_instances == 3 && old_back.index_size == 1);
  // Fields of the other layout, or out of range.
  CHECK(!draw_initiator(Generation::A3xx, d).has_value() && !draw_initiator(Generation::A6xx, old).has_value());
  DrawInitiator wide = d;
  wide.prim_type = 64;
  CHECK(!draw_initiator(Generation::A6xx, wide).has_value());
  wide = d;
  wide.index_size = 3;
  CHECK(!draw_initiator(Generation::A6xx, wide).has_value());
  wide = old;
  wide.index_size = 2;   // 8-bit on A3xx: no encoding
  CHECK(!draw_initiator(Generation::A3xx, wide).has_value());
  wide = d;
  wide.patch_type = 3;
  CHECK(!draw_initiator(Generation::A6xx, wide).has_value());
  // CP_DRAW_INDX_OFFSET.
  d.patch_type = 0;
  d.tess_enable = false;
  IndexedDraw draw;
  draw.initiator = d;
  draw.instances = 2;
  draw.count = 300;
  draw.first_index = 6;
  draw.index_base = 0x5'0000'0100ull;
  draw.index_size_or_max = 1000;
  const uint32_t init = *draw_initiator(Generation::A6xx, d);
  CHECK(run(Generation::A6xx, [&](StreamWriter& w) { draw_indx_offset(w, draw); }) ==
        std::vector<uint32_t>({pkt7(op::kCpDrawIndxOffset, 7), init, 2, 300, 6, 0x100, 5, 1000}));
  draw.index_base = 0x100;
  CHECK(run(Generation::A4xx, [&](StreamWriter& w) { draw_indx_offset(w, draw); }) ==
        std::vector<uint32_t>({pkt3(op::kCpDrawIndxOffset, 6), init, 2, 300, 6, 0x100, 1000}));
  draw.index_base = 0;
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { draw_indx_offset(w, draw); }));
  draw.index_base = 0x1'0000'0000ull;
  CHECK(refused(Generation::A4xx, [&](StreamWriter& w) { draw_indx_offset(w, draw); }));
  draw.index_base = 0x100;
  draw.instances = 0;
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { draw_indx_offset(w, draw); }));
  // CP_DRAW_INDX (A3xx): auto index has no index fields.
  const uint32_t old_init = *draw_initiator(Generation::A3xx, old);
  CHECK(run(Generation::A3xx, [&](StreamWriter& w) { draw_indx(w, 0, old, 30, 0, 0); }) ==
        std::vector<uint32_t>({pkt3(op::kCpDrawIndx, 3), 0, old_init, 30}));
  DrawInitiator dma_old = old;
  dma_old.source = 0;
  CHECK(run(Generation::A3xx, [&](StreamWriter& w) { draw_indx(w, 0, dma_old, 30, 0x4000, 60); }).size() == 6);
  CHECK(refused(Generation::A3xx, [&](StreamWriter& w) { draw_indx(w, 0, dma_old, 30, 0, 60); }));
  CHECK(refused(Generation::A4xx, [&](StreamWriter& w) { draw_indx(w, 0, old, 30, 0, 0); }, WriterError::NotInGeneration));
  // CP_EXEC_CS.
  CHECK(run(Generation::A6xx, [](StreamWriter& w) { exec_cs(w, 4, 2, 1); }) == std::vector<uint32_t>({pkt7(op::kCpExecCs, 4), 0, 4, 2, 1}));
  CHECK(refused(Generation::A6xx, [](StreamWriter& w) { exec_cs(w, 4, 0, 1); }));
}

void test_load_state() {
  uint32_t h[3] = {};
  LoadState s;
  s.block = enums::a6xx_state_block::kSb6FsShader;
  s.type = enums::a6xx_state_type::kSt6Shader;
  s.source = LoadStateSource::Indirect;
  s.dst_offset = 0;
  s.num_units = 16;
  s.ext_address = 0x7'0000'1000ull;
  CHECK(load_state_header(Generation::A6xx, s, h) == 3 && h[0] == ((0u << 14) | (2u << 16) | (0xcu << 18) | (16u << 22)) && h[1] == 0x1000 && h[2] == 7);
  s.source = LoadStateSource::Bindless;
  s.ext_address = 0;
  s.type = 1;
  CHECK(load_state_header(Generation::A6xx, s, h) == 3 && h[0] == ((1u << 14) | (1u << 16) | (0xcu << 18) | (16u << 22)) && h[1] == 0 && h[2] == 0);
  CHECK(load_state_header(Generation::A5xx, s, h) == 0);   // bindless is A6xx+
  // A5xx CP_LOAD_STATE4: type in dword 1, address >> 2 in 31:2, high dword.
  LoadState s4;
  s4.block = enums::a4xx_state_block::kSb4VsShader;
  s4.type = enums::a4xx_state_type::kSt4Constants;
  s4.source = LoadStateSource::Indirect;
  s4.dst_offset = 0x10;
  s4.num_units = 2;
  s4.ext_address = 0x2'0000'0040ull;
  CHECK(load_state_header(Generation::A5xx, s4, h) == 3 && h[0] == (0x10u | (2u << 16) | (8u << 18) | (2u << 22)) && h[1] == (1u | 0x40u) && h[2] == 2);
  CHECK(load_state_header(Generation::A4xx, s4, h) == 0);   // above 4 GiB
  s4.ext_address = 0x40;
  CHECK(load_state_header(Generation::A4xx, s4, h) == 2 && h[1] == 0x41);
  // A3xx CP_LOAD_STATE: 3-bit source, indirect = 4.
  LoadState s3;
  s3.block = enums::adreno_state_block::kSbFragShader;
  s3.type = enums::adreno_state_type::kStShader;
  s3.source = LoadStateSource::Indirect;
  s3.dst_offset = 0x20;
  s3.num_units = 8;
  s3.ext_address = 0x8000;
  CHECK(load_state_header(Generation::A3xx, s3, h) == 2 && h[0] == (0x20u | (4u << 16) | (6u << 19) | (8u << 22)) && h[1] == 0x8000);
  // Refusals: unaligned, a direct source with an address, fields too wide.
  s3.ext_address = 0x8002;
  CHECK(load_state_header(Generation::A3xx, s3, h) == 0);
  s3.source = LoadStateSource::Direct;
  s3.ext_address = 0x8000;
  CHECK(load_state_header(Generation::A3xx, s3, h) == 0);
  s3.ext_address = 0;
  s3.block = 8;
  CHECK(load_state_header(Generation::A3xx, s3, h) == 0);
  s3.block = 6;
  s3.num_units = 1024;
  CHECK(load_state_header(Generation::A3xx, s3, h) == 0);
  CHECK(load_state_header(Generation::A2xx, s, h) == 0);
  // Packets: inline data follows the header in one packet.
  LoadState direct;
  direct.block = enums::a6xx_state_block::kSb6VsShader;
  direct.num_units = 1;
  const uint32_t data[4] = {1, 2, 3, 4};
  const auto v = run(Generation::A6xx, [&](StreamWriter& w) { load_state(w, direct, ArrayView<const uint32_t>(data, 4), op::kCpLoadState6Geom); });
  CHECK(v.size() == 8 && v[0] == pkt7(op::kCpLoadState6Geom, 7) && v[4] == 1 && v[7] == 4);
  CHECK(run(Generation::A6xx, [&](StreamWriter& w) { load_state(w, s, ArrayView<const uint32_t>()); }).size() == 4);
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { load_state(w, direct, ArrayView<const uint32_t>()); }));
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { load_state(w, s, ArrayView<const uint32_t>(data, 4)); }));
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { load_state(w, direct, ArrayView<const uint32_t>(data, 4), op::kCpNop); }));
  CHECK(refused(Generation::A5xx, [&](StreamWriter& w) { load_state(w, s4, ArrayView<const uint32_t>(), op::kCpLoadState6); }));
  std::vector<uint32_t> big(kPkt7MaxCount, 0);
  CHECK(refused(Generation::A6xx, [&](StreamWriter& w) { load_state(w, direct, ArrayView<const uint32_t>(big.data(), big.size())); }));
  // A4xx type-3 header.
  LoadState d4 = s4;
  d4.source = LoadStateSource::Direct;
  d4.ext_address = 0;
  const auto v4 = run(Generation::A4xx, [&](StreamWriter& w) { load_state(w, d4, ArrayView<const uint32_t>(data, 2)); });
  CHECK(v4.size() == 5 && v4[0] == pkt3(op::kCpLoadState4, 4) && v4[2] == 1);
}

void test_ambles() {
  CHECK(amble_allowed(AmbleType::Preamble, false) && !amble_allowed(AmbleType::KernelPostamble, false) && amble_allowed(AmbleType::KernelPostamble, true));
  CHECK(amble_runs(AmbleType::Preamble, {true, false, false}) && !amble_runs(AmbleType::Preamble, {false, false, false}));
  CHECK(amble_runs(AmbleType::BinPreamble, {true, true, false}) && !amble_runs(AmbleType::BinPreamble, {true, false, false}));
  CHECK(amble_runs(AmbleType::Postamble, {false, false, false}) && !amble_runs(AmbleType::Postamble, {false, false, true}) &&
        !amble_runs(AmbleType::KernelPostamble, {false, false, true}) && !amble_runs(AmbleType::Postamble, {true, false, false}));
}

void test_fuzz() {
  srand(7);
  for (int round = 0; round < 20000; ++round) {
    const uint32_t n = static_cast<uint32_t>(rand() % 10);
    std::vector<uint32_t> payload(n);
    for (auto& w : payload) w = static_cast<uint32_t>(rand()) ^ (static_cast<uint32_t>(rand()) << 16);
    const Generation g = static_cast<Generation>(rand() % 7);
    const uint32_t index = static_cast<uint32_t>(rand() % 5);
    const auto group = decode_draw_state_group(ArrayView<const uint32_t>(payload.data(), payload.size()), index, g, (rand() & 1) ? 32 : 64);
    if (group.has_value()) CHECK(uint64_t{index + 1} * (g == Generation::A4xx ? 2 : 3) <= n);
    const uint32_t word = n ? payload[0] : 0;
    (void)decode_marker(g, word);
    (void)decode_draw_initiator(g, word);
    // Bit flips of a valid overflow word never claim more than the current pitch.
    const auto layout = vsc_layout(1 + rand() % 32);
    const uint32_t flipped = 0x441u ^ (1u << (rand() % 32));
    const auto r = decode_vsc_overflow(flipped, *layout);
    CHECK(r.kind == VscOverflow::Corrupt || r.kind == VscOverflow::None || r.pitch_at_overflow <= layout->prim_pitch);
  }
}

}  // namespace

int main() {
  test_draw_state();
  test_markers();
  test_binning();
  test_draws();
  test_load_state();
  test_ambles();
  test_fuzz();
  if (g_failed) {
    printf("AdrenoCsStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoCsStateTest: all passed\n");
  return 0;
}
