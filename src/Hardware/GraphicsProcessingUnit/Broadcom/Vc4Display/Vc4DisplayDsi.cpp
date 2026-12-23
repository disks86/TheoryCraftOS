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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"

namespace hardware::vc4_display {

using namespace reg;
using driver::ResourceStatus;

namespace {

constexpr const char* kClockPhy = "phy";
constexpr const char* kClockEscape = "escape";
constexpr const char* kClockPixel = "pixel";

constexpr uint64_t div_round_up(uint64_t a, uint64_t b) { return (a + b - 1) / b; }
bool fits(driver::RegisterField field, uint64_t value) { return value <= field.take(~uint32_t{0}); }

// MIPI DSI data types with a long packet (word count + payload) and the read requests.
constexpr uint8_t kLongTypes[] = {0x09, 0x19, 0x29, 0x39, 0x0c, 0x1c, 0x2c, 0x0d, 0x1d, 0x3d, 0x0e, 0x1e, 0x2e, 0x3e};
constexpr uint8_t kReadTypes[] = {0x04, 0x14, 0x24, 0x06};

// The events the waiter cares about, in a port-independent form (bits of events_).
constexpr uint32_t kEventDone = 1u << 0;
constexpr uint32_t kEventHstx = 1u << 1;

}  // namespace

// The parts of the two register maps that differ (Vc4Display.Registers.md, Vc4Display.Downstream.md section 1).
struct DsiPortMap {
  uint32_t ctrl, txpkt1c, txpkt1h, rxpkt1h, cmd_fifo, pix_fifo, disp0, disp1, int_stat, int_en, stat;
  uint32_t hstx_to, lprx_to, ta_to, pr_to, phyc, hs_clt0, afec0, afec1, id;
  uint32_t fifo_resets, done, done_enable, dir_rtf, hstx, errors;
  uint32_t phyc_clane_enable, phyc_hs_continuous, phyc_clane_ulps;
  driver::RegisterField phyc_esc;
  uint32_t afec0_reset, afec0_latch_ulps, afec0_pd, afec0_pd_bg, afec0_pd_dlanes;
  uint32_t stat_err_cont_lp1;
};

namespace {

constexpr uint32_t kDsi0Errors = kDsi0IntErrSyncEsc | kDsi0IntErrControl | kDsi0IntErrContLp0 | kDsi0IntErrContLp1 | kDsi0IntHstxTo |
                                 kDsi0IntLprxTo | kDsi0IntTaTo | kDsi0IntPrTo;
constexpr uint32_t kDsi1Errors = kDsi1IntErrSyncEsc | kDsi1IntErrControl | kDsi1IntErrContLp0 | kDsi1IntErrContLp1 | kDsi1IntHstxTo |
                                 kDsi1IntLprxTo | kDsi1IntTaTo | kDsi1IntPrTo;

// The timing registers sit in a block of eight consecutive words on both ports (HS_CLT0 .. HS_DLT7).
const DsiPortMap kMaps[2] = {
    {kDsi0Ctrl, kDsi0Txpkt1c, kDsi0Txpkt1h, kDsi0Rxpkt1h, kDsi0TxpktCmdFifo, kDsi0TxpktPixFifo, kDsi0Disp0Ctrl, kDsi0Disp1Ctrl, kDsi0IntStat,
     kDsi0IntEn, kDsi0Stat, kDsi0HstxToCnt, kDsi0LprxToCnt, kDsi0TaToCnt, kDsi0PrToCnt, kDsi0Phyc, kDsi0HsClt0, kDsi0PhyAfec0, kDsi0PhyAfec1,
     kDsi0Id, kDsiCtrlClrLdf | kDsi0CtrlClrPbcf | kDsi0CtrlClrCpbcf | kDsi0CtrlClrPdf | kDsi0CtrlClrCdf, kDsi0IntCmdcDone.mask(),
     kDsi0IntCmdcDone.place(kDsi0IntCmdcDoneNoRepeat), kDsi0IntPhyDirRtf, kDsi0IntHstxTo, kDsi0Errors, kDsi0PhycClaneEnable,
     kDsi0PhycHsClkContinuous, kDsi0PhycClaneUlps, kDsi0PhycEscClkLpdt, kDsi0PhyAfec0Reset, kDsi0PhyAfec0LatchUlps, kDsi0PhyAfec0Pd,
     kDsi0PhyAfec0PdBg, kDsi0PhyAfec0PdDlane1, kDsi0IntErrContLp1},
    {kDsi1Ctrl, kDsi1Txpkt1c, kDsi1Txpkt1h, kDsi1Rxpkt1h, kDsi1TxpktCmdFifo, kDsi1TxpktPixFifo, kDsi1Disp0Ctrl, kDsi1Disp1Ctrl, kDsi1IntStat,
     kDsi1IntEn, kDsi1Stat, kDsi1HstxToCnt, kDsi1LprxToCnt, kDsi1TaToCnt, kDsi1PrToCnt, kDsi1Phyc, kDsi1HsClt0, kDsi1PhyAfec0, kDsi1PhyAfec1,
     kDsi1Id, kDsiCtrlClrLdf | kDsi1CtrlClrRxf | kDsi1CtrlClrPdf | kDsi1CtrlClrCdf, kDsi1IntTxpkt1Done, kDsi1IntTxpkt1Done, kDsi1IntPhyDirRtf,
     kDsi1IntHstxTo, kDsi1Errors, kDsi1PhycClaneEnable, kDsi1PhycHsClkContinuous, kDsi1PhycClaneUlps, kDsi1PhycEscClkLpdt,
     kDsi1PhyAfec0Reset, kDsi1PhyAfec0LatchUlps, kDsi1PhyAfec0Pd, kDsi1PhyAfec0PdBg,
     kDsi1PhyAfec0PdDlane1 | kDsi1PhyAfec0PdDlane2 | kDsi1PhyAfec0PdDlane3, kDsi1StatErrContLp1},
};
static_assert(kDsi0HsDlt7 - kDsi0HsClt0 == 7 * 4 && kDsi1HsDlt7 - kDsi1HsClt0 == 7 * 4);

// The lane bits of ULPS (12.11): data lanes in use, and the clock lane when it may stop. STAT uses the DSI1 layout on both ports, as Linux does.
struct UlpsMasks {
  uint32_t phyc, stat_ulps, stat_stop;
};
UlpsMasks ulps_masks(const DsiPanel& panel, uint32_t phyc_clane_ulps) {
  constexpr uint32_t kPhyc[4] = {kDsiPhycDlane0Ulps, kDsiPhycDlane1Ulps, kDsiPhycDlane2Ulps, kDsiPhycDlane3Ulps};
  constexpr uint32_t kUlps[4] = {kDsi1StatPhyD0Ulps, kDsi1StatPhyD1Ulps, kDsi1StatPhyD2Ulps, kDsi1StatPhyD3Ulps};
  constexpr uint32_t kStop[4] = {kDsi1StatPhyD0Stop, kDsi1StatPhyD1Stop, kDsi1StatPhyD2Stop, kDsi1StatPhyD3Stop};
  UlpsMasks m{0, 0, 0};
  for (uint32_t lane = 0; lane < panel.lanes && lane < 4; ++lane) {
    m.phyc |= kPhyc[lane];
    m.stat_ulps |= kUlps[lane];
    m.stat_stop |= kStop[lane];
  }
  if (panel.non_continuous_clock) {
    m.phyc |= phyc_clane_ulps;
    m.stat_ulps |= kDsi1StatPhyClockUlps;
    m.stat_stop |= kDsi1StatPhyClockStop;
  }
  return m;
}

}  // namespace

// --- arithmetic

uint32_t dsi_divider(const DsiPanel& panel) {
  const uint32_t lanes = panel.lanes ? panel.lanes : 1;
  switch (panel.format) {
    case DsiFormat::Rgb888:
    case DsiFormat::Rgb666: return 24 / lanes;
    case DsiFormat::Rgb666Packed: return 18 / lanes;
    case DsiFormat::Rgb565: return 16 / lanes;
  }
  return 24 / lanes;
}

uint32_t dsi_pformat(DsiFormat format) {
  switch (format) {
    case DsiFormat::Rgb888: return kDsiPformatRgb888;
    case DsiFormat::Rgb666: return kDsiPformatRgb666;
    case DsiFormat::Rgb666Packed: return kDsiPformatRgb666Packed;
    case DsiFormat::Rgb565: return kDsiPformatRgb565;
  }
  return kDsiPformatRgb888;
}

Optional<DisplayMode> dsi_mode_fixup(const DisplayMode& mode, uint32_t dsi_divider, uint64_t pll_parent_hz) {
  if (mode.clock_khz == 0 || dsi_divider == 0) [[unlikely]] return {};
  if (pll_parent_hz == 0) return mode;
  const uint64_t wanted = uint64_t{mode.clock_khz} * 1000 * dsi_divider;
  uint32_t divider = 1;
  while (divider < kDsiMaxPllDivider && pll_parent_hz / (divider + 1) >= wanted) ++divider;
  const uint64_t pll = pll_parent_hz / divider;
  const uint64_t pixel_khz = pll / dsi_divider / 1000;
  if (pixel_khz == 0 || pixel_khz > UINT32_MAX) [[unlikely]] return {};
  DisplayMode fixed = mode;
  fixed.clock_khz = static_cast<uint32_t>(pixel_khz);
  // Same refresh rate: htotal grows with the clock; the sync pulse moves with it (the back porch keeps its length).
  const uint64_t htotal = pixel_khz * mode.htotal / mode.clock_khz;
  if (htotal < mode.htotal || htotal > UINT32_MAX) [[unlikely]] return {};
  const uint32_t stretch = static_cast<uint32_t>(htotal) - mode.htotal;
  fixed.htotal = static_cast<uint32_t>(htotal);
  fixed.hsync_start += stretch;
  fixed.hsync_end += stretch;
  return fixed;
}

uint64_t dsi_phy_clock(const DisplayMode& mode, uint32_t dsi_divider) { return (uint64_t{mode.clock_khz} * 1000 + 1000) * dsi_divider; }

Optional<DsiTimings> dsi_timings(uint64_t hs_clock_hz) {
  if (hs_clock_hz == 0) [[unlikely]] return {};
  const uint64_t ui_ns = div_round_up(500'000'000, hs_clock_hz);
  const auto t = [ui_ns](uint64_t ns, uint64_t ui) { return (ui + div_round_up(ns, ui_ns) + 7) & ~uint64_t{7}; };
  const auto e = [](uint64_t ns) { return div_round_up(ns, 10); };
  const uint64_t lpx = e(60);
  const uint64_t czero = t(262, 0), cpre = t(0, 8), cprep = t(38, 0), ctrail = t(60, 0), cpost = t(60, 52), wup = t(1'000'000, 0);
  const uint64_t exit = t(100, 0), zero = t(105, 6), pre = t(40, 4), lpx_hs = t(lpx * 10, 0);
  const uint64_t trail_a = t(0, 8), trail_b = t(60, 4);
  const uint64_t trail = trail_a > trail_b ? trail_a : trail_b;
  const uint64_t init = t(5'000'000, 0), lp_wup = e(1'000'000);
  if (!fits(kDsiHsClt0Czero, czero) || !fits(kDsiHsClt0Cpre, cpre) || !fits(kDsiHsClt0Cprep, cprep) || !fits(kDsiHsClt1Ctrail, ctrail) ||
      !fits(kDsiHsClt1Cpost, cpost) || !fits(kDsiHsClt2Wup, wup) || !fits(kDsiHsDlt3Exit, exit) || !fits(kDsiHsDlt3Zero, zero) ||
      !fits(kDsiHsDlt3Pre, pre) || !fits(kDsiHsDlt4Lpx, lpx_hs) || !fits(kDsiHsDlt4Trail, trail) || !fits(kDsiHsDlt5Init, init) ||
      !fits(kDsiHsDlt6TaGet, lpx * 5) || !fits(kDsiHsDlt7LpWup, lp_wup)) [[unlikely]]
    return {};
  const auto u = [](uint64_t v) { return static_cast<uint32_t>(v); };
  DsiTimings out;
  out.hs_clt0 = kDsiHsClt0Czero.place(u(czero)) | kDsiHsClt0Cpre.place(u(cpre)) | kDsiHsClt0Cprep.place(u(cprep));
  out.hs_clt1 = kDsiHsClt1Ctrail.place(u(ctrail)) | kDsiHsClt1Cpost.place(u(cpost));
  out.hs_clt2 = kDsiHsClt2Wup.place(u(wup));
  out.hs_dlt3 = kDsiHsDlt3Exit.place(u(exit)) | kDsiHsDlt3Zero.place(u(zero)) | kDsiHsDlt3Pre.place(u(pre));
  out.hs_dlt4 = kDsiHsDlt4Lpx.place(u(lpx_hs)) | kDsiHsDlt4Trail.place(u(trail)) | kDsiHsDlt4Anlat.place(0);
  out.hs_dlt5 = kDsiHsDlt5Init.place(u(init));
  out.hs_dlt6 = kDsiHsDlt6TaGet.place(u(lpx * 5)) | kDsiHsDlt6TaSure.place(u(lpx)) | kDsiHsDlt6TaGo.place(u(lpx * 4)) |
                kDsiHsDlt6LpLpx.place(u(lpx));
  out.hs_dlt7 = kDsiHsDlt7LpWup.place(u(lp_wup));
  out.lpx = u(lpx);
  return out;
}

uint32_t dsi_phyc(DsiPort port, const DsiPanel& panel, uint32_t lpx) {
  const DsiPortMap& m = kMaps[port == DsiPort::Dsi0 ? 0 : 1];
  uint32_t value = kDsiPhycDlane0Enable | m.phyc_clane_enable | m.phyc_esc.place(lpx - 1);
  value |= panel.lanes >= 2 ? kDsiPhycDlane1Enable : 0;
  value |= panel.lanes >= 3 ? kDsiPhycDlane2Enable : 0;
  value |= panel.lanes >= 4 ? kDsiPhycDlane3Enable : 0;
  value |= panel.non_continuous_clock ? 0 : m.phyc_hs_continuous;
  return value;
}

bool dsi_type_is_long(uint8_t data_type) {
  bool found = false;
  for (uint8_t t : kLongTypes) found |= t == data_type;
  return found;
}

bool dsi_type_is_read(uint8_t data_type) {
  bool found = false;
  for (uint8_t t : kReadTypes) found |= t == data_type;
  return found;
}

const char* dsi_status_name(DsiStatus status) {
  switch (status) {
    case DsiStatus::Ok: return "ok";
    case DsiStatus::NotPresent: return "DSI block not present";
    case DsiStatus::BadPanel: return "lane count not supported";
    case DsiStatus::BadMode: return "mode not reachable";
    case DsiStatus::ClockFailed: return "clock failed";
    case DsiStatus::NotEnabled: return "DSI host not enabled";
    case DsiStatus::BadMessage: return "message not representable";
    case DsiStatus::Timeout: return "transfer timed out";
    case DsiStatus::HstxTimeout: return "high-speed transmit timeout";
    case DsiStatus::RxOverflow: return "answer longer than the buffer";
    case DsiStatus::RxNotSupported: return "long reads not supported on DSI0";
    case DsiStatus::UlpsTimeout: return "lanes did not change state";
  }
  return "?";
}

// --- DSI1 DMA writes

void Dsi1DmaWriteSpace::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (bytes != 4 || word_.size() < 4 || offset > mmio_.length() || mmio_.length() - offset < 4) [[unlikely]] {
    ++failed_;
    return;
  }
  const uint32_t v = static_cast<uint32_t>(value);
  for (uint32_t i = 0; i < 4; ++i) word_[i] = static_cast<uint8_t>(v >> (8 * i));
  driver::dma_clean(word_.first(4));
  if (!dma_.copy_word(word_bus_, register_bus_base_ + offset)) [[unlikely]] ++failed_;
}

