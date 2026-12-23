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

// Display FIFO watermarks of R300-R500 (AMD/R300/AmdR300Bandwidth) against docs/Hardware/AMD/R300.Bandwidth.md. The expected values
// come from a separate step-by-step computation of the companion's formulas in 20.12 arithmetic (not from this code): the legacy
// memory timings, latency and critical points of R300, R350 (start-request adjustment, MC_READ_CNTL_CD through MC_IND), RV350, R420,
// RS400 and RS480 (fixed request registers), the RV515 watermarks with and without the scaler, both priority-counter branches and the
// single-display forms, RS690 with and without sideport memory, RS600, the line-buffer split, and every rejected input (nothing
// written then).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Bandwidth.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR300Chip make(uint16_t id) {
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, BusFacts{}, &chip)) CHECK(false);
  return chip;
}
constexpr uint16_t kR300 = 0x4144, kR350 = 0x4148, kRv350 = 0x4150, kR420 = 0x4A48, kRs400 = 0x5A41, kRs480 = 0x5954;
constexpr uint16_t kRs600 = 0x7941, kRs690 = 0x791E, kRv515 = 0x7140, kR520 = 0x7100;

FakeMc fake_mc(const AmdR300Chip& chip) {
  switch (chip.mc_space()) {
    case McSpace::R420: return FakeMc::R420;
    case McSpace::Rv515: return FakeMc::Rv515;
    case McSpace::Rs600: return FakeMc::Rs600;
    case McSpace::Rs400: return FakeMc::Rs400;
    case McSpace::Rs690: return FakeMc::Rs690;
    case McSpace::Mmio: return FakeMc::None;
  }
  return FakeMc::None;
}

struct Rig {
  explicit Rig(uint16_t id)
      : chip(make(id)), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time) {}
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
};

CrtcTiming crtc(uint32_t khz, uint32_t h, uint32_t total, uint32_t bpp = 4) {
  CrtcTiming c;
  c.enabled = true, c.pixel_clock_khz = khz, c.hdisplay = h, c.htotal = total, c.bytes_per_pixel = bpp;
  return c;
}

void test_fixed_point() {
  CHECK(fx::k(3) == 12288 && fx::mul(fx::k(3), fx::k(2)) == fx::k(6) && fx::mul(1, 2048) == 1 && fx::mul(1, 2047) == 0);
  CHECK(fx::div(fx::k(1), fx::k(3)) == 1365 && fx::div(fx::k(2), fx::k(3)) == 2731 && fx::div(1, 0) == 0xFFFFFFFFu);
  CHECK(fx::trunc(fx::k(5) + 4095) == 5 && fx::ceil(fx::k(5) + 1) == fx::k(6) && fx::ceil(fx::k(5)) == fx::k(5));
  CHECK(fx::kPoint8 == 3277 && fx::kAgpStep == 68267);
  CHECK(display_priority_high(make(kR300), DisplayPriority::Auto) && display_priority_high(make(kRv515), DisplayPriority::Auto));
  CHECK(!display_priority_high(make(kRs480), DisplayPriority::Auto) && !display_priority_high(make(kR520), DisplayPriority::Auto));
  CHECK(!display_priority_high(make(kR300), DisplayPriority::Normal) && display_priority_high(make(kRs690), DisplayPriority::High));
}

// ------------------------------------------------------------------------------------------------------------------------ legacy
BandwidthInputs legacy_inputs(uint32_t sclk, uint32_t mclk, uint32_t width, bool ddr, uint32_t agp, DisplayPriority p = DisplayPriority::Normal) {
  BandwidthInputs in;
  in.priority = p, in.sclk_10khz = sclk, in.mclk_10khz = mclk, in.vram_width_bits = width, in.ddr = ddr, in.agp_mode = agp;
  return in;
}

