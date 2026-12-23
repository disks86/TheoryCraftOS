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

// Watermarks and CxSR (DisplayLegacy.md sections 12.19 and 15.3), every value worked out by hand from the document's formulas: the two
// methods, the Gen2/Gen3 formula with its clamps, the DSPARB FIFO split, i945/i915GM self-refresh, Pineview's four self-refresh values
// from the latency table, i965, the three G4x levels with the TLB miss allowance and FBC watermarks, the Ironlake to Broadwell latency
// decoding (SNB raise, HSW level 4), level values, maxima, LP mapping, the 5/6 partition, the LP write order, WM_LINETIME, and CxSR
// on every platform that has it.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyWatermarks.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::make_chip;
using intel_display_legacy_test::Rig;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

// 1920x1080 at 148.5 MHz, htotal 2200, 32 bpp, a 64x64 cursor.
static WmPipe hd_pipe() {
  WmPipe pipe;
  pipe.active = true;
  pipe.pixel_rate_khz = 148500;
  pipe.htotal = 2200;
  pipe.primary = WmPlane{true, 1920, 4};
  pipe.cursor = WmPlane{true, 64, 4};
  return pipe;
}

static WmPipe xga_pipe() {
  WmPipe pipe;
  pipe.active = true;
  pipe.pixel_rate_khz = 65000;
  pipe.htotal = 1344;
  pipe.primary = WmPlane{true, 1024, 4};
  return pipe;
}

static const WmRegisterWrite* find(const WmPlan& plan, uint32_t offset) {
  for (uint32_t i = 0; i < plan.count; ++i) {
    if (plan.writes[i].reg.offset == offset) return &plan.writes[i];
  }
  return nullptr;
}

static bool is(const Optional<uint16_t>& value, uint16_t expected) { return value.has_value() && *value == expected; }

static bool write_is(const WmPlan& plan, uint32_t offset, uint32_t value, uint32_t mask = 0xFFFFFFFFu) {
  const WmRegisterWrite* w = find(plan, offset);
  return w != nullptr && w->value == value && w->mask == mask;
}

static void test_methods() {
  CHECK(wm::method1(148500, 4, 50) == 2970);
  CHECK(wm::method1(65000, 4, 1) == 26);   // 26 exactly: 65000 * 4 * 100 / 1e6
  CHECK(wm::method1(65001, 4, 1) == 27);   // rounded up
  CHECK(wm::method2(148500, 2200, 1920, 4, 120) == 7680);
  CHECK(wm::method2(148500, 2200, 1920, 4, 350) == 3 * 7680);
  CHECK(wm::method2(148500, 0, 1920, 4, 350) == 0);
  // Gen3 FIFO split: A 96 entries, B ends at 127.
  const uint32_t dsparb = 96u | 127u << 7;
  CHECK(wm::gmch_fifo_size(Platform::I945G, dsparb, 0) == 96 && wm::gmch_fifo_size(Platform::I945G, dsparb, 1) == 31);
  // Gen2: 9-bit fields.
  const uint32_t dsparb2 = 200u | 300u << 9;
  CHECK(wm::gmch_fifo_size(Platform::I85x, dsparb2, 0) == 200 && wm::gmch_fifo_size(Platform::I830, dsparb2, 1) == 100);
  CHECK(wm::gmch_fifo_size(Platform::I845G, 0xFFFFu, 0) == 0x7F && wm::gmch_fifo_size(Platform::I845G, 0xFFFFu, 1) == 0);
  CHECK(wm::gmch_fifo_size(Platform::I945G, 100u | 50u << 7, 1) == 0);   // a B end below A gives no FIFO
  // The formula: 127 - (47 + 2) = 78 → clamped to 63; 31 - (21 + 2) = 8; a negative value becomes the default (1), then 8.
  CHECK(wm::gmch_plane_wm(148500, wm::kI945, 127, 4, 50) == 63);
  CHECK(wm::gmch_plane_wm(148500, wm::kI945, 96, 4, 50) == 47);
  CHECK(wm::gmch_plane_wm(65000, wm::kI945, 31, 4, 50) == 8);
  CHECK(wm::gmch_plane_wm(400000, wm::kI945, 31, 4, 50) == 8);
}

