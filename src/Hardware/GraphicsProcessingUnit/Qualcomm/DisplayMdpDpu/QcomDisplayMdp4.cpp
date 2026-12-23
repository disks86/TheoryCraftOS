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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp4.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

using driver::PlatformReference;
using driver::PlatformReferenceKind;
using driver::ResourceStatus;
namespace r = mdp_reg::mdp4;
namespace irq = mdp_reg::mdp4_irq;

namespace {

constexpr uint32_t kOvlpStride0 = r::kOvlpInstances[0];   // the companion's OVLP offsets are those of instance 0
constexpr uint32_t kDmaBase0 = r::kDmaInstances[0];

// The BPC codes of DMA CONFIG and SRC_FORMAT: 4 -> 0, 5 -> 1, 6 -> 2, 8 -> 3.
bool bpc_code(uint32_t bpc, uint32_t* code) {
  switch (bpc) {
    case 4: *code = 0; return true;
    case 5: *code = 1; return true;
    case 6: *code = 2; return true;
    case 8: *code = 3; return true;
    default: return false;
  }
}

// 12.6 step 3: the serial bit position bytes per mux channel, lowest byte first (3_TO_0 bytes 0..3, 6_TO_4 bytes 0..2).
struct MuxRow {
  uint8_t low[4];
  uint8_t high[3];
};
constexpr MuxRow kMux24[4] = {{{0x08, 0x05, 0x04, 0x03}, {0x02, 0x01, 0x00}},
                              {{0x11, 0x10, 0x0d, 0x0c}, {0x0b, 0x0a, 0x09}},
                              {{0x1a, 0x19, 0x18, 0x15}, {0x14, 0x13, 0x12}},
                              {{0x1b, 0x17, 0x16, 0x0f}, {0x0e, 0x07, 0x06}}};
constexpr MuxRow kMux18[3] = {{{0x0a, 0x07, 0x06, 0x05}, {0x04, 0x03, 0x02}},
                              {{0x13, 0x12, 0x0f, 0x0e}, {0x0d, 0x0c, 0x0b}},
                              {{0x1a, 0x19, 0x18, 0x17}, {0x16, 0x15, 0x14}}};

// 12.6 step 2: the 72 MHz entry, in the document's order.
struct PllWrite {
  uint32_t offset, value;
};
constexpr PllWrite kPll72[] = {{r::kLvdsPhyPllCtrl1, 0x8f}, {r::kLvdsPhyPllCtrl2, 0x30}, {r::kLvdsPhyPllCtrl3, 0xc6},
                               {r::kLvdsPhyPllCtrl5, 0x10}, {r::kLvdsPhyPllCtrl6, 0x07}, {r::kLvdsPhyPllCtrl7, 0x62},
                               {r::kLvdsPhyPllCtrl8, 0x41}, {r::kLvdsPhyPllCtrl9, 0x0d}};

// The registers of one timing engine (LCDC, DTV and DSI have their own layouts).
struct TimingRegs {
  uint32_t enable, hsync_ctrl, vsync_period, vsync_len, display_hctrl, display_vstart, display_vend, active_hctl, active_vstart,
      active_vend, border, underflow, hsync_skew, polarity;
};
constexpr TimingRegs kTiming[3] = {
    {r::kLcdcEnable, r::kLcdcHsyncCtrl, r::kLcdcVsyncPeriod, r::kLcdcVsyncLen, r::kLcdcDisplayHctrl, r::kLcdcDisplayVstart,
     r::kLcdcDisplayVend, r::kLcdcActiveHctl, r::kLcdcActiveVstart, r::kLcdcActiveVend, r::kLcdcBorderClr, r::kLcdcUnderflowClr,
     r::kLcdcHsyncSkew, r::kLcdcCtrlPolarity},
    {r::kDtvEnable, r::kDtvHsyncCtrl, r::kDtvVsyncPeriod, r::kDtvVsyncLen, r::kDtvDisplayHctrl, r::kDtvDisplayVstart,
     r::kDtvDisplayVend, r::kDtvActiveHctl, r::kDtvActiveVstart, r::kDtvActiveVend, r::kDtvBorderClr, r::kDtvUnderflowClr,
     r::kDtvHsyncSkew, r::kDtvCtrlPolarity},
    {r::kDsiEnable, r::kDsiHsyncCtrl, r::kDsiVsyncPeriod, r::kDsiVsyncLen, r::kDsiDisplayHctrl, r::kDsiDisplayVstart,
     r::kDsiDisplayVend, r::kDsiActiveHctl, r::kDsiActiveVstart, r::kDsiActiveVend, r::kDsiBorderClr, r::kDsiUnderflowClr,
     r::kDsiHsyncSkew, r::kDsiCtrlPolarity}};

}  // namespace