// --- the host

Dsi::Dsi(driver::IRegisterSpace& regs, driver::IResourceControl& resources, const driver::PlatformDevice& device, driver::ITimeSource& time,
         const DsiConfig& config, const DsiPanel& panel)
    : regs_(regs), resources_(resources), device_(device), time_(time), config_(config), panel_(panel) {}

Dsi::~Dsi() {
  post_disable();
  power_down();
}

const DsiPortMap& Dsi::map() const { return kMaps[dsi0() ? 0 : 1]; }

DsiStatus Dsi::probe() {
  status_ = dsi_present(regs_, config_.port) ? DsiStatus::Ok : DsiStatus::NotPresent;
  return status_;
}

Optional<DisplayMode> Dsi::fixup(const DisplayMode& mode) {
  const uint32_t max_lanes = dsi0() ? 2 : 4;   // the DSI0 front end has two data lanes (AFEC0/AFEC1)
  if (panel_.lanes < 1 || panel_.lanes > max_lanes) [[unlikely]] {
    status_ = DsiStatus::BadPanel;
    return {};
  }
  const Optional<DisplayMode> fixed = dsi_mode_fixup(mode, dsi_divider(panel_), config_.pll_parent_hz);
  if (!fixed.has_value() || !dsi_timings(dsi_phy_clock(*fixed, dsi_divider(panel_))).has_value()) [[unlikely]] {
    status_ = DsiStatus::BadMode;
    return {};
  }
  status_ = DsiStatus::Ok;
  return fixed;
}

