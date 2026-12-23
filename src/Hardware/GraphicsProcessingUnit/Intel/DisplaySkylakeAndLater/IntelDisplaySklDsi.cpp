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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t ceil_div(uint64_t a, uint64_t b) { return uint32_t((a + b - 1) / b); }
constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint64_t k100Us = 100;   // the VBT panel delays are in 100 µs units

bool is_read_request(uint8_t dt) {
  return dt == dsidt::kGenericRead0 || dt == dsidt::kGenericRead1 || dt == dsidt::kGenericRead2 || dt == dsidt::kDcsRead;
}
}  // namespace

const char* dsi_status_name(DsiStatus status) {
  switch (status) {
    case DsiStatus::Ok: return "ok";
    case DsiStatus::NotSupported: return "DSI not supported here";
    case DsiStatus::BadConfig: return "bad DSI configuration";
    case DsiStatus::BadMode: return "mode not possible on DSI";
    case DsiStatus::CreditTimeout: return "no command credit";
    case DsiStatus::TooLong: return "packet too long";
    case DsiStatus::NoResponse: return "no response from the panel";
    case DsiStatus::BadResponse: return "bad response from the panel";
    case DsiStatus::BufferNotIdle: return "DDI buffer idle state did not follow";
    case DsiStatus::LinkNotReady: return "DSI link not ready";
    case DsiStatus::TranscoderTimeout: return "transcoder state did not follow";
    case DsiStatus::UlpsTimeout: return "ULPS not entered";
    case DsiStatus::SequenceFailed: return "MIPI sequence failed";
    case DsiStatus::HookFailed: return "a step of another layer failed";
    case DsiStatus::DeviceNotAnswering: return "device not answering";
    case DsiStatus::PllNotLocked: return "DSI PLL did not lock";
    case DsiStatus::PortNotReady: return "MIPI port did not become ready";
    case DsiStatus::FifoTimeout: return "MIPI FIFO time-out";
  }
  return "?";
}

bool dsidt::is_long(uint8_t dt) {
  // The long packet types of the MIPI DSI specification: null, blanking, generic and DCS long writes, PPS, compressed and the packed
  // pixel streams.
  constexpr uint8_t kLong[] = {0x09, 0x19, 0x29, 0x39, 0x0A, 0x0B, 0x0C, 0x1C, 0x2C, 0x0D, 0x1D, 0x3D, 0x0E, 0x1E, 0x2E, 0x3E};
  bool found = false;
  for (const uint8_t t : kLong) found |= t == dt;
  return found;
}

// ------------------------------------------------------------------ computed values
DsiStatus dsi_clocks(const DisplayInfo& info, const VbtMipiConfig& config, uint32_t pixel_clock_khz, uint32_t bpp_x16, DsiClocks* out) {
  if (info.version < 11) [[unlikely]] return DsiStatus::NotSupported;
  const uint32_t lanes = config.lane_count;
  if (lanes == 0 || lanes > 4 || bpp_x16 == 0 || pixel_clock_khz == 0) [[unlikely]] return DsiStatus::BadConfig;
  DsiClocks c;
  // AFE per lane = pixel clock x bpp / lanes, to the nearest kHz.
  const uint64_t denominator = 16ull * lanes;
  c.afe_khz = uint32_t((uint64_t(pixel_clock_khz) * bpp_x16 + denominator / 2) / denominator);
  c.port_clock_khz = c.afe_khz / 5;
  constexpr uint32_t kTlpx[3] = {50, 100, 200};
  if (config.escape_clock_divider > 2) [[unlikely]] return DsiStatus::BadConfig;
  c.tlpx_ns = kTlpx[config.escape_clock_divider];
  constexpr uint32_t kMaxEscKhz = 20000;
  c.adl = info.platform == Platform::AlderLakeS || info.platform == Platform::AlderLakeP;
  if (c.adl) {
    const uint32_t word = ceil_div(c.afe_khz, 8ull * kMaxEscKhz);
    const uint32_t odd = word | 1u;   // the odd value at or above
    const uint32_t act = odd < 3 ? 3 : odd;
    c.esc_div = act * 8;
    c.adl_phy_div = (act - 1) / 2;
  } else {
    c.esc_div = ceil_div(c.afe_khz, kMaxEscKhz);
  }
  if (c.esc_div == 0 || c.esc_div > 0x1FF || c.adl_phy_div > 0xFF) [[unlikely]] return DsiStatus::BadConfig;
  *out = c;
  return DsiStatus::Ok;
}

DsiDphy dsi_dphy(const DisplayInfo& info, const VbtMipiConfig& config, const DsiClocks& clocks) {
  const uint32_t tlpx = clocks.tlpx_ns ? clocks.tlpx_ns : 50;
  auto esc = [&](uint32_t ns) { return ceil_div(ns, tlpx); };
  auto minus = [](uint32_t a, uint32_t b) { return a > b ? a - b : 0u; };
  DsiDphy d;
  d.clk_prepare = min_u32(esc(uint32_t(config.tclk_prepare) * 4), 7);
  d.clk_zero = min_u32(esc(minus(config.tclk_prepare_clkzero, config.tclk_prepare)), 15);
  d.clk_pre = min_u32(esc(config.tclk_pre), 3);
  d.hs_prepare = min_u32(esc(uint32_t(config.ths_prepare) * 4), 7);
  d.hs_zero = min_u32(esc(minus(config.ths_prepare_hszero, config.ths_prepare)), 15);
  d.hs_exit = min_u32(esc(config.ths_exit), 7);
  d.clk_word = dsireg::kClkPrepareOverride | d.clk_prepare << 28 | dsireg::kClkZeroOverride | d.clk_zero << 20 | dsireg::kClkPreOverride |
               d.clk_pre << 16;
  d.data_word = dsireg::kHsPrepareOverride | d.hs_prepare << 24 | dsireg::kHsZeroOverride | d.hs_zero << 16 | dsireg::kHsExitOverride |
                d.hs_exit;
  d.write_ta = info.version == 11 && clocks.afe_khz <= 800000;
  d.ta_word = dsireg::kTaSureOverride;   // TA-sure 0
  return d;
}