// --- LAYERMIXER_IN_CFG, OVERLAY_FLUSH ---------------------------------------------------------------------------------------------

Mdp4Error mdp4_stage_pipe(driver::IRegisterSpace& mdp, Mdp4Pipe pipe, uint32_t mixer, uint32_t stage) {
  const uint32_t p = static_cast<uint32_t>(pipe);
  if (p > static_cast<uint32_t>(Mdp4Pipe::Vg3) || mixer > 1 || stage > mdp_reg::mdp_mixer_stage_id::kStage3) [[unlikely]] {
    return Mdp4Error::BadArgument;
  }
  const uint32_t shift = 4 * p;   // PIPEn [4n+2:4n], PIPEn_MIXER1 bit 4n+3
  const uint32_t value = stage == 0 ? 0 : (stage | (mixer << 3));
  mdp.update32(r::kLayermixerInCfg, 0xfu << shift, value << shift);
  return Mdp4Error::None;
}

uint32_t mdp4_pipe_flush(Mdp4Pipe pipe) {
  switch (pipe) {
    case Mdp4Pipe::Vg1: return r::kOverlayFlushVg1;
    case Mdp4Pipe::Vg2: return r::kOverlayFlushVg2;
    case Mdp4Pipe::Rgb1: return r::kOverlayFlushRgb1;
    case Mdp4Pipe::Rgb2: return r::kOverlayFlushRgb2;
    default: return 0;   // RGB3 and VG3 have no OVERLAY_FLUSH bit in the companion
  }
}

uint32_t mdp4_overlay_flush(uint32_t ovlp) { return ovlp == 0 ? r::kOverlayFlushOvlp0 : ovlp == 1 ? r::kOverlayFlushOvlp1 : 0; }

void mdp4_flush(driver::IRegisterSpace& mdp, uint32_t mask) {
  io_store_barrier();
  mdp.write32(r::kOverlayFlush, mask);
}

// --- overlay mixers ----------------------------------------------------------------------------------------------------------------

Mdp4Error Mdp4Overlay::set_output(uint32_t width, uint32_t height) {
  if (!present()) [[unlikely]] return Mdp4Error::BadArgument;
  if (width == 0 || height == 0 || width > 0xffff || height > 0xffff) [[unlikely]] return Mdp4Error::BadArgument;
  const uint32_t b = base() - kOvlpStride0;
  mdp_.write32(b + r::kOvlpBase, 0);
  mdp_.write32(b + r::kOvlpSize, (height << 16) | width);
  mdp_.write32(b + r::kOvlpStride, 0);
  mdp_.write32(b + r::kOvlpCfg, 1);
  return Mdp4Error::None;
}

Mdp4Error Mdp4Overlay::set_stage(uint32_t stage, bool has_alpha) {
  constexpr uint32_t kStage0 = mdp_reg::mdp_mixer_stage_id::kStage0;
  if (!present() || stage < kStage0 || stage - kStage0 >= kStages) [[unlikely]] return Mdp4Error::BadArgument;
  const uint32_t j = stage - kStage0;
  const uint32_t b = base() - kOvlpStride0;
  const uint32_t s = b + r::kOvlpStageInstances[j] - r::kOvlpStageInstances[0];
  // Alpha select codes FG_CONST 0, BG_CONST 1, FG_PIXEL 2: FG [1:0], BG [5:4].
  const uint32_t op = has_alpha ? (2u | (2u << 4) | r::kOvlpStageOpBgInvAlpha) : (0u | (1u << 4));
  mdp_.write32(s + r::kOvlpStageOp, op);
  mdp_.write32(s + r::kOvlpStageFgAlpha, 0xff);
  mdp_.write32(s + r::kOvlpStageBgAlpha, 0);
  mdp_.write32(b + r::kOvlpStageCo3Sel + r::kOvlpStageCo3Instances[j] - r::kOvlpStageCo3Instances[0], r::kOvlpStageCo3SelFgAlpha);
  mdp_.write32(s + r::kOvlpStageTranspLow0, 0);
  mdp_.write32(s + r::kOvlpStageTranspLow1, 0);
  mdp_.write32(s + r::kOvlpStageTranspHigh0, 0);
  mdp_.write32(s + r::kOvlpStageTranspHigh1, 0);
  return Mdp4Error::None;
}