DsiStatus Dsi::start_clocks(uint64_t phy_hz) {
  // 4: escape and phy on; the pixel clock (DSIxP) at the byte clock.
  if (resources_.clock_set_rate(device_, kClockEscape, kDsiEscapeClockHz) != ResourceStatus::Ok ||
      resources_.clock_enable(device_, kClockEscape) != ResourceStatus::Ok) [[unlikely]]
    return DsiStatus::ClockFailed;
  if (resources_.clock_set_rate(device_, kClockPhy, phy_hz) != ResourceStatus::Ok ||
      resources_.clock_enable(device_, kClockPhy) != ResourceStatus::Ok) [[unlikely]] {
    (void)resources_.clock_disable(device_, kClockEscape);
    return DsiStatus::ClockFailed;
  }
  if (resources_.clock_set_rate(device_, kClockPixel, phy_hz / 8) != ResourceStatus::Ok ||
      resources_.clock_enable(device_, kClockPixel) != ResourceStatus::Ok) [[unlikely]] {
    (void)resources_.clock_disable(device_, kClockPhy);
    (void)resources_.clock_disable(device_, kClockEscape);
    return DsiStatus::ClockFailed;
  }
  clocks_on_ = true;
  return DsiStatus::Ok;
}

void Dsi::stop_clocks() {
  if (!clocks_on_) return;
  (void)resources_.clock_disable(device_, kClockPixel);
  (void)resources_.clock_disable(device_, kClockPhy);
  (void)resources_.clock_disable(device_, kClockEscape);
  clocks_on_ = false;
}

