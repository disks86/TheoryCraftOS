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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Dsi.hpp"

namespace hardware::vc4_display {

using namespace rp1reg;

namespace {

constexpr uint64_t kRefDivMaxHz = 40'000'000, kRefDivMinHz = 5'000'000;
constexpr uint32_t kMaxN = 100, kMaxHalfM = 150;
constexpr uint64_t kMinLaneMbps = 80, kMaxLaneMbps = 1500;
constexpr uint64_t kMaxPixelKhz = 200000;
constexpr uint64_t kEscapeMaxHz = 20'000'000;
constexpr uint32_t kTimeoutClockDivider = 0x50, kLpRxTimeout = 0x40, kBtaTimeout = 0xd00;
constexpr uint32_t kPllDividerFromRegisters = 0x30;
constexpr uint32_t kLpShift = 0, kHsToLpShift = 16;   // PHY_TMR_LPCLK_CFG / PHY_TMR_CFG: LP to HS from bit 0, HS to LP from bit 16
constexpr uint32_t kOutvactShift = 16, kTimeoutShift = 16, kTimeoutDividerShift = 8;
constexpr uint32_t kPllLocked = 1u << 0;
constexpr uint32_t kLaneStop[4] = {1u << 4, 1u << 7, 1u << 9, 1u << 11};
constexpr uint64_t kPllPolls = 16384, kLanePolls = 1024, kPhyPollUs = 10;
constexpr uint64_t kFifoPolls = 256, kReadPolls = 1024, kCommandPollUs = 100;
constexpr uint32_t kMatchLineDsi = 4095;
constexpr uint32_t kLpVideoMask = (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11) | (1u << 12) | (1u << 13);   // LP_VSA .. LP_HFP

constexpr uint32_t masks(uint32_t r, uint32_t g, uint32_t b) { return kDmaImaskR.place(r) | kDmaImaskG.place(g) | kDmaImaskB.place(b); }
constexpr uint32_t outputs(uint32_t r, uint32_t g, uint32_t b) { return kDmaShiftOr.place(r) | kDmaShiftOg.place(g) | kDmaShiftOb.place(b); }

uint64_t distance(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

}  // namespace

uint32_t rp1_dsi_bpp(Rp1DsiFormat format) {
  switch (format) {
    case Rp1DsiFormat::Rgb888:
    case Rp1DsiFormat::Rgb666: return 24;
    case Rp1DsiFormat::Rgb666Packed: return 18;
    case Rp1DsiFormat::Rgb565: return 16;
  }
  return 24;
}

uint32_t rp1_dsi_color_coding(Rp1DsiFormat format) {
  switch (format) {
    case Rp1DsiFormat::Rgb565: return 0x000;
    case Rp1DsiFormat::Rgb666Packed: return 0x003;
    case Rp1DsiFormat::Rgb666: return 0x104;
    case Rp1DsiFormat::Rgb888: return 0x005;
  }
  return 0x005;
}

uint64_t rp1_dsi_byte_clock(uint32_t clock_khz, uint32_t bpp, uint32_t lanes) {
  if (lanes == 0) [[unlikely]] return kRp1DsiMinByteHz;
  const uint64_t khz = clock_khz < kMaxPixelKhz ? clock_khz : kMaxPixelKhz;
  const uint64_t byte = uint64_t{bpp} * 125 * khz / lanes;
  return byte < kRp1DsiMinByteHz ? kRp1DsiMinByteHz : byte > kRp1DsiMaxByteHz ? kRp1DsiMaxByteHz : byte;
}

Optional<Rp1DphyPll> rp1_dphy_pll(uint64_t refclk_hz, uint64_t vco_hz) {
  if (refclk_hz == 0 || vco_hz == 0) [[unlikely]] return {};
  Rp1DphyPll best{0, 0, 0};
  uint64_t best_error = vco_hz;
  for (uint32_t n = 1 + static_cast<uint32_t>(refclk_hz / kRefDivMaxHz); n * kRefDivMinHz <= refclk_hz && n < kMaxN; ++n) {
    const uint64_t half_m = (uint64_t{n} * vco_hz + refclk_hz) / (2 * refclk_hz);   // nearest of n * vco / (2 * refclk)
    if (half_m >= kMaxHalfM) continue;
    const uint64_t rate = 2 * half_m * refclk_hz / n;
    const uint64_t error = distance(rate, vco_hz);
    if (error < best_error) {
      best = {n, static_cast<uint32_t>(2 * half_m), rate};
      best_error = error;
      if (error == 0) break;
    }
  }
  if (best.n == 0 || 64 * best_error >= vco_hz) [[unlikely]] return {};
  return best;
}

const table::Rp1DphyRow* rp1_dphy_row(uint64_t lane_rate_hz) {
  const uint64_t mbps = lane_rate_hz / 1'000'000;
  if (mbps < kMinLaneMbps || mbps > kMaxLaneMbps) [[unlikely]] return nullptr;
  for (const table::Rp1DphyRow& row : table::kRp1Dphy)
    if (mbps <= row.max_mbps) return &row;
  return &table::kRp1Dphy[sizeof(table::kRp1Dphy) / sizeof(table::kRp1Dphy[0]) - 1];
}

Optional<Rp1DsiPlan> rp1_dsi_plan(const Rp1DsiPanel& panel, const DisplayMode& mode) {
  if (panel.lanes == 0 || panel.lanes > 4 || panel.virtual_channel > 3) [[unlikely]] return {};
  if (!mode_is_ordered(mode) || mode.interlaced || mode.clock_khz == 0) [[unlikely]] return {};
  Rp1DsiPlan p{};
  const uint64_t lanes = panel.lanes;
  p.bpp = rp1_dsi_bpp(panel.format);
  const uint64_t bpp = p.bpp;
  const uint64_t nominal_byte = rp1_dsi_byte_clock(mode.clock_khz, p.bpp, panel.lanes);
  const Optional<Rp1DphyPll> pll = rp1_dphy_pll(kRp1DsiRefclkHz, 8 * nominal_byte);
  if (!pll.has_value()) [[unlikely]] return {};
  p.pll = pll.value();
  p.row = rp1_dphy_row(p.pll.vco_hz);
  if (!p.row) [[unlikely]] return {};
  p.byte_clock_hz = p.pll.vco_hz >> 3;

  // Step 3. Burst and sync events are never set together: on this host that selects sync pulses.
  uint32_t video = kLpVideoMask | kDsiVidModeCfgLpCmdEn.place(panel.lp_commands);
  if (panel.burst)
    video |= kRp1DsiModeBurst;
  else if (!panel.sync_pulses)
    video |= kRp1DsiModeSyncEvents;
  else if (8 * lanes > bpp)
    video &= ~kDsiVidModeCfgLpHbpEn.mask();
  p.vid_mode_cfg = video;
  // Step 4.
  p.cmd_mode_cfg = panel.lp_commands ? kRp1DsiCmdAllLp : 0;
  p.pckhdl_cfg = kDsiPckhdlCfgBtaEn.mask() | kDsiPckhdlCfgEotpTxEn.place(!panel.no_eot);
  // Step 5.
  uint64_t timeout = bpp * mode.htotal * mode.vdisplay / (7 * kTimeoutClockDivider * lanes);
  if (timeout > 0xffff) timeout = 0;
  p.to_cnt_cfg = static_cast<uint32_t>(timeout << kTimeoutShift) | kLpRxTimeout;
  const uint64_t escape = 1 + nominal_byte / kEscapeMaxHz;
  p.escape_divider = static_cast<uint32_t>(escape < 2 ? 2 : escape);
  p.clkmgr_cfg = (kTimeoutClockDivider << kTimeoutDividerShift) | p.escape_divider;
  // Step 6: in byte clocks and lines.
  p.packet_size = mode.hdisplay;
  p.hsa = static_cast<uint32_t>(bpp * (mode.hsync_end - mode.hsync_start) / (8 * lanes));
  p.hbp = static_cast<uint32_t>(bpp * (mode.htotal - mode.hsync_end) / (8 * lanes));
  p.hline = static_cast<uint32_t>(bpp * mode.htotal / (8 * lanes));
  p.vsa = mode.vsync_end - mode.vsync_start;
  p.vbp = mode.vtotal - mode.vsync_end;
  p.vfp = mode.vsync_start - mode.vdisplay;
  p.vactive = mode.vdisplay;
  // Step 8: how many LP bytes fit in a blanking line (outvact).
  int64_t command = mode.htotal;
  if (panel.sync_pulses) command -= mode.hsync_end - mode.hsync_start;
  command = (static_cast<int64_t>(bpp) * command - 64) / static_cast<int64_t>(8 * lanes);
  command -= p.row->data_hs_to_lp;
  command -= p.row->data_lp_to_hs;
  command = command / static_cast<int64_t>(p.escape_divider) - 24;
  const uint32_t outvact = command < 0 ? 0 : static_cast<uint32_t>(command >> 4);
  p.lp_cmd_tim = outvact << kOutvactShift;
  p.lpclk_ctrl = panel.non_continuous_clock ? 3 : 1;
  // Step 10: the DPI clock, on the byte clock when that gives an exact ratio.
  p.dpi_source = bpp >= 8 * lanes ? ClockSource::DsiByteClock : ClockSource::PllSys;
  p.dpi_hz = 4 * lanes * p.byte_clock_hz / (bpp / 2);
  if (p.dpi_hz == 0 || p.dpi_hz > kClocks[static_cast<uint32_t>(Clock::Mipi0Dpi)].max_hz) [[unlikely]] return {};
  return p;
}

Rp1ColourWords rp1_dsi_colour(Rp1Format framebuffer, Rp1DsiFormat format) {
  Rp1ColourWords w = rp1_input_words(framebuffer, false);
  const uint32_t bpp = w.rgbsz & kDmaRgbszBpp.mask();
  switch (format) {
    case Rp1DsiFormat::Rgb565:
      w.shift |= outputs(15, 10, 4);
      w.omask = masks(0x3e0, 0x3f0, 0x3e0);
      w.rgbsz = bpp;
      break;
    case Rp1DsiFormat::Rgb666Packed:
      w.shift |= outputs(17, 11, 5);
      w.omask = masks(0x3f0, 0x3f0, 0x3f0);
      w.rgbsz = bpp;
      break;
    case Rp1DsiFormat::Rgb666:
      w.shift |= outputs(21, 13, 5);
      w.omask = masks(0x3f0, 0x3f0, 0x3f0);
      w.rgbsz = bpp;
      break;
    case Rp1DsiFormat::Rgb888:
      w.shift |= outputs(23, 15, 7);
      w.omask = masks(0x3fc, 0x3fc, 0x3fc);
      break;   // RGBSZ keeps the input widths
  }
  return w;
}

uint32_t rp1_dsi_header(uint8_t data_type, uint8_t virtual_channel, ConstByteView tx, bool is_long) {
  uint32_t data = 0;
  if (is_long) {
    data = static_cast<uint32_t>(tx.size()) & 0xffff;
  } else {
    if (tx.size() > 0) data |= tx[0];
    if (tx.size() > 1) data |= uint32_t{tx[1]} << 8;
  }
  return (data_type & 0x3fu) | ((virtual_channel & 3u) << 6) | (data << 8);
}

Rp1Status Rp1Dsi::bind() {
  if (bound_) return Rp1Status::Ok;
  if (panel_.lanes == 0 || panel_.lanes > 4 || panel_.virtual_channel > 3) [[unlikely]] return Rp1Status::BadMode;
  if (clocks_.set_rate(cfg_clock(), ClockSource::Xosc, kXoscHz, kRp1MipiCfgHz) != Rp1ClockStatus::Ok) [[unlikely]] return Rp1Status::ClockFailed;
  clocks_.enable(cfg_clock());
  mipi_.write32(kMipiCfg, 0);
  mipi_.write32(kMipiInte, kRp1MipiDmaInterrupt);
  bound_ = true;
  return Rp1Status::Ok;
}

void Rp1Dsi::unbind() {
  if (!bound_) return;
  if (enabled_) disable();
  mipi_.write32(kMipiInte, 0);
  clocks_.disable(cfg_clock());
  bound_ = false;
}

Rp1Status Rp1Dsi::check(const DisplayMode& mode) const {
  if (!rp1_dsi_plan(panel_, mode).has_value() || !rp1_dma_timing(mode).has_value()) [[unlikely]] return Rp1Status::BadMode;
  return Rp1Status::Ok;
}

void Rp1Dsi::phy_write(uint8_t code, uint8_t data) {
  host_.write32(kDsiPhyTstCtrl1, kDsiPhyTstCtrl1Testdin.place(code) | kDsiPhyTstCtrl1Testen.mask());
  host_.write32(kDsiPhyTstCtrl0, 0);   // TESTCLK low latches the code
  host_.write32(kDsiPhyTstCtrl1, kDsiPhyTstCtrl1Testdin.place(data));
  host_.write32(kDsiPhyTstCtrl0, kDsiPhyTstCtrl0Testclk.mask());   // the rising edge writes the data
}

Rp1Status Rp1Dsi::enable(const DisplayMode& mode) {
  if (!bound_) [[unlikely]] return Rp1Status::NotEnabled;
  if (enabled_) [[unlikely]] return Rp1Status::Busy;
  if (check(mode) != Rp1Status::Ok) [[unlikely]] return Rp1Status::BadMode;
  const Rp1DsiPlan p = rp1_dsi_plan(panel_, mode).value();

  // Steps 2 to 6.
  host_.write32(kDsiPhyIfCfg, panel_.lanes - 1u);
  host_.write32(kDsiDpiCfgPol, 0);
  host_.write32(kDsiGenVcid, panel_.virtual_channel);
  host_.write32(kDsiDpiColorCoding, rp1_dsi_color_coding(panel_.format));
  host_.write32(kDsiVidModeCfg, p.vid_mode_cfg);
  host_.write32(kDsiCmdModeCfg, p.cmd_mode_cfg);
  host_.write32(kDsiPckhdlCfg, p.pckhdl_cfg);
  host_.write32(kDsiModeCfg, 1);
  host_.write32(kDsiToCntCfg, p.to_cnt_cfg);
  host_.write32(kDsiBta, kBtaTimeout);
  host_.write32(kDsiClkmgrCfg, p.clkmgr_cfg);
  host_.write32(kDsiVidPktSize, p.packet_size);
  host_.write32(kDsiVidNumChunks, 0);
  host_.write32(kDsiVidNullSize, 0);
  host_.write32(kDsiVidHsaTime, p.hsa);
  host_.write32(kDsiVidHbpTime, p.hbp);
  host_.write32(kDsiVidHlineTime, p.hline);
  host_.write32(kDsiVidVsaLines, p.vsa);
  host_.write32(kDsiVidVbpLines, p.vbp);
  host_.write32(kDsiVidVfpLines, p.vfp);
  host_.write32(kDsiVidVactiveLines, p.vactive);

  // Step 7: the PHY out of reset with its PLL and lane polarities.
  const uint32_t testclk = kDsiPhyTstCtrl0Testclk.mask();
  host_.write32(kDsiPhyrstz, 0);
  host_.write32(kDsiPhyTstCtrl0, testclk);
  host_.write32(kDsiPhyTstCtrl1, 0);
  host_.write32(kDsiPhyTstCtrl0, testclk | kDsiPhyTstCtrl0Testclr.mask());
  time_.delay_us(1);
  host_.write32(kDsiPhyTstCtrl0, testclk);
  time_.delay_us(1);
  phy_write(kDphyHsRxLane0, static_cast<uint8_t>(p.row->hsfreqrange << 1));
  phy_write(kDphyPllDividerControl, kPllDividerFromRegisters);
  phy_write(kDphyPllInputDivider, static_cast<uint8_t>(p.pll.n - 1));
  phy_write(kDphyPllLoopDivider, static_cast<uint8_t>(0x80 | ((p.pll.m - 1) >> 5)));
  phy_write(kDphyPllLoopDivider, static_cast<uint8_t>((p.pll.m - 1) & 0x1f));
  for (uint32_t lane = 0; lane < 5; ++lane) phy_write(kDphyPnSwap[lane], (panel_.pn_swap >> lane) & 1u);
  time_.delay_us(1);
  host_.write32(kDsiPhyrstz, kDsiPhyrstzShutdownz.mask());
  time_.delay_us(1);
  host_.write32(kDsiPhyrstz, kDsiPhyrstzShutdownz.mask() | kDsiPhyrstzRstz.mask());

  // Step 8.
  host_.write32(kDsiPhyTmrLpclkCfg, (uint32_t{p.row->clock_lp_to_hs} << kLpShift) | (uint32_t{p.row->clock_hs_to_lp} << kHsToLpShift));
  host_.write32(kDsiPhyTmrCfg, (uint32_t{p.row->data_lp_to_hs} << kLpShift) | (uint32_t{p.row->data_hs_to_lp} << kHsToLpShift));
  host_.write32(kDsiDpiLpCmdTim, p.lp_cmd_tim);

  // Step 9.
  plan_ = p;
  mode_ = mode;
  enabled_ = true;   // from here on a failure runs disable()
  if (!host_.poll32(kDsiPhyStatus, kPllLocked, kPllLocked, time_, kPllPolls * kPhyPollUs, kPhyPollUs)) [[unlikely]] {
    disable();
    return Rp1Status::PllTimeout;
  }
  host_.write32(kDsiLpclkCtrl, p.lpclk_ctrl);
  host_.write32(kDsiPhyTstCtrl0, testclk);
  host_.write32(kDsiPwrUp, 1);

  // Step 10.
  const uint64_t parent = clocks_.source_rate(p.dpi_source, p.byte_clock_hz);
  if (clocks_.set_rate(dpi_clock(), p.dpi_source, parent, p.dpi_hz) != Rp1ClockStatus::Ok) [[unlikely]] {
    disable();
    return Rp1Status::ClockFailed;
  }
  clocks_.enable(dpi_clock());
  uint32_t lanes = 0;
  for (uint32_t i = 0; i < panel_.lanes; ++i) lanes |= kLaneStop[i];
  if (!host_.poll32(kDsiPhyStatus, lanes, lanes, time_, kLanePolls * kPhyPollUs, kPhyPollUs)) [[unlikely]] {
    disable();
    return Rp1Status::LaneTimeout;
  }
  return Rp1Status::Ok;
}

Rp1Status Rp1Dsi::start_video(const Rp1Framebuffer& framebuffer) {
  if (!enabled_) [[unlikely]] return Rp1Status::NotEnabled;
  if (video_) [[unlikely]] return Rp1Status::Busy;
  if (!rp1_framebuffer_fits(framebuffer, mode_)) [[unlikely]] return Rp1Status::BadFramebuffer;
  const Optional<Rp1DmaTiming> timing = rp1_dma_timing(mode_);
  if (!timing.has_value()) [[unlikely]] return Rp1Status::BadMode;
  host_.write32(kDsiModeCfg, 0);
  if (dma_.busy()) (void)dma_.stop(true);
  Rp1DmaSetup setup;
  setup.colour = rp1_dsi_colour(framebuffer.format, panel_.format);
  setup.timing = timing.value();
  setup.all_enables = true;
  setup.match_line = kMatchLineDsi;
  if (!dma_.setup(setup)) [[unlikely]] {
    (void)dma_.stop(true);
    host_.write32(kDsiModeCfg, 1);
    return Rp1Status::Busy;
  }
  dma_.flip(framebuffer.address, framebuffer.pitch);
  framebuffer_ = framebuffer;
  video_ = true;
  return Rp1Status::Ok;
}

Rp1Status Rp1Dsi::flip(const Rp1Framebuffer& framebuffer) {
  if (!video_) [[unlikely]] return Rp1Status::NotEnabled;
  if (framebuffer.format != framebuffer_.format || !rp1_framebuffer_fits(framebuffer, mode_)) [[unlikely]] return Rp1Status::BadFramebuffer;
  dma_.flip(framebuffer.address, framebuffer.pitch);
  framebuffer_ = framebuffer;
  return Rp1Status::Ok;
}

bool Rp1Dsi::stop_video(bool poll) {
  if (!video_) return true;
  const bool drained = dma_.stop(poll);
  host_.write32(kDsiModeCfg, 1);
  video_ = false;
  return drained;
}

void Rp1Dsi::disable() {
  if (!enabled_) return;
  if (video_) (void)stop_video(true);
  host_.write32(kDsiModeCfg, 1);
  host_.write32(kDsiLpclkCtrl, 2);
  host_.write32(kDsiPwrUp, 0);
  host_.write32(kDsiPhyrstz, 0);
  clocks_.disable(dpi_clock());
  enabled_ = false;
}

bool Rp1Dsi::wait_fifos_empty() {
  return host_.poll32(kDsiCmdPktStatus, 0xf, kRp1DsiFifosEmpty, time_, kFifoPolls * kCommandPollUs, kCommandPollUs);
}

Rp1Status Rp1Dsi::transfer(const Rp1DsiMessage& message, uint32_t* received) {
  if (received) *received = 0;
  if (!enabled_) [[unlikely]] return Rp1Status::NotEnabled;
  const bool is_long = dsi_type_is_long(message.data_type);
  const bool is_read = dsi_type_is_read(message.data_type);
  if ((!is_long && message.tx.size() > 2) || (is_long && message.tx.size() > 0xffff) || (is_read && message.rx.size() == 0)) [[unlikely]]
    return Rp1Status::BadMessage;
  if (!wait_fifos_empty()) [[unlikely]] return Rp1Status::FifoTimeout;
  host_.update32(kDsiVidModeCfg, kDsiVidModeCfgLpCmdEn.mask(), kDsiVidModeCfgLpCmdEn.place(message.low_power));
  host_.write32(kDsiCmdModeCfg, (message.low_power ? kRp1DsiCmdAllLp : 0) | (message.request_ack ? kRp1DsiCmdAckRequest : 0));
  if (is_long) {
    const ConstByteView tx = message.tx;
    for (uint64_t at = 0; at < tx.size(); at += 4) {
      uint32_t word = 0;
      for (uint64_t i = 0; i < 4 && at + i < tx.size(); ++i) word |= uint32_t{tx[at + i]} << (8 * i);
      host_.write32(kDsiGenPldData, word);
    }
  }
  host_.write32(kDsiGenHdr, rp1_dsi_header(message.data_type, panel_.virtual_channel, message.tx, is_long));
  if (!wait_fifos_empty()) [[unlikely]] return Rp1Status::FifoTimeout;
  if (!is_read) return Rp1Status::Ok;

  // The answer: wait until no read is in progress and the read FIFO holds data, then read words while it is not empty.
  if (!host_.poll32(kDsiCmdPktStatus, kRp1DsiReadBusy | kRp1DsiReadEmpty, 0, time_, kReadPolls * kCommandPollUs, kCommandPollUs)) [[unlikely]]
    return Rp1Status::ReadFailed;
  const ByteView rx = message.rx;
  uint64_t got = 0;
  while (got < rx.size()) {
    if (host_.read32(kDsiCmdPktStatus) & kRp1DsiReadEmpty) break;
    const uint32_t word = host_.read32(kDsiGenPldData);
    for (uint64_t i = 0; i < 4 && got < rx.size(); ++i, ++got) rx[got] = static_cast<uint8_t>(word >> (8 * i));
  }
  if (received) *received = static_cast<uint32_t>(got);
  return got > 0 ? Rp1Status::Ok : Rp1Status::ReadFailed;
}

uint32_t Rp1Dsi::interrupt() {
  const uint32_t flags = dma_.interrupt();
  if (flags & kRp1DmaReady) __atomic_fetch_add(&vblanks_, 1, __ATOMIC_ACQ_REL);
  return flags;
}

}  // namespace hardware::vc4_display