DsiTimeouts dsi_timeouts(const VbtMipiConfig& config, const DsiClocks& clocks) {
  DsiTimeouts t;
  const uint64_t divisor = uint64_t(clocks.tlpx_ns) * clocks.afe_khz * 1000ull;
  auto convert = [&](uint32_t value) -> uint32_t {
    if (divisor == 0) return 0;
    const uint64_t v = (uint64_t(value) * 8'000'000ull + divisor - 1) / divisor;
    return v > 0xFFFF ? 0xFFFFu : uint32_t(v);
  };
  t.hs_tx = convert(config.hs_tx_timeout);
  t.lp_rx = convert(config.lp_rx_timeout);
  t.turn_around = convert(config.turn_around_timeout);
  return t;
}

uint32_t dsi_func_conf(const DisplayInfo& info, const VbtMipiConfig& config, const DsiClocks& clocks, bool dsc) {
  using namespace dsireg;
  uint32_t v = 0;
  v |= config.eot_disabled ? kEotpDisabled : 0u;
  v |= clocks.afe_khz >= 1'500'000 ? kCalibrationInitialOnly : 0u;
  v |= (config.clock_stop ? kClockEnterLpAfterData : kClockHsContinuous) << kClockModeShift;
  v |= info.version >= 12 && config.lp_clock_during_lpm ? kLpClockDuringLpm : 0u;
  v |= config.bgr ? kBgr : 0u;   // pixel buffer threshold 1/4 and virtual channel 0 are zero fields
  uint32_t format = kPixRgb888;
  switch (config.pixel_format) {
    case DsiPixelFormat::Rgb565: format = kPixRgb565; break;
    case DsiPixelFormat::Rgb666: format = kPixRgb666Packed; break;
    case DsiPixelFormat::Rgb666Loose: format = kPixRgb666Loose; break;
    default: break;
  }
  v |= (dsc ? kPixCompressed : format) << kPixFmtShift;
  if (config.command_mode) {
    v |= kOpCmdTeGate << kOpModeShift | kTeSourceGpio;
  } else {
    v |= (config.video_mode == DsiVideoMode::NonBurstSyncPulse ? kOpVideoSyncPulse : kOpVideoSyncEvent) << kOpModeShift;
    v |= info.version >= 12 && config.blanking_during_bllp ? kBlankingPackets : 0u;
  }
  return v;
}

DsiStatus dsi_timings(const DisplayInfo& info, const VbtMipiConfig& config, const ModeTiming& mode, uint32_t bpp, uint32_t dsc_bpp_x16,
                      DsiTimingRegs* out) {
  uint32_t hactive = mode.hdisplay, htotal = mode.htotal, hss = mode.hsync_start, hse = mode.hsync_end;
  uint32_t vactive = mode.vdisplay, vtotal = mode.vtotal;
  if (hactive == 0 || vactive == 0 || htotal <= hactive || vtotal <= vactive || bpp == 0 || mode.clock_khz == 0) [[unlikely]]
    return DsiStatus::BadMode;
  if (hss < hactive || hse < hss || hse > htotal || mode.vsync_start < vactive || mode.vsync_end < mode.vsync_start ||
      mode.vsync_end > vtotal) [[unlikely]]
    return DsiStatus::BadMode;
  DsiTimingRegs t;
  t.video = !config.command_mode;
  // Per link for dual link; the front/back overlap belongs to each half's active area.
  if (config.dual_link != 0) {
    hactive /= 2, htotal /= 2, hss /= 2, hse /= 2;
    if (config.dual_link == 1) hactive += config.pixel_overlap;
  }
  if (t.video && dsc_bpp_x16 != 0) {
    // Compressed video: the horizontal counts in compressed pixels.
    const uint64_t num = dsc_bpp_x16, den = 16ull * bpp;
    auto scale = [&](uint32_t v) { return uint32_t((uint64_t(v) * num + den - 1) / den); };
    hactive = scale(hactive), htotal = scale(htotal), hss = scale(hss), hse = scale(hse);
  }
  if (!t.video) {
    htotal = hactive + 160;
    // At least 400 µs of blanking: lines = ceil(400 µs / line time), line time = htotal / pixel clock.
    vtotal = vactive + ceil_div(400ull * mode.clock_khz, uint64_t(htotal) * 1000ull);
  }
  if (hactive < 256) [[unlikely]] return DsiStatus::BadMode;
  if (config.pixel_format == DsiPixelFormat::Rgb666Loose && hactive % 4 != 0) [[unlikely]] return DsiStatus::BadMode;
  if (t.video && config.video_mode == DsiVideoMode::NonBurstSyncPulse && (hse - hss < 16 || htotal - hse < 16)) [[unlikely]]
    return DsiStatus::BadMode;
  if (htotal > 0x10000 || vtotal > 0x10000 || hse > 0x10000 || mode.vsync_end > 0x10000 || hss == 0 || hse == 0) [[unlikely]]
    return DsiStatus::BadMode;
  auto pair = [](uint32_t high, uint32_t low) { return (high - 1) << 16 | (low - 1); };
  t.htotal = pair(htotal, hactive);
  t.vtotal = pair(vtotal, vactive);
  if (t.video) {
    t.hsync = pair(hse, hss);
    t.vsync = pair(mode.vsync_end, mode.vsync_start);
    t.vsyncshift = (hss - htotal / 2) & 0xFFFFu;   // may be negative: the 16-bit field takes the two's complement
  }
  t.write_vblank = info.version >= 12;
  t.vblank = pair(vtotal, vactive);
  *out = t;
  return DsiStatus::Ok;
}