static void test_i9xx() {
  const uint32_t dsparb = 96u | 127u << 7;
  // i945G, both pipes: plane A 47, plane B 8; no self-refresh with two pipes.
  {
    const WmPipe pipes[2] = {hd_pipe(), xga_pipe()};
    const Optional<WmPlan> plan = compute_gmch_watermarks(Platform::I945G, ArrayView<const WmPipe>(pipes, 2), dsparb, nullptr);
    CHECK(plan.has_value() && plan->count == 2 && !plan->cxsr);
    CHECK(write_is(*plan, 0x20D8, 8u << 16 | 47u | 1u << 24 | 1u << 8) && write_is(*plan, 0x20DC, 2u | 1u << 8));
  }
  // i945G, pipe A alone: SR = 127 - ceil(7680 / 64) = 7.
  {
    WmPipe pipes[2] = {hd_pipe(), WmPipe{}};
    const Optional<WmPlan> plan = compute_gmch_watermarks(Platform::I945G, ArrayView<const WmPipe>(pipes, 2), dsparb, nullptr);
    CHECK(plan.has_value() && plan->cxsr && write_is(*plan, 0x20E0, 1u << 16 | 7u));
    // Plane B idle: its FIFO less the guard (31 - 2).
    CHECK(write_is(*plan, 0x20D8, 29u << 16 | 47u | 1u << 24 | 1u << 8));
    // i945G uses the real cpp (2 bytes: 127 - 60), i945GM always 4.
    pipes[0].primary.cpp = 2;
    const Optional<WmPlan> g = compute_gmch_watermarks(Platform::I945G, ArrayView<const WmPipe>(pipes, 2), dsparb, nullptr);
    const Optional<WmPlan> gm = compute_gmch_watermarks(Platform::I945GM, ArrayView<const WmPipe>(pipes, 2), dsparb, nullptr);
    CHECK(g.has_value() && write_is(*g, 0x20E0, 1u << 16 | 67u));
    CHECK(gm.has_value() && write_is(*gm, 0x20E0, 1u << 16 | 7u));
  }
  // i915GM: FIFO 95 → SR at least 1, 6 bits; no CxSR with a linear framebuffer.
  {
    WmPipe pipes[1] = {hd_pipe()};
    pipes[0].primary_tiled = false;
    const Optional<WmPlan> plan = compute_gmch_watermarks(Platform::I915GM, ArrayView<const WmPipe>(pipes, 1), dsparb, nullptr);
    CHECK(plan.has_value() && write_is(*plan, 0x20E0, 1u) && !plan->cxsr);
    pipes[0].primary_tiled = true;
    CHECK(compute_gmch_watermarks(Platform::I915GM, ArrayView<const WmPipe>(pipes, 1), dsparb, nullptr)->cxsr);
  }
  // G33 and i915G have no CxSR: no FW_BLC_SELF.
  {
    const WmPipe pipes[1] = {hd_pipe()};
    const Optional<WmPlan> plan = compute_gmch_watermarks(Platform::G33, ArrayView<const WmPipe>(pipes, 1), dsparb, nullptr);
    CHECK(plan.has_value() && find(*plan, 0x20E0) == nullptr && !plan->cxsr);
  }
  // i830: 32-byte lines, plane B limited to 31: A fifo 200: 200 - (ceil(2970 / 32) + 2) = 105 → 63.
  {
    const WmPipe pipes[2] = {hd_pipe(), xga_pipe()};
    const Optional<WmPlan> plan = compute_gmch_watermarks(Platform::I830, ArrayView<const WmPipe>(pipes, 2), 200u | 300u << 9, nullptr);
    // B: fifo 100 - (ceil(1300 / 32) + 2) = 100 - 43 = 57 → 31.
    CHECK(plan.has_value() && write_is(*plan, 0x20D8, 31u << 16 | 63u | 1u << 24 | 1u << 8));
  }
  // i845G: FW_BLC bits 11:0 = 3 << 8 | wm (fifo 95: 95 - (93 + 2) ≤ 0 → 1 → 8).
  {
    const WmPipe pipes[1] = {hd_pipe()};
    const Optional<WmPlan> plan = compute_gmch_watermarks(Platform::I845G, ArrayView<const WmPipe>(pipes, 1), 95u, nullptr);
    CHECK(plan.has_value() && write_is(*plan, 0x20D8, 3u << 8 | 8u, 0xFFFu));
  }
  // Not a GMCH watermark platform, and too many pipes.
  {
    const WmPipe pipes[3] = {hd_pipe(), hd_pipe(), hd_pipe()};
    CHECK(!compute_gmch_watermarks(Platform::IvyBridge, ArrayView<const WmPipe>(pipes, 1), 0, nullptr).has_value());
    CHECK(!compute_gmch_watermarks(Platform::I945G, ArrayView<const WmPipe>(pipes, 3), 0, nullptr).has_value());
  }
}