void test_legacy_timings() {
  LegacyTimings t;
  LegacyMemoryRegisters r;
  r.mem_timing_cntl = 0x00005A22, r.mem_sdram_mode = 3u << 20, r.mc_read_cntl_ab = 1;
  CHECK(legacy_memory_timings(make(kRv350), r, &t));
  CHECK(t.trcd == fx::k(5) && t.trp == fx::k(5) && t.tras == fx::k(17) && t.tcas == fx::k(3) + 6144);
  CHECK(legacy_memory_timings(make(kR300), r, &t) && t.trcd == fx::k(3) && t.trp == fx::k(3) && t.tras == fx::k(15));
  r.mem_timing_cntl = 0x0001F3FF, r.mem_sdram_mode = 5u << 20, r.mc_read_cntl_ab = 2;
  CHECK(legacy_memory_timings(make(kR420), r, &t));
  CHECK(t.trcd == fx::k(15) && t.trp == fx::k(6) && t.tras == fx::k(31) && t.tcas == fx::k(5 + 6));   // capped, tRBS 4 + 2
  r.mem_timing_cntl = 0x3A, r.mem_sdram_mode = 5u << 20 | 2u << 23;
  CHECK(legacy_memory_timings(make(kRs480), r, &t) && t.trcd == fx::k(3) && t.trp == fx::k(3) && t.tras == fx::k(4) && t.tcas == 6144 + fx::k(2));
  r.mem_sdram_mode = 4u << 20 | 6u << 23;   // RS400 table, e >= 5 not added
  CHECK(legacy_memory_timings(make(kRs400), r, &t) && t.tcas == 6144);
  r.mem_sdram_mode = 7u << 20;   // the uninitialised eighth entry
  CHECK(legacy_memory_timings(make(kRs400), r, &t) && t.tcas == 0);
  // One channel with MEM_USE_CD_CH_ONLY: tRBS from MC_READ_CNTL_CD.
  r.mem_timing_cntl = 0, r.mem_sdram_mode = 0, r.mem_cntl = 5, r.mc_read_cntl_ab = 0, r.mc_read_cntl_cd = 3;
  CHECK(legacy_memory_timings(make(kR350), r, &t) && t.tcas == 10240);
  CHECK(!legacy_memory_timings(make(kRv515), r, &t));
  CHECK(legacy_buffer_cntl(0xD17F7F7Fu, 108, 124, 45) == (0x01000000u | 108u | 124u << 8 | 45u << 16 | 1u << 29));
}