DsiStatus dsi_dual_link(const DisplayInfo& info, const VbtMipiConfig& config, uint8_t pipe, uint32_t hactive, DsiDualLink* out) {
  using namespace dsireg;
  DsiDualLink d;
  if (config.dual_link == 0) {
    *out = d;
    return DsiStatus::Ok;
  }
  if (config.pixel_overlap > 15 || pipe > 3) [[unlikely]] return DsiStatus::BadConfig;
  d.dss_ctl1_reg = info.version >= 12 ? treg::kDssCtl1 + treg::kDssStride * pipe : kDssCtl1;
  d.dss_ctl2_reg = info.version >= 12 ? treg::kDssCtl2 + treg::kDssStride * pipe : kDssCtl2;
  d.dss_ctl1 = kDssSplitterEnable | uint32_t(config.pixel_overlap) << kDssOverlapShift;
  if (config.dual_link == 2) {
    d.dss_ctl1 |= kDssInterleave;
  } else {
    const uint32_t depth = hactive / 2 + config.pixel_overlap;
    if (depth > kDssMaxDepth) [[unlikely]] return DsiStatus::BadMode;
    d.dss_ctl1 |= depth;
    d.dss_ctl2 = depth;
  }
  *out = d;
  return DsiStatus::Ok;
}

// ------------------------------------------------------------------ the host
void IntelDisplaySklDsiHost::set_active(uint8_t mask) {
  kernel::ScopedMutex hold(lock_);
  active_ = (mask & 3u) ? uint8_t(mask & 3u) : uint8_t(1);
  max_return_[0] = max_return_[1] = 0xFFFFFFFFu;   // a new link: the panel's maximum is unknown again
}

uint8_t IntelDisplaySklDsiHost::route(uint8_t dsi) const {
  if (dsi < 2 && (active_ >> dsi) & 1u) return dsi;
  return (active_ & 1u) ? 0 : 1;
}

bool IntelDisplaySklDsiHost::wait_credits(uint8_t dsi, uint32_t header, uint32_t payload) {
  bool dead = false;
  const bool ok = driver::IRegisterSpace::poll(time_, kCreditTimeoutUs, kCreditPollUs, [&] {
    const uint32_t v = r_.read32(dsireg::at(dsireg::kCmdTxctl, dsi));
    dead = v == 0xFFFFFFFFu;
    return !dead && ((v >> dsireg::kFreeHeaderShift) & dsireg::kFreeHeaderMask) >= header && (v & dsireg::kFreePayloadMask) >= payload;
  });
  return ok && !dead;
}

DsiStatus IntelDisplaySklDsiHost::send_locked(uint8_t dsi, const DsiPacket& p) {
  using namespace dsireg;
  const bool long_packet = dsidt::is_long(p.data_type);
  uint32_t parameter = 0;
  if (long_packet) {
    const uint64_t bytes = p.payload.size();
    if (bytes > uint64_t(kMaxPayloadDwords) * 4) [[unlikely]] return DsiStatus::TooLong;
    for (uint64_t offset = 0; offset < bytes; offset += 4) {
      uint32_t word = 0;
      for (uint64_t i = 0; i < 4 && offset + i < bytes; ++i) word |= uint32_t(p.payload[offset + i]) << (8 * i);
      if (!wait_credits(dsi, 0, 1)) [[unlikely]] return DsiStatus::CreditTimeout;
      r_.write32(at(kCmdTxpyld, dsi), word);
    }
    parameter = uint32_t(bytes);   // the word count
  } else {
    if (p.payload.size() > 2) [[unlikely]] return DsiStatus::TooLong;
    for (uint64_t i = 0; i < p.payload.size(); ++i) parameter |= uint32_t(p.payload[i]) << (8 * i);
  }
  if (!wait_credits(dsi, 1, 0)) [[unlikely]] return DsiStatus::CreditTimeout;
  uint32_t header = (long_packet ? kHdrPayloadPresent : 0u) | (p.high_speed ? kHdrPipelineFlush : kHdrLpData) |
                    (p.vblank_fence ? kHdrVblankFence : 0u) | (parameter & 0xFFFFu) << 8 | uint32_t(p.virtual_channel & 3u) << 6 |
                    (p.data_type & 0x3Fu);
  r_.write32(at(kCmdTxhdr, dsi), header);
  return DsiStatus::Ok;
}

DsiStatus IntelDisplaySklDsiHost::send(uint8_t dsi, const DsiPacket& packet) {
  kernel::ScopedMutex hold(lock_);
  return send_locked(route(dsi), packet);
}