static void test_pineview_i965() {
  // Pineview desktop DDR2 FSB 800 memory 400: 3382 / 33382 / 3983 / 33983 ns.
  const Optional<tables::PineviewLatency> row = pineview_latency(true, false, 800, 400);
  CHECK(row.has_value() && row->display_sr == 3382 && row->cursor_hpll_off == 33983);
  CHECK(!pineview_latency(true, false, 800, 533).has_value());
  {
    const WmPipe pipes[1] = {xga_pipe()};
    const Optional<WmPlan> plan = compute_gmch_watermarks(Platform::Pineview, ArrayView<const WmPipe>(pipes, 1), 0, &*row);
    CHECK(plan.has_value() && plan->cxsr);
    CHECK(write_is(*plan, 0x70034, 488u << 23, 0x1FFu << 23));
    CHECK(write_is(*plan, 0x7003C, 42u << 24 | 8u << 16 | 366u, 0x3Fu << 24 | 0x3Fu << 16 | 0x1FFu));
    // No latency row, or two pipes: nothing written, CxSR off.
    const Optional<WmPlan> none = compute_gmch_watermarks(Platform::Pineview, ArrayView<const WmPipe>(pipes, 1), 0, nullptr);
    CHECK(none.has_value() && none->count == 0 && !none->cxsr);
  }
  // i965GM one pipe: SR 512 - 120 = 392, cursor SR 64 - (4 + 2) = 58 → 32.
  {
    const WmPipe pipes[1] = {hd_pipe()};
    const Optional<WmPlan> plan = compute_gmch_watermarks(Platform::I965GM, ArrayView<const WmPipe>(pipes, 1), 0, nullptr);
    CHECK(plan.has_value() && plan->cxsr);
    CHECK(write_is(*plan, 0x70034, 0xC4080808u) && write_is(*plan, 0x70038, 0x0808u) && write_is(*plan, 0x7003C, 32u << 24));
    // i965G: the same values but no CxSR bit to set.
    CHECK(!compute_gmch_watermarks(Platform::I965G, ArrayView<const WmPipe>(pipes, 1), 0, nullptr)->cxsr);
  }
  // Two pipes: SR 1, cursor SR 16.
  {
    const WmPipe pipes[2] = {hd_pipe(), xga_pipe()};
    const Optional<WmPlan> plan = compute_gmch_watermarks(Platform::I965GM, ArrayView<const WmPipe>(pipes, 2), 0, nullptr);
    CHECK(plan.has_value() && !plan->cxsr && write_is(*plan, 0x70034, 0x00880808u) && write_is(*plan, 0x7003C, 16u << 24));
  }
}