// --- DMA engines ------------------------------------------------------------------------------------------------------------------

Mdp4Error Mdp4Dma::set_config(const Mdp4DmaConfig& config) {
  uint32_t code = 0;
  if (!bpc_code(config.bpc, &code)) [[unlikely]] return Mdp4Error::BadArgument;
  uint32_t value = code | (code << 2) | (code << 4) | (kPack << 8);
  if (config.pack_align_msb) value |= r::kDmaConfigPackAlignMsb;
  if (config.dither) value |= r::kDmaConfigDitherEn;
  mdp_.write32(base() - kDmaBase0 + r::kDmaConfig, value);
  return Mdp4Error::None;
}

Mdp4Error Mdp4Dma::set_source_overlay(uint32_t width, uint32_t height) {
  if (width == 0 || height == 0 || width > 0xffff || height > 0xffff) [[unlikely]] return Mdp4Error::BadArgument;
  const uint32_t b = base() - kDmaBase0;
  mdp_.write32(b + r::kDmaSrcSize, (height << 16) | width);
  mdp_.write32(b + r::kDmaSrcBase, 0);
  mdp_.write32(b + r::kDmaSrcStride, 0);
  mdp_.write32(b + r::kDmaDstSize, 0);
  if (dma_ == Mdp4DmaId::E) {
    for (uint32_t i = 0; i < 3; ++i) mdp_.write32(r::kDmaEQuant + 4 * i, kQuantValue);
  }
  return Mdp4Error::None;
}

void Mdp4Dma::select_interface(Mdp4Intf intf) {
  const uint32_t shift = dma_ == Mdp4DmaId::P ? r::kDispIntfSelPrimShift : dma_ == Mdp4DmaId::S ? r::kDispIntfSelSecShift : r::kDispIntfSelExtShift;
  uint32_t mask = 3u << shift;
  uint32_t value = static_cast<uint32_t>(intf) << shift;
  if (intf == Mdp4Intf::DsiVideo || intf == Mdp4Intf::DsiCmd) {
    mask |= r::kDispIntfSelDsiVideo | r::kDispIntfSelDsiCmd;   // one of the two DSI modes
    value |= intf == Mdp4Intf::DsiVideo ? r::kDispIntfSelDsiVideo : r::kDispIntfSelDsiCmd;
  }
  mdp_.update32(r::kDispIntfSel, mask, value);
}

uint32_t Mdp4Dma::done_irq() const { return dma_ == Mdp4DmaId::P ? irq::kDmaPDone : dma_ == Mdp4DmaId::S ? irq::kDmaSDone : irq::kDmaEDone; }

// --- timing engines ---------------------------------------------------------------------------------------------------------------

Mdp4Error Mdp4Timing::program(const DisplayMode& m) {
  const bool order_ok = m.hdisplay > 0 && m.hdisplay <= m.hsync_start && m.hsync_start < m.hsync_end && m.hsync_end <= m.htotal &&
                        m.vdisplay > 0 && m.vdisplay <= m.vsync_start && m.vsync_start < m.vsync_end && m.vsync_end <= m.vtotal;
  if (!order_ok || m.htotal > 0xffff || m.vtotal > 0xffff) [[unlikely]] return Mdp4Error::BadArgument;
  const TimingRegs& t = kTiming[static_cast<uint32_t>(kind_)];
  const uint32_t hsync_start_x = m.htotal - m.hsync_start;
  const uint32_t hsync_end_x = m.htotal - (m.hsync_start - m.hdisplay) - 1;
  const uint32_t vsync_period = m.vtotal * m.htotal;
  mdp_.write32(t.hsync_ctrl, (m.htotal << 16) | (m.hsync_end - m.hsync_start));
  mdp_.write32(t.vsync_period, vsync_period);
  mdp_.write32(t.vsync_len, (m.vsync_end - m.vsync_start) * m.htotal);
  mdp_.write32(t.display_hctrl, (hsync_end_x << 16) | hsync_start_x);
  mdp_.write32(t.display_vstart, (m.vtotal - m.vsync_start) * m.htotal);
  mdp_.write32(t.display_vend, vsync_period - (m.vsync_start - m.vdisplay) * m.htotal - 1);
  mdp_.write32(t.border, 0);
  mdp_.write32(t.underflow, r::kLcdcUnderflowClrEnableRecovery | 0xff);
  mdp_.write32(t.hsync_skew, 0);
  mdp_.write32(t.polarity, (m.hsync_negative ? r::kLcdcCtrlPolarityHsyncLow : 0) | (m.vsync_negative ? r::kLcdcCtrlPolarityVsyncLow : 0));
  mdp_.write32(t.active_hctl, 0);
  mdp_.write32(t.active_vstart, 0);
  mdp_.write32(t.active_vend, 0);
  return Mdp4Error::None;
}