void test_legacy_watermarks() {
  LegacyWatermarks w;
  {
    BandwidthInputs in = legacy_inputs(32500, 27000, 128, true, 0);
    in.crtc[0] = crtc(108000, 1280, 1688), in.crtc[1] = crtc(65000, 1024, 1344, 2);
    LegacyMemoryRegisters r;
    r.mem_timing_cntl = 0x00005A22, r.mem_sdram_mode = 3u << 20, r.mc_read_cntl_ab = 1;
    CHECK(compute_legacy_watermarks(make(kRv350), in, r, &w) == BandwidthStatus::Ok);
    CHECK(w.disp_latency == 0xD7E && w.drain[0] == 0x1B000 && w.stop_req[0] == 124 && w.stop_req[1] == 124);
    CHECK(w.start_req[0] == 124 && w.crit[0] == 23 && w.crit[1] == 14 && !w.high && !w.bandwidth_exceeded);
    in.vram_width_bits = 16, in.mclk_10khz = 5000;   // 50 MHz x 2 bytes x 2 x 0.8 = 160 MB/s against 432 + 130
    CHECK(compute_legacy_watermarks(make(kRv350), in, r, &w) == BandwidthStatus::Ok && w.bandwidth_exceeded);
  }
  {
    BandwidthInputs in = legacy_inputs(32500, 31000, 256, true, 4);
    in.crtc[0] = crtc(108000, 1280, 1688), in.crtc[1] = crtc(65000, 1024, 1344);
    LegacyMemoryRegisters r;
    r.mem_timing_cntl = 0x00002A11, r.mem_sdram_mode = 2u << 20, r.mc_read_cntl_ab = 2;
    CHECK(compute_legacy_watermarks(make(kR300), in, r, &w) == BandwidthStatus::Ok);
    CHECK(w.disp_latency == 0x10DF && w.crit[0] == 28 && w.crit[1] == 36);
    in.priority = DisplayPriority::High;   // high priority: 0, raised to 0x10 on R300 with both heads
    CHECK(compute_legacy_watermarks(make(kR300), in, r, &w) == BandwidthStatus::Ok && w.high && w.crit[0] == 0x10 && w.crit[1] == 0x10);
    in.crtc[1].enabled = false;
    CHECK(compute_legacy_watermarks(make(kR300), in, r, &w) == BandwidthStatus::Ok && w.crit[0] == 0);
  }
  {
    BandwidthInputs in = legacy_inputs(38000, 34000, 256, true, 8);
    in.crtc[0] = crtc(162000, 1600, 2160);
    LegacyMemoryRegisters r;
    r.mem_timing_cntl = 0x00002A11, r.mem_sdram_mode = 2u << 20, r.mem_cntl = 5, r.mc_read_cntl_cd = 3;
    CHECK(compute_legacy_watermarks(make(kR350), in, r, &w) == BandwidthStatus::Ok);
    CHECK(w.disp_latency == 0x1197 && w.stop_req[0] == 124 && w.start_req[0] == 108 && w.crit[0] == 45 && w.crit[1] == 0);
  }
  {
    BandwidthInputs in = legacy_inputs(50000, 50000, 256, true, 0);
    in.crtc[0] = crtc(148500, 1920, 2200), in.crtc[1] = crtc(148500, 1920, 2200);
    LegacyMemoryRegisters r;
    r.mem_timing_cntl = 0x0001F3FF, r.mem_sdram_mode = 5u << 20, r.mc_read_cntl_ab = 2;
    CHECK(compute_legacy_watermarks(make(kR420), in, r, &w) == BandwidthStatus::Ok);
    CHECK(w.disp_latency == 0x8C5 && w.crit[0] == 20 && w.crit[1] == 42);
    // A 64-bit bus: read-return rate 0 (the operator order of step 13.2), not above the drain rate: display 2 always high.
    in.vram_width_bits = 64;
    CHECK(compute_legacy_watermarks(make(kR420), in, r, &w) == BandwidthStatus::Ok && w.crit[1] == 0);
  }
  {
    BandwidthInputs in = legacy_inputs(30000, 20000, 64, true, 0);
    in.crtc[1] = crtc(65000, 1024, 1344);
    LegacyMemoryRegisters r;
    r.mem_timing_cntl = 0x3A, r.mem_sdram_mode = 5u << 20 | 2u << 23;
    CHECK(compute_legacy_watermarks(make(kRs480), in, r, &w) == BandwidthStatus::Ok);
    CHECK(w.disp_latency == 0xE9C && w.crit[0] == 0 && w.stop_req[1] == 124 && w.crit[1] == 30);
  }
  // Rejections.
  LegacyMemoryRegisters r;
  BandwidthInputs in = legacy_inputs(32500, 27000, 128, true, 0);
  in.crtc[0] = crtc(108000, 1280, 1688);
  CHECK(compute_legacy_watermarks(make(kRv350), in, r, &w) == BandwidthStatus::Ok);
  BandwidthInputs bad = in;
  bad.crtc[0].bytes_per_pixel = 3;
  CHECK(compute_legacy_watermarks(make(kRv350), bad, r, &w) == BandwidthStatus::BadInputs);
  bad = in, bad.crtc[0].pixel_clock_khz = 999;
  CHECK(compute_legacy_watermarks(make(kRv350), bad, r, &w) == BandwidthStatus::BadInputs);
  bad = in, bad.crtc[0].htotal = 1000;
  CHECK(compute_legacy_watermarks(make(kRv350), bad, r, &w) == BandwidthStatus::BadInputs);
  bad = in, bad.sclk_10khz = 0;
  CHECK(compute_legacy_watermarks(make(kRv350), bad, r, &w) == BandwidthStatus::BadInputs);
  bad = in, bad.mclk_10khz = 1u << 20;
  CHECK(compute_legacy_watermarks(make(kRv350), bad, r, &w) == BandwidthStatus::BadInputs);
  bad = in, bad.agp_mode = 3;
  CHECK(compute_legacy_watermarks(make(kRv350), bad, r, &w) == BandwidthStatus::BadInputs);
  bad = in, bad.agp_mode = 8, bad.sclk_10khz = 13000;   // 130 MHz minus 8 x 16.666
  CHECK(compute_legacy_watermarks(make(kRv350), bad, r, &w) == BandwidthStatus::BadInputs);
  bad = in, bad.vram_width_bits = 0;
  CHECK(compute_legacy_watermarks(make(kRv350), bad, r, &w) == BandwidthStatus::BadInputs);
  CHECK(compute_legacy_watermarks(make(kRv515), in, r, &w) == BandwidthStatus::BadInputs);
}