static void test_g4x() {
  const WmPipe pipe = hd_pipe();
  CHECK(is(g4x_plane_wm(pipe, 0, G4xLevel::Normal), 49));
  CHECK(is(g4x_plane_wm(pipe, 2, G4xLevel::Normal), 37));
  CHECK(is(g4x_plane_wm(pipe, 0, G4xLevel::SelfRefresh), 114));
  CHECK(is(g4x_plane_wm(pipe, 2, G4xLevel::SelfRefresh), 37));
  CHECK(is(g4x_plane_wm(pipe, 0, G4xLevel::HpllOff), 327));
  CHECK(is(g4x_plane_wm(pipe, 2, G4xLevel::HpllOff), 45));
  CHECK(is(g4x_fbc_wm(pipe, 114, G4xLevel::SelfRefresh), 3));
  CHECK(is(g4x_fbc_wm(pipe, 327, G4xLevel::HpllOff), 5));
  CHECK(!g4x_fbc_wm(pipe, 700, G4xLevel::SelfRefresh).has_value());   // ceil(44800 / 7680) + 2 = 8 > 7
  CHECK(!g4x_fbc_wm(pipe, 114, G4xLevel::Normal).has_value());
  CHECK(!g4x_plane_wm(pipe, 3, G4xLevel::Normal).has_value());
  // A visible sprite has no FIFO above the normal level.
  WmPipe with_sprite = pipe;
  with_sprite.sprite = WmPlane{true, 720, 2};
  CHECK(!g4x_plane_wm(with_sprite, 1, G4xLevel::SelfRefresh).has_value());
  // TLB miss allowance on a narrow plane: 320 pixels at 2 bytes, normal level: 127 * 64 - 320 * 2 * 8 = 3008.
  WmPipe narrow = pipe;
  narrow.primary = WmPlane{true, 320, 2};
  // method1 = ceil(148500 * 2 * 5000 / 1e6) = 1485; (1485 + 3008) / 64 = 70.2 → 71 + 2 = 73.
  CHECK(is(g4x_plane_wm(narrow, 0, G4xLevel::Normal), 73));
  {
    WmPipe pipes[1] = {pipe};
    pipes[0].fbc = true;
    const Optional<WmPlan> plan = compute_g4x_watermarks(ArrayView<const WmPipe>(pipes, 1));
    CHECK(plan.has_value() && plan->cxsr && !plan->level0_overflow);
    CHECK(write_is(*plan, 0x70034, 114u << 23 | 49u));
    CHECK(write_is(*plan, 0x70038, 1u << 31 | 3u << 28 | 5u << 24 | 37u << 8));
    CHECK(write_is(*plan, 0x7003C, 1u << 31 | 37u << 24 | 45u << 16 | 327u));
  }
  // Two pipes: normal level only, the second pipe's values in the B fields.
  {
    const WmPipe pipes[2] = {pipe, xga_pipe()};
    const Optional<WmPlan> plan = compute_g4x_watermarks(ArrayView<const WmPipe>(pipes, 2));
    // B primary: ceil(1300 / 64) + 2 = 23.
    CHECK(plan.has_value() && !plan->cxsr && write_is(*plan, 0x70034, 23u << 8 | 49u) && write_is(*plan, 0x7003C, 0u));
  }
  // A primary too fast for the normal FIFO: clamped and reported.
  {
    WmPipe pipes[1] = {pipe};
    pipes[0].pixel_rate_khz = 500000;
    const Optional<WmPlan> plan = compute_g4x_watermarks(ArrayView<const WmPipe>(pipes, 1));
    CHECK(plan.has_value() && plan->level0_overflow && (find(*plan, 0x70034)->value & 0x7F) == 127);
  }
}

static void test_ilk_latencies() {
  const Optional<IlkLatencies> ilk = decode_ilk_latencies(Platform::Ironlake, 6u | 10u << 8, 0);
  CHECK(ilk.has_value() && ilk->levels == 3 && ilk->primary[0] == 7 && ilk->sprite[0] == 13 && ilk->cursor[0] == 13);
  CHECK(ilk->primary[1] == 30 && ilk->primary[2] == 50 && ilk->raw[1] == 6 && ilk->raw[2] == 10);
  const Optional<IlkLatencies> snb = decode_ilk_latencies(Platform::SandyBridge, 0, 3u | 1u << 8 | 4u << 16 | 10u << 24);
  CHECK(snb.has_value() && snb->levels == 3 && snb->primary[0] == 12 && snb->primary[1] == 15 && snb->primary[2] == 20 &&
        snb->primary[3] == 50 && snb->raw[1] == 3);
  const Optional<IlkLatencies> ivb = decode_ilk_latencies(Platform::IvyBridge, 0, 12u | 4u << 8 | 8u << 16 | 16u << 24);
  CHECK(ivb.has_value() && ivb->levels == 4 && ivb->primary[0] == 12 && ivb->primary[3] == 80);
  const uint64_t hsw_old = 5u | 4u << 4 | 8u << 12 | 16u << 20;
  const Optional<IlkLatencies> hsw = decode_ilk_latencies(Platform::Haswell, 0, hsw_old);
  CHECK(hsw.has_value() && hsw->levels == 4 && hsw->primary[0] == 5 && hsw->primary[1] == 20 && hsw->primary[2] == 40 && hsw->primary[3] == 80);
  const Optional<IlkLatencies> hsw5 = decode_ilk_latencies(Platform::Broadwell, 0, hsw_old | uint64_t{25} << 32 | uint64_t{7} << 56);
  CHECK(hsw5.has_value() && hsw5->levels == 5 && hsw5->primary[0] == 7 && hsw5->primary[4] == 125);
  CHECK(!decode_ilk_latencies(Platform::G45, 0, 0).has_value());
  // Reading through the MCHBAR mirror.
  Rig rig(Platform::Broadwell, Pch::LynxPointLp);
  rig.mmio.poke(0x145D10, static_cast<uint32_t>(hsw_old));
  rig.mmio.poke(0x145D14, 25u | 7u << 24);
  const Optional<IlkLatencies> read = read_ilk_latencies(rig.io);
  CHECK(read.has_value() && read->levels == 5 && read->primary[0] == 7);
}