DsiStatus IntelDisplaySklDsiHost::read(uint8_t dsi, uint8_t data_type, ConstByteView params, ByteView out) {
  using namespace dsireg;
  // The receive queue holds 8 dwords: the payload and its 2-byte checksum.
  constexpr uint64_t kMaxRead = 8 * 4 - 2;
  if (out.size() == 0 || out.size() > kMaxRead) [[unlikely]] return DsiStatus::TooLong;
  if (!is_read_request(data_type) || params.size() > 2) [[unlikely]] return DsiStatus::BadConfig;
  kernel::ScopedMutex hold(lock_);
  const uint8_t d = route(dsi);
  // 1. The panel may return no more than we take.
  if (max_return_[d] != out.size()) {
    const uint8_t size[2] = {uint8_t(out.size()), uint8_t(out.size() >> 8)};
    DsiPacket m;
    m.data_type = dsidt::kSetMaxReturnPacketSize;
    m.payload = ConstByteView(size);
    const DsiStatus s = send_locked(d, m);
    if (s != DsiStatus::Ok) [[unlikely]] return s;
    max_return_[d] = uint32_t(out.size());
  }
  r_.set_bits32(at(kCmdRxctl, d), kRxReadUnloadsDw);
  const uint32_t ident_bits = kIdentRxDataOrBta | kIdentNonTeTrigger | kIdentPeripheralErrors;
  r_.write32(at(kIntrIdent, d), ident_bits);   // write one to clear: a stale report is not taken for this one
  // 2. The request, 3. the bus turn-around (it takes a header credit like a command).
  DsiPacket q;
  q.data_type = data_type;
  q.payload = params;
  DsiStatus s = send_locked(d, q);
  if (s != DsiStatus::Ok) [[unlikely]] return s;
  if (!wait_credits(d, 1, 0)) [[unlikely]] return DsiStatus::CreditTimeout;
  r_.set_bits32(at(kLpMsg, d), kLpBtaRequest);
  // 4. A response or the end of the BTA, or only an acknowledge.
  uint32_t ident = 0;
  const bool answered = driver::IRegisterSpace::poll(time_, kReadTimeoutUs, kReadPollUs, [&] {
    ident = r_.read32(at(kIntrIdent, d));
    return ident != 0xFFFFFFFFu && (ident & (kIdentRxDataOrBta | kIdentNonTeTrigger)) != 0;
  });
  if (ident == 0xFFFFFFFFu) [[unlikely]] return DsiStatus::DeviceNotAnswering;
  r_.write32(at(kIntrIdent, d), ident & ident_bits);
  if (!answered || !(ident & kIdentRxDataOrBta) || (ident & kIdentPeripheralErrors)) [[unlikely]] return DsiStatus::NoResponse;
  // 5. The response.
  const uint32_t header = r_.read32(at(kCmdRxhdr, d));
  const uint32_t rxctl = r_.read32(at(kCmdRxctl, d));
  if (rxctl & (kRxPayloadLost | kRxCrcLost)) [[unlikely]] return DsiStatus::NoResponse;
  const uint8_t type = header & 0x3F;
  switch (type) {
    case dsidt::kDcsShortRead1:
    case dsidt::kGenericShortRead1:
      if (out.size() != 1) [[unlikely]] return DsiStatus::BadResponse;
      out[0] = uint8_t(header >> 8);
      return DsiStatus::Ok;
    case dsidt::kDcsShortRead2:
    case dsidt::kGenericShortRead2:
      if (out.size() != 2) [[unlikely]] return DsiStatus::BadResponse;
      out[0] = uint8_t(header >> 8), out[1] = uint8_t(header >> 16);
      return DsiStatus::Ok;
    case dsidt::kDcsLongRead:
    case dsidt::kGenericLongRead: {
      const uint32_t count = (header >> 8) & 0xFFFF;
      if (count != out.size()) [[unlikely]] return DsiStatus::BadResponse;
      const uint32_t dwords = (count + 3) / 4;
      if ((rxctl & kRxDwMask) < dwords) [[unlikely]] return DsiStatus::BadResponse;
      for (uint32_t w = 0; w < dwords; ++w) {
        const uint32_t v = r_.read32(at(kCmdRxpyld, d));
        for (uint32_t i = 0; i < 4 && 4 * w + i < count; ++i) out[4 * w + i] = uint8_t(v >> (8 * i));
      }
      return DsiStatus::Ok;
    }
    case dsidt::kAckErrorReport: return DsiStatus::NoResponse;
    default: return DsiStatus::BadResponse;
  }
}

DsiStatus IntelDisplaySklDsiHost::wait_dispatch(uint8_t dsi) {
  using namespace dsireg;
  kernel::ScopedMutex hold(lock_);
  const uint8_t d = route(dsi);
  if (!wait_credits(d, kMaxHeaderCredit, kMaxPayloadCredit)) [[unlikely]] return DsiStatus::CreditTimeout;
  const uint8_t nop[1] = {dsidt::kDcsNop};
  DsiPacket p;
  p.data_type = dsidt::kDcsShortWrite0;
  p.payload = ConstByteView(nop);
  const DsiStatus s = send_locked(d, p);
  if (s != DsiStatus::Ok) [[unlikely]] return s;
  if (!wait_credits(d, kMaxHeaderCredit, 0)) [[unlikely]] return DsiStatus::CreditTimeout;
  if (!r_.poll32(at(kLpMsg, d), kLpTxInProgress, 0, time_, kLpTxTimeoutUs, 1)) [[unlikely]] return DsiStatus::CreditTimeout;
  return DsiStatus::Ok;
}

DsiStatus IntelDisplaySklDsiHost::enter_ulps(uint8_t dsi) {
  using namespace dsireg;
  kernel::ScopedMutex hold(lock_);
  const uint8_t d = route(dsi);
  r_.update32(at(kLpMsg, d), kLpEnterUlps | kLpUlpsTypeLp11, kLpEnterUlps);
  return r_.poll32(at(kLpMsg, d), kLpInUlps, kLpInUlps, time_, kUlpsTimeoutUs, 1) ? DsiStatus::Ok : DsiStatus::UlpsTimeout;
}

bool IntelDisplaySklDsiHost::frame_update(uint8_t dsi) {
  using namespace dsireg;
  kernel::ScopedMutex hold(lock_);
  const uint8_t d = route(dsi);
  const uint32_t v = r_.read32(at(kCmdFrmctl, d));
  if (v == 0xFFFFFFFFu || (v & kFrameInProgress)) return false;   // the previous update is still going out
  r_.write32(at(kCmdFrmctl, d), v | kFrameUpdateRequest);
  return true;
}

void IntelDisplaySklDsiHost::set_periodic_update(uint8_t dsi, bool on) {
  kernel::ScopedMutex hold(lock_);
  r_.update32(dsireg::at(dsireg::kCmdFrmctl, route(dsi)), dsireg::kPeriodicFrameUpdate, on ? dsireg::kPeriodicFrameUpdate : 0u);
}

bool IntelDisplaySklDsiHost::dcs_write(uint8_t port, ConstByteView payload, bool high_speed) {
  if (payload.size() == 0) [[unlikely]] return false;
  DsiPacket p;
  p.data_type = payload.size() == 1 ? dsidt::kDcsShortWrite0 : payload.size() == 2 ? dsidt::kDcsShortWrite1 : dsidt::kDcsLongWrite;
  p.payload = payload;
  p.high_speed = high_speed;
  return send(port, p) == DsiStatus::Ok;
}

bool IntelDisplaySklDsiHost::dcs_read(uint8_t port, uint8_t command, ByteView out) {
  const uint8_t params[1] = {command};
  return read(port, dsidt::kDcsRead, ConstByteView(params), out) == DsiStatus::Ok;
}