void Mdp4Timing::set_enabled(bool on) {
  io_store_barrier();
  mdp_.write32(kTiming[static_cast<uint32_t>(kind_)].enable, on ? 1u : 0u);
}

// --- LVDS --------------------------------------------------------------------------------------------------------------------------

Mdp4Error Mdp4Lvds::pll_enable(uint64_t pixel_hz) {
  if (pixel_hz != kPixelHz) [[unlikely]] return Mdp4Error::Unsupported;   // the table has the 72 MHz entry only
  mdp_.write32(r::kLcdcLvdsPhyReset, 0x33);
  mdp_.write32(r::kLcdcLvdsPhyReset, 0);
  for (const PllWrite& w : kPll72) mdp_.write32(w.offset, w.value);
  mdp_.write32(r::kLvdsPhyPllCtrl0, 1);
  for (uint32_t i = 0; i < kLockPolls; ++i) {
    if ((mdp_.read32(r::kLvdsPhyPllLocked) & 1u) != 0) return Mdp4Error::None;
    time_.delay_us(kLockPollUs);
  }
  pll_disable();
  return Mdp4Error::Timeout;
}

void Mdp4Lvds::pll_disable() { mdp_.write32(r::kLvdsPhyPllCtrl0, 0); }

Mdp4Error Mdp4Lvds::phy_enable(uint32_t bpp, uint32_t channels, bool swap) {
  if (bpp != 18 && bpp != 24) [[unlikely]] return Mdp4Error::Unsupported;
  if (channels == 0 || channels > 2) [[unlikely]] return Mdp4Error::BadArgument;
  const bool wide = bpp == 24;
  const uint32_t rows = wide ? 4 : 3;
  for (uint32_t n = 0; n < rows; ++n) {
    const MuxRow& row = wide ? kMux24[n] : kMux18[n];
    const uint32_t low = uint32_t{row.low[0]} | uint32_t{row.low[1]} << 8 | uint32_t{row.low[2]} << 16 | uint32_t{row.low[3]} << 24;
    const uint32_t high = uint32_t{row.high[0]} | uint32_t{row.high[1]} << 8 | uint32_t{row.high[2]} << 16;
    mdp_.write32(r::kLcdcLvdsMuxCtl3To0 + n * r::kLcdcLvdsMuxCtlStride, low);
    mdp_.write32(r::kLcdcLvdsMuxCtl6To4 + n * r::kLcdcLvdsMuxCtlStride, high);
  }
  // Data lanes: one per mux row, on channel 1 and (dual) channel 2.
  const uint32_t ch1_lanes = wide ? 0xfu : 0x7u;
  uint32_t intf = ch1_lanes << 8;
  if (channels == 2) intf |= ch1_lanes << 12;
  if (!wide) intf |= r::kLcdcLvdsIntfCtlRgbOut;
  uint32_t cfg0;
  if (channels == 1) {
    cfg0 = r::kLvdsPhyCfg0Channel0;
    intf |= r::kLcdcLvdsIntfCtlCh1ClkLaneEn | r::kLcdcLvdsIntfCtlModeSel;
  } else {
    cfg0 = r::kLvdsPhyCfg0Channel0 | r::kLvdsPhyCfg0Channel1;
    intf |= r::kLcdcLvdsIntfCtlCh1ClkLaneEn | r::kLcdcLvdsIntfCtlCh2ClkLaneEn;
  }
  if (swap) intf |= r::kLcdcLvdsIntfCtlChSwap;
  intf |= r::kLcdcLvdsIntfCtlEnable;
  mdp_.write32(r::kLvdsPhyCfg0, cfg0);
  mdp_.write32(r::kLcdcLvdsIntfCtl, intf);
  mdp_.write32(r::kLvdsPhyCfg2, 0x30);
  io_store_barrier();
  time_.delay_us(1);
  mdp_.write32(r::kLvdsPhyCfg0, cfg0 | r::kLvdsPhyCfg0SerializationEnble);
  return Mdp4Error::None;
}