static void test_ilk_compute() {
  const Chip ivb = make_chip(Platform::IvyBridge, Pch::CougarPoint);
  const IlkLatencies lat = *decode_ilk_latencies(Platform::IvyBridge, 0, 12u | 4u << 8 | 8u << 16 | 16u << 24);
  const WmPipe pipe = hd_pipe();
  const IlkLevel l0 = ilk_pipe_level(lat, 0, pipe);
  CHECK(l0.enable && l0.primary == 14 && l0.cursor == 6 && l0.sprite == 0);
  const IlkLevel l1 = ilk_pipe_level(lat, 1, pipe);
  CHECK(l1.primary == 21 && l1.cursor == 6 && l1.fbc == 3);
  CHECK(ilk_pipe_level(lat, 2, pipe).primary == 40 && ilk_pipe_level(lat, 3, pipe).primary == 77);
  // Maxima: IVB level 0, 3 pipes: 768 / 3 = 256 → register 127; LP single pipe: 768; with a sprite 1/2, with 5/6 the primary 640.
  CHECK(ilk_maxima(ivb, 0, 1, false, false).primary == 127 && ilk_maxima(ivb, 0, 1, false, false).cursor == 63);
  CHECK(ilk_maxima(ivb, 1, 1, false, false).primary == 768 && ilk_maxima(ivb, 1, 1, false, false).cursor == 255 &&
        ilk_maxima(ivb, 1, 1, false, false).fbc == 15 && ilk_maxima(ivb, 1, 1, false, false).sprite == 0);
  CHECK(ilk_maxima(ivb, 1, 1, true, false).primary == 384 && ilk_maxima(ivb, 1, 1, true, false).sprite == 384);
  CHECK(ilk_maxima(ivb, 1, 1, true, true).primary == 640 && ilk_maxima(ivb, 1, 1, true, true).sprite == 128);
  CHECK(ilk_maxima(ivb, 1, 2, false, false).primary == 256);
  const Chip snb = make_chip(Platform::SandyBridge, Pch::CougarPoint);
  CHECK(ilk_maxima(snb, 0, 1, false, false).primary == 127 && ilk_maxima(snb, 1, 2, false, false).primary == 128 &&
        ilk_maxima(snb, 1, 1, false, false).primary == 511 && ilk_maxima(snb, 0, 1, false, false).cursor == 31);
  const Chip bdw = make_chip(Platform::Broadwell, Pch::LynxPointLp);
  CHECK(ilk_maxima(bdw, 0, 1, false, false).primary == 255 && ilk_maxima(bdw, 1, 1, false, false).primary == 2047 &&
        ilk_maxima(bdw, 1, 1, false, false).fbc == 31);

  // One pipe on Ivy Bridge: all three LP levels with the raw latencies.
  {
    const WmPipe pipes[1] = {pipe};
    const Optional<IlkWatermarks> w = compute_ilk_watermarks(ivb, lat, ArrayView<const WmPipe>(pipes, 1));
    CHECK(w.has_value() && w->wm0[0] == (14u << 16 | 6u) && !w->level0_overflow && !w->fbc_wm_disabled && !w->partition_5_6);
    CHECK(w->lp[0] == (1u << 31 | 4u << 24 | 3u << 20 | 21u << 8 | 6u));
    CHECK(w->lp[1] == (1u << 31 | 8u << 24 | 3u << 20 | 40u << 8 | 6u));
    CHECK(w->lp[2] == (1u << 31 | 16u << 24 | 3u << 20 | 77u << 8 | 6u));
    CHECK(w->lp_sprite[0] == 0 && w->lp_levels[0] == 1 && w->lp_levels[2] == 3);
  }
  // Two pipes before Haswell: no LP level.
  {
    const WmPipe pipes[2] = {pipe, xga_pipe()};
    const Optional<IlkWatermarks> w = compute_ilk_watermarks(ivb, lat, ArrayView<const WmPipe>(pipes, 2));
    CHECK(w.has_value() && w->lp[0] == 0 && w->lp[1] == 0 && w->lp[2] == 0 && w->wm0[1] != 0);
  }
  // Haswell with two pipes keeps LP levels; HSW latency field = level * 2; level 4 maps LP2/LP3 to levels 3 and 4.
  {
    const Chip hsw = make_chip(Platform::Haswell, Pch::LynxPointH);
    const IlkLatencies hlat = *decode_ilk_latencies(Platform::Haswell, 0, 5u | 4u << 4 | 8u << 12 | 16u << 20 | uint64_t{30} << 32);
    const WmPipe pipes[2] = {pipe, xga_pipe()};
    const Optional<IlkWatermarks> w = compute_ilk_watermarks(hsw, hlat, ArrayView<const WmPipe>(pipes, 2));
    CHECK(w.has_value() && w->lp_levels[1] == 3 && w->lp_levels[2] == 4);
    CHECK((w->lp[0] >> 24 & 0x7F) == 2 && (w->lp[1] >> 24 & 0x7F) == 6 && (w->lp[2] >> 24 & 0x7F) == 8);
    CHECK((w->lp[0] & (1u << 31)) != 0 && (w->lp[2] & (1u << 31)) != 0);
    // Level 4 (15 us): primary min(m1 8910, m2 7680 * 7) → ceil(8910 / 64) + 2 = 142, merged with the XGA pipe (smaller).
    CHECK((w->lp[2] >> 8 & 0x7FF) == 142);
  }
  // Ironlake: the FBC watermark is always off; Sandy Bridge with a sprite: LP1 only, WM1S with its enable bit.
  {
    const Chip ilk = make_chip(Platform::Ironlake, Pch::IbexPeak);
    const WmPipe pipes[1] = {pipe};
    const Optional<IlkWatermarks> w = compute_ilk_watermarks(ilk, *decode_ilk_latencies(Platform::Ironlake, 4u | 8u << 8, 0),
                                                             ArrayView<const WmPipe>(pipes, 1));
    CHECK(w.has_value() && w->fbc_wm_disabled && w->lp[2] == 0 && (w->lp[0] >> 24 & 0x7F) == 4);
    WmPipe sprite_pipe = pipe;
    sprite_pipe.sprite = WmPlane{true, 1280, 4};
    const WmPipe spipes[1] = {sprite_pipe};
    const Optional<IlkWatermarks> s = compute_ilk_watermarks(snb, *decode_ilk_latencies(Platform::SandyBridge, 0, 12u | 4u << 8 | 8u << 16),
                                                             ArrayView<const WmPipe>(spipes, 1));
    CHECK(s.has_value() && (s->lp[0] & (1u << 31)) != 0 && s->lp[1] == 0 && (s->lp_sprite[0] & (1u << 31)) != 0 &&
          (s->lp_sprite[0] & 0x7FF) != 0 && s->lp_sprite[1] == 0);
    // A scaled sprite: no LP level at all.
    sprite_pipe.sprite_scaled = true;
    const WmPipe scaled[1] = {sprite_pipe};
    const Optional<IlkWatermarks> sc = compute_ilk_watermarks(ivb, lat, ArrayView<const WmPipe>(scaled, 1));
    CHECK(sc.has_value() && sc->lp[0] == 0 && sc->wm0[0] != 0);
  }
  // The 5/6 partition is taken when it enables more LP levels: a wide fast primary and a small sprite.
  {
    WmPipe big = pipe;
    big.pixel_rate_khz = 533250;
    big.htotal = 4000;
    big.primary = WmPlane{true, 3840, 4};
    big.sprite = WmPlane{true, 64, 4};
    const WmPipe pipes[1] = {big};
    const Optional<IlkWatermarks> w = compute_ilk_watermarks(ivb, lat, ArrayView<const WmPipe>(pipes, 1));
    // LP3 primary: m1 = ceil(533250 * 4 * 8000 / 1e6) = 17064 → 269 entries > 384? no: fits 1/2 too. Level values below.
    CHECK(w.has_value());
    const IlkLevel l3 = ilk_pipe_level(lat, 3, big);
    const bool fits_half = l3.primary <= 384;
    const bool fits_56 = l3.primary <= 640;
    CHECK(w->partition_5_6 == (!fits_half && fits_56));
  }
  {
    WmPipe big = pipe;
    big.pixel_rate_khz = 600000;
    big.htotal = 4400;
    big.primary = WmPlane{true, 3840, 8};
    big.sprite = WmPlane{true, 64, 4};
    const WmPipe pipes[1] = {big};
    const Optional<IlkWatermarks> w = compute_ilk_watermarks(ivb, lat, ArrayView<const WmPipe>(pipes, 1));
    const IlkLevel l3 = ilk_pipe_level(lat, 3, big);
    // m1 = ceil(600000 * 8 * 8000 / 1e6) = 38400 → 600 + 2 = 602: above 384, within 640 → 5/6.
    CHECK(l3.primary == 602 && w.has_value() && w->partition_5_6 && (w->lp[2] & (1u << 31)) != 0);
  }
  // Level 0 too large: clamped and reported.
  {
    WmPipe fast = pipe;
    fast.pixel_rate_khz = 1000000;   // ceil(9600 / 64) + 2 = 152 > 127
    fast.primary.cpp = 8;
    const WmPipe pipes[1] = {fast};
    const Optional<IlkWatermarks> w = compute_ilk_watermarks(ivb, lat, ArrayView<const WmPipe>(pipes, 1));
    CHECK(w.has_value() && w->level0_overflow && (w->wm0[0] >> 16) == 127);
  }
  // Wrong platform, too many pipes, no latencies.
  {
    const WmPipe pipes[3] = {pipe, pipe, pipe};
    CHECK(!compute_ilk_watermarks(make_chip(Platform::G45), lat, ArrayView<const WmPipe>(pipes, 1)).has_value());
    CHECK(!compute_ilk_watermarks(snb, lat, ArrayView<const WmPipe>(pipes, 3)).has_value());
    CHECK(!compute_ilk_watermarks(ivb, IlkLatencies{}, ArrayView<const WmPipe>(pipes, 1)).has_value());
  }
}

