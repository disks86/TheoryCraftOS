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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kNoReg = 0xFFFFFFFFu;
constexpr uint32_t pack(uint32_t high, uint32_t low) { return ((high - 1u) & 0xFFFFu) << 16 | ((low - 1u) & 0xFFFFu); }
constexpr uint32_t hi(uint32_t reg) { return (reg >> 16) + 1u; }
constexpr uint32_t lo(uint32_t reg) { return (reg & 0xFFFFu) + 1u; }
constexpr bool nova_lake_a(const DisplayInfo& info) { return info.platform == Platform::NovaLake && info.stepping.letter == 'A' && !info.stepping.future; }
}  // namespace

const char* timing_status_name(TimingStatus status) {
  switch (status) {
    case TimingStatus::Ok: return "ok";
    case TimingStatus::BadMode: return "mode timings out of range";
    case TimingStatus::NoInterlace: return "interlaced modes not supported";
    case TimingStatus::BadMultiplier: return "pixel multiplier not supported";
    case TimingStatus::BadFrameStartDelay: return "frame start delay out of range";
    case TimingStatus::NoSuchTranscoder: return "no such transcoder";
  }
  return "?";
}

const char* transcoder_status_name(TranscoderStatus status) {
  switch (status) {
    case TranscoderStatus::Ok: return "ok";
    case TranscoderStatus::NoSuchPipe: return "no such pipe";
    case TranscoderStatus::NoSuchTranscoder: return "no such transcoder";
    case TranscoderStatus::BadTiming: return "timings refused";
    case TranscoderStatus::PipeNotRunning: return "pipe scan-line counter did not start";
    case TranscoderStatus::PipeNotStopping: return "pipe scan-line counter did not stop";
    case TranscoderStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

const char* modeset_status_name(ModesetStatus status) {
  switch (status) {
    case ModesetStatus::Ok: return "ok";
    case ModesetStatus::PipeDmc: return "pipe DMC enable failed";
    case ModesetStatus::PrePll: return "port pre-PLL step failed";
    case ModesetStatus::Pll: return "PLL enable failed";
    case ModesetStatus::PortPreEnable: return "port pre-enable failed";
    case ModesetStatus::Dsc: return "DSC enable failed";
    case ModesetStatus::Joiner: return "joiner programming failed";
    case ModesetStatus::Pipe: return "pipe source programming failed";
    case ModesetStatus::Transcoder: return "transcoder programming failed";
    case ModesetStatus::PipeSetup: return "pipe setup failed";
    case ModesetStatus::PortEnable: return "port enable failed";
  }
  return "?";
}

uint32_t chicken_trans(const DisplayInfo& info, uint8_t transcoder) {
  if (!info.has_transcoder(transcoder)) [[unlikely]] return kNoReg;
  if (info.version >= 14) return trans_reg(0x604E0, transcoder);
  switch (transcoder) {
    case kTranscoderA: return 0x420C0;
    case kTranscoderB: return 0x420C4;
    case kTranscoderC: return 0x420C8;
    case kTranscoderEdp: return 0x420CC;
    case kTranscoderD: return 0x420D8;
    default: return kNoReg;   // DSI0/DSI1: not in the document
  }
}

// ------------------------------------------------------------------ timings

uint32_t effective_set_context_latency(const DisplayInfo& info, const TimingOptions& options) {
  if (info.version < 12) return 0;
  uint32_t scl = options.set_context_latency;
  const bool wa = (info.version == 13 || info.version == 14) && options.vrr_possible;   // Wa_14015401596
  const uint32_t minimum = info.version >= 30 || wa ? 1u : 0u;
  return scl < minimum ? minimum : scl;
}

TimingStatus encode_timings(const DisplayInfo& info, uint8_t transcoder, const ModeTiming& m, const TimingOptions& options, TimingRegisters* out) {
  if (!info.has_transcoder(transcoder)) [[unlikely]] return TimingStatus::NoSuchTranscoder;
  const uint32_t hblank_start = m.hblank_start ? m.hblank_start : m.hdisplay;
  const uint32_t hblank_end = m.hblank_end ? m.hblank_end : m.htotal;
  const uint32_t vblank_start = m.vblank_start ? m.vblank_start : m.vdisplay;
  const uint32_t vblank_end = m.vblank_end ? m.vblank_end : m.vtotal;
  // Sizes: non-zero, ordered inside the total, every value (minus one) within 16 bits.
  const bool h_ok = m.hdisplay > 0 && m.hdisplay < m.htotal && hblank_start >= m.hdisplay && hblank_start < hblank_end &&
                    hblank_end <= m.htotal && m.hsync_start >= m.hdisplay && m.hsync_start < m.hsync_end && m.hsync_end <= m.htotal;
  const bool v_ok = m.vdisplay > 0 && m.vdisplay < m.vtotal && vblank_start >= m.vdisplay && vblank_start < vblank_end &&
                    vblank_end <= m.vtotal && m.vsync_start >= m.vdisplay && m.vsync_start < m.vsync_end && m.vsync_end <= m.vtotal;
  if (!h_ok || !v_ok || m.htotal > 0x10000u || m.vtotal > 0x10000u) [[unlikely]] return TimingStatus::BadMode;
  if (m.interlace && info.version >= 35) [[unlikely]] return TimingStatus::NoInterlace;
  if (m.interlace && m.vtotal < 3) [[unlikely]] return TimingStatus::BadMode;
  if (m.pixel_multiplier == 0 || m.pixel_multiplier > 16 || (transcoder == kTranscoderEdp && m.pixel_multiplier != 1)) [[unlikely]]
    return TimingStatus::BadMultiplier;
  if (info.version < 12 && (options.frame_start_delay < 1 || options.frame_start_delay > 4)) [[unlikely]] return TimingStatus::BadFrameStartDelay;

  TimingRegisters r;
  const uint32_t scl = effective_set_context_latency(info, options);
  // Interlaced: one more off vtotal and vblank end.
  const uint32_t interlace_extra = m.interlace ? 1u : 0u;
  uint32_t vtotal_reg = m.vtotal - interlace_extra;
  const uint32_t vblank_end_reg = vblank_end - interlace_extra;
  uint32_t vblank_start_reg = vblank_start;
  if (info.version == 12) vblank_start_reg = vblank_start + scl;   // the delayed vblank
  if (info.version >= 13) vblank_start_reg = 1;                    // the hardware derives it from SCL
  if (info.version == 12 && vblank_start_reg > vblank_end_reg) [[unlikely]] return TimingStatus::BadMode;
  if (nova_lake_a(info)) vtotal_reg = 1;                           // the real total comes from the VRR registers

  r.htotal = pack(m.htotal, m.hdisplay);
  r.hblank = pack(hblank_end, hblank_start);
  r.hsync = pack(m.hsync_end, m.hsync_start);
  r.vtotal = pack(vtotal_reg, m.vdisplay);
  r.vblank = pack(vblank_end_reg, vblank_start_reg);
  r.vsync = pack(m.vsync_end, m.vsync_start);
  if (info.version < 35) {
    r.write_vsyncshift = true;
    if (m.interlace) {
      int32_t shift = int32_t(m.hsync_start) - int32_t(m.htotal / 2);
      shift += shift < 0 ? int32_t(m.htotal) : 0;
      r.vsyncshift = uint32_t(shift);
      r.transconf_interlace = kTransconfInterlaced;
    }
  }
  r.write_mult = transcoder != kTranscoderEdp;
  r.mult = uint32_t(m.pixel_multiplier) - 1u;
  r.write_scl = info.version >= 13;   // version 12 has no register: the SCL is folded into the vblank start
  r.set_context_latency = scl;
  if (info.version >= 30) {
    r.write_min_hblank = true;
    r.min_hblank = options.min_hblank_symbols;
  }
  if (info.version < 12) {
    r.write_frame_start_delay = true;
    r.frame_start_delay_field = options.frame_start_delay - 1u;
  }
  *out = r;
  return TimingStatus::Ok;
}

ModeTiming decode_timings(const DisplayInfo& info, const TimingRegisters& r) {
  ModeTiming m;
  m.htotal = hi(r.htotal);
  m.hdisplay = lo(r.htotal);
  m.hblank_end = hi(r.hblank);
  m.hblank_start = lo(r.hblank);
  m.hsync_end = hi(r.hsync);
  m.hsync_start = lo(r.hsync);
  m.vdisplay = lo(r.vtotal);
  m.interlace = info.version < 35 && (r.transconf_interlace & kTransconfInterlaceMask) == kTransconfInterlaced;
  const uint32_t extra = m.interlace ? 1u : 0u;
  m.vtotal = hi(r.vtotal) + extra;
  m.vblank_end = hi(r.vblank) + extra;
  m.vblank_start = lo(r.vblank);
  if (info.version == 12) m.vblank_start = m.vblank_start > r.set_context_latency ? m.vblank_start - r.set_context_latency : m.vblank_start;
  if (info.version >= 13) m.vblank_start = m.vdisplay;
  m.vsync_end = hi(r.vsync);
  m.vsync_start = lo(r.vsync);
  m.pixel_multiplier = uint8_t(r.write_mult ? (r.mult & 0xFu) + 1u : 1u);
  return m;
}

// ------------------------------------------------------------------ PIPE_MISC

bool pipe_misc(const DisplayInfo& info, const PipeMiscRequest& q, uint32_t* value) {
  uint32_t v = 0;
  switch (q.pipe_bpp) {
    case 18: v |= 2u << 5; break;
    case 24: break;
    case 30: v |= 1u << 5; break;
    case 36:
      if (info.version < 13) [[unlikely]] return false;   // the 12 bpc code exists from version 13 only
      v |= 4u << 5;
      break;
    default: [[unlikely]] return false;
  }
  if (q.dither) v |= 1u << 4;   // type 0: spatial
  if (q.format != PipeColorFormat::Rgb) v |= 1u << 11;
  if (q.format == PipeColorFormat::Ycbcr420) {
    v |= 1u << 27;
    if (info.version < 30) v |= 1u << 26;   // full blend
  }
  if (info.version >= 11 && q.hdr_planes_only) v |= 1u << 23;
  if (info.version >= 12) v |= 1u << 8;     // pixel rounding truncation
  *value = v;
  return true;
}

// ------------------------------------------------------------------ DP M/N

uint32_t dp_bw_overhead_ppm(bool ssc, bool fec, bool uhbr, uint32_t extra_ppm) {
  uint64_t ppm = extra_ppm;
  if (ssc) ppm = (ppm * 1005u + 999u) / 1000u;           // 0.5 %
  if (fec && !uhbr) ppm = (ppm * 1024u + 999u) / 1000u;  // 2.4 % (DisplayPort FEC parity on 8b/10b)
  return ppm > 0xFFFFFFFFull ? 0xFFFFFFFFu : uint32_t(ppm);
}

namespace {
// Halve both until each fits in 24 bits.
void reduce(uint64_t* m, uint64_t* n) {
  while (*m > kMnMask || *n > kMnMask) {
    *m >>= 1;
    *n >>= 1;
  }
}
}  // namespace

bool compute_dp_m_n(uint32_t pixel_khz, uint32_t link_bpp_x16, uint32_t overhead_ppm, uint32_t port_clock, uint8_t lanes, bool uhbr, DpMn* out) {
  if (pixel_khz == 0 || link_bpp_x16 == 0 || overhead_ppm == 0 || port_clock == 0 || lanes == 0 || lanes > 4) [[unlikely]] return false;
  // The stream's data rate in kB/s: pixel clock x bpp / 8 x overhead (rounded up). pixel_khz x bpp_x16 < 2^42, x ppm < 2^64.
  const uint64_t stream = uint64_t(pixel_khz) * link_bpp_x16;
  if (stream > ~uint64_t{0} / overhead_ppm) [[unlikely]] return false;
  const uint64_t data_rate = (stream * overhead_ppm + (16ull * 8ull * 1'000'000ull - 1)) / (16ull * 8ull * 1'000'000ull);
  // What the link carries in kB/s: link rate (port_clock x 10 kbps) x lanes x coding efficiency / 8.
  const uint64_t link_rate = uhbr ? uint64_t(port_clock) * lanes * 160u / 132u : uint64_t(port_clock) * lanes;
  if (data_rate == 0 || data_rate > link_rate) [[unlikely]] return false;
  uint64_t data_n = 0x8000000u;
  uint64_t data_m = data_rate * data_n / link_rate;   // < 2^32 x 2^27
  reduce(&data_m, &data_n);
  const uint64_t symbol = link_symbol_clock_khz(port_clock, uhbr);
  uint64_t link_n = 0x80000u;
  uint64_t link_m = uint64_t(pixel_khz) * link_n / symbol;
  reduce(&link_m, &link_n);
  out->tu = 64;
  out->data_m = uint32_t(data_m);
  out->data_n = uint32_t(data_n);
  out->link_m = uint32_t(link_m);
  out->link_n = uint32_t(link_n);
  return true;
}

// ------------------------------------------------------------------ joiners

uint32_t max_pipe_width(const DisplayInfo& info) { return info.version >= 30 ? 6144u : 5120u; }

uint32_t max_pipe_dotclock_khz(const DisplayInfo& info, uint32_t max_cdclk_khz, bool dsc) {
  const uint32_t ppc = info.version >= 10 ? 2u : 1u;
  uint64_t limit = uint64_t(ppc) * max_cdclk_khz;
  if (info.version >= 30 && !dsc) {
    const uint64_t cap = info.version == 30 && info.release == 2 ? 937'500u : 1'350'000u;
    limit = limit < cap ? limit : cap;
  }
  return limit > 0xFFFFFFFFull ? 0xFFFFFFFFu : uint32_t(limit);
}

JoinerPlan plan_joiner(const DisplayInfo& info, const JoinerRequest& q) {
  JoinerPlan plan;
  if (!info.has_pipe(q.pipe) || q.hdisplay == 0 || q.clock_khz == 0) [[unlikely]] return plan;
  const uint32_t width = max_pipe_width(info);
  const uint32_t clock = max_pipe_dotclock_khz(info, q.max_cdclk_khz, q.dsc);
  auto fits = [&](uint32_t pipes) { return q.hdisplay <= width * pipes && uint64_t(q.clock_khz) <= uint64_t(clock) * pipes; };
  if (fits(1)) {
    plan.pipes = 1;
    return plan;
  }
  // Joining is possible at all?
  const bool wildcat = info.version == 30 && info.release == 2;
  const bool joinable = info.version >= 11 && !wildcat && !q.edp_mso && (!q.edp || q.vbt_allows_joiner) &&
                        !(info.version == 11 && q.port == kPortA) && (q.dsc || info.version >= 13);
  if (!joinable) [[unlikely]] return plan;
  auto consecutive = [&](uint32_t pipes) {
    for (uint32_t i = 0; i < pipes; ++i)
      if (!info.has_pipe(q.pipe + i)) return false;
    return true;
  };
  uint8_t pipes = 0;
  if (fits(2) && consecutive(2)) {
    pipes = 2;
  } else if (info.version == 14 && info.discrete && q.dsc && fits(4) && consecutive(4) && (q.pipe & 3u) == 0) {
    pipes = 4;   // the ultra joiner: Battlemage, always compressed
  }
  if (pipes == 0) [[unlikely]] return plan;
  plan.pipes = pipes;
  plan.ultra = pipes == 4;
  plan.uncompressed = !q.dsc;
  for (uint32_t i = 0; i < pipes; ++i) {
    uint32_t v = 0;
    if (plan.uncompressed) {
      v = i == 0 ? 1u << 21 : 1u << 20;   // uncompressed joiner primary / secondary
    } else {
      v = 1u << 29;                       // big joiner
      if (i == 0 || (plan.ultra && i == 2)) v |= 1u << 28;   // primary of each big-joined pair
      if (plan.ultra) v |= 1u << 23 | (i == 0 ? 1u << 22 : 0u);
    }
    plan.dss_ctl1[i] = v;
  }
  return plan;
}

// ------------------------------------------------------------------ the transcoder

TranscoderStatus IntelDisplaySklTranscoder::write_pipe(uint8_t pipe, uint32_t src_width, uint32_t src_height, uint32_t misc) {
  if (!info_.has_pipe(pipe)) [[unlikely]] return TranscoderStatus::NoSuchPipe;
  if (src_width == 0 || src_height == 0 || src_width > 0x10000u || src_height > 0x10000u) [[unlikely]] return TranscoderStatus::BadTiming;
  r_.write32(trans_reg(treg::kPipeSrc, pipe), pipe_src(src_width, src_height));
  r_.write32(treg::kPipeMisc + treg::kPipeStride * pipe, misc);
  return TranscoderStatus::Ok;
}

void IntelDisplaySklTranscoder::write_m_n(uint8_t transcoder, const DpMn& mn, bool second) {
  const uint32_t m = second ? treg::kDataM2 : treg::kDataM1;
  r_.write32(trans_reg(m, transcoder), mn.data_m_reg());
  r_.write32(trans_reg(m + 4, transcoder), mn.data_n & kMnMask);
  r_.write32(trans_reg(m + 0x10, transcoder), mn.link_m & kMnMask);
  r_.write32(trans_reg(m + 0x14, transcoder), mn.link_n & kMnMask);   // LINK_N last: it arms the update
}

DpMn IntelDisplaySklTranscoder::read_m_n(uint8_t transcoder, bool second) {
  const uint32_t m = second ? treg::kDataM2 : treg::kDataM1;
  DpMn mn;
  const uint32_t dm = r_.read32(trans_reg(m, transcoder));
  mn.tu = ((dm >> 25) & 0x3Fu) + 1u;
  mn.data_m = dm & kMnMask;
  mn.data_n = r_.read32(trans_reg(m + 4, transcoder)) & kMnMask;
  mn.link_m = r_.read32(trans_reg(m + 0x10, transcoder)) & kMnMask;
  mn.link_n = r_.read32(trans_reg(m + 0x14, transcoder)) & kMnMask;
  return mn;
}

TranscoderStatus IntelDisplaySklTranscoder::write_transcoder(uint8_t transcoder, const ModeTiming& mode, const TimingOptions& options, const DpMn* m_n,
                                                             const DpMn* m_n2) {
  if (!info_.has_transcoder(transcoder)) [[unlikely]] return TranscoderStatus::NoSuchTranscoder;
  TimingRegisters t;
  timing_status_ = encode_timings(info_, transcoder, mode, options, &t);
  if (timing_status_ != TimingStatus::Ok) [[unlikely]] return TranscoderStatus::BadTiming;
  if (m_n) write_m_n(transcoder, *m_n, false);
  if (m_n2) write_m_n(transcoder, *m_n2, true);
  if (t.write_scl) r_.write32(trans_reg(treg::kSetContextLatency, transcoder), t.set_context_latency);
  r_.write32(trans_reg(treg::kHtotal, transcoder), t.htotal);
  r_.write32(trans_reg(treg::kHblank, transcoder), t.hblank);
  r_.write32(trans_reg(treg::kHsync, transcoder), t.hsync);
  r_.write32(trans_reg(treg::kVtotal, transcoder), t.vtotal);
  r_.write32(trans_reg(treg::kVblank, transcoder), t.vblank);
  r_.write32(trans_reg(treg::kVsync, transcoder), t.vsync);
  if (t.write_vsyncshift) r_.write32(trans_reg(treg::kVsyncShift, transcoder), t.vsyncshift);
  if (t.write_min_hblank) r_.write32(trans_reg(treg::kMinHblank, transcoder), t.min_hblank);
  if (t.write_mult) r_.write32(trans_reg(treg::kMult, transcoder), t.mult);
  if (t.write_frame_start_delay) {
    const uint32_t chicken = chicken_trans(info_, transcoder);
    if (chicken != kNoReg) r_.update32(chicken, kChickenFrameStartDelayMask, t.frame_start_delay_field << 27);
  }
  // TRANSCONF: the interlace mode, enable later.
  const uint32_t conf = trans_reg(treg::kTransconf, transcoder);
  r_.update32(conf, kTransconfEnable | kTransconfInterlaceMask, t.transconf_interlace);
  return TranscoderStatus::Ok;
}

bool IntelDisplaySklTranscoder::wait_dsl(uint8_t pipe, bool moving) {
  const uint32_t dsl = treg::kPipeDsl + treg::kPipeStride * pipe;
  uint32_t last = r_.read32(dsl) & kPipeDslLineMask;
  return driver::IRegisterSpace::poll(time_, kPipeDslTimeoutUs, kPipeDslPollUs, [&] {
    time_.delay_us(5);   // a line takes at least a few microseconds: compare two reads apart
    const uint32_t now = r_.read32(dsl) & kPipeDslLineMask;
    const bool moved = now != last;
    last = now;
    return moved == moving;
  });
}

TranscoderStatus IntelDisplaySklTranscoder::enable(uint8_t pipe, uint8_t transcoder, const TranscoderEnable& e) {
  if (!info_.has_pipe(pipe)) [[unlikely]] return TranscoderStatus::NoSuchPipe;
  if (!info_.has_transcoder(transcoder)) [[unlikely]] return TranscoderStatus::NoSuchTranscoder;
  const uint32_t chicken = chicken_trans(info_, transcoder);
  if (chicken != kNoReg && info_.version >= 14) {
    uint32_t set = 0;
    if (info_.version == 14) set |= kChickenFecBsJitter;
    r_.update32(chicken, kChickenDscInsertSfAtEol | kChickenFecBsJitter, set);
  }
  if (info_.platform == Platform::AlderLakeP) r_.set_bits32(treg::kPipeArbCtl + treg::kPipeStride * pipe, kPipeArbUseProgSlots);   // Wa_22012358565
  r_.write32(trans_reg(treg::kDdiFuncCtl, transcoder), e.ddi_func_ctl | kTransDdiFuncEnable);
  const uint32_t conf = trans_reg(treg::kTransconf, transcoder);
  const uint32_t scaling = info_.version >= 13 && e.dsc ? kTransconfPixelCountX4 : 0u;   // Wa_1409098942
  const uint32_t old = r_.update32(conf, kTransconfEnable | kTransconfPixelCountScalingMask, kTransconfEnable | scaling);
  if (old == kAllOnes) [[unlikely]] return TranscoderStatus::DeviceNotAnswering;
  if (!wait_dsl(pipe, true)) [[unlikely]] return TranscoderStatus::PipeNotRunning;
  return TranscoderStatus::Ok;
}

TranscoderStatus IntelDisplaySklTranscoder::disable(uint8_t pipe, uint8_t transcoder) {
  if (!info_.has_pipe(pipe)) [[unlikely]] return TranscoderStatus::NoSuchPipe;
  if (!info_.has_transcoder(transcoder)) [[unlikely]] return TranscoderStatus::NoSuchTranscoder;
  const uint32_t conf = trans_reg(treg::kTransconf, transcoder);
  const uint32_t old = r_.update32(conf, kTransconfEnable | kTransconfPixelCountScalingMask, 0);
  if (old == kAllOnes) [[unlikely]] return TranscoderStatus::DeviceNotAnswering;
  const bool stopped = wait_dsl(pipe, false);
  r_.write32(trans_reg(treg::kDdiFuncCtl, transcoder), 0);
  const uint32_t chicken = chicken_trans(info_, transcoder);
  if (info_.version >= 12 && chicken != kNoReg) r_.clear_bits32(chicken, kChickenFecStall);
  if (!stopped) [[unlikely]] return TranscoderStatus::PipeNotStopping;
  return TranscoderStatus::Ok;
}

TranscoderStatus IntelDisplaySklTranscoder::read_timings(uint8_t transcoder, TimingRegisters* out) {
  if (!info_.has_transcoder(transcoder)) [[unlikely]] return TranscoderStatus::NoSuchTranscoder;
  TimingRegisters t;
  t.htotal = r_.read32(trans_reg(treg::kHtotal, transcoder));
  if (t.htotal == kAllOnes) [[unlikely]] return TranscoderStatus::DeviceNotAnswering;
  t.hblank = r_.read32(trans_reg(treg::kHblank, transcoder));
  t.hsync = r_.read32(trans_reg(treg::kHsync, transcoder));
  t.vtotal = r_.read32(trans_reg(treg::kVtotal, transcoder));
  t.vblank = r_.read32(trans_reg(treg::kVblank, transcoder));
  t.vsync = r_.read32(trans_reg(treg::kVsync, transcoder));
  t.write_vsyncshift = info_.version < 35;
  if (t.write_vsyncshift) t.vsyncshift = r_.read32(trans_reg(treg::kVsyncShift, transcoder));
  t.write_mult = transcoder != kTranscoderEdp;
  if (t.write_mult) t.mult = r_.read32(trans_reg(treg::kMult, transcoder));
  t.write_scl = info_.version >= 13;
  if (t.write_scl) t.set_context_latency = r_.read32(trans_reg(treg::kSetContextLatency, transcoder)) & 0xFFFFu;
  t.write_min_hblank = info_.version >= 30;
  if (t.write_min_hblank) t.min_hblank = r_.read32(trans_reg(treg::kMinHblank, transcoder));
  if (info_.version < 12) {
    const uint32_t chicken = chicken_trans(info_, transcoder);
    t.write_frame_start_delay = true;
    t.frame_start_delay_field = chicken != kNoReg ? (r_.read32(chicken) & kChickenFrameStartDelayMask) >> 27 : 0u;
  }
  t.transconf_interlace = info_.version < 35 ? r_.read32(trans_reg(treg::kTransconf, transcoder)) & kTransconfInterlaceMask : 0u;
  *out = t;
  return TranscoderStatus::Ok;
}

bool IntelDisplaySklTranscoder::enabled(uint8_t transcoder) {
  if (!info_.has_transcoder(transcoder)) [[unlikely]] return false;
  const uint32_t conf = r_.read32(trans_reg(treg::kTransconf, transcoder));
  return conf != kAllOnes && (conf & kTransconfEnable);
}

TranscoderStatus IntelDisplaySklTranscoder::write_joiner(uint8_t pipe, const JoinerPlan& plan) {
  if (plan.pipes <= 1) return TranscoderStatus::Ok;
  for (uint32_t i = 0; i < plan.pipes; ++i)
    if (!info_.has_pipe(pipe + i)) [[unlikely]] return TranscoderStatus::NoSuchPipe;
  constexpr uint32_t kJoinerBits = 1u << 29 | 1u << 28 | 1u << 23 | 1u << 22 | 1u << 21 | 1u << 20;
  for (uint32_t i = 0; i < plan.pipes; ++i) r_.update32(treg::kDssCtl1 + treg::kDssStride * (pipe + i), kJoinerBits, plan.dss_ctl1[i]);
  return TranscoderStatus::Ok;
}

void IntelDisplaySklTranscoder::clear_joiner(uint8_t pipe, const JoinerPlan& plan) {
  if (plan.pipes <= 1) return;
  for (uint32_t i = 0; i < plan.pipes; ++i) {
    if (!info_.has_pipe(pipe + i)) [[unlikely]] continue;
    r_.write32(treg::kDssCtl1 + treg::kDssStride * (pipe + i), 0);
    r_.write32(treg::kDssCtl2 + treg::kDssStride * (pipe + i), 0);
  }
}

// ------------------------------------------------------------------ the mode-set order

namespace {
enum Done : uint32_t {
  kDoneDmc = 1u << 0, kDonePrePll = 1u << 1, kDonePll = 1u << 2, kDonePreEnable = 1u << 3, kDoneDsc = 1u << 4, kDoneJoiner = 1u << 5,
  kDonePipeSetup = 1u << 6,
};
}  // namespace

void IntelDisplaySklModeset::undo(const ModesetConfig& c, uint32_t done) {
  const uint8_t pipes = c.joiner.pipes ? c.joiner.pipes : 1;
  if (done & kDonePipeSetup)
    for (uint32_t i = pipes; i-- > 0;) steps_.pipe_teardown(uint8_t(c.pipe + i));
  if (done & kDoneJoiner) t_.clear_joiner(c.pipe, c.joiner);
  if (done & kDoneDsc) steps_.dsc_disable();
  if (done & kDonePreEnable) steps_.port_post_disable();
  if (done & kDonePll) steps_.pll_disable();
  if (done & kDonePrePll) steps_.port_post_pll_disable();
  if (done & kDoneDmc)
    for (uint32_t i = pipes; i-- > 0;) steps_.pipe_dmc_disable(uint8_t(c.pipe + i));
}

ModesetStatus IntelDisplaySklModeset::enable(const ModesetConfig& c) {
  const uint8_t pipes = c.joiner.pipes ? c.joiner.pipes : 1;
  uint32_t done = 0;
  // Step 1: the pipe DMC of every pipe of the set.
  for (uint32_t i = 0; i < pipes; ++i) {
    if (!steps_.pipe_dmc_enable(uint8_t(c.pipe + i))) [[unlikely]] {
      for (uint32_t k = i; k-- > 0;) steps_.pipe_dmc_disable(uint8_t(c.pipe + k));
      return ModesetStatus::PipeDmc;
    }
  }
  done |= kDoneDmc;
  // Step 2.
  if (!steps_.port_pre_pll()) [[unlikely]] {
    undo(c, done);
    return ModesetStatus::PrePll;
  }
  done |= kDonePrePll;
  if (!steps_.pll_enable()) [[unlikely]] {
    undo(c, done);
    return ModesetStatus::Pll;
  }
  done |= kDonePll;
  if (!steps_.port_pre_enable()) [[unlikely]] {
    undo(c, done);
    return ModesetStatus::PortPreEnable;
  }
  done |= kDonePreEnable;
  // Step 3: DSC, the joiner, PIPESRC and PIPE_MISC per pipe.
  if (!steps_.dsc_enable()) [[unlikely]] {
    undo(c, done);
    return ModesetStatus::Dsc;
  }
  done |= kDoneDsc;
  if (t_.write_joiner(c.pipe, c.joiner) != TranscoderStatus::Ok) [[unlikely]] {
    undo(c, done);
    return ModesetStatus::Joiner;
  }
  done |= kDoneJoiner;
  for (uint32_t i = 0; i < pipes; ++i) {
    if (t_.write_pipe(uint8_t(c.pipe + i), c.src_width, c.src_height, c.pipe_misc) != TranscoderStatus::Ok) [[unlikely]] {
      undo(c, done);
      return ModesetStatus::Pipe;
    }
  }
  // Step 4: the transcoder belongs to the primary pipe.
  if (t_.write_transcoder(c.transcoder, c.transcoder_timing(), c.options, c.dp ? &c.m_n : nullptr, c.dp && c.has_m_n2 ? &c.m_n2 : nullptr) != TranscoderStatus::Ok)
      [[unlikely]] {
    undo(c, done);
    return ModesetStatus::Transcoder;
  }
  // Step 5 per pipe.
  for (uint32_t i = 0; i < pipes; ++i) {
    if (!steps_.pipe_setup(uint8_t(c.pipe + i))) [[unlikely]] {
      for (uint32_t k = i; k-- > 0;) steps_.pipe_teardown(uint8_t(c.pipe + k));
      undo(c, done);
      return ModesetStatus::PipeSetup;
    }
  }
  done |= kDonePipeSetup;
  // Step 6: the port enables TRANS_DDI_FUNC_CTL and TRANSCONF (IntelDisplaySklTranscoder::enable). Step 7, the planes, follows.
  if (!steps_.port_enable()) [[unlikely]] {
    undo(c, done);
    return ModesetStatus::PortEnable;
  }
  return ModesetStatus::Ok;
}

void IntelDisplaySklModeset::disable(const ModesetConfig& c) {
  const uint8_t pipes = c.joiner.pipes ? c.joiner.pipes : 1;
  for (uint32_t i = pipes; i-- > 0;) steps_.planes_disable(uint8_t(c.pipe + i));
  steps_.port_disable();
  undo(c, kDoneDmc | kDonePrePll | kDonePll | kDonePreEnable | kDoneDsc | kDoneJoiner | kDonePipeSetup);
}

}  // namespace hardware::intel_display_skl