void Mdp4Lvds::phy_disable() {
  mdp_.write32(r::kLvdsPhyCfg0, 0);
  mdp_.write32(r::kLcdcLvdsIntfCtl, 0);
}

// --- interrupts --------------------------------------------------------------------------------------------------------------------

void Mdp4Interrupts::reset() {
  mdp_.write32(r::kIntrClear, 0xffffffffu);
  mdp_.write32(r::kIntrEnable, 0);
  enabled_ = 0;
}

void Mdp4Interrupts::enable(uint32_t bits) {
  mdp_.write32(r::kIntrClear, bits);
  enabled_ |= bits;
  mdp_.write32(r::kIntrEnable, enabled_);
}

void Mdp4Interrupts::disable(uint32_t bits) {
  enabled_ &= ~bits;
  mdp_.write32(r::kIntrEnable, enabled_);
  mdp_.write32(r::kIntrClear, bits);
}

uint32_t Mdp4Interrupts::handle() {
  const uint32_t pending = mdp_.read32(r::kIntrStatus) & mdp_.read32(r::kIntrEnable);
  if (pending != 0) mdp_.write32(r::kIntrClear, pending);
  return pending;
}

// --- the bring-up of 7.4 -----------------------------------------------------------------------------------------------------------

Mdp4Error Mdp4Core::clocks_on(bool lut) {
  clock_status_ = ResourceStatus::Ok;
  uint32_t n = 0;
  for (const PlatformReference& ref : device_.reference_view()) {
    if (ref.kind != PlatformReferenceKind::Clock) continue;
    if (n >= kMaxClocks) [[unlikely]] {
      clock_status_ = ResourceStatus::NotFound;
      return Mdp4Error::Clock;
    }
    const bool is_lut = ref.name.view().equals(kLutClock);
    if (clocks_switched_[n] != 0 || (is_lut && !lut)) {
      ++n;
      continue;
    }
    const ResourceStatus status = resources_.clock_enable(device_, ref.name.view());
    if (status == ResourceStatus::Unsupported) {
      unsupported_ |= 1u << n;
    } else if (status != ResourceStatus::Ok) [[unlikely]] {
      clock_status_ = status;
      return Mdp4Error::Clock;
    } else {
      clocks_switched_[n] = 1;
    }
    ++n;
  }
  return Mdp4Error::None;
}

void Mdp4Core::clocks_off() {
  uint32_t count = 0;
  for (const PlatformReference& ref : device_.reference_view()) count += ref.kind == PlatformReferenceKind::Clock;
  if (count > kMaxClocks) count = kMaxClocks;
  for (uint32_t i = count; i-- > 0;) {
    if (clocks_switched_[i] == 0) continue;
    uint32_t n = 0;
    for (const PlatformReference& ref : device_.reference_view()) {
      if (ref.kind != PlatformReferenceKind::Clock) continue;
      if (n++ != i) continue;
      (void)resources_.clock_disable(device_, ref.name.view());
      break;
    }
    clocks_switched_[i] = 0;
  }
}

Mdp4Error Mdp4Core::core_rate() {
  if (device_.reference(PlatformReferenceKind::Clock, kCoreClock) == nullptr) [[unlikely]] {
    clock_status_ = ResourceStatus::NotFound;
    return Mdp4Error::Clock;
  }
  if (platform_.max_core_clk_hz != 0) {
    const ResourceStatus s = resources_.clock_set_rate(device_, kCoreClock, platform_.max_core_clk_hz);
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] {
      clock_status_ = s;
      return Mdp4Error::Clock;
    }
  }
  core_hz_ = resources_.clock_rate(device_, kCoreClock);
  if (core_hz_ == 0) core_hz_ = platform_.max_core_clk_hz;   // a provider that cannot report the rate
  return Mdp4Error::None;
}

Mdp4Error Mdp4Core::fail(Mdp4Error error) {
  interrupts_.reset();
  if (iommu_attached_ && platform_.detach_iommu != nullptr) platform_.detach_iommu(platform_.iommu_context);
  iommu_attached_ = false;
  clocks_off();
  running_ = suspended_ = false;
  return error;
}