// ------------------------------------------------------------------ VBT sequences
DsiStatus IntelDisplaySklMipiSequences::run(MipiSequence which) {
  if (uint32_t(which) >= uint32_t(MipiSequence::Count)) [[unlikely]] return DsiStatus::SequenceFailed;
  const ConstByteView stream = sequences_.sequence[uint32_t(which)];
  if (stream.size() == 0) return DsiStatus::Ok;
  MipiElementReader reader(stream, sequences_.version);
  MipiElement e;
  while (reader.next(&e)) {
    switch (MipiElementType(e.opcode)) {
      case MipiElementType::SendPacket: {
        // A read request in a sequence is sent without the turn-around: the panel's answer is not used.
        DsiPacket p;
        p.data_type = e.data_type;
        p.virtual_channel = e.virtual_channel;
        p.payload = e.payload;
        p.high_speed = e.hs_mode;
        const DsiStatus s = host_.send(e.port, p);
        if (s != DsiStatus::Ok) [[unlikely]] return s;
        break;
      }
      case MipiElementType::Delay: time_.delay_us(e.delay_us); break;
      case MipiElementType::Gpio:
        if (!panel_.gpio(e)) [[unlikely]] return DsiStatus::SequenceFailed;
        break;
      case MipiElementType::I2c:
        if (!panel_.i2c(e)) [[unlikely]] return DsiStatus::SequenceFailed;
        break;
      case MipiElementType::Spi:
        if (!panel_.spi(e)) [[unlikely]] return DsiStatus::SequenceFailed;
        break;
      case MipiElementType::Pmic:
        if (!panel_.pmic(e)) [[unlikely]] return DsiStatus::SequenceFailed;
        break;
      default: break;   // an unknown element of a version 3 stream: skipped by its size
    }
  }
  return reader.failed() ? DsiStatus::SequenceFailed : DsiStatus::Ok;
}

// ------------------------------------------------------------------ enable and disable
namespace {
// What the enable has switched on, for the undo.
enum Stage : uint8_t { kNothing, kPanelOn, kIoOn, kPllOn, kBufOn, kUtilPin, kFuncOn, kTransOn };
}  // namespace

DsiStatus IntelDisplaySklDsi::check(const DsiOutput& o, DsiClocks* clocks) const {
  if (info_.version < 11) [[unlikely]] return DsiStatus::NotSupported;
  if (o.ports == 0 || o.ports > 3) [[unlikely]] return DsiStatus::NotSupported;
  if ((o.ports == 3) != (o.config.dual_link != 0)) [[unlikely]] return DsiStatus::BadConfig;
  if (o.config.bits_per_pixel() == 0 || o.pipe > 3) [[unlikely]] return DsiStatus::BadConfig;
  const uint32_t bpp_x16 = o.dsc_bpp_x16 != 0 ? o.dsc_bpp_x16 : o.bpp * 16;
  DsiStatus s = dsi_clocks(info_, o.config, o.mode.clock_khz, bpp_x16, clocks);
  if (s != DsiStatus::Ok) [[unlikely]] return s;
  DsiTimingRegs t;
  s = dsi_timings(info_, o.config, o.mode, o.bpp, o.dsc_bpp_x16, &t);
  if (s != DsiStatus::Ok) [[unlikely]] return s;
  DsiDualLink dl;
  return dsi_dual_link(info_, o.config, o.pipe, o.mode.hdisplay, &dl);
}

void IntelDisplaySklDsi::wait_since_off(const VbtMipiConfig& config) {
  if (!ever_off_ || !config.has_pps) return;
  const uint64_t cycle = uint64_t(config.panel_power_cycle_delay) * k100Us;
  const uint64_t since = time_.now_us() - off_us_;
  if (since < cycle) time_.delay_us(cycle - since);
}

void IntelDisplaySklDsi::lane_sequence(uint8_t dsi) {
  // The load generator: off on the AUX lane, on for lanes 0, 1 and 3; FRC latency 5; on JSL/EHL and 12+ the PCS latency.
  r_.clear_bits32(phy::IclPortTxDw4Aux(dsi), phy::kLoadgenSelect.mask());
  for (uint32_t ln = 0; ln < 4; ++ln)
    r_.update32(phy::IclPortTxDw4Ln(ln, dsi), phy::kLoadgenSelect.mask(), ln != 2 ? phy::kLoadgenSelect.mask() : 0u);
  r_.update32(phy::IclPortTxDw2Aux(dsi), phy::kFrcLatencyOptimMask.mask(), phy::FrcLatencyOptimVal(5));
  for (uint32_t ln = 0; ln < 4; ++ln) r_.update32(phy::IclPortTxDw2Ln(ln, dsi), phy::kFrcLatencyOptimMask.mask(), phy::FrcLatencyOptimVal(5));
  if (info_.version >= 12 || info_.platform == Platform::JasperLake || info_.platform == Platform::ElkhartLake) {
    r_.update32(phy::IclPortPcsDw1Aux(dsi), phy::kLatencyOptimMask.mask(), phy::LatencyOptimVal(0));
    for (uint32_t ln = 0; ln < 4; ++ln) r_.update32(phy::IclPortPcsDw1Ln(ln, dsi), phy::kLatencyOptimMask.mask(), phy::LatencyOptimVal(1));
  }
}

