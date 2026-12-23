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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Bandwidth.hpp"

namespace hardware::amd_r300 {

using amd_radeon::Family;
using namespace fx;

namespace {

uint32_t max3(uint32_t a, uint32_t b, uint32_t c) {
  const uint32_t ab = a > b ? a : b;
  return ab > c ? ab : c;
}

// MHz in 20.12 from a clock in 10 kHz units.
uint32_t mhz(uint32_t clock_10khz) { return div(k(clock_10khz), k(100)); }

bool crtc_valid(const CrtcTiming& c, bool legacy) {
  if (!c.enabled) return true;
  if (c.pixel_clock_khz < 1000 || c.pixel_clock_khz >= (1u << 20) || c.hdisplay == 0 || c.hdisplay >= (1u << 16) ||
      c.htotal < c.hdisplay || c.htotal >= (1u << 16)) [[unlikely]] {
    return false;
  }
  if (legacy && c.bytes_per_pixel != 1 && c.bytes_per_pixel != 2 && c.bytes_per_pixel != 4) [[unlikely]] return false;
  if (!legacy && c.scaler && (c.vsc == 0 || c.hsc == 0)) [[unlikely]] return false;
  return true;
}

uint32_t pixel_clock_mhz(const CrtcTiming& c) { return div(k(c.pixel_clock_khz), k(1000)); }

// tCAS tables of step 4 in 20.12 (1.5 = 6144).
constexpr uint32_t kRs480Cas[8] = {0, 4096, 8192, 12288, 0, 6144, 10240, 14336};
constexpr uint32_t kRs400Cas[8] = {4096, 8192, 12288, 0, 6144, 10240, 0, 0};
constexpr uint32_t kR300Rbs[4] = {4096, 6144, 8192, 10240};

}  // namespace

bool display_priority_high(const AmdR300Chip& chip, DisplayPriority priority) {
  if (priority == DisplayPriority::High) return true;
  if (priority == DisplayPriority::Normal) return false;
  const Group g = chip.group();
  return (g == Group::R300 || g == Group::R400 || g == Group::Rs400 || g == Group::Rv515) && !chip.igp();
}

IgpBandwidth igp_bandwidth(const IgpSystemInfo& info, uint32_t bios_default_mclk_10khz) {
  IgpBandwidth b;
  if (info.crev == 1) {
    b.sideport_mclk = div(k(info.boot_memory_clock_10khz), k(100));
    b.system_mclk = info.k8_memory_clock_mhz != 0 ? k(info.k8_memory_clock_mhz)
                    : bios_default_mclk_10khz != 0 ? div(k(bios_default_mclk_10khz), k(100))
                                                   : k(400);
    b.ht_clk = k(info.fsb_clock_mhz);
    b.ht_width = k(info.ht_link_width);
  } else if (info.crev == 2) {
    b.sideport_mclk = div(k(info.boot_sideport_clock_10khz), k(100));
    const uint32_t uma = info.boot_uma_clock_10khz != 0 ? info.boot_uma_clock_10khz
                         : bios_default_mclk_10khz != 0 ? bios_default_mclk_10khz
                                                        : 66700u;
    b.system_mclk = div(k(uma), k(100));
    b.ht_clk = div(k(info.ht_link_freq_10khz), k(100));
    b.ht_width = k(info.min_ht_link_width);
  } else {
    b.sideport_mclk = k(200), b.system_mclk = k(200), b.ht_clk = k(1000), b.ht_width = k(8);
  }
  b.k8_bw = mul(b.system_mclk, k(4));
  b.ht_bw = div(mul(b.ht_clk, b.ht_width), k(5));
  b.sideport_bw = div(mul(b.sideport_mclk, k(14)), k(10));
  return b;
}

// ------------------------------------------------------------------------------------------------------------------------ legacy

bool legacy_memory_timings(const AmdR300Chip& chip, const LegacyMemoryRegisters& regs, LegacyTimings* out) {
  const uint32_t t = regs.mem_timing_cntl;
  uint32_t trcd, trp, tras;
  const Group g = chip.group();
  if (g == Group::Rs400) {
    trcd = ((t >> 2) & 3) + 1, trp = (t & 3) + 1, tras = ((t >> 4) & 7) + 1;
  } else if (chip.is(Family::R300) || chip.is(Family::R350)) {
    trcd = (t & 7) + 1, trp = ((t >> 8) & 7) + 1, tras = ((t >> 11) & 0xF) + 4;
  } else if (chip.is(Family::RV350) || chip.is(Family::RV380)) {
    trcd = (t & 7) + 3, trp = ((t >> 8) & 7) + 3, tras = ((t >> 11) & 0xF) + 6;
  } else if (g == Group::R400) {
    trcd = (t & 0xF) + 3, trp = ((t >> 8) & 0xF) + 3, tras = ((t >> 12) & 0x1F) + 6;
    trcd = trcd > 15 ? 15 : trcd;
    trp = trp > 15 ? 15 : trp;
    tras = tras > 31 ? 31 : tras;
  } else [[unlikely]] {
    return false;   // not a legacy-display family
  }
  const uint32_t d = (regs.mem_sdram_mode >> 20) & 7;
  uint32_t tcas = chip.is(Family::RS480) ? kRs480Cas[d] : chip.is(Family::RS400) ? kRs400Cas[d] : k(d);
  if (g == Group::Rs400) {
    const uint32_t e = (regs.mem_sdram_mode >> 23) & 7;
    if (e < 5) tcas += k(e);
  } else {
    const bool cd_only = (regs.mem_cntl & 3) == 1 && (regs.mem_cntl & 4) != 0;
    const uint32_t r = (cd_only ? regs.mc_read_cntl_cd : regs.mc_read_cntl_ab) & 3;
    tcas += g == Group::R400 ? k(4 + r) : kR300Rbs[r];
  }
  out->trcd = k(trcd), out->trp = k(trp), out->tras = k(tras), out->tcas = tcas;
  return true;
}

uint32_t legacy_buffer_cntl(uint32_t old, uint32_t start_req, uint32_t stop_req, uint32_t crit) {
  const uint32_t cleared = old & ~(0x7Fu | 0x7Fu << 8 | 0x7Fu << 16 | 1u << 28 | 1u << 30 | 1u << 31);
  return cleared | (start_req & 0x7F) | (stop_req & 0x7F) << 8 | (crit & 0x7F) << 16 | 1u << 29;
}

BandwidthStatus compute_legacy_watermarks(const AmdR300Chip& chip, const BandwidthInputs& in, const LegacyMemoryRegisters& regs,
                                          LegacyWatermarks* out) {
  if (!crtc_valid(in.crtc[0], true) || !crtc_valid(in.crtc[1], true)) [[unlikely]] return BandwidthStatus::BadInputs;
  if (in.sclk_10khz == 0 || in.mclk_10khz == 0 || in.sclk_10khz >= (1u << 20) || in.mclk_10khz >= (1u << 20)) [[unlikely]] {
    return BandwidthStatus::BadInputs;
  }
  if (in.vram_width_bits == 0 || in.vram_width_bits > 512 || in.agp_mode > 8 || (in.agp_mode & (in.agp_mode - 1)) != 0) [[unlikely]] {
    return BandwidthStatus::BadInputs;
  }
  LegacyTimings tm;
  if (!legacy_memory_timings(chip, regs, &tm)) [[unlikely]] return BandwidthStatus::BadInputs;
  LegacyWatermarks w;
  w.high = display_priority_high(chip, in.priority);
  const uint32_t sclk = mhz(in.sclk_10khz), mclk = mhz(in.mclk_10khz);

  // Step 2: advisory.
  const uint32_t mem_bw = mul(mul(mul(mclk, k(in.vram_width_bits / 8)), k(in.ddr ? 2 : 1)), kPoint8);
  uint32_t peak = 0;
  for (const CrtcTiming& c : in.crtc) {
    if (c.enabled) peak += mul(pixel_clock_mhz(c), k(c.bytes_per_pixel));
  }
  w.bandwidth_exceeded = peak >= mem_bw;

  // Steps 6-10.
  const uint32_t agp = mul(k(in.agp_mode), kAgpStep);
  if (agp >= sclk) [[unlikely]] return BandwidthStatus::BadInputs;
  const uint32_t sclk_eff = sclk - agp;
  const uint32_t sclk_delay = div(k(250), sclk_eff);
  const bool narrow_ddr = in.ddr && in.vram_width_bits == 32;
  const uint32_t k1 = in.ddr && !narrow_ddr ? k(20) : k(40), c = in.ddr && !narrow_ddr ? k(1) : k(3);
  uint32_t mc_mclk = mul(k(2), tm.trcd) + mul(c, tm.tcas) + mul(k(4), tm.tras) + mul(k(4), tm.trp) + k1;
  mc_mclk = div(mc_mclk, mclk) + div(k(4), sclk_eff);
  uint32_t cursor = k(2 * (16 - (in.ddr ? 2 : 1))) + tm.trcd;
  cursor = cursor < tm.tras ? tm.tras : cursor;
  const uint32_t cur_mclk = div(cursor, mclk), cur_sclk = div(k(16), sclk_eff);
  const uint32_t overhead = div(k(8), sclk);
  mc_mclk += overhead + cur_mclk;
  const uint32_t mc_sclk = sclk_delay + overhead + cur_sclk;
  w.disp_latency = mc_mclk > mc_sclk ? mc_mclk : mc_sclk;

  constexpr uint32_t kMaxStopReq = 0x7C;
  const bool r300 = chip.is(Family::R300), r350 = chip.is(Family::R350);
  for (uint32_t i = 0; i < 2; ++i) {
    const CrtcTiming& m = in.crtc[i];
    if (!m.enabled) continue;
    const uint32_t stop = m.hdisplay * m.bytes_per_pixel / 16;
    w.stop_req[i] = stop < kMaxStopReq ? stop : kMaxStopReq;
    w.start_req[i] = r350 && w.stop_req[i] > 0x15 ? w.stop_req[i] - 0x10 : w.stop_req[i];
    w.drain[i] = div(pixel_clock_mhz(m), k(16 / m.bytes_per_pixel));
  }
  if (in.crtc[0].enabled) {
    w.crit1_ff = mul(w.drain[0], w.disp_latency) + kHalf;
    uint32_t crit = trunc(w.crit1_ff);
    crit = w.high ? 0 : crit;
    crit = kMaxStopReq - crit < 4 ? 0 : crit;   // unsigned as in the reference: a point above the maximum stays
    if (crit == 0 && in.crtc[1].enabled && r300) crit = 0x10;
    w.crit[0] = crit;
  }
  if (in.crtc[1].enabled) {
    const uint32_t q = (in.vram_width_bits * (in.ddr ? 1u : 0u) + 1) / 128;
    const uint32_t mq = mul(mclk, k(q));
    const uint32_t rr = sclk < mq ? sclk : mq;
    uint32_t crit;
    if (in.crtc[0].enabled && rr <= w.drain[0]) {
      // The reference divides by zero or by a wrapped difference here: display 1 alone takes all the read return bandwidth, so
      // display 2 runs at high priority all the time (critical point 0).
      crit = 0;
    } else {
      const uint32_t drop = in.crtc[0].enabled ? div(w.crit1_ff, rr - w.drain[0]) : 0;
      crit = trunc(mul(mul(k(2), w.disp_latency) + drop, w.drain[1]) + kHalf);
      crit = w.high ? 0 : crit;
      crit = kMaxStopReq - crit < 4 ? 0 : crit;
    }
    if (crit == 0 && r300) crit = 0x10;
    w.crit[1] = crit;
  }
  *out = w;
  return BandwidthStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------- AVIVO

uint32_t line_buffer_preset(const CrtcTiming& c1, const CrtcTiming& c2) {
  if (c1.enabled && c2.enabled) {
    if (c1.hdisplay > c2.hdisplay) return c1.hdisplay > 2560 ? 1u : 0u;
    if (c2.hdisplay > c1.hdisplay) return c2.hdisplay > 2560 ? 3u : 0u;
    return 0;
  }
  if (c1.enabled) return 2;
  if (c2.enabled) return 3;
  return 0;
}

uint32_t line_buffer_split(uint32_t old, uint32_t preset) { return (old & 4u) | (preset & 3u); }

BandwidthStatus avivo_watermark(const CrtcTiming& crtc, uint32_t sclk, bool rs690, bool sideport, const IgpBandwidth& igp,
                                AvivoWatermark* out) {
  AvivoWatermark w;
  if (!crtc.enabled) {
    *out = w;
    return BandwidthStatus::Ok;
  }
  if (!crtc_valid(crtc, false) || sclk == 0) [[unlikely]] return BandwidthStatus::BadInputs;
  if (rs690 && sideport && igp.sideport_mclk == 0) [[unlikely]] return BandwidthStatus::BadInputs;
  w.enabled = true;
  w.nlp = crtc.vsc > k(2) ? 2 : 1;
  const uint32_t a = div(k(crtc.hdisplay), k(256));
  w.req_depth = ceil(mul(a, k(w.nlp)));
  w.depth = a < k(4) ? 4 : trunc(w.req_depth);
  const uint32_t pclk = div(k(1000), pixel_clock_mhz(crtc));
  if (crtc.scaler) {
    const uint32_t b = div(mul(crtc.vsc > k(2) ? crtc.vsc : k(2), crtc.hsc), k(2));
    w.cons_time = div(pclk, b);
  } else {
    w.cons_time = pclk;
  }
  if (w.cons_time == 0) [[unlikely]] return BandwidthStatus::BadInputs;
  w.cons = div(k(1), w.cons_time);
  w.line_time = mul(k(crtc.htotal), pclk);
  w.active_time = div(mul(w.line_time, k(crtc.hdisplay)), k(crtc.htotal));   // wraps at 32 bits as in the reference
  uint32_t read_delay = k(1000);
  if (rs690) {
    uint32_t max_bw = div(sclk, k(16));
    if (sideport) {
      if (max_bw > igp.sideport_bw && igp.sideport_bw != 0) max_bw = igp.sideport_bw;
      read_delay = mul(div(k(370 * 800), div(igp.sideport_mclk, k(1000))), k(1000));
    } else {
      if (max_bw > igp.k8_bw && igp.k8_bw != 0) max_bw = igp.k8_bw;
      if (max_bw > igp.ht_bw && igp.ht_bw != 0) max_bw = igp.ht_bw;
      read_delay = k(5000);
    }
    const uint32_t sclk_ns = div(k(1000), mul(max_bw, k(16)));
    w.chunk_time = div(mul(sclk_ns, k(256 * 13)), k(10));
    w.worst = mul(k(w.nlp > 1 ? 3 : 2), w.chunk_time) + read_delay;
  } else {
    w.chunk_time = div(k(600000), sclk);
    w.worst = (w.nlp > 1 ? mul(k(3), w.chunk_time) : w.chunk_time) + read_delay;
  }
  if (2 + w.depth >= trunc(w.req_depth)) {
    w.tolerable = w.line_time;
  } else {
    w.tolerable = w.line_time - mul(w.req_depth - k(w.depth - 2), w.chunk_time);
  }
  w.mark_max = ceil(div(k(crtc.hdisplay), k(16)));
  const uint32_t est = div(w.tolerable - w.worst, w.cons_time);
  if (trunc(est) > crtc.hdisplay) {
    w.mark = rs690 ? k(10) : w.mark_max;
  } else {
    w.mark = w.mark_max - ceil(div(est, k(16)));
  }
  *out = w;
  return BandwidthStatus::Ok;
}

void avivo_priority(const AvivoWatermark& w1, const AvivoWatermark& w2, uint32_t fill_clock, bool rs690, bool high, uint32_t* counter1,
                    uint32_t* counter2) {
  constexpr uint32_t kDbpp = 32;   // R300.Bandwidth.md 2 step 3
  *counter1 = bw_reg::kPriorityOff, *counter2 = bw_reg::kPriorityOff;
  if (!w1.enabled && !w2.enabled) return;
  // a, b of step 4 for dbpp 32: the line-pair counts (the dbpp > 64 forms never apply).
  const uint32_t a = kDbpp > 64 ? 0 : k(w1.nlp), b = kDbpp > 64 ? 0 : k(w2.nlp);
  const uint32_t fill = div(fill_clock, w1.enabled && w2.enabled ? a + b : w1.enabled ? a : b);
  // `single_first`: the single-display RV515 formula of display 1, which divides by 16 instead of 16000.
  auto mark = [&](const AvivoWatermark& w, bool single_first) {
    uint32_t pm;
    const uint32_t wc = mul(w.worst, w.cons);
    if (w.cons > fill) {
      const uint32_t excess = mul(w.cons - fill, w.active_time);
      pm = rs690 ? div(wc + excess, k(16000)) : wc + div(excess, k(16));
    } else {
      pm = div(wc, k(single_first && !rs690 ? 16 : 16000));
    }
    return trunc(max3(pm, w.mark, w.mark_max)) | (high ? bw_reg::kPriorityAlwaysOn : 0u);
  };
  if (w1.enabled) *counter1 = mark(w1, !w2.enabled);
  if (w2.enabled) *counter2 = mark(w2, false);
}

// ------------------------------------------------------------------------------------------------------------------------ update

BandwidthStatus update_display_bandwidth(AmdR300Access& access, const BandwidthInputs& in, BandwidthResult* out) {
  const AmdR300Chip& chip = access.chip();
  BandwidthResult r;
  r.high = display_priority_high(chip, in.priority);
  for (uint32_t i = 0; i < 2; ++i) {
    const CrtcTiming& c = in.crtc[i];
    if (c.enabled && c.hdisplay != 0) r.line_buffer_lead[i] = (8192 + c.hdisplay - 1) / c.hdisplay;
  }
  const uint32_t lat_bits = (in.crtc[0].enabled ? 1u << 8 : 0u) | (in.crtc[1].enabled ? 1u << 12 : 0u);

  if (chip.legacy_display()) {
    LegacyMemoryRegisters regs;
    regs.mem_cntl = access.read(bw_reg::kMemCntl);
    regs.mem_timing_cntl = access.read(bw_reg::kMemTimingCntl);
    regs.mem_sdram_mode = access.read(bw_reg::kMemSdramModeReg);
    regs.mc_read_cntl_ab = access.read(bw_reg::kMcReadCntlAb);
    const bool cd_only = chip.group() != Group::Rs400 && (regs.mem_cntl & 3) == 1 && (regs.mem_cntl & 4) != 0;
    if (cd_only) {
      access.write(bw_reg::kMcIndIndex, (access.read(bw_reg::kMcIndIndex) & ~0x3Fu) | bw_reg::kMcReadCntlCd);
      regs.mc_read_cntl_cd = access.read(bw_reg::kMcIndData);
    }
    const BandwidthStatus s = compute_legacy_watermarks(chip, in, regs, &r.legacy);
    if (s != BandwidthStatus::Ok) [[unlikely]] return s;
    if (r.high) {
      const uint32_t old = access.read(bw_reg::kMcInitMiscLatTimer);
      access.write(bw_reg::kMcInitMiscLatTimer, (old & ~0xFF00u) | lat_bits);
    }
    if (in.crtc[0].enabled) {
      const uint32_t old = access.read(bw_reg::kGrphBufferCntl);
      access.write(bw_reg::kGrphBufferCntl, legacy_buffer_cntl(old, r.legacy.start_req[0], r.legacy.stop_req[0], r.legacy.crit[0]));
    }
    if (in.crtc[1].enabled) {
      const uint32_t old = access.read(bw_reg::kGrph2BufferCntl);
      access.write(bw_reg::kGrph2BufferCntl, legacy_buffer_cntl(old, r.legacy.start_req[1], r.legacy.stop_req[1], r.legacy.crit[1]));
      if (chip.group() == Group::Rs400) {
        access.write(bw_reg::kRs400Disp2ReqCntl1, 0x105DC1CCu);
        access.write(bw_reg::kRs400Disp2ReqCntl2, 0x2749D000u);
        access.write(bw_reg::kRs400DmifMemCntl1, 0x29CA71DCu);
        access.write(bw_reg::kRs400Disp1ReqCntl1, 0x28FBC3ACu);
      }
    }
    *out = r;
    return BandwidthStatus::Ok;
  }

  const bool rs600 = chip.group() == Group::Rs600, rs690 = chip.group() == Group::Rs690;
  const uint32_t preset = line_buffer_preset(in.crtc[0], in.crtc[1]);
  if (rs600) {
    r.lb_split = line_buffer_split(access.read(bw_reg::kDcLbMemorySplit), preset);
    access.write(bw_reg::kDcLbMemorySplit, r.lb_split);
    if (r.high) {
      const uint32_t d1 = access.read(bw_reg::kD1ModePriorityA) | bw_reg::kPriorityAlwaysOn;
      const uint32_t d2 = access.read(bw_reg::kD2ModePriorityA) | bw_reg::kPriorityAlwaysOn;
      access.write(bw_reg::kD1ModePriorityA, d1);
      access.write(bw_reg::kD1ModePriorityB, d1);
      access.write(bw_reg::kD2ModePriorityA, d2);
      access.write(bw_reg::kD2ModePriorityB, d2);
      r.priority_a[0] = r.priority_b[0] = d1, r.priority_a[1] = r.priority_b[1] = d2;
    }
    *out = r;
    return BandwidthStatus::Ok;
  }

  // RV515, the R520 group, RS690/RS740: every input check before the first write.
  if (in.sclk_10khz == 0 || in.sclk_10khz >= (1u << 20)) [[unlikely]] return BandwidthStatus::BadInputs;
  const uint32_t sclk = mhz(in.sclk_10khz);
  for (uint32_t i = 0; i < 2; ++i) {
    const BandwidthStatus s = avivo_watermark(in.crtc[i], sclk, rs690, in.sideport, in.igp, &r.avivo[i]);
    if (s != BandwidthStatus::Ok) [[unlikely]] return s;
  }
  // Both clock sets use the current engine clock on these chips, so the "low" (B) set equals the "high" (A) set.
  avivo_priority(r.avivo[0], r.avivo[1], sclk, rs690, r.high, &r.priority_a[0], &r.priority_a[1]);
  r.priority_b[0] = r.priority_a[0], r.priority_b[1] = r.priority_a[1];
  r.lb_max_req = rs690 ? (r.avivo[0].depth - 1) | (r.avivo[1].depth - 1) << 16 : r.avivo[0].depth | r.avivo[1].depth << 16;

  if (r.high && (chip.group() == Group::Rv515 || rs690)) {
    const uint32_t reg = rs690 ? bw_reg::kRs690McInitMiscLatTimer : bw_reg::kRv515McMiscLatTimer;
    access.mc_write(reg, (access.mc_read(reg) & ~0xFF00u) | lat_bits);
  }
  r.lb_split = line_buffer_split(access.read(bw_reg::kDcLbMemorySplit), preset);
  access.write(bw_reg::kDcLbMemorySplit, r.lb_split);
  if (rs690) access.write(bw_reg::kDcpControl, 0);
  access.write(bw_reg::kLbMaxReqOutstanding, r.lb_max_req);
  access.write(bw_reg::kD1ModePriorityA, r.priority_a[0]);
  access.write(bw_reg::kD1ModePriorityB, r.priority_b[0]);
  access.write(bw_reg::kD2ModePriorityA, r.priority_a[1]);
  access.write(bw_reg::kD2ModePriorityB, r.priority_b[1]);
  *out = r;
  return BandwidthStatus::Ok;
}

}  // namespace hardware::amd_r300
