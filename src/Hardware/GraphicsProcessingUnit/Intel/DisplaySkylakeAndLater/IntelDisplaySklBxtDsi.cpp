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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBxtDsi.hpp"

namespace hardware::intel_display_skl {

using namespace bxtdsi;

namespace {
constexpr uint64_t k100Us = 100;   // the VBT's panel delays are in 100 µs units

constexpr uint32_t ceil_div(uint64_t a, uint64_t b) { return uint32_t((a + b - 1) / b); }

bool is_read_request(uint8_t dt) {
  return dt == dsidt::kGenericRead0 || dt == dsidt::kGenericRead1 || dt == dsidt::kGenericRead2 || dt == dsidt::kDcsRead;
}

// The port indices of a mask, in order (A then C).
template <typename F>
void for_each_port(uint8_t ports, F&& f) {
  for (uint8_t p = 0; p < 2; ++p)
    if (ports & (1u << p)) f(p);
}
}  // namespace

// ------------------------------------------------------------------ computed values
DsiStatus bxt_dsi_rates(const VbtMipiConfig& c, const ModeTiming& mode, BxtDsiRates* out) {
  const uint32_t bpp = c.bits_per_pixel();
  if (bpp == 0 || c.lane_count == 0 || c.lane_count > 4 || mode.clock_khz == 0) [[unlikely]] return DsiStatus::BadConfig;
  BxtDsiRates r;
  if (!vbt_dsi_pixel_clock(c, mode.clock_khz, mode.vtotal, &r.pixel_clock_khz)) [[unlikely]] return DsiStatus::BadConfig;
  if (c.video_mode == DsiVideoMode::Burst && !c.command_mode) {
    // 8.6.7: the ratio of the target burst frequency to the bit rate of the (dual-link adjusted) pixel clock, in percent, rounded up.
    uint64_t pclk = mode.clock_khz;
    if (c.dual_link) {
      pclk /= 2;
      if (c.dual_link == 1) pclk += (uint64_t{mode.vtotal} * c.pixel_overlap * 60 + 999) / 1000;
    }
    const uint64_t bit_rate = pclk * bpp / c.lane_count;
    if (bit_rate == 0) [[unlikely]] return DsiStatus::BadConfig;
    r.burst_percent = ceil_div(uint64_t{c.target_burst_khz} * 100, bit_rate);
  }
  *out = r;
  return DsiStatus::Ok;
}

DsiStatus bxt_dsi_pll(const DisplayInfo& info, const VbtMipiConfig& c, uint32_t pixel_clock_khz, uint8_t ports, BxtDsiPll* out) {
  if (!bxt_dsi_platform(info)) [[unlikely]] return DsiStatus::NotSupported;
  const uint32_t bpp = c.bits_per_pixel();
  if (bpp == 0 || c.lane_count == 0 || c.lane_count > 4 || ports == 0 || ports > 3) [[unlikely]] return DsiStatus::BadConfig;
  // The DSI bit rate per lane; the PLL runs at twice it (16x), from the 19.2 MHz reference.
  const uint64_t rate = uint64_t{pixel_clock_khz} * bpp / c.lane_count;
  const uint64_t ratio = (rate * 2 + kRefClockKhz - 1) / kRefClockKhz;
  const bool broxton = info.platform == Platform::Broxton;
  const uint32_t lo = broxton ? kBxtRatioMin : kGlkRatioMin, hi = broxton ? kBxtRatioMax : kGlkRatioMax;
  if (ratio < lo || ratio > hi) [[unlikely]] return DsiStatus::BadConfig;
  BxtDsiPll p;
  p.ratio = uint32_t(ratio);
  p.ctl = p.ratio | kDsiA16xBy2;
  if (ports & 2u) p.ctl |= kDsiC16xBy2;
  if (broxton && p.ratio <= 50) p.ctl |= kPvdRatio1;
  p.link_khz = p.ratio * kRefClockKhz / 2;
  *out = p;
  return DsiStatus::Ok;
}

uint32_t bxt_mipi_clock_ctl_cleared(uint32_t current, uint8_t ports) {
  for_each_port(ports, [&](uint8_t p) {
    const ClockCtlFields& f = kClockCtlPort[p];
    current &= ~(f.tx.mask() | f.rx_upper.mask() | f.by3.mask() | f.rx_lower.mask());
  });
  return current;
}

uint32_t bxt_mipi_clock_ctl(uint32_t current, uint32_t link_khz, uint8_t ports) {
  uint32_t v = bxt_mipi_clock_ctl_cleared(current, ports);
  // TX escape clock at most 20 MHz, RX at most 150 MHz; both dividers are programmed less one.
  const uint32_t tx = link_khz ? ceil_div(link_khz, 20000) - 1 : 0;
  const uint32_t rx = link_khz ? ceil_div(link_khz, 150000) - 1 : 0;
  for_each_port(ports, [&](uint8_t p) {
    const ClockCtlFields& f = kClockCtlPort[p];
    v |= f.tx.place(tx) | f.rx_lower.place(rx & 3u) | f.rx_upper.place((rx >> 2) & 3u) | f.by3.place(kBy3Divider);
  });
  return v;
}

GlkEscClock glk_esc_clock(uint32_t link_khz) {
  GlkEscClock g;
  const uint32_t ddr = link_khz / 2;
  uint32_t div1 = (ddr + 10000) / 20000;   // rounded to the nearest
  div1 = div1 == 0 ? 1 : div1;
  if (div1 <= 10) g.first = div1;
  else if (div1 <= 20) g.first = ceil_div(div1, 2);
  else if (div1 <= 30) g.first = ceil_div(div1, 4);
  else if (div1 <= 40) g.first = ceil_div(div1, 6);
  else if (div1 <= 50) g.first = ceil_div(div1, 8);
  else g.first = 10;
  const uint32_t second = ceil_div(div1, g.first);
  g.second = second < 10 ? second : 10;
  g.div1 = (1u << (g.first - 1)) & kTxescDividerMask;
  g.div2 = (1u << (g.second - 1)) & kTxescDividerMask;
  return g;
}

uint32_t bxt_dsi_byte_count(uint32_t pixels, uint32_t bpp, uint32_t lanes, uint32_t burst_percent) {
  if (lanes == 0) [[unlikely]] return 0;
  const uint32_t bytes = ceil_div(uint64_t{pixels} * bpp * burst_percent, 800);
  return ceil_div(bytes, lanes);
}

DsiStatus bxt_dsi_port_values(const DisplayInfo& info, const BxtDsiOutput& o, BxtDsiPortValues* out) {
  if (!bxt_dsi_platform(info)) [[unlikely]] return DsiStatus::NotSupported;
  const VbtMipiConfig& c = o.config;
  if (o.ports == 0 || o.ports > 3 || o.pipe > 2) [[unlikely]] return DsiStatus::NotSupported;
  if ((o.ports == 3) != (c.dual_link != 0) || c.dual_link > 2) [[unlikely]] return DsiStatus::BadConfig;
  BxtDsiRates rates;
  const DsiStatus s = bxt_dsi_rates(c, o.mode, &rates);
  if (s != DsiStatus::Ok) [[unlikely]] return s;
  const ModeTiming& m = o.mode;
  if (m.hdisplay == 0 || m.vdisplay == 0 || m.hsync_start < m.hdisplay || m.hsync_end < m.hsync_start || m.htotal < m.hsync_end ||
      m.vsync_start < m.vdisplay || m.vsync_end < m.vsync_start || m.vtotal < m.vsync_end) [[unlikely]] {
    return DsiStatus::BadMode;
  }
  const uint32_t bpp = c.bits_per_pixel();
  BxtDsiPortValues v;
  v.pipe_select = kBxtPipeSelectMask.place(o.pipe);
  v.dphy = kPrepareCountMask.place(c.prepare_cnt) | kClkZeroCountMask.place(c.clk_zero_cnt) | kTrailCountMask.place(c.trail_cnt) |
           kExitZeroCountMask.place(c.exit_zero_cnt);
  // Each link carries half the line in dual link (front/back adds the overlap to the active part).
  uint32_t hactive = m.hdisplay, hfp = m.hsync_start - m.hdisplay, hsync = m.hsync_end - m.hsync_start, hbp = m.htotal - m.hsync_end;
  if (c.dual_link) {
    hactive /= 2;
    if (c.dual_link == 1) hactive += c.pixel_overlap;
    hfp /= 2, hsync /= 2, hbp /= 2;
    v.overlap = c.dual_link == 1 ? kBxtPixelOverlapCntMask.place(c.pixel_overlap) : 0u;
  }
  if (hactive > 0xFFFFu || m.vdisplay > 0xFFFFu) [[unlikely]] return DsiStatus::BadMode;
  v.resolution = kVerticalAddressMask.place(m.vdisplay) | kHorizontalAddressMask.place(hactive);
  v.trans_hactive = m.hdisplay;
  v.trans_vactive = m.vdisplay;
  v.trans_vtotal = m.vtotal - 1;
  v.hactive = bxt_dsi_byte_count(hactive, bpp, c.lane_count, rates.burst_percent);
  v.hfp = bxt_dsi_byte_count(hfp, bpp, c.lane_count, rates.burst_percent);
  v.hsync = bxt_dsi_byte_count(hsync, bpp, c.lane_count, rates.burst_percent);
  v.hbp = bxt_dsi_byte_count(hbp, bpp, c.lane_count, rates.burst_percent);
  v.vfp = m.vsync_start - m.vdisplay;
  v.vsync = m.vsync_end - m.vsync_start;
  v.vbp = m.vtotal - m.vsync_end;
  v.func_prg = kDataLanesPrgRegMask.place(c.lane_count);
  if (c.command_mode) {
    v.func_prg |= kCmdModeDataWidth8Bit;   // virtual channel 0
  } else {
    // VID_MODE_FORMAT: 1 RGB565, 2 RGB666 packed, 3 RGB666 loose, 4 RGB888 (DsiPixelFormat has the same numbering).
    v.func_prg |= kVidModeFormatMask.place(uint32_t(c.pixel_format));
  }
  v.hs_tx_timeout = kHighSpeedTxTimeoutCounterMask.place(c.hs_tx_timeout);
  v.lp_rx_timeout = kLowPowerRxTimeoutCounterMask.place(c.lp_rx_timeout);
  v.turn_around = kTurnAroundTimeoutMask.place(c.turn_around_timeout);
  v.reset_timer = kDeviceResetTimerMask.place(c.device_reset_timer);
  v.init_count = kMasterInitTimerMask.place(c.master_init_timer);
  v.eot_disable = (c.eot_disabled ? kEotDisable.mask() : 0u) | (c.clock_stop ? kClockstop.mask() : 0u) | kBxtDphyDefeatureEn.mask() |
                  (c.command_mode ? 0u : kBxtDefeatureDpiFifoCtr.mask());
  v.hl_switch = c.hl_switch_cnt;
  v.lp_byteclk = kLpByteclkMask.place(c.lp_byte_clk);
  v.clk_lane_switch = c.clk_lane_switch_cnt;
  v.dbi_bw = c.dbi_bw_timer;
  if (!c.command_mode) {
    uint32_t mode = 0;
    switch (c.video_mode) {
      case DsiVideoMode::NonBurstSyncPulse: mode = kVideoModeNonBurstWithSyncPulse.mask(); break;
      case DsiVideoMode::NonBurstSyncEvents: mode = kVideoModeNonBurstWithSyncEvents; break;
      case DsiVideoMode::Burst: mode = kVideoModeBurst; break;
      case DsiVideoMode::Unknown: return DsiStatus::BadConfig;
    }
    // Resolutions that are not a multiple of 64 pixels (1366 x 768) need the random-resolution mode; it serves the others too.
    v.video_format = mode | kIpTgConfig.mask() | kRandomDpiDisplayResolution.mask();
  }
  v.port_ctrl_mask = kLaneConfigurationMask.mask() | kDualLinkModeMask.mask() | kDitheringEnable.mask();
  if (o.ports == 3) {
    v.port_ctrl_bits |= kDualLinkModeMask.place(c.dual_link - 1u);
    const bool link_b = info.platform == Platform::GeminiLake && o.pipe != 0;
    v.port_ctrl_bits |= link_b ? kLaneConfigurationDualLinkB : kLaneConfigurationDualLinkA.mask();
  }
  if (c.pixel_format != DsiPixelFormat::Rgb888) v.port_ctrl_bits |= kDitheringEnable.mask();
  *out = v;
  return DsiStatus::Ok;
}

// ------------------------------------------------------------------ the command interface
void IntelDisplaySklBxtDsiHost::set_active(uint8_t mask) {
  kernel::ScopedMutex hold(lock_);
  active_ = uint8_t(mask & 3u);
}

uint8_t IntelDisplaySklBxtDsiHost::route(uint8_t port) const {
  // VBT sequences name port A as 0 and port C as 1; a single-link panel may name the other port.
  const uint8_t p = port > 1 ? 1 : port;
  if (active_ & (1u << p)) return p;
  return (active_ & 1u) ? 0 : (active_ & 2u) ? 1 : p;
}

bool IntelDisplaySklBxtDsiHost::wait_not_full(uint8_t port, uint32_t full_bit) {
  return r_.poll32(MipiGenFifoStat(port), full_bit, 0, time_, kFifoTimeoutUs, kFifoPollUs);
}

void IntelDisplaySklBxtDsiHost::forget_return_size(uint8_t port) {
  kernel::ScopedMutex hold(lock_);
  max_return_[route(port)] = 0xFFFFFFFFu;
}

DsiStatus IntelDisplaySklBxtDsiHost::send(uint8_t port, const DsiPacket& packet) {
  kernel::ScopedMutex hold(lock_);
  return send_locked(route(port), packet);
}

DsiStatus IntelDisplaySklBxtDsiHost::send_locked(uint8_t p, const DsiPacket& packet) {
  const bool lp = !packet.high_speed;
  const uint32_t data_reg = lp ? MipiLpGenData(p) : MipiHsGenData(p);
  const uint32_t ctrl_reg = lp ? MipiLpGenCtrl(p) : MipiHsGenCtrl(p);
  const uint32_t data_full = lp ? kLpDataFifoFull.mask() : kHsDataFifoFull.mask();
  const uint32_t ctrl_full = lp ? kLpCtrlFifoFull.mask() : kHsCtrlFifoFull.mask();
  uint32_t param = 0;
  if (dsidt::is_long(packet.data_type)) {
    const uint64_t n = packet.payload.size();
    if (n > kMaxPayloadBytes) [[unlikely]] return DsiStatus::TooLong;
    // The payload goes into the data FIFO first, little-endian, four bytes per write.
    for (uint64_t i = 0; i < n; i += 4) {
      uint32_t word = 0;
      for (uint64_t j = 0; j < 4 && i + j < n; ++j) word |= uint32_t(packet.payload[i + j]) << (8 * j);
      if (!wait_not_full(p, data_full)) [[unlikely]] return DsiStatus::FifoTimeout;
      r_.write32(data_reg, word);
    }
    param = kLongPacketWordCountMask.place(uint32_t(n));
  } else {
    if (packet.payload.size() > 2) [[unlikely]] return DsiStatus::TooLong;
    const uint32_t p0 = packet.payload.size() > 0 ? packet.payload[0] : 0u;
    const uint32_t p1 = packet.payload.size() > 1 ? packet.payload[1] : 0u;
    param = kShortPacketParamMask.place(p0 | p1 << 8);
  }
  if (!wait_not_full(p, ctrl_full)) [[unlikely]] return DsiStatus::FifoTimeout;
  r_.write32(ctrl_reg, param | kVirtualChannelMask.place(packet.virtual_channel) | kDataTypeMask.place(packet.data_type));
  return DsiStatus::Ok;
}

DsiStatus IntelDisplaySklBxtDsiHost::read(uint8_t port, uint8_t data_type, ConstByteView params, ByteView out) {
  if (out.size() == 0 || out.size() > kMaxReadBytes) [[unlikely]] return DsiStatus::TooLong;
  if (!is_read_request(data_type) || params.size() > 2) [[unlikely]] return DsiStatus::BadConfig;
  kernel::ScopedMutex hold(lock_);
  const uint8_t p = route(port);
  // The panel may return no more than is taken from the FIFO.
  if (max_return_[p] != out.size()) {
    const uint8_t size[2] = {uint8_t(out.size()), uint8_t(out.size() >> 8)};
    DsiPacket m;
    m.data_type = dsidt::kSetMaxReturnPacketSize;
    m.payload = ConstByteView(size);
    const DsiStatus s = send_locked(p, m);
    if (s != DsiStatus::Ok) [[unlikely]] return s;
    max_return_[p] = uint32_t(out.size());
  }
  // A stale "read data available" must not be taken for this answer (write one to clear).
  r_.write32(MipiIntrStat(p), kGenReadDataAvail.mask());
  DsiPacket q;
  q.data_type = data_type;
  q.payload = params;
  const DsiStatus s = send_locked(p, q);
  if (s != DsiStatus::Ok) [[unlikely]] return s;
  if (!r_.poll32(MipiIntrStat(p), kGenReadDataAvail.mask(), kGenReadDataAvail.mask(), time_, kFifoTimeoutUs, kFifoPollUs)) [[unlikely]] {
    return DsiStatus::NoResponse;
  }
  // The answer is in the LP data FIFO, four bytes per read, little-endian.
  for (uint64_t i = 0; i < out.size(); i += 4) {
    const uint32_t word = r_.read32(MipiLpGenData(p));
    if (word == 0xFFFFFFFFu && r_.read32(MipiGenFifoStat(p)) == 0xFFFFFFFFu) [[unlikely]] return DsiStatus::DeviceNotAnswering;
    for (uint64_t j = 0; j < 4 && i + j < out.size(); ++j) out[i + j] = uint8_t(word >> (8 * j));
  }
  r_.write32(MipiIntrStat(p), kGenReadDataAvail.mask());
  return DsiStatus::Ok;
}

DsiStatus IntelDisplaySklBxtDsiHost::dpi_command(uint8_t port, uint32_t command, bool high_speed) {
  kernel::ScopedMutex hold(lock_);
  const uint8_t p = route(port);
  const uint32_t cmd = high_speed ? (command & ~kDpiLpMode.mask()) : (command | kDpiLpMode.mask());
  r_.write32(MipiIntrStat(p), kSplPktSentInterrupt.mask());
  r_.write32(MipiDpiControl(p), cmd);
  if (!r_.poll32(MipiIntrStat(p), kSplPktSentInterrupt.mask(), kSplPktSentInterrupt.mask(), time_, kSpecialPacketTimeoutUs, kFifoPollUs))
      [[unlikely]] {
    return DsiStatus::FifoTimeout;
  }
  return DsiStatus::Ok;
}

DsiStatus IntelDisplaySklBxtDsiHost::wait_fifo_empty(uint8_t port) {
  kernel::ScopedMutex hold(lock_);
  const uint32_t empty = kLpCtrlFifoEmpty.mask() | kHsCtrlFifoEmpty.mask() | kLpDataFifoEmpty.mask() | kHsDataFifoEmpty.mask();
  if (!r_.poll32(MipiGenFifoStat(route(port)), empty, empty, time_, kDrainTimeoutUs, kFifoPollUs)) [[unlikely]] return DsiStatus::FifoTimeout;
  return DsiStatus::Ok;
}

bool IntelDisplaySklBxtDsiHost::dcs_write(uint8_t port, ConstByteView payload, bool high_speed) {
  if (payload.size() == 0) [[unlikely]] return false;
  DsiPacket p;
  p.data_type = payload.size() == 1 ? dsidt::kDcsShortWrite0 : payload.size() == 2 ? dsidt::kDcsShortWrite1 : dsidt::kDcsLongWrite;
  p.payload = payload;
  p.high_speed = high_speed;
  return send(port, p) == DsiStatus::Ok;
}

bool IntelDisplaySklBxtDsiHost::dcs_read(uint8_t port, uint8_t command, ByteView out) {
  const uint8_t params[1] = {command};
  return read(port, dsidt::kDcsRead, ConstByteView(params), out) == DsiStatus::Ok;
}

// ------------------------------------------------------------------ enable and disable
bool IntelDisplaySklBxtDsi::poll(uint32_t offset, uint32_t mask, uint32_t expected, uint64_t timeout_us) {
  return r_.poll32(offset, mask, expected, time_, timeout_us, kPollUs);
}

DsiStatus IntelDisplaySklBxtDsi::check(const BxtDsiOutput& o, BxtDsiRates* rates, BxtDsiPll* pll, BxtDsiPortValues* values) const {
  if (!bxt_dsi_platform(info_)) [[unlikely]] return DsiStatus::NotSupported;
  DsiStatus s = bxt_dsi_port_values(info_, o, values);
  if (s != DsiStatus::Ok) [[unlikely]] return s;
  s = bxt_dsi_rates(o.config, o.mode, rates);
  if (s != DsiStatus::Ok) [[unlikely]] return s;
  return bxt_dsi_pll(info_, o.config, rates->pixel_clock_khz, o.ports, pll);
}

void IntelDisplaySklBxtDsi::wait_since_off(const VbtMipiConfig& config) {
  if (!ever_off_ || !config.has_pps) return;
  const uint64_t cycle = uint64_t(config.panel_power_cycle_delay) * k100Us;
  const uint64_t since = time_.now_us() - off_us_;
  if (since < cycle) time_.delay_us(cycle - since);
}

DsiStatus IntelDisplaySklBxtDsi::pll_off() {
  r_.clear_bits32(kDsiPllEnable, kPllDoEnable);
  if (!poll(kDsiPllEnable, kPllLocked, 0, kPllLockTimeoutUs)) [[unlikely]] return DsiStatus::PllNotLocked;
  return DsiStatus::Ok;
}

DsiStatus IntelDisplaySklBxtDsi::pll_on(const BxtDsiOutput& o, const BxtDsiPll& pll) {
  // A PLL the firmware left running may not lock again after a change: it is switched fully off first.
  if (r_.read32(kDsiPllEnable) & (kPllDoEnable | kPllLocked)) {
    const DsiStatus s = pll_off();
    if (s != DsiStatus::Ok) [[unlikely]] return s;
  }
  r_.write32(kDsiPllCtl, pll.ctl);
  if (info_.platform == Platform::Broxton) {
    r_.write32(kMipiClockCtl, bxt_mipi_clock_ctl(r_.read32(kMipiClockCtl), pll.link_khz, o.ports));
  } else {
    const GlkEscClock esc = glk_esc_clock(pll.link_khz);
    r_.write32(kTxescClkDiv1, esc.div1);
    r_.write32(kTxescClkDiv2, esc.div2);
  }
  r_.set_bits32(kDsiPllEnable, kPllDoEnable);
  if (!poll(kDsiPllEnable, kPllLocked, kPllLocked, kPllLockTimeoutUs)) [[unlikely]] return DsiStatus::PllNotLocked;
  return DsiStatus::Ok;
}

void IntelDisplaySklBxtDsi::regulator(bool on) {
  if (info_.platform != Platform::Broxton) return;
  if (on) {
    r_.set_bits32(kGtDispPwron, kMipioResetControl);
    r_.write32(kBxtPDsiRegulatorCfg, kStapSelect.mask());
    r_.write32(kBxtPDsiRegulatorTxCtrl, 0);
  } else {
    r_.write32(kBxtPDsiRegulatorCfg, kStapSelect.mask());
    r_.write32(kBxtPDsiRegulatorTxCtrl, kHsIoCtrlSelect.mask());
    r_.clear_bits32(kGtDispPwron, kMipioResetControl);
  }
}

void IntelDisplaySklBxtDsi::prepare(const BxtDsiOutput& o, const BxtDsiPortValues& v) {
  for_each_port(o.ports, [&](uint8_t p) {
    // 1. Pipe select; every interrupt cleared and enabled.
    r_.update32(MipiCtrl(p), kBxtPipeSelectMask.mask(), v.pipe_select);
    r_.write32(MipiIntrStat(p), 0xFFFFFFFFu);
    r_.write32(MipiIntrEn(p), 0xFFFFFFFFu);
    // 2. The D-PHY word; 3. the resolution, the transcoder sizes and the counts.
    r_.write32(MipiDphyParam(p), v.dphy);
    r_.write32(MipiDpiResolution(p), v.resolution);
    r_.write32(BxtMipiTransHactive(p), v.trans_hactive);
    r_.write32(BxtMipiTransVactive(p), v.trans_vactive);
    r_.write32(BxtMipiTransVtotal(p), v.trans_vtotal);
    r_.write32(MipiHactiveAreaCount(p), v.hactive);
    r_.write32(MipiHfpCount(p), v.hfp);
    r_.write32(MipiHsyncPaddingCount(p), v.hsync);
    r_.write32(MipiHbpCount(p), v.hbp);
    r_.write32(MipiVfpCount(p), v.vfp);
    r_.write32(MipiVsyncPaddingCount(p), v.vsync);
    r_.write32(MipiVbpCount(p), v.vbp);
  });
  for_each_port(o.ports, [&](uint8_t p) {
    // 4. Lanes, channel, format; 5. time-outs and init counts (single link: the init count of the unused port as well).
    r_.write32(MipiDsiFuncPrg(p), v.func_prg);
    r_.write32(MipiHsTxTimeout(p), v.hs_tx_timeout);
    r_.write32(MipiLpRxTimeout(p), v.lp_rx_timeout);
    r_.write32(MipiTurnAroundTimeout(p), v.turn_around);
    r_.write32(MipiDeviceResetTimer(p), v.reset_timer);
    if (o.ports != 3) r_.write32(MipiInitCount(p ^ 1u), v.init_count);
    // 6. EOT and the D-PHY defeature bits; the init count.
    r_.write32(MipiEotDisable(p), v.eot_disable);
    r_.write32(MipiInitCount(p), v.init_count);
    // 7. The LP/HS switch counts and the byte-clock equivalents.
    r_.write32(MipiHighLowSwitchCount(p), v.hl_switch);
    r_.write32(MipiLpByteclk(p), v.lp_byteclk);
    if (info_.platform == Platform::GeminiLake) {
      r_.write32(MipiTlpxTimeCount(p), v.lp_byteclk);
      r_.write32(MipiClkLaneTiming(p), v.dphy);
    }
    r_.write32(MipiDbiBwCtrl(p), v.dbi_bw);
    r_.write32(MipiClkLaneSwitchTimeCnt(p), v.clk_lane_switch);
    if (!o.config.command_mode) r_.write32(MipiVideoModeFormat(p), v.video_format);
  });
}

void IntelDisplaySklBxtDsi::unprepare(const BxtDsiOutput& o) {
  if (info_.platform == Platform::GeminiLake) return;   // Gemini Lake prepares again on every enable
  for_each_port(o.ports, [&](uint8_t p) {
    // Commands can still be sent with the clock lane in LP-11.
    r_.write32(MipiDeviceReady(p), 0);
    r_.write32(kMipiClockCtl, bxt_mipi_clock_ctl_cleared(r_.read32(kMipiClockCtl), uint8_t(1u << p)));
    r_.write32(MipiEotDisable(p), kClockstop.mask());
    r_.clear_bits32(MipiDsiFuncPrg(p), kVidModeFormatMask.mask());
    r_.write32(MipiDeviceReady(p), kDeviceReady.mask());
  });
}

DsiStatus IntelDisplaySklBxtDsi::glk_enable_io(const BxtDsiOutput& o, bool* cold) {
  // MIPI mode first (LP wake only sticks with it on), then the IO into reset, LP wake where the port is already ready.
  for_each_port(o.ports, [&](uint8_t p) { r_.set_bits32(MipiCtrl(p), kGlkMipiioEnable.mask()); });
  r_.clear_bits32(MipiCtrl(0), kGlkMipiioResetReleased.mask());
  for_each_port(o.ports, [&](uint8_t p) {
    const bool ready = r_.read32(MipiDeviceReady(p)) & kDeviceReady.mask();
    r_.update32(MipiCtrl(p), kGlkLpWake.mask(), ready ? kGlkLpWake.mask() : 0u);
  });
  bool ok = true;
  for_each_port(o.ports, [&](uint8_t p) { ok &= poll(MipiCtrl(p), kGlkMipiioPortPowered.mask(), kGlkMipiioPortPowered.mask(), kPortWaitUs); });
  if (!ok) [[unlikely]] return DsiStatus::PortNotReady;
  bool c = false;
  for_each_port(o.ports, [&](uint8_t p) { c |= !(r_.read32(MipiDeviceReady(p)) & kDeviceReady.mask()); });
  *cold = c;
  return DsiStatus::Ok;
}

DsiStatus IntelDisplaySklBxtDsi::device_ready(const BxtDsiOutput& o) {
  bool ok = true;
  if (info_.platform == Platform::Broxton) {
    for_each_port(o.ports, [&](uint8_t p) {
      r_.set_bits32(BxtMipiPortCtrl(p), kLpOutputHold.mask());
      time_.delay_us(kLpHoldUs);
    });
    for_each_port(o.ports, [&](uint8_t p) {
      const uint32_t v = r_.read32(MipiDeviceReady(p)) & ~kUlpsStateMask.mask();
      r_.write32(MipiDeviceReady(p), v);
      time_.delay_us(kUlpsStepUs);
      r_.write32(MipiDeviceReady(p), v | kDeviceReady.mask());
    });
    return DsiStatus::Ok;
  }
  // Gemini Lake: the PHY up, the IO out of reset, out of low power, then stop state and the AFE latch.
  for_each_port(o.ports, [&](uint8_t p) { ok &= poll(MipiCtrl(p), kGlkPhyStatusPortReady.mask(), kGlkPhyStatusPortReady.mask(), kPortWaitUs); });
  if (!ok) [[unlikely]] return DsiStatus::PortNotReady;
  r_.set_bits32(MipiCtrl(0), kGlkMipiioResetReleased.mask());
  for_each_port(o.ports, [&](uint8_t p) {
    if (!ok) return;
    if (!(r_.read32(MipiDeviceReady(p)) & kDeviceReady.mask())) {
      r_.update32(MipiDeviceReady(p), kUlpsStateMask.mask() | kDeviceReady.mask(), kDeviceReady.mask());
      time_.delay_us(kColdReadyUs);
      return;
    }
    r_.update32(MipiDeviceReady(p), kUlpsStateMask.mask() | kDeviceReady.mask(), kUlpsStateEnter | kDeviceReady.mask());
    ok &= poll(MipiCtrl(p), kGlkUlpsNotActive.mask(), 0, kPortWaitUs);
    r_.update32(MipiDeviceReady(p), kUlpsStateMask.mask() | kDeviceReady.mask(), kUlpsStateExit.mask() | kDeviceReady.mask());
    r_.update32(MipiDeviceReady(p), kUlpsStateMask.mask() | kDeviceReady.mask(), kUlpsStateNormalOperation | kDeviceReady.mask());
    r_.clear_bits32(MipiCtrl(p), kGlkLpWake.mask());
  });
  if (!ok) [[unlikely]] return DsiStatus::UlpsTimeout;
  for_each_port(o.ports, [&](uint8_t p) { ok &= poll(MipiCtrl(p), kGlkDataLaneStopState.mask(), kGlkDataLaneStopState.mask(), kPortWaitUs); });
  for_each_port(o.ports, [&](uint8_t p) { ok &= poll(BxtMipiPortCtrl(p), kAfeLatchout.mask(), kAfeLatchout.mask(), kPortWaitUs); });
  if (!ok) [[unlikely]] return DsiStatus::PortNotReady;
  return DsiStatus::Ok;
}

DsiStatus IntelDisplaySklBxtDsi::clear_device_ready(const BxtDsiOutput& o) {
  bool ok = true;
  if (info_.platform == Platform::GeminiLake) {
    // Low power: ULPS, the PHY and the IO power going down; then the IO into reset and out of MIPI mode.
    for_each_port(o.ports, [&](uint8_t p) {
      r_.update32(MipiDeviceReady(p), kUlpsStateMask.mask() | kDeviceReady.mask(), kUlpsStateEnter | kDeviceReady.mask());
    });
    for_each_port(o.ports, [&](uint8_t p) { ok &= poll(MipiCtrl(p), kGlkPhyStatusPortReady.mask(), 0, kPortWaitUs); });
    for_each_port(o.ports, [&](uint8_t p) { ok &= poll(MipiCtrl(p), kGlkMipiioPortPowered.mask(), 0, kPortWaitUs); });
    r_.clear_bits32(MipiCtrl(0), kGlkMipiioResetReleased.mask());
    for_each_port(o.ports, [&](uint8_t p) { ok &= poll(MipiCtrl(p), kGlkPhyStatusPortReady.mask(), 0, kPortWaitUs); });
    for_each_port(o.ports, [&](uint8_t p) { r_.clear_bits32(MipiCtrl(p), kGlkMipiioEnable.mask()); });
    return ok ? DsiStatus::Ok : DsiStatus::PortNotReady;
  }
  // Broxton: ULPS enter, exit, enter; the clock lane to LP-00 (AFE latch-out clear); the latch released; device ready off.
  for_each_port(o.ports, [&](uint8_t p) {
    r_.write32(MipiDeviceReady(p), kDeviceReady.mask() | kUlpsStateEnter);
    time_.delay_us(kUlpsStepUs);
    r_.write32(MipiDeviceReady(p), kDeviceReady.mask() | kUlpsStateExit.mask());
    time_.delay_us(kUlpsStepUs);
    r_.write32(MipiDeviceReady(p), kDeviceReady.mask() | kUlpsStateEnter);
    time_.delay_us(kUlpsStepUs);
    ok &= poll(BxtMipiPortCtrl(p), kAfeLatchout.mask(), 0, kAfeOffTimeoutUs);
    r_.clear_bits32(BxtMipiPortCtrl(p), kLpOutputHold.mask());
    time_.delay_us(kLatchOffUs);
    r_.write32(MipiDeviceReady(p), 0);
    time_.delay_us(kUlpsStepUs);
  });
  return ok ? DsiStatus::Ok : DsiStatus::PortNotReady;
}

DsiStatus IntelDisplaySklBxtDsi::port_enable(const BxtDsiOutput& o, const BxtDsiPortValues& v) {
  if (o.config.dual_link == 1) for_each_port(o.ports, [&](uint8_t p) { r_.update32(MipiCtrl(p), kBxtPixelOverlapCntMask.mask(), v.overlap); });
  for_each_port(o.ports, [&](uint8_t p) {
    r_.update32(BxtMipiPortCtrl(p), v.port_ctrl_mask | kDpiEnable.mask(), v.port_ctrl_bits | kDpiEnable.mask());
    (void)r_.read32(BxtMipiPortCtrl(p));   // posting read: the timing generator starts now
  });
  return DsiStatus::Ok;
}

DsiStatus IntelDisplaySklBxtDsi::port_disable(const BxtDsiOutput& o) {
  DsiStatus first = DsiStatus::Ok;
  for_each_port(o.ports, [&](uint8_t p) {
    const DsiStatus s = host_.wait_fifo_empty(p);
    if (s != DsiStatus::Ok && first == DsiStatus::Ok) [[unlikely]] first = s;
  });
  for_each_port(o.ports, [&](uint8_t p) {
    r_.clear_bits32(BxtMipiPortCtrl(p), kDpiEnable.mask());
    (void)r_.read32(BxtMipiPortCtrl(p));
  });
  time_.delay_us(kPortOffWaitUs);
  return first;
}

void IntelDisplaySklBxtDsi::panel_off(const BxtDsiOutput& o) {
  (void)seq_.run(MipiSequence::AssertReset);
  if (o.config.has_pps) time_.delay_us(uint64_t(o.config.panel_off_delay) * k100Us);
  (void)seq_.run(MipiSequence::PowerOff);
  ever_off_ = true;
  off_us_ = time_.now_us();
}

DsiStatus IntelDisplaySklBxtDsi::enable(const BxtDsiOutput& o) {
  if (on_) [[unlikely]] return DsiStatus::BadConfig;
  BxtDsiRates rates;
  BxtDsiPll pll;
  BxtDsiPortValues v;
  DsiStatus s = check(o, &rates, &pll, &v);
  if (s != DsiStatus::Ok) [[unlikely]] return s;
  wait_since_off(o.config);
  bool panel_powered = false;
  // Everything after the PLL is undone by the same teardown, which tolerates ports that never came up.
  auto fail = [&](DsiStatus status) {
    (void)clear_device_ready(o);
    regulator(false);
    (void)pll_off();
    if (panel_powered) panel_off(o);
    host_.set_active(0);
    return status;
  };
  // 1. The PLL and the escape clocks.
  s = pll_on(o, pll);
  if (s != DsiStatus::Ok) [[unlikely]] {
    (void)pll_off();
    return s;
  }
  // 2. Broxton: MIPI IO reset control and the DSI regulator.
  regulator(true);
  // 3. Broxton prepares the ports before the panel powers up.
  if (info_.platform == Platform::Broxton) prepare(o, v);
  host_.set_active(o.ports);
  for_each_port(o.ports, [&](uint8_t p) { host_.forget_return_size(p); });
  // 4. Power On, the panel-on delay, Deassert Reset.
  panel_powered = true;
  s = seq_.run(MipiSequence::PowerOn);
  if (s != DsiStatus::Ok) [[unlikely]] return fail(s);
  if (o.config.has_pps) time_.delay_us(uint64_t(o.config.panel_on_delay) * k100Us);
  s = seq_.run(MipiSequence::DeassertReset);
  if (s != DsiStatus::Ok) [[unlikely]] return fail(s);
  // 5. Gemini Lake: the MIPI IO; a cold boot prepares before device ready, a warm one after leaving ULPS.
  cold_ = false;
  if (info_.platform == Platform::GeminiLake) {
    s = glk_enable_io(o, &cold_);
    if (s != DsiStatus::Ok) [[unlikely]] return fail(s);
    if (cold_) prepare(o, v);
  }
  // 6. Device ready (LP-11).
  s = device_ready(o);
  if (s != DsiStatus::Ok) [[unlikely]] return fail(s);
  if (info_.platform == Platform::GeminiLake && !cold_) prepare(o, v);
  // 7. The panel's initialisation commands, in LP.
  s = seq_.run(MipiSequence::InitOtp);
  if (s != DsiStatus::Ok) [[unlikely]] return fail(s);
  if (o.config.command_mode) {
    // 8. Command mode: maximum return packet 32 bytes, Tear On, Display On.
    for_each_port(o.ports, [&](uint8_t p) {
      r_.write32(MipiMaxReturnPktSize(p), kMaxReturnPktSizeMask.place(32));
      host_.forget_return_size(p);
    });
    s = seq_.run(MipiSequence::TearOn);
    if (s == DsiStatus::Ok) s = seq_.run(MipiSequence::DisplayOn);
    if (s != DsiStatus::Ok) [[unlikely]] return fail(s);
  } else {
    // 9. Video mode: TURN_ON, 100 ms, Display On, then the port.
    for_each_port(o.ports, [&](uint8_t p) {
      if (s == DsiStatus::Ok) s = host_.dpi_command(p, kTurnOn.mask(), false);
    });
    if (s != DsiStatus::Ok) [[unlikely]] return fail(s);
    time_.delay_us(kDisplayOnWaitUs);
    s = seq_.run(MipiSequence::DisplayOn);
    if (s != DsiStatus::Ok) [[unlikely]] return fail(s);
    s = port_enable(o, v);
    if (s != DsiStatus::Ok) [[unlikely]] return fail(s);
  }
  // 10. Backlight On.
  if (!hooks_.backlight(true)) [[unlikely]] {
    if (!o.config.command_mode) (void)port_disable(o);
    return fail(DsiStatus::HookFailed);
  }
  s = seq_.run(MipiSequence::BacklightOn);
  if (s != DsiStatus::Ok) [[unlikely]] {
    (void)hooks_.backlight(false);
    if (!o.config.command_mode) (void)port_disable(o);
    return fail(s);
  }
  on_ = true;
  return DsiStatus::Ok;
}

DsiStatus IntelDisplaySklBxtDsi::disable(const BxtDsiOutput& o) {
  if (!on_) return DsiStatus::Ok;
  DsiStatus first = DsiStatus::Ok;
  auto note = [&](DsiStatus s) {
    if (s != DsiStatus::Ok && first == DsiStatus::Ok) [[unlikely]] first = s;
  };
  // Backlight off; in video mode SHUTDOWN in LP and 10 ms.
  note(seq_.run(MipiSequence::BacklightOff));
  if (!hooks_.backlight(false)) [[unlikely]] note(DsiStatus::HookFailed);
  if (!o.config.command_mode) {
    for_each_port(o.ports, [&](uint8_t p) { note(host_.dpi_command(p, kShutdown.mask(), false)); });
    time_.delay_us(kShutdownWaitUs);
    // (The caller has stopped the pipe and planes.) The FIFOs drain, the timing generator stops.
    note(port_disable(o));
  }
  unprepare(o);
  if (o.config.command_mode) note(seq_.run(MipiSequence::TearOff));
  note(seq_.run(MipiSequence::DisplayOff));
  // LP-00, the regulator and the PLL off, then the panel's reset and power.
  note(clear_device_ready(o));
  regulator(false);
  note(pll_off());
  host_.set_active(0);
  panel_off(o);
  on_ = false;
  return first;
}

}  // namespace hardware::intel_display_skl