void IntelDisplaySklDsi::voltage_swing(uint8_t dsi) {
  // The AUX lane and the four data lanes, each written by itself (a group write would copy lane 0's load generator bit).
  uint32_t regs_pcs[5], regs_dw2[5], regs_dw4[5], regs_dw5[5];
  regs_pcs[0] = phy::IclPortPcsDw1Aux(dsi), regs_dw2[0] = phy::IclPortTxDw2Aux(dsi), regs_dw4[0] = phy::IclPortTxDw4Aux(dsi),
  regs_dw5[0] = phy::IclPortTxDw5Aux(dsi);
  for (uint32_t ln = 0; ln < 4; ++ln) {
    regs_pcs[ln + 1] = phy::IclPortPcsDw1Ln(ln, dsi), regs_dw2[ln + 1] = phy::IclPortTxDw2Ln(ln, dsi);
    regs_dw4[ln + 1] = phy::IclPortTxDw4Ln(ln, dsi), regs_dw5[ln + 1] = phy::IclPortTxDw5Ln(ln, dsi);
  }
  // 1. Keeper off, SUS clock, training off.
  for (const uint32_t reg : regs_pcs) r_.clear_bits32(reg, phy::kCommonKeeperEn.mask());
  r_.update32(phy::IclPortClDw5(dsi), phy::kSusClockConfig.mask(), phy::kSusClockConfig.place(3));
  for (const uint32_t reg : regs_dw5) r_.clear_bits32(reg, phy::kTxTrainingEn.mask());
  // 2. Scaling mode 2, taps 2 and 3 off, RTERM 6.
  const uint32_t dw5_mask = phy::kScalingModeSelMask.mask() | phy::kRtermSelectMask.mask() | phy::kTap2Disable.mask() | phy::kTap3Disable.mask();
  const uint32_t dw5 = phy::ScalingModeSel(2) | phy::RtermSelect(6) | phy::kTap2Disable.mask() | phy::kTap3Disable.mask();
  for (const uint32_t reg : regs_dw5) r_.update32(reg, dw5_mask, dw5);
  // 3. Swing select 2 (upper and lower parts), RCOMP scalar 0x98.
  constexpr uint32_t kSwing = 2;
  const uint32_t dw2_mask = phy::kSwingSelUpperMask.mask() | phy::kSwingSelLowerMask.mask() | phy::kRcompScalarMask.mask();
  const uint32_t dw2 = phy::kSwingSelUpperMask.place(kSwing >> 3) | phy::kSwingSelLowerMask.place(kSwing & 7u) | phy::RcompScalar(0x98);
  for (const uint32_t reg : regs_dw2) r_.update32(reg, dw2_mask, dw2);
  // 4. No post cursors, cursor coefficient 0x3F.
  const uint32_t dw4_mask = phy::kPostCursor1Mask.mask() | phy::kPostCursor2Mask.mask() | phy::kCursorCoeffMask.mask();
  for (const uint32_t reg : regs_dw4) r_.update32(reg, dw4_mask, phy::CursorCoeff(0x3F));
  // 5. Training on.
  for (const uint32_t reg : regs_dw5) r_.set_bits32(reg, phy::kTxTrainingEn.mask());
}

DsiStatus IntelDisplaySklDsi::power_up_panel(const DsiOutput& o) {
  for (uint8_t d = 0; d < 2; ++d) {
    if (!((o.ports >> d) & 1u)) continue;
    // The maximum return packet size: 4 x the receive queue's dword count.
    const uint32_t size = 4u * (r_.read32(dsireg::at(dsireg::kCmdRxctl, d)) & dsireg::kRxDwMask);
    const uint8_t param[2] = {uint8_t(size), uint8_t(size >> 8)};
    DsiPacket p;
    p.data_type = dsidt::kSetMaxReturnPacketSize;
    p.payload = ConstByteView(param);
    const DsiStatus s = host_.send(d, p);
    if (s != DsiStatus::Ok) [[unlikely]] return s;
  }
  DsiStatus s = seq_.run(MipiSequence::InitOtp);
  if (s != DsiStatus::Ok) [[unlikely]] return s;
  for (uint8_t d = 0; d < 2; ++d) {
    if (!((o.ports >> d) & 1u)) continue;
    s = host_.wait_dispatch(d);
    if (s != DsiStatus::Ok) [[unlikely]] return s;
  }
  return DsiStatus::Ok;
}

void IntelDisplaySklDsi::transcoder_timings(const DsiOutput& o, uint8_t dsi, const DsiTimingRegs& t) {
  (void)o;
  const uint8_t tc = uint8_t(kTranscoderDsi0 + dsi);
  r_.write32(trans_reg(treg::kHtotal, tc), t.htotal);
  if (t.video) {
    r_.write32(trans_reg(treg::kHsync, tc), t.hsync);
    r_.write32(trans_reg(treg::kVsync, tc), t.vsync);
    r_.write32(trans_reg(treg::kVsyncShift, tc), t.vsyncshift);
  }
  r_.write32(trans_reg(treg::kVtotal, tc), t.vtotal);
  if (t.write_vblank) r_.write32(trans_reg(treg::kVblank, tc), t.vblank);
}

void IntelDisplaySklDsi::undo(const DsiOutput& o, uint8_t stage) {
  using namespace dsireg;
  for (uint8_t d = 0; d < 2; ++d) {
    if (!((o.ports >> d) & 1u)) continue;
    const uint8_t tc = uint8_t(kTranscoderDsi0 + d);
    if (stage >= kTransOn) r_.clear_bits32(trans_reg(treg::kTransconf, tc), kTransconfEnable);
    if (stage >= kFuncOn) {
      r_.clear_bits32(ddi_func_ctl(d), kTransDdiFuncEnable);
      r_.clear_bits32(trans_reg(treg::kDdiFuncCtl + 4, tc), kFuncCtl2PortSync);
    }
    if (stage >= kBufOn) r_.clear_bits32(0x64000u + 0x100u * d, kBufCtlEnable);
    if (stage >= kIoOn) {
      if (d == 0 && stage >= kUtilPin && o.config.command_mode) r_.clear_bits32(kUtilPinCtl, kUtilPinEnable | kUtilPinDirectionInput);
      (void)hooks_.io_power(d, false);
      r_.clear_bits32(at(kIoModectl, d), kIoModeDsi);
    }
  }
  if (stage >= kPanelOn) {
    (void)seq_.run(MipiSequence::AssertReset);
    (void)seq_.run(MipiSequence::PowerOff);
    ever_off_ = true;
    off_us_ = time_.now_us();
  }
}