static void test_ilk_write() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  // The LP registers are on with other values; WM0 of pipe B already matches.
  rig.mmio.poke(0x45108, 1u << 31 | 0x111);
  rig.mmio.poke(0x4510C, 1u << 31 | 0x222);
  rig.mmio.poke(0x45110, 0x333);   // already off
  rig.mmio.poke(0x45104, 0x00050003);
  rig.mmio.poke(0x45000, 0x1);
  IlkWatermarks w;
  w.wm0[0] = 0x000E0006;
  w.wm0[1] = 0x00050003;
  w.wm0[2] = 0;
  w.lp[0] = 1u << 31 | 0x444;
  w.lp[1] = 1u << 31 | 0x222;   // same as now: no disable step for LP2
  w.lp[2] = 0;
  w.lp_sprite[1] = 0x12;
  w.fbc_wm_disabled = true;
  w.partition_5_6 = true;
  CHECK(write_ilk_watermarks(rig.io, w) == DisplayStatus::Ok);
  const std::vector<RegisterModel::Write> want = {
      {0x45108, 0x111},                // LP1 off (LP3 already off, LP2 unchanged)
      {0x45100, 0x000E0006},           // WM0 pipe A (pipe B unchanged, pipe C 0 = 0)
      {0x45004, 1u << 6},              // DISP_ARB_CTL2 partition
      {0x45000, 0x1u | 1u << 15},      // FBC watermark off
      {0x45120, 0}, {0x45124, 0x12}, {0x45128, 0},
      {0x45108, 1u << 31 | 0x444}, {0x4510C, 1u << 31 | 0x222}, {0x45110, 0}};
  CHECK(intel_display_legacy_test::same_writes(rig.mmio.writes(), want));
  // Haswell writes the partition to WM_MISC; Sandy Bridge has no WM2S/WM3S.
  Rig hsw(Platform::Haswell, Pch::LynxPointH);
  w.partition_5_6 = true;
  CHECK(write_ilk_watermarks(hsw.io, w) == DisplayStatus::Ok && hsw.mmio.peek(0x45260) == 1);
  Rig snb(Platform::SandyBridge, Pch::CougarPoint);
  CHECK(write_ilk_watermarks(snb.io, w) == DisplayStatus::Ok && snb.mmio.peek(0x45124) == 0);
  bool wm2s = false;
  for (const auto& x : snb.mmio.writes()) wm2s |= x.offset == 0x45124 || x.offset == 0x45200;
  CHECK(!wm2s);
  Rig g45(Platform::G45);
  CHECK(write_ilk_watermarks(g45.io, w) == DisplayStatus::WrongPlatform);
  Rig gone(Platform::IvyBridge, Pch::CougarPoint);
  for (uint32_t r : {0x45108u, 0x4510Cu, 0x45110u}) gone.mmio.poke(r, 0xFFFFFFFFu);
  CHECK(write_ilk_watermarks(gone.io, w) == DisplayStatus::DeviceGone && gone.mmio.writes().empty());
}