void Dsi::reset_fifos(uint32_t extra) {
  const DsiPortMap& m = map();
  regs_.write32(m.ctrl, kDsiCtrlSoftResetCfg | m.fifo_resets | extra);
  regs_.write32(m.ctrl, kDsiCtrlHsdtEotDisable | kDsiCtrlRxLpdtEotDisable);
}

bool Dsi::pre_configure(const DisplayMode& mode) {
  const DsiPortMap& m = map();
  if (clocks_on_) [[unlikely]] {
    post_disable();
    power_down();
  }
  const Optional<DisplayMode> fixed = fixup(mode);
  if (!fixed.has_value()) [[unlikely]] return false;
  const uint32_t divider = dsi_divider(panel_);
  const uint64_t phy_hz = dsi_phy_clock(*fixed, divider);

  // 1, 2 (downstream: after the clocks, with EN, below).
  if (!config_.downstream_rules) reset_fifos(0);
  regs_.write32(m.stat, regs_.read32(m.stat));
  // 3
  const uint32_t trim = kDsiPhyAfec0Ptatadj.place(7) | kDsiPhyAfec0Ctatadj.place(7);
  if (dsi0()) {
    uint32_t afec0 = trim;
    afec0 |= panel_.lanes == 1 ? kDsi0PhyAfec0PdDlane1 : 0;
    afec0 |= panel_.video_mode ? 0 : kDsi0PhyAfec0Reset;
    regs_.write32(m.afec0, afec0);
    time_.delay_us(kDsiAfeWaitUs);
    regs_.write32(m.afec1, kDsi0PhyAfec1IdrDlane1.place(6) | kDsi0PhyAfec1IdrDlane0.place(6) | kDsi0PhyAfec1IdrClane.place(6));
  } else {
    uint32_t afec0 = trim | kDsi1PhyAfec0IdrClane.place(6) | kDsi1PhyAfec0IdrDlane0.place(6) | kDsi1PhyAfec0IdrDlane1.place(6) |
                     kDsi1PhyAfec0IdrDlane2.place(6) | kDsi1PhyAfec0IdrDlane3.place(6) | kDsi1PhyAfec0Reset;
    afec0 |= panel_.lanes < 4 ? kDsi1PhyAfec0PdDlane3 : 0;
    afec0 |= panel_.lanes < 3 ? kDsi1PhyAfec0PdDlane2 : 0;
    afec0 |= panel_.lanes < 2 ? kDsi1PhyAfec0PdDlane1 : 0;
    regs_.write32(m.afec0, afec0);
    regs_.write32(m.afec1, 0);
    time_.delay_us(kDsiAfeWaitUs);
  }
  // 4
  const DsiStatus clocks = start_clocks(phy_hz);
  if (clocks != DsiStatus::Ok) [[unlikely]] return fail(clocks);
  if (config_.downstream_rules) {
    // Downstream 1: the FIFO resets act only while the block is enabled.
    regs_.write32(m.ctrl, kDsi1CtrlEn | m.fifo_resets);
    regs_.write32(m.ctrl, kDsiCtrlHsdtEotDisable | kDsiCtrlRxLpdtEotDisable);
  }
  // 5, 6 (the rate the clock actually runs at)
  const uint64_t actual = resources_.clock_rate(device_, kClockPhy);
  phy_hz_ = actual ? actual : phy_hz;
  const Optional<DsiTimings> timings = dsi_timings(phy_hz_);
  if (!timings.has_value()) [[unlikely]] {
    stop_clocks();
    return fail(DsiStatus::BadMode);
  }
  const uint32_t words[8] = {timings->hs_clt0, timings->hs_clt1, timings->hs_clt2, timings->hs_dlt3,
                             timings->hs_dlt4, timings->hs_dlt5, timings->hs_dlt6, timings->hs_dlt7};
  for (uint32_t i = 0; i < 8; ++i) regs_.write32(m.hs_clt0 + 4 * i, words[i]);
  // 7 .. 10
  regs_.write32(m.phyc, dsi_phyc(config_.port, panel_, timings->lpx));
  regs_.set_bits32(m.ctrl, kDsiCtrlCalByte);
  regs_.write32(m.hstx_to, 0);
  regs_.write32(m.lprx_to, 0xffffff);
  regs_.write32(m.ta_to, 100000);
  regs_.write32(m.pr_to, 100000);
  regs_.write32(m.disp1, kDsiDisp1Pformat.place(kDsiDisp1Pformat32bitLe) | kDsiDisp1Enable);
  regs_.write32(m.int_en, m.errors);
  // 11 (CTRL0 on DSI0 and EN on DSI1 are both bit 0), 12
  regs_.set_bits32(m.ctrl, kDsi1CtrlEn);
  regs_.clear_bits32(m.afec0, m.afec0_reset);
  // 13
  const DsiStatus left = ulps(false);
  if (left != DsiStatus::Ok) [[unlikely]] {
    stop_clocks();
    return fail(left);
  }
  // 14
  if (panel_.video_mode)
    regs_.write32(m.disp0, kDsiDisp0PixClkDiv.place(divider) | kDsiDisp0Pformat.place(dsi_pformat(panel_.format)) |
                               kDsiDisp0LpStopCtrl.place(kDsiDisp0LpStopPerframe) | kDsiDisp0StEnd);
  else
    regs_.write32(m.disp0, kDsiDisp0CommandMode);
  status_ = DsiStatus::Ok;
  return true;
}