DsiStatus IntelDisplaySklDsi::enable(const DsiOutput& o) {
  using namespace dsireg;
  DsiClocks clk;
  DsiStatus s = check(o, &clk);
  if (s != DsiStatus::Ok) [[unlikely]] return s;
  const DsiDphy dphy = dsi_dphy(info_, o.config, clk);
  const DsiTimeouts to = dsi_timeouts(o.config, clk);
  DsiTimingRegs timing;
  DsiDualLink dual;
  if (dsi_timings(info_, o.config, o.mode, o.bpp, o.dsc_bpp_x16, &timing) != DsiStatus::Ok ||
      dsi_dual_link(info_, o.config, o.pipe, o.mode.hdisplay, &dual) != DsiStatus::Ok) [[unlikely]]
    return DsiStatus::BadMode;   // check() passed: cannot happen
  const bool dsc = o.dsc_bpp_x16 != 0;
  host_.set_active(o.ports);
  auto each = [&](auto&& fn) {
    for (uint8_t d = 0; d < 2; ++d)
      if ((o.ports >> d) & 1u) fn(d);
  };
  auto fail = [&](DsiStatus status, uint8_t stage) {
    undo(o, stage);
    return status;
  };
  // 1-2. The panel's power cycle, Power On, the panel-on delay, Deassert Reset.
  wait_since_off(o.config);
  s = seq_.run(MipiSequence::PowerOn);
  if (s != DsiStatus::Ok) [[unlikely]] return fail(s, kPanelOn);
  if (o.config.has_pps) time_.delay_us(uint64_t(o.config.panel_on_delay) * k100Us);
  s = seq_.run(MipiSequence::DeassertReset);
  if (s != DsiStatus::Ok) [[unlikely]] return fail(s, kPanelOn);
  // 3. The combo PHYs in DSI mode, their IO power.
  bool ok = true;
  each([&](uint8_t d) {
    r_.set_bits32(at(kIoModectl, d), kIoModeDsi);
    ok &= hooks_.io_power(d, true);
  });
  if (!ok) [[unlikely]] return fail(DsiStatus::HookFailed, kIoOn);
  // 4. Escape clock dividers.
  each([&](uint8_t d) {
    r_.update32(at(kEscClkDiv, d), 0x1FFu, clk.esc_div);
    r_.update32(dsireg::phy(kDphyEscClkDiv, d), 0x1FFu, clk.esc_div);
    if (clk.adl) r_.update32(dsireg::phy(kAdlMipioDw8, d), 0xFFu << 16, clk.adl_phy_div << 16);
  });
  // 5. The DPLL; 6. lane power.
  if (!hooks_.pll_enable(o.ports, clk.port_clock_khz)) [[unlikely]] return fail(DsiStatus::HookFailed, kIoOn);
  each([&](uint8_t d) { ok &= hooks_.lanes_power_up(d, o.config.lane_count); });
  if (!ok) [[unlikely]] return fail(DsiStatus::HookFailed, kPllOn);
  // 7. Lane sequence, 8. voltage swing, 9. the D-PHY copies of the timings.
  each([&](uint8_t d) { lane_sequence(d); });
  each([&](uint8_t d) { voltage_swing(d); });
  each([&](uint8_t d) {
    r_.write32(dsireg::phy(kDphyClkTiming, d), dphy.clk_word);
    r_.write32(dsireg::phy(kDphyDataTiming, d), dphy.data_word);
    if (dphy.write_ta) r_.write32(dsireg::phy(kDphyTaTiming, d), dphy.ta_word);
    if (info_.platform == Platform::JasperLake || info_.platform == Platform::ElkhartLake)
      r_.set_bits32(phy::IclDphyChkn(d), kDphyChknAfeOverPpiStrap);
  });
  // 10. DDI buffers on; 11. the DDI clock gated.
  each([&](uint8_t d) {
    r_.set_bits32(0x64000u + 0x100u * d, kBufCtlEnable);
    ok &= r_.poll32(0x64000u + 0x100u * d, kBufIdle, 0, time_, kBufIdleTimeoutUs, 10);
  });
  if (!ok) [[unlikely]] return fail(DsiStatus::BufferNotIdle, kBufOn);
  each([&](uint8_t d) { hooks_.ddi_clock_gate(d, true); });
  // 12. T_INIT and the transcoder copies of the timings; 13. the TE input.
  each([&](uint8_t d) {
    r_.update32(at(kTInitMaster, d), 0xFFFFu, o.config.master_init_timer & 0xFFFFu);
    r_.write32(at(kClkTiming, d), dphy.clk_word);
    r_.write32(at(kDataTiming, d), dphy.data_word);
    if (dphy.write_ta) r_.write32(at(kTaTiming, d), dphy.ta_word);
  });
  if (o.config.command_mode && (o.ports & 1u)) r_.set_bits32(kUtilPinCtl, kUtilPinEnable | kUtilPinDirectionInput);
  // 14. Time-outs, 15. DSI_TRANS_FUNC_CONF.
  const uint32_t func_conf = dsi_func_conf(info_, o.config, clk, dsc);
  each([&](uint8_t d) {
    r_.update32(at(kHstxTo, d), 0xFFFFu << 16, to.hs_tx << 16);
    r_.update32(at(kLprxHostTo, d), 0xFFFFu, to.lp_rx);
    r_.update32(at(kTaTo, d), 0xFFFFu, to.turn_around);
    r_.write32(at(kTransFuncConf, d), func_conf);
  });
  // 16. Dual link: port sync and the splitter.
  if (o.config.dual_link != 0) {
    each([&](uint8_t d) { r_.set_bits32(trans_reg(treg::kDdiFuncCtl + 4, uint8_t(kTranscoderDsi0 + d)), kFuncCtl2PortSync); });
    // A read-modify-write: the small joiner bit of DSC (written before, 12.10.4) stays.
    r_.update32(dual.dss_ctl1_reg, kDssSplitterEnable | kDssInterleave | 0xFu << kDssOverlapShift | kDssDepthMask, dual.dss_ctl1);
    if (o.config.dual_link == 1) r_.update32(dual.dss_ctl2_reg, kDssDepthMask, dual.dss_ctl2);
  }
  // 17. TRANS_DDI_FUNC_CTL: width, input pipe, enable; the link must come ready.
  constexpr uint32_t kInputPipe[4] = {0x0u, 0x5000u, 0x6000u, 0x7000u};   // A on, B/C/D on-off
  const uint32_t func = kTransDdiFuncEnable | (uint32_t(o.config.lane_count) - 1u) << 1 | kInputPipe[o.pipe];
  each([&](uint8_t d) { r_.write32(ddi_func_ctl(d), func); });
  each([&](uint8_t d) { ok &= r_.poll32(at(kTransFuncConf, d), kLinkReady, kLinkReady, time_, kLinkReadyTimeoutUs, 100); });
  if (!ok) [[unlikely]] return fail(DsiStatus::LinkNotReady, kFuncOn);
  // 18. The panel's power-up commands; 19. the PPS.
  s = power_up_panel(o);
  if (s != DsiStatus::Ok) [[unlikely]] return fail(s, kFuncOn);
  if (dsc && !hooks_.write_dsc_pps()) [[unlikely]] return fail(DsiStatus::HookFailed, kFuncOn);
  // 20. Timings; 21. the version 11 pipe B chicken bit and the version 13 LP-HS guard band.
  each([&](uint8_t d) { transcoder_timings(o, d, timing); });
  if (info_.version == 11 && o.pipe == 1) r_.set_bits32(kChickenPar1_1, kChickenIgnoreKvmrPipeA);
  if (info_.version == 13) each([&](uint8_t d) { r_.update32(at(kChkn, d), 0xFu << 12, 4u << 12); });
  // 22. The transcoders.
  each([&](uint8_t d) { r_.set_bits32(trans_reg(treg::kTransconf, uint8_t(kTranscoderDsi0 + d)), kTransconfEnable); });
  each([&](uint8_t d) {
    ok &= r_.poll32(trans_reg(treg::kTransconf, uint8_t(kTranscoderDsi0 + d)), kTransconfStateEnable, kTransconfStateEnable, time_,
                    kTransconfOnTimeoutUs, 100);
  });
  if (!ok) [[unlikely]] return fail(DsiStatus::TranscoderTimeout, kTransOn);
  // 23. Display On, the backlight, Backlight On.
  s = seq_.run(MipiSequence::DisplayOn);
  if (s != DsiStatus::Ok) [[unlikely]] return fail(s, kTransOn);
  if (!hooks_.backlight(true)) [[unlikely]] return fail(DsiStatus::HookFailed, kTransOn);
  s = seq_.run(MipiSequence::BacklightOn);
  if (s != DsiStatus::Ok) [[unlikely]] {
    (void)hooks_.backlight(false);
    return fail(s, kTransOn);
  }
  on_ = true;
  return DsiStatus::Ok;
}