static void test_linetime_and_plan() {
  CHECK(linetime_value(2200, 148500, 450000) == (119u | 39u << 16));
  CHECK(linetime_value(8000, 25000, 337500) == (0x1FFu | 190u << 16));   // 2560 → 0x1FF
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  CHECK(write_linetime(rig.io, 1, 2200, 148500, 450000) == DisplayStatus::Ok && rig.mmio.peek(0x45274) == (119u | 39u << 16));
  CHECK(write_linetime(rig.io, 3, 2200, 148500, 450000) == DisplayStatus::InvalidArgument);
  CHECK(write_linetime(rig.io, 0, 2200, 0, 450000) == DisplayStatus::InvalidArgument);
  Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
  CHECK(write_linetime(ivb.io, 0, 2200, 148500, 450000) == DisplayStatus::WrongPlatform);
  // A plan with a masked write keeps the other bits.
  Rig pnv(Platform::Pineview);
  pnv.mmio.poke(0x70034, 0x007F7F7Fu);
  WmPlan plan;
  plan.add(reg::kDspfw1, 488u << 23, 0x1FFu << 23);
  plan.add(reg::kFwBlc2, 0x102);
  CHECK(write_watermark_plan(pnv.io, plan) == DisplayStatus::Ok);
  CHECK(pnv.mmio.peek(0x70034) == (488u << 23 | 0x007F7F7Fu) && pnv.mmio.peek(0x20DC) == 0x102);
}