bool Dsi::post_enable(const DisplayMode&) {
  if (!clocks_on_) [[unlikely]] return fail(DsiStatus::NotEnabled);
  regs_.set_bits32(map().disp0, kDsiDisp0Enable);
  video_on_ = true;
  return true;
}

void Dsi::post_disable() {
  if (!video_on_) return;
  regs_.clear_bits32(map().disp0, kDsiDisp0Enable);
  video_on_ = false;
}

void Dsi::power_down() {
  if (!clocks_on_) return;
  post_disable();
  if (config_.downstream_rules) {
    // Downstream 3: soft reset and FIFO reset, then the analogue front end off.
    const DsiPortMap& m = map();
    reset_fifos(0);
    regs_.write32(m.afec0, m.afec0_reset | m.afec0_pd | m.afec0_pd_bg | m.afec0_pd_dlanes);
  }
  stop_clocks();
}

void Dsi::vblank() {
  if (config_.downstream_rules && dsi0() && clocks_on_) regs_.set_bits32(kDsi0Ctrl, kDsi0CtrlClrPbcf);
}

DsiStatus Dsi::ulps(bool enter) {
  const DsiPortMap& m = map();
  const bool latched = (regs_.read32(m.afec0) & m.afec0_latch_ulps) != 0;
  if (latched == enter) return DsiStatus::Ok;
  const UlpsMasks masks = ulps_masks(panel_, m.phyc_clane_ulps);
  // 1
  regs_.write32(m.stat, masks.stat_ulps);
  regs_.set_bits32(m.phyc, masks.phyc);
  if (!regs_.poll32(m.stat, masks.stat_ulps, masks.stat_ulps, time_, kDsiUlpsTimeoutUs, 1000)) [[unlikely]] {
    regs_.clear_bits32(m.phyc, masks.phyc);
    regs_.clear_bits32(m.afec0, m.afec0_latch_ulps);
    return DsiStatus::UlpsTimeout;
  }
  // 2
  if (enter) regs_.set_bits32(m.afec0, m.afec0_latch_ulps);
  else regs_.clear_bits32(m.afec0, m.afec0_latch_ulps);
  // 3
  regs_.write32(m.stat, masks.stat_stop);
  regs_.clear_bits32(m.phyc, masks.phyc);
  if (!regs_.poll32(m.stat, masks.stat_stop, masks.stat_stop, time_, kDsiUlpsTimeoutUs, 1000)) [[unlikely]] return DsiStatus::UlpsTimeout;
  return DsiStatus::Ok;
}