void test_legacy_update() {
  {
    Rig rig(kRv350);
    rig.model.poke(bw_reg::kMemTimingCntl, 0x00005A22);
    rig.model.poke(bw_reg::kMemSdramModeReg, 3u << 20);
    rig.model.poke(bw_reg::kMcReadCntlAb, 1);
    rig.model.poke(bw_reg::kGrphBufferCntl, 0xD17F7F7Fu);
    rig.model.poke(bw_reg::kGrph2BufferCntl, 0x0F000000u);
    rig.model.poke(bw_reg::kMcInitMiscLatTimer, 0xFFFFFFFFu);
    BandwidthInputs in = legacy_inputs(32500, 27000, 128, true, 0, DisplayPriority::Auto);   // auto: high on a discrete RV350
    in.crtc[0] = crtc(108000, 1280, 1688), in.crtc[1] = crtc(65000, 1024, 1344, 2);
    BandwidthResult r;
    CHECK(update_display_bandwidth(rig.access, in, &r) == BandwidthStatus::Ok && r.high);
    CHECK(r.line_buffer_lead[0] == 7 && r.line_buffer_lead[1] == 8);
    CHECK(rig.model.wrote_exactly({{bw_reg::kMcInitMiscLatTimer, 0xFFFF11FFu},
                                   {bw_reg::kGrphBufferCntl, 0x01000000u | 124u | 124u << 8 | 1u << 29},
                                   {bw_reg::kGrph2BufferCntl, 0x0F000000u | 124u | 124u << 8 | 1u << 29}}));
  }
  {
    Rig rig(kR350);   // one channel, CD only: MC_READ_CNTL_CD through MC_IND_INDEX / MC_IND_DATA
    rig.model.poke(bw_reg::kMemTimingCntl, 0x00002A11);
    rig.model.poke(bw_reg::kMemSdramModeReg, 2u << 20);
    rig.model.poke(bw_reg::kMemCntl, 5);
    rig.model.poke(bw_reg::kMcIndIndex, 0x1C0);
    rig.model.poke(bw_reg::kMcIndData, 3);
    BandwidthInputs in = legacy_inputs(38000, 34000, 256, true, 8);
    in.crtc[0] = crtc(162000, 1600, 2160);
    BandwidthResult r;
    CHECK(update_display_bandwidth(rig.access, in, &r) == BandwidthStatus::Ok && r.legacy.crit[0] == 45);
    CHECK(rig.model.wrote_exactly({{bw_reg::kMcIndIndex, 0x1E4}, {bw_reg::kGrphBufferCntl, 108u | 124u << 8 | 45u << 16 | 1u << 29}}));
  }
  {
    Rig rig(kRs480);
    rig.model.poke(bw_reg::kMemTimingCntl, 0x3A);
    rig.model.poke(bw_reg::kMemSdramModeReg, 5u << 20 | 2u << 23);
    BandwidthInputs in = legacy_inputs(30000, 20000, 64, true, 0);
    in.crtc[1] = crtc(65000, 1024, 1344);
    BandwidthResult r;
    CHECK(update_display_bandwidth(rig.access, in, &r) == BandwidthStatus::Ok && !r.high);
    CHECK(rig.model.wrote_exactly({{bw_reg::kGrph2BufferCntl, 124u | 124u << 8 | 30u << 16 | 1u << 29},
                                   {bw_reg::kRs400Disp2ReqCntl1, 0x105DC1CCu},
                                   {bw_reg::kRs400Disp2ReqCntl2, 0x2749D000u},
                                   {bw_reg::kRs400DmifMemCntl1, 0x29CA71DCu},
                                   {bw_reg::kRs400Disp1ReqCntl1, 0x28FBC3ACu}}));
  }
  {
    Rig rig(kRs400);
    rig.model.poke(bw_reg::kMemSdramModeReg, 4u << 20 | 6u << 23);
    rig.model.poke(bw_reg::kMemTimingCntl, 0x3A);
    BandwidthInputs in = legacy_inputs(30000, 20000, 64, false, 0, DisplayPriority::High);
    in.crtc[0] = crtc(65000, 1024, 1344);
    BandwidthResult r;
    CHECK(update_display_bandwidth(rig.access, in, &r) == BandwidthStatus::Ok && r.legacy.crit[0] == 0 && r.legacy.disp_latency == 0xE9C);
  }
  {
    Rig rig(kRv350);   // bad inputs: nothing written
    BandwidthInputs in = legacy_inputs(32500, 27000, 128, true, 0, DisplayPriority::High);
    in.crtc[0] = crtc(108000, 1280, 1000);
    BandwidthResult r;
    CHECK(update_display_bandwidth(rig.access, in, &r) == BandwidthStatus::BadInputs && rig.model.write_count() == 0);
  }
  {
    Rig rig(kRv350);   // no display: only the reads
    BandwidthResult r;
    CHECK(update_display_bandwidth(rig.access, legacy_inputs(32500, 27000, 128, true, 0), &r) == BandwidthStatus::Ok);
    CHECK(rig.model.write_count() == 0);
  }
}