DsiStatus IntelDisplaySklDsi::disable(const DsiOutput& o) {
  using namespace dsireg;
  if (!on_) return DsiStatus::Ok;
  DsiStatus first = DsiStatus::Ok;
  auto note = [&](DsiStatus s) {
    if (first == DsiStatus::Ok) first = s;
  };
  auto each = [&](auto&& fn) {
    for (uint8_t d = 0; d < 2; ++d)
      if ((o.ports >> d) & 1u) fn(d);
  };
  // Every step runs even after a failure: the output must end up off. The first failure is returned.
  // 1. Backlight Off and the backlight.
  note(seq_.run(MipiSequence::BacklightOff));
  if (!hooks_.backlight(false)) note(DsiStatus::HookFailed);
  // 2. The transcoders off.
  each([&](uint8_t d) { r_.clear_bits32(trans_reg(treg::kTransconf, uint8_t(kTranscoderDsi0 + d)), kTransconfEnable); });
  each([&](uint8_t d) {
    if (!r_.poll32(trans_reg(treg::kTransconf, uint8_t(kTranscoderDsi0 + d)), kTransconfStateEnable, 0, time_, kTransconfOffTimeoutUs, 100))
      note(DsiStatus::TranscoderTimeout);
  });
  // 3. Display Off, dispatched; 4. no periodic frame updates; 5. ULPS.
  note(seq_.run(MipiSequence::DisplayOff));
  each([&](uint8_t d) { note(host_.wait_dispatch(d)); });
  if (o.config.command_mode) each([&](uint8_t d) { host_.set_periodic_update(d, false); });
  each([&](uint8_t d) { note(host_.enter_ulps(d)); });
  // 6. TRANS_DDI_FUNC_CTL and port sync; 7. DSC and the scaler.
  each([&](uint8_t d) {
    r_.clear_bits32(ddi_func_ctl(d), kTransDdiFuncEnable);
    r_.clear_bits32(trans_reg(treg::kDdiFuncCtl + 4, uint8_t(kTranscoderDsi0 + d)), kFuncCtl2PortSync);
  });
  hooks_.disable_dsc_and_scaler();
  // 8. The buffers off with the clock running.
  each([&](uint8_t d) {
    hooks_.ddi_clock_gate(d, false);
    r_.clear_bits32(0x64000u + 0x100u * d, kBufCtlEnable);
    if (!r_.poll32(0x64000u + 0x100u * d, kBufIdle, kBufIdle, time_, kBufDisableIdleUs, 1)) note(DsiStatus::BufferNotIdle);
    hooks_.ddi_clock_gate(d, true);
  });
  // 9. Utility pin, IO power, IO mode.
  if (o.config.command_mode && (o.ports & 1u)) r_.clear_bits32(kUtilPinCtl, kUtilPinEnable | kUtilPinDirectionInput);
  each([&](uint8_t d) {
    if (!hooks_.io_power(d, false)) note(DsiStatus::HookFailed);
    r_.clear_bits32(at(kIoModectl, d), kIoModeDsi);
  });
  // 10. Assert Reset, the panel-off delay, Power Off.
  note(seq_.run(MipiSequence::AssertReset));
  if (o.config.has_pps) time_.delay_us(uint64_t(o.config.panel_off_delay) * k100Us);
  note(seq_.run(MipiSequence::PowerOff));
  ever_off_ = true;
  off_us_ = time_.now_us();
  on_ = false;
  return first;
}

}  // namespace hardware::intel_display_skl