static void test_cxsr() {
  struct Case {
    Platform platform;
    uint32_t offset, on, off, enabled_bit;
  };
  const Case cases[] = {
      {Platform::I945G, 0x20E0, 0x80008000u, 0x80000000u, 1u << 15},
      {Platform::I945GM, 0x20E0, 0x80008000u, 0x80000000u, 1u << 15},
      {Platform::I915GM, 0x20C0, 0x10001000u, 0x10000000u, 1u << 12},
      {Platform::I965GM, 0x20E0, 0x8000u, 0u, 1u << 15},
      {Platform::G45, 0x20E0, 0x8000u, 0u, 1u << 15},
      {Platform::GM45, 0x20E0, 0x8000u, 0u, 1u << 15},
      {Platform::Valleyview, 0x186500, 0x8000u, 0u, 1u << 15},
      {Platform::Cherryview, 0x186500, 0x8000u, 0u, 1u << 15},
  };
  for (const Case& c : cases) {
    Rig rig(c.platform);
    bool was = true;
    CHECK(has_cxsr(c.platform));
    CHECK(set_cxsr(rig.io, true, &was) == DisplayStatus::Ok && !was && rig.mmio.peek(c.offset) == c.on);
    rig.mmio.poke(c.offset, c.enabled_bit);
    CHECK(set_cxsr(rig.io, false, &was) == DisplayStatus::Ok && was && rig.mmio.peek(c.offset) == c.off);
  }
  // Pineview: DSPFW3 bit 30, the watermark fields kept.
  Rig pnv(Platform::Pineview);
  pnv.mmio.poke(0x7003C, 0x2A08016Eu);
  bool was = true;
  CHECK(set_cxsr(pnv.io, true, &was) == DisplayStatus::Ok && !was && pnv.mmio.peek(0x7003C) == (0x2A08016Eu | 1u << 30));
  CHECK(set_cxsr(pnv.io, false, &was) == DisplayStatus::Ok && was && pnv.mmio.peek(0x7003C) == 0x2A08016Eu);
  for (Platform p : {Platform::I830, Platform::I915G, Platform::G33, Platform::I965G, Platform::IvyBridge, Platform::Broadwell}) {
    Rig rig(p);
    CHECK(!has_cxsr(p) && set_cxsr(rig.io, true) == DisplayStatus::WrongPlatform && rig.mmio.writes().empty());
  }
}

int main() {
  test_methods();
  test_i9xx();
  test_pineview_i965();
  test_g4x();
  test_ilk_latencies();
  test_ilk_compute();
  test_ilk_write();
  test_linetime_and_plan();
  test_cxsr();
  if (g_failed) {
    printf("IntelDisplayLegacyWatermarksTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyWatermarksTest: all passed\n");
  return 0;
}