// ------------------------------------------------------------------------------------------------------------------------- AVIVO
CrtcTiming scaled_1024() {
  CrtcTiming c = crtc(65000, 1024, 1344);
  c.scaler = true, c.vsc = fx::k(3), c.hsc = fx::k(1) + 2048;
  return c;
}

void test_line_buffer() {
  CrtcTiming a = crtc(148500, 1920, 2200), b = crtc(65000, 1024, 1344), off;
  CHECK(line_buffer_preset(a, b) == 0 && line_buffer_preset(b, a) == 0 && line_buffer_preset(a, a) == 0);
  CrtcTiming wide = crtc(268500, 2561, 2720);
  CHECK(line_buffer_preset(wide, b) == 1 && line_buffer_preset(b, wide) == 3);
  CHECK(line_buffer_preset(a, off) == 2 && line_buffer_preset(off, a) == 3 && line_buffer_preset(off, off) == 0);
  CHECK(line_buffer_split(0xFFFFFFFFu, 2) == 6 && line_buffer_split(0xFFFFFFFBu, 1) == 1);
}

void test_avivo_watermarks() {
  const uint32_t sclk = fx::div(fx::k(50000), fx::k(100));
  AvivoWatermark w1, w2, off;
  CHECK(avivo_watermark(crtc(148500, 1920, 2200), sclk, false, false, IgpBandwidth{}, &w1) == BandwidthStatus::Ok);
  CHECK(w1.nlp == 1 && w1.depth == 8 && w1.req_depth == 0x8000 && w1.cons_time == 0x6BBE && w1.cons == 0x260);
  CHECK(w1.line_time == 0x39DE8D0 && w1.active_time == 0x3C2CE && w1.chunk_time == 0x4B0000 && w1.worst == 0x898000);
  CHECK(w1.tolerable == w1.line_time && w1.mark == 0x2000 && w1.mark_max == 0x78000);
  CHECK(avivo_watermark(scaled_1024(), sclk, false, false, IgpBandwidth{}, &w2) == BandwidthStatus::Ok);
  CHECK(w2.nlp == 2 && w2.depth == 8 && w2.cons_time == 0x6D67 && w2.cons == 0x257 && w2.active_time == 0x95F0C);
  CHECK(w2.worst == 0x11F8000 && w2.mark == 0x40000 && w2.mark_max == 0x40000);
  CHECK(avivo_watermark(CrtcTiming{}, sclk, false, false, IgpBandwidth{}, &off) == BandwidthStatus::Ok && !off.enabled && off.depth == 4);
  // Narrow mode: depth 4.
  AvivoWatermark narrow;
  CHECK(avivo_watermark(crtc(25175, 640, 800), sclk, false, false, IgpBandwidth{}, &narrow) == BandwidthStatus::Ok && narrow.depth == 4);

  uint32_t c1, c2;
  avivo_priority(w1, w2, sclk, false, false, &c1, &c2);
  CHECK(c1 == 0x78 && c2 == 0x40);
  avivo_priority(w1, off, sclk, false, true, &c1, &c2);
  CHECK(c1 == (0x78u | bw_reg::kPriorityAlwaysOn) && c2 == bw_reg::kPriorityOff);
  avivo_priority(off, w2, sclk, false, false, &c1, &c2);
  CHECK(c1 == bw_reg::kPriorityOff && c2 == 0x40);
  avivo_priority(off, off, sclk, false, true, &c1, &c2);
  CHECK(c1 == bw_reg::kPriorityOff && c2 == bw_reg::kPriorityOff);
  // The consumption rate above the fill rate (a slow engine clock): the first formula of step 4.
  AvivoWatermark fast = w1;
  fast.mark = 0, fast.mark_max = 0, fast.worst = fx::k(2000), fast.active_time = fx::k(100);
  avivo_priority(fast, off, 0x100, false, false, &c1, &c2);
  // fill = 0x100 / 1 = 0x100; excess (0x260 - 0x100) x 100 = 0x22333 -> / 16 = 0x2233; worst x cons = 0x128000 + 0x2233.
  CHECK(c1 == fx::trunc(fx::mul(fast.worst, fast.cons) + fx::div(fx::mul(fast.cons - 0x100, fast.active_time), fx::k(16))));
  avivo_priority(fast, off, 0x100, true, false, &c1, &c2);
  CHECK(c1 == fx::trunc(fx::div(fx::mul(fast.worst, fast.cons) + fx::mul(fast.cons - 0x100, fast.active_time), fx::k(16000))));

  // RS690/RS740.
  IgpSystemInfo info;
  info.crev = 2, info.boot_sideport_clock_10khz = 33300, info.boot_uma_clock_10khz = 40000, info.ht_link_freq_10khz = 100000;
  info.min_ht_link_width = 16;
  const IgpBandwidth igp = igp_bandwidth(info, 0);
  CHECK(igp.sideport_mclk == 0x14D000 && igp.k8_bw == 0x640000 && igp.ht_bw == 0xC80000 && igp.sideport_bw == 0x1D2333);
  AvivoWatermark r;
  CHECK(avivo_watermark(crtc(148500, 1920, 2200), sclk, true, false, igp, &r) == BandwidthStatus::Ok);
  CHECK(r.chunk_time == 0x29999A && r.worst == 0x18BB334 && r.mark == 0x29000 && r.depth == 8);
  avivo_priority(r, off, sclk, true, false, &c1, &c2);
  CHECK(c1 == 0x78 && c2 == bw_reg::kPriorityOff);
  CHECK(avivo_watermark(crtc(148500, 1920, 2200), sclk, true, true, igp, &r) == BandwidthStatus::Ok);
  CHECK(r.worst == 0xB11F65B4u && r.mark == fx::k(10));   // the latency estimate exceeds the line: mark 10
  IgpBandwidth no_sideport = igp;
  no_sideport.sideport_mclk = 0;
  CHECK(avivo_watermark(crtc(148500, 1920, 2200), sclk, true, true, no_sideport, &r) == BandwidthStatus::BadInputs);
  // Table revisions 1 and missing.
  IgpSystemInfo v1;
  v1.crev = 1, v1.boot_memory_clock_10khz = 20000, v1.fsb_clock_mhz = 800, v1.ht_link_width = 8;
  IgpBandwidth b1 = igp_bandwidth(v1, 0);
  CHECK(b1.sideport_mclk == fx::k(200) && b1.system_mclk == fx::k(400) && b1.ht_bw == fx::k(1280) && b1.k8_bw == fx::k(1600));
  b1 = igp_bandwidth(v1, 53300);
  CHECK(b1.system_mclk == fx::k(533));
  v1.k8_memory_clock_mhz = 667;
  CHECK(igp_bandwidth(v1, 53300).system_mclk == fx::k(667));
  const IgpBandwidth none = igp_bandwidth(IgpSystemInfo{}, 0);
  CHECK(none.system_mclk == fx::k(200) && none.ht_clk == fx::k(1000) && none.ht_width == fx::k(8) && none.ht_bw == fx::k(1600));
  IgpSystemInfo v2;
  v2.crev = 2;
  CHECK(igp_bandwidth(v2, 0).system_mclk == fx::k(667));
  // Rejections.
  CHECK(avivo_watermark(crtc(148500, 1920, 2200), 0, false, false, igp, &r) == BandwidthStatus::BadInputs);
  CrtcTiming bad = scaled_1024();
  bad.hsc = 0;
  CHECK(avivo_watermark(bad, sclk, false, false, igp, &r) == BandwidthStatus::BadInputs);
  CHECK(avivo_watermark(crtc(148500, 0, 2200), sclk, false, false, igp, &r) == BandwidthStatus::BadInputs);
}