Mdp4Error Mdp4Core::bring_up(const Mdp4Platform& platform) {
  if (running_) return Mdp4Error::None;
  platform_ = platform;
  unsupported_ = 0;
  // Step 1: the core rate (the board's limit), then core, iface and bus; the LUT clock once the revision says it is needed.
  if (const Mdp4Error e = core_rate(); e != Mdp4Error::None) [[unlikely]] return fail(e);
  if (const Mdp4Error e = clocks_on(false); e != Mdp4Error::None) [[unlikely]] return fail(e);
  // Step 2: major 4, minor = revision 0..2.
  version_ = mdp_.read32(r::kVersion);
  if (version_ == 0xffffffffu) [[unlikely]] return fail(Mdp4Error::DeviceGone);
  const uint32_t major = (version_ & r::kVersionMajorMask) >> r::kVersionMajorShift;
  revision_ = (version_ & r::kVersionMinorMask) >> r::kVersionMinorShift;
  if (major != 4 || revision_ > 2) [[unlikely]] return fail(Mdp4Error::WrongVersion);
  if (revision_ >= 2) {
    if (device_.reference(PlatformReferenceKind::Clock, kLutClock) == nullptr) [[unlikely]] {
      clock_status_ = ResourceStatus::NotFound;
      return fail(Mdp4Error::Clock);
    }
    if (const Mdp4Error e = clocks_on(true); e != Mdp4Error::None) [[unlikely]] return fail(e);
  }
  // Step 3.
  if (revision_ > 1) {
    mdp_.write32(r::kCsController0, 0x0707ffff);
    mdp_.write32(r::kCsController1, 0x03073f3f);
  }
  // Step 4.
  mdp_.write32(r::kPortmapMode, 3);
  mdp_.write32(r::kReadCnfg, 0x02222);
  // Step 5: fetch configuration of DMA_P, DMA_S, DMA_E, VG1, VG2.
  const bool fast = revision_ >= 1 || core_hz_ >= kFastFetchHz;
  const uint32_t dma_cfg = fast ? 0x47 : 0x27, vg_cfg = fast ? 0x47 : 0x43;
  for (uint32_t base : r::kDmaInstances) mdp_.write32(base - kDmaBase0 + r::kDmaFetchConfig, dma_cfg);
  mdp_.write32(r::kPipeFetchConfig + 0 * r::kPipeStride, vg_cfg);
  mdp_.write32(r::kPipeFetchConfig + 1 * r::kPipeStride, vg_cfg);
  // Step 6, 7.
  if (revision_ >= 2) mdp_.write32(r::kLayermixerInCfgUpdateMethod, 1);
  mdp_.write32(r::kLayermixerInCfg, 0);
  mdp_.write32(r::kPipeOpMode + 0 * r::kPipeStride, 0);
  mdp_.write32(r::kPipeOpMode + 1 * r::kPipeStride, 0);
  mdp_.write32(r::kDmaPOpMode, 0);
  mdp_.write32(r::kDmaSOpMode, 0);
  mdp_.write32(r::kOvlpCscConfig, 0);
  mdp_.write32(r::kOvlpInstances[1] - kOvlpStride0 + r::kOvlpCscConfig, 0);
  // Step 8.
  if (revision_ > 1) mdp_.write32(r::kResetStatus, 1);
  interrupts_.emplace(mdp_);
  interrupts_->reset();
  // Step 9: every timing engine off, one frame, then the IOMMU.
  mdp_.write32(r::kDtvEnable, 0);
  mdp_.write32(r::kLcdcEnable, 0);
  mdp_.write32(r::kDsiEnable, 0);
  io_store_barrier();
  time_.delay_us(kSplashWaitUs);
  if (platform.attach_iommu != nullptr) {
    if (!platform.attach_iommu(platform.iommu_context)) [[unlikely]] return fail(Mdp4Error::Iommu);
    iommu_attached_ = true;
  }
  running_ = true;
  suspended_ = false;
  return Mdp4Error::None;
}

void Mdp4Core::shut_down() {
  if (!running_) return;
  if (!suspended_ && interrupts_.has_value()) interrupts_->reset();
  (void)fail(Mdp4Error::None);
}

void Mdp4Core::suspend() {
  if (!running_ || suspended_) return;
  if (interrupts_.has_value()) interrupts_->reset();
  clocks_off();
  suspended_ = true;
}

Mdp4Error Mdp4Core::resume() {
  if (!running_) [[unlikely]] return Mdp4Error::NotRunning;
  if (!suspended_) return Mdp4Error::None;
  if (const Mdp4Error e = clocks_on(revision_ >= 2); e != Mdp4Error::None) [[unlikely]] {
    clocks_off();
    return e;
  }
  interrupts_->reset();
  suspended_ = false;
  return Mdp4Error::None;
}

}  // namespace hardware::qcom_display