bool Dsi::interrupt() {
  const DsiPortMap& m = map();
  const uint32_t stat = regs_.read32(m.int_stat);
  if (stat == 0) return false;
  regs_.write32(m.int_stat, stat);
  uint32_t events = 0;
  events |= (stat & (m.done | m.dir_rtf)) ? kEventDone : 0;
  events |= (stat & m.hstx) ? kEventHstx : 0;
  if (stat & m.errors) [[unlikely]] __atomic_fetch_add(&errors_, 1, __ATOMIC_RELAXED);
  if (events) __atomic_fetch_or(&events_, events, __ATOMIC_RELEASE);
  return true;
}

uint32_t Dsi::take_events() { return __atomic_exchange_n(&events_, 0, __ATOMIC_ACQUIRE); }

void Dsi::abort_transfer() {
  const DsiPortMap& m = map();
  // 8
  regs_.clear_bits32(m.txpkt1c, kDsiTxpkt1cCmdEn);
  time_.delay_us(1);
  regs_.set_bits32(m.ctrl, m.fifo_resets);
  regs_.write32(m.txpkt1c, 0);
  regs_.write32(m.int_en, m.errors);
}

DsiStatus Dsi::transfer_once(const DsiMessage& message, uint32_t* received, uint64_t timeout_us) {
  const DsiPortMap& m = map();
  const bool is_long = dsi_type_is_long(message.data_type);
  const bool is_read = dsi_type_is_read(message.data_type);
  const uint64_t length = message.tx.size();
  // DSI0's pixel FIFO takes 3-byte words (24-bit DISP1 format, Downstream 1), DSI1's 4-byte ones.
  const uint32_t word_bytes = dsi0() ? 3 : 4;
  if ((!is_long && length > 2) || (is_read && message.rx.empty())) [[unlikely]] return DsiStatus::BadMessage;
  uint32_t cmd_bytes = 0, pix_words = 0;
  if (is_long) {
    if (length <= kDsiCmdFifoDepth) {
      cmd_bytes = static_cast<uint32_t>(length);
    } else {
      cmd_bytes = static_cast<uint32_t>(length % word_bytes);
      const uint64_t words = length / word_bytes;
      if (words > kDsiPixelFifoWords || length > 0xffff) [[unlikely]] return DsiStatus::BadMessage;
      pix_words = static_cast<uint32_t>(words);
    }
  }
  // 1: the header.
  uint32_t header = kDsiTxpkt1hBcDt.place(message.data_type);
  if (is_long) {
    header |= kDsiTxpkt1hBcParam.place(static_cast<uint32_t>(length)) | kDsiTxpkt1hBcCmdfifo.place(cmd_bytes);
  } else {
    const uint32_t p0 = length > 0 ? message.tx[0] : 0, p1 = length > 1 ? message.tx[1] : 0;
    header |= kDsiTxpkt1hBcParam.place(p0 | (p1 << 8));
  }
  // 2: the payload, command-FIFO bytes first.
  for (uint32_t i = 0; i < cmd_bytes; ++i) regs_.write32(m.cmd_fifo, message.tx[i]);
  for (uint32_t w = 0; w < pix_words; ++w) {
    const uint64_t at = cmd_bytes + uint64_t{w} * word_bytes;
    uint32_t word = 0;
    if (word_bytes == 3) word = uint32_t{message.tx[at + 2]} | (uint32_t{message.tx[at + 1]} << 8) | (uint32_t{message.tx[at]} << 16);
    else
      for (uint32_t i = 0; i < 4; ++i) word |= uint32_t{message.tx[at + i]} << (8 * i);
    regs_.write32(m.pix_fifo, word);
  }
  // 3
  const uint32_t control = kDsiTxpkt1cCmdCtrl.place(is_read ? kDsiTxpkt1cCmdCtrlRx : kDsiTxpkt1cCmdCtrlTx) |
                           (message.low_power ? kDsiTxpkt1cCmdModeLp : 0) | (is_long ? kDsiTxpkt1cCmdTypeLong : 0) |
                           kDsiTxpkt1cCmdRepeat.place(1) | kDsiTxpkt1cCmdEn |
                           kDsiTxpkt1cDisplayNo.place(pix_words ? kDsiTxpkt1cDisplayNoSecondary : kDsiTxpkt1cDisplayNoShort);
  // 4
  (void)take_events();
  regs_.write32(m.int_stat, m.done | m.dir_rtf);
  regs_.write32(m.int_en, m.errors | (is_read ? m.dir_rtf : m.done_enable));
  // 5
  regs_.write32(m.txpkt1h, header);
  regs_.write32(m.txpkt1c, control);
  uint32_t seen = 0;
  const bool done = driver::IRegisterSpace::poll(time_, timeout_us, 100, [&] {
    if (!irq_attached_) (void)interrupt();
    seen |= take_events();
    return seen != 0;
  });
  if (!done) [[unlikely]] {
    abort_transfer();
    return DsiStatus::Timeout;
  }
  if (seen & kEventHstx) [[unlikely]] {
    abort_transfer();
    return DsiStatus::HstxTimeout;
  }
  // 6
  regs_.write32(m.int_en, m.errors);
  // 7
  uint32_t got = 0;
  if (is_read) {
    const uint32_t rx = regs_.read32(m.rxpkt1h);
    if (rx & kDsiRxpkt1hPktTypeLong) {
      if (dsi0()) [[unlikely]] {
        abort_transfer();
        return DsiStatus::RxNotSupported;
      }
      const uint32_t count = kDsiRxpkt1hBcParam.take(rx);
      if (count > message.rx.size()) [[unlikely]] {
        abort_transfer();
        return DsiStatus::RxOverflow;
      }
      for (uint32_t i = 0; i < count; ++i) message.rx[i] = static_cast<uint8_t>(regs_.read32(kDsi1RxpktFifo));
      got = count;
    } else {
      message.rx[0] = static_cast<uint8_t>(kDsiRxpkt1hShort0.take(rx));
      got = 1;
      if (message.rx.size() > 1) {
        message.rx[1] = static_cast<uint8_t>(kDsiRxpkt1hShort1.take(rx));
        got = 2;
      }
    }
  }
  if (received) *received = got;
  return DsiStatus::Ok;
}

DsiStatus Dsi::transfer(const DsiMessage& message, uint32_t* received) {
  if (received) *received = 0;
  if (!clocks_on_) [[unlikely]] return status_ = DsiStatus::NotEnabled;
  const uint64_t timeout = config_.downstream_rules ? kDsiDownstreamTimeoutUs : kDsiTransferTimeoutUs;
  DsiStatus result = transfer_once(message, received, timeout);
  if (result == DsiStatus::Timeout && config_.downstream_rules && !video_on_) {
    // Downstream 4: recover the lanes (clear ERR_CONT_LP1, pulse DISP0 ENABLE 30 ms on and off) and try once more.
    const DsiPortMap& m = map();
    regs_.write32(m.stat, m.stat_err_cont_lp1);
    regs_.set_bits32(m.disp0, kDsiDisp0Enable);
    time_.delay_us(kDsiRecoveryPulseUs);
    regs_.clear_bits32(m.disp0, kDsiDisp0Enable);
    time_.delay_us(kDsiRecoveryPulseUs);
    result = transfer_once(message, received, timeout);
  }
  return status_ = result;
}

}  // namespace hardware::vc4_display