void test_avivo_update() {
  {
    Rig rig(kRv515);
    rig.model.poke(bw_reg::kDcLbMemorySplit, 0xFFFF);
    rig.spaces.set_mc(bw_reg::kRv515McMiscLatTimer, 0xFFFFFFFFu);
    BandwidthInputs in;
    in.priority = DisplayPriority::Auto;   // high on RV515
    in.sclk_10khz = 50000;
    in.crtc[0] = crtc(148500, 1920, 2200), in.crtc[1] = scaled_1024();
    BandwidthResult r;
    CHECK(update_display_bandwidth(rig.access, in, &r) == BandwidthStatus::Ok && r.high);
    CHECK(rig.spaces.mc(bw_reg::kRv515McMiscLatTimer) == 0xFFFF11FFu);
    CHECK(rig.model.wrote_in_order({{bw_reg::kDcLbMemorySplit, 4},
                                    {bw_reg::kLbMaxReqOutstanding, 0x80008},
                                    {bw_reg::kD1ModePriorityA, 0x100078},
                                    {bw_reg::kD1ModePriorityB, 0x100078},
                                    {bw_reg::kD2ModePriorityA, 0x100040},
                                    {bw_reg::kD2ModePriorityB, 0x100040}}));
    CHECK(rig.model.writes_to(bw_reg::kDcpControl).empty());
  }
  {
    Rig rig(kR520);   // R520 group: automatic is normal, no MC latency write
    BandwidthInputs in;
    in.sclk_10khz = 50000;
    in.crtc[1] = crtc(148500, 1920, 2200);
    BandwidthResult r;
    CHECK(update_display_bandwidth(rig.access, in, &r) == BandwidthStatus::Ok && !r.high);
    CHECK(rig.model.wrote_exactly({{bw_reg::kDcLbMemorySplit, 3},
                                   {bw_reg::kLbMaxReqOutstanding, 4u | 8u << 16},
                                   {bw_reg::kD1ModePriorityA, bw_reg::kPriorityOff},
                                   {bw_reg::kD1ModePriorityB, bw_reg::kPriorityOff},
                                   {bw_reg::kD2ModePriorityA, 0x78},
                                   {bw_reg::kD2ModePriorityB, 0x78}}));
  }
  {
    Rig rig(kRs690);
    rig.spaces.set_mc(bw_reg::kRs690McInitMiscLatTimer, 0);
    IgpSystemInfo info;
    info.crev = 2, info.boot_sideport_clock_10khz = 33300, info.boot_uma_clock_10khz = 40000, info.ht_link_freq_10khz = 100000;
    info.min_ht_link_width = 16;
    BandwidthInputs in;
    in.priority = DisplayPriority::High;
    in.sclk_10khz = 50000, in.igp = igp_bandwidth(info, 0);
    in.crtc[0] = crtc(148500, 1920, 2200);
    BandwidthResult r;
    CHECK(update_display_bandwidth(rig.access, in, &r) == BandwidthStatus::Ok);
    CHECK(rig.spaces.mc(bw_reg::kRs690McInitMiscLatTimer) == 0x100);
    CHECK(rig.model.wrote_in_order({{bw_reg::kDcLbMemorySplit, 2},
                                    {bw_reg::kDcpControl, 0},
                                    {bw_reg::kLbMaxReqOutstanding, 7u | 3u << 16},
                                    {bw_reg::kD1ModePriorityA, 0x100078},
                                    {bw_reg::kD1ModePriorityB, 0x100078},
                                    {bw_reg::kD2ModePriorityA, bw_reg::kPriorityOff},
                                    {bw_reg::kD2ModePriorityB, bw_reg::kPriorityOff}}));
    // Sideport without a clock: rejected before any write.
    Rig bad(kRs690);
    in.sideport = true, in.igp.sideport_mclk = 0;
    CHECK(update_display_bandwidth(bad.access, in, &r) == BandwidthStatus::BadInputs && bad.model.write_count() == 0);
    in.sideport = false, in.sclk_10khz = 0;
    CHECK(update_display_bandwidth(bad.access, in, &r) == BandwidthStatus::BadInputs && bad.model.write_count() == 0);
  }
  {
    Rig rig(kRs600);
    rig.model.poke(bw_reg::kDcLbMemorySplit, 0x7);
    rig.model.poke(bw_reg::kD1ModePriorityA, 0x1234);
    rig.model.poke(bw_reg::kD2ModePriorityA, 0x10000);
    BandwidthInputs in;
    in.priority = DisplayPriority::High;
    in.crtc[0] = crtc(148500, 1920, 2200), in.crtc[1] = crtc(268500, 2561, 2720);
    BandwidthResult r;
    CHECK(update_display_bandwidth(rig.access, in, &r) == BandwidthStatus::Ok);
    CHECK(rig.model.wrote_exactly({{bw_reg::kDcLbMemorySplit, 7},
                                   {bw_reg::kD1ModePriorityA, 0x101234},
                                   {bw_reg::kD1ModePriorityB, 0x101234},
                                   {bw_reg::kD2ModePriorityA, 0x110000},
                                   {bw_reg::kD2ModePriorityB, 0x110000}}));
    Rig normal(kRs600);
    in.priority = DisplayPriority::Normal;
    CHECK(update_display_bandwidth(normal.access, in, &r) == BandwidthStatus::Ok && normal.model.write_count() == 1);
  }
}

}  // namespace

int main() {
  test_fixed_point();
  test_legacy_timings();
  test_legacy_watermarks();
  test_legacy_update();
  test_line_buffer();
  test_avivo_watermarks();
  test_avivo_update();
  if (g_failed) {
    printf("AmdR300BandwidthTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300BandwidthTest: all passed\n");
  return 0;
}
