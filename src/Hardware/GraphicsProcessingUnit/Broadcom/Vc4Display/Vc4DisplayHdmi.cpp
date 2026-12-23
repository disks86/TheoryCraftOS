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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiAudio.hpp"

namespace hardware::vc4_display {

namespace {

using R = HdmiRegister;
using driver::RegisterField;
using driver::ResourceStatus;

// Device tree names of the controller's clocks and its only reset.
constexpr const char* kClockHsm = "hdmi";
constexpr const char* kClockPixel = "pixel";
constexpr const char* kClockBvb = "bvb";
constexpr const char* kClockAudio = "audio";
constexpr const char* kClockCec = "cec";
constexpr const char* kReset = "";

// BCM2711/2712 timing fields: 12.7 "Timings (BCM2711/2712)". The register companion lists only the BCM2835 layout. The VBP field of VERTB is not given
// for these controllers; the BCM2835 position [8:0] is used (status file).
constexpr RegisterField kVc5HorzaHfp{16, 13};
constexpr uint32_t kVc5HorzaVpos = 1u << 15, kVc5HorzaHpos = 1u << 14;
constexpr RegisterField kVc5HorzaHap{0, 14};
constexpr RegisterField kVc5HorzbHbp{16, 11};
constexpr RegisterField kVc5HorzbHsp{0, 11};
constexpr RegisterField kVc5VertaVsp{24, 5};
constexpr RegisterField kVc5VertaVfp{16, 7};
constexpr RegisterField kVc5VertaVal{0, 13};
constexpr RegisterField kVc5VertbVspo{16, 14};
constexpr RegisterField kVc5VertbVbp{0, 9};
constexpr RegisterField kMiscControlPixelRep{0, 4};
constexpr RegisterField kDeepColorInitPackPhase{8, 3};
constexpr RegisterField kDeepColorColorDepth{0, 4};
constexpr uint32_t kGcpWord1GcpMask = 0xffu << 8, kGcpWord1ClearAvmute = 1u << 4;
constexpr uint32_t kGcpConfigSend = 1u << 31;
constexpr uint32_t kScramblerCtlEnable = 1u << 0;
constexpr uint32_t kGcpDepth12 = 6, kGcpDepth10 = 5;

// BCM2835 limited-range RGB CSC (12.7 CSC): 0.859 scale and a +16 offset.
constexpr uint32_t kBcm2835Csc[6] = {0, (0x100u << 16) | 0x6e0, 0x6e0u << 16, 0x100u << 16, 0x6e0, 0x100u << 16};
constexpr R kCscRegs[6] = {R::Csc1211, R::Csc1413, R::Csc2221, R::Csc2423, R::Csc3231, R::Csc3433};

bool fits(RegisterField field, uint32_t value) { return value <= field.take(~uint32_t{0}); }

}  // namespace

const char* hdmi_status_name(HdmiStatus status) {
  switch (status) {
    case HdmiStatus::Ok: return "ok";
    case HdmiStatus::NoResources: return "no clock control";
    case HdmiStatus::ClockFailed: return "clock or reset failed";
    case HdmiStatus::HsmStopped: return "HSM clock not running";
    case HdmiStatus::BadMode: return "mode refused";
    case HdmiStatus::PhyRefused: return "no PHY divider for the rate";
    case HdmiStatus::NotActive: return "HDMI_ACTIVE did not follow";
    case HdmiStatus::PacketTimeout: return "packet RAM timeout";
    case HdmiStatus::RecenterTimeout: return "FIFO recentre timeout";
  }
  return "?";
}

HdmiEncoder::HdmiEncoder(allocators::IAllocator& allocator, HdmiRegs& regs, driver::IResourceControl* resources, const driver::PlatformDevice& device,
                         driver::ITimeSource& time, const HdmiConfig& config, II2cBus* ddc, IHotplugLine* hotplug)
    : regs_(regs), resources_(resources), device_(device), time_(time), config_(config), ddc_(ddc), hotplug_(hotplug),
      phy_(regs), edid_(allocator) {
  // Section 8 step 5: a controller that can go above 340 MHz may have been left scrambling by the firmware; the first disable clears it.
  scrambling_ = config.max_tmds_hz > kHdmi14MaxTmdsHz;
}

void HdmiEncoder::set_hdr(const HdrMetadata* metadata) {
  hdr_set_ = metadata != nullptr;
  if (metadata) hdr_ = *metadata;
}

HdmiLimits HdmiEncoder::limits() const {
  HdmiLimits limits;
  limits.max_tmds_hz = config_.max_tmds_hz;
  limits.firmware_max_core_hz = config_.firmware_max_core_hz;
  limits.wifi_coexistence = config_.wifi_coexistence;
  limits.sink_max_tmds_hz = sink_.max_tmds_hz;
  limits.sink_scrambling = sink_.scdc && ddc_ != nullptr;
  return limits;
}

HdmiModeStatus HdmiEncoder::check(DisplayMode& mode) const {
  DisplayMode adjusted = mode;
  const HdmiModeStatus status = hdmi_check_mode(regs_.variant(), limits(), output_, adjusted);
  if (status != HdmiModeStatus::Ok) [[unlikely]] return status;
  if (!timings_fit(adjusted)) [[unlikely]] return HdmiModeStatus::BadMode;
  mode = adjusted;
  return HdmiModeStatus::Ok;
}

// --- clocks and power

ResourceStatus HdmiEncoder::clock(const char* name, bool on) {
  if (!resources_) [[unlikely]] return ResourceStatus::NotFound;
  return on ? resources_->clock_enable(device_, name) : resources_->clock_disable(device_, name);
}

ResourceStatus HdmiEncoder::clock_rate(const char* name, uint64_t hertz) {
  if (!resources_) [[unlikely]] return ResourceStatus::NotFound;
  return resources_->clock_set_rate(device_, name, hertz);
}

HdmiStatus HdmiEncoder::reset() {
  if (bcm2835()) {
    regs_.write(R::MCtl, reg::kVc4HdMSwRst);
    time_.delay_us(kHdmiResetPulseUs);
    regs_.write(R::MCtl, 0);
    regs_.write(R::MCtl, reg::kVc4HdMEnable);
    regs_.write(R::SwResetControl, reg::kVc4HdmiSwResetHdmi | reg::kVc4HdmiSwResetFormatDetect);
    regs_.write(R::SwResetControl, 0);
    return HdmiStatus::Ok;
  }
  if (resources_->reset_assert(device_, kReset) != ResourceStatus::Ok) [[unlikely]] return HdmiStatus::ClockFailed;
  if (resources_->reset_release(device_, kReset) != ResourceStatus::Ok) [[unlikely]] return HdmiStatus::ClockFailed;
  regs_.write(R::DvpCtl, 0);
  regs_.set_bits(R::ClockStop, reg::kVc4DvpHtClockStopPixel);
  return HdmiStatus::Ok;
}

HdmiStatus HdmiEncoder::resume() {
  if (!resources_) [[unlikely]] return HdmiStatus::NoResources;
  if (clock(kClockHsm, true) != ResourceStatus::Ok) [[unlikely]] return HdmiStatus::ClockFailed;
  if (!bcm2835() && clock(kClockAudio, true) != ResourceStatus::Ok) [[unlikely]] {
    (void)clock(kClockHsm, false);
    return HdmiStatus::ClockFailed;
  }
  const auto undo = [&] {
    if (!bcm2835()) (void)clock(kClockAudio, false);
    (void)clock(kClockHsm, false);
  };
  if (resources_->clock_rate(device_, kClockHsm) == 0) [[unlikely]] {
    undo();
    return HdmiStatus::HsmStopped;
  }
  const HdmiStatus reset_status = reset();
  if (reset_status != HdmiStatus::Ok) [[unlikely]] {
    undo();
    return reset_status;
  }
  set_cec_address(15);
  update_cec_divider();
  if (bcm2835()) regs_.write(R::CecCpuMaskSet, 0xffffffffu);
  regs_.write(R::RamPacketConfig, reg::kVc4HdmiRamPacketEnable);
  return HdmiStatus::Ok;
}

void HdmiEncoder::suspend() {
  regs_.write(R::RamPacketConfig, 0);
  if (!bcm2835()) (void)clock(kClockAudio, false);
  (void)clock(kClockHsm, false);
}

HdmiStatus HdmiEncoder::runtime_get() {
  if (references_ == 0) {
    const HdmiStatus status = resume();
    if (status != HdmiStatus::Ok) [[unlikely]] {
      status_ = status;
      return status;
    }
  }
  ++references_;
  return HdmiStatus::Ok;
}

void HdmiEncoder::runtime_put() {
  if (references_ == 0) [[unlikely]] return;
  if (--references_ == 0) suspend();
}

void HdmiEncoder::set_cec_address(uint8_t address) {
  (void)regs_.update(R::CecCntrl1, reg::kVc4HdmiCecAddr.mask(), reg::kVc4HdmiCecAddr.place(address));
}

void HdmiEncoder::update_cec_divider() {
  if (!resources_) [[unlikely]] return;
  const uint64_t rate = resources_->clock_rate(device_, bcm2835() ? kClockHsm : kClockCec);
  const uint64_t divider = rate / kCecTickHz;
  const uint32_t limit = reg::kVc4HdmiCecDivClkCnt.take(~uint32_t{0});
  (void)regs_.update(R::CecCntrl1, reg::kVc4HdmiCecDivClkCnt.mask(),
                     reg::kVc4HdmiCecDivClkCnt.place(static_cast<uint32_t>(divider < limit ? divider : limit)));
}

uint64_t HdmiEncoder::audio_clock_hz() const {
  if (!resources_) [[unlikely]] return 0;
  return resources_->clock_rate(device_, bcm2835() ? kClockHsm : kClockAudio);
}

void HdmiEncoder::set_audio(uint32_t sample_rate, const Infoframe* frame) {
  if (!frame || sample_rate == 0) {
    audio_rate_ = 0;
    audio_frame_ = Infoframe{};
    return;
  }
  audio_rate_ = sample_rate;
  audio_frame_ = *frame;
  if (pixel_hz_ != 0) (void)write_audio_clock_regeneration();
}

bool HdmiEncoder::write_audio_clock_regeneration() {
  if (audio_rate_ == 0 || pixel_hz_ == 0) [[unlikely]] return false;
  const uint32_t n = audio_acr_n(audio_rate_);
  const uint32_t cts = audio_acr_cts(pixel_hz_, audio_rate_);
  regs_.write(R::CrpCfg, reg::kVc4HdmiCrpCfgExternalCtsEn | reg::kVc4HdmiCrpCfgN.place(n));
  regs_.write(R::Cts0, cts);
  regs_.write(R::Cts1, cts);
  return true;
}

HdmiStatus HdmiEncoder::set_mode_clocks(uint64_t tmds_hz) {
  if (clock_rate(kClockHsm, hdmi_hsm_rate(tmds_hz)) != ResourceStatus::Ok) [[unlikely]] return HdmiStatus::ClockFailed;
  // BCM2835 runs the pixel clock at the TMDS rate; BCM2711/2712 the BVB clock at half or a whole multiple of 75 MHz. On failure nothing stays on.
  const char* name = bcm2835() ? kClockPixel : kClockBvb;
  const uint64_t rate = bcm2835() ? tmds_hz : hdmi_bvb_rate(tmds_hz);
  if (clock_rate(name, rate) != ResourceStatus::Ok || clock(name, true) != ResourceStatus::Ok) [[unlikely]] return HdmiStatus::ClockFailed;
  update_cec_divider();
  mode_clocks_ = true;
  return HdmiStatus::Ok;
}

void HdmiEncoder::release_mode_clocks() {
  if (!mode_clocks_) return;
  mode_clocks_ = false;
  if (!bcm2835()) (void)clock(kClockBvb, false);
  else (void)clock(kClockPixel, false);
}

// --- timings

bool HdmiEncoder::timings_fit(const DisplayMode& m) const {
  if (!mode_is_ordered(m)) [[unlikely]] return false;
  const uint32_t rep = m.double_clock ? 2 : 1;
  const FieldTiming f = field_timing(m);
  if (f.vdisplay == 0 || f.vsync_start < f.vdisplay || f.vsync_end < f.vsync_start || f.vtotal < f.vsync_end) [[unlikely]] return false;
  const uint32_t hap = m.hdisplay * rep, hfp = (m.hsync_start - m.hdisplay) * rep, hsp = (m.hsync_end - m.hsync_start) * rep,
                 hbp = (m.htotal - m.hsync_end) * rep;
  const uint32_t vbp1 = f.vtotal - f.vsync_end + (m.interlaced ? 1 : 0), vsync = f.vsync_end - f.vsync_start, vfp = f.vsync_start - f.vdisplay;
  if (bcm2835())
    return fits(reg::kVc4HdmiHorzaHap, hap) && fits(reg::kVc4HdmiHorzbHfp, hfp) && fits(reg::kVc4HdmiHorzbHsp, hsp) && fits(reg::kVc4HdmiHorzbHbp, hbp) &&
           fits(reg::kVc4HdmiVertaVsp, vsync) && fits(reg::kVc4HdmiVertaVfp, vfp) && fits(reg::kVc4HdmiVertaVal, f.vdisplay) &&
           fits(reg::kVc4HdmiVertbVbp, vbp1);
  return fits(kVc5HorzaHap, hap) && fits(kVc5HorzaHfp, hfp) && fits(kVc5HorzbHsp, hsp) && fits(kVc5HorzbHbp, hbp) && fits(kVc5VertaVsp, vsync) &&
         fits(kVc5VertaVfp, vfp) && fits(kVc5VertaVal, f.vdisplay) && fits(kVc5VertbVbp, vbp1) && fits(kVc5VertbVspo, m.htotal >> (2 - rep));
}

void HdmiEncoder::write_timings(const DisplayMode& m) {
  const uint32_t rep = m.double_clock ? 2 : 1;
  const FieldTiming f = field_timing(m);
  const uint32_t vbp = f.vtotal - f.vsync_end, vsync = f.vsync_end - f.vsync_start, vfp = f.vsync_start - f.vdisplay;
  const uint32_t vbp_odd = vbp + (m.interlaced ? 1 : 0);
  const bool hpos = !m.hsync_negative, vpos = !m.vsync_negative;
  if (bcm2835()) {
    regs_.write(R::Horza, (vpos ? reg::kVc4HdmiHorzaVpos : 0) | (hpos ? reg::kVc4HdmiHorzaHpos : 0) | reg::kVc4HdmiHorzaHap.place(m.hdisplay * rep));
    regs_.write(R::Horzb, reg::kVc4HdmiHorzbHbp.place((m.htotal - m.hsync_end) * rep) | reg::kVc4HdmiHorzbHsp.place((m.hsync_end - m.hsync_start) * rep) |
                              reg::kVc4HdmiHorzbHfp.place((m.hsync_start - m.hdisplay) * rep));
    const uint32_t verta = reg::kVc4HdmiVertaVsp.place(vsync) | reg::kVc4HdmiVertaVfp.place(vfp) | reg::kVc4HdmiVertaVal.place(f.vdisplay);
    regs_.write(R::Verta0, verta);
    regs_.write(R::Verta1, verta);
    regs_.write(R::Vertb0, reg::kVc4HdmiVertbVspo.place(0) | reg::kVc4HdmiVertbVbp.place(vbp));
    regs_.write(R::Vertb1, reg::kVc4HdmiVertbVspo.place(0) | reg::kVc4HdmiVertbVbp.place(vbp_odd));
    (void)regs_.update(R::MiscControl, kMiscControlPixelRep.mask(), kMiscControlPixelRep.place(rep - 1));
    return;
  }
  regs_.write(R::Horza, kVc5HorzaHfp.place((m.hsync_start - m.hdisplay) * rep) | (vpos ? kVc5HorzaVpos : 0) | (hpos ? kVc5HorzaHpos : 0) |
                            kVc5HorzaHap.place(m.hdisplay * rep));
  regs_.write(R::Horzb, kVc5HorzbHbp.place((m.htotal - m.hsync_end) * rep) | kVc5HorzbHsp.place((m.hsync_end - m.hsync_start) * rep));
  const uint32_t verta = kVc5VertaVsp.place(vsync) | kVc5VertaVfp.place(vfp) | kVc5VertaVal.place(f.vdisplay);
  regs_.write(R::Verta0, verta);
  regs_.write(R::Verta1, verta);
  regs_.write(R::Vertb0, kVc5VertbVspo.place(0) | kVc5VertbVbp.place(vbp));
  regs_.write(R::Vertb1, kVc5VertbVspo.place(m.htotal >> (2 - rep)) | kVc5VertbVbp.place(vbp_odd));
  uint32_t gcp = 0;
  if (output_.format != HdmiFormat::Yuv422) gcp = output_.bpc == 12 ? kGcpDepth12 : (output_.bpc == 10 ? kGcpDepth10 : 0);
  (void)regs_.update(R::DeepColorConfig1, kDeepColorInitPackPhase.mask() | kDeepColorColorDepth.mask(),
                     kDeepColorInitPackPhase.place(2) | kDeepColorColorDepth.place(gcp));
  (void)regs_.update(R::GcpWord1, kGcpWord1GcpMask | kGcpWord1ClearAvmute, (gcp << 8) | kGcpWord1ClearAvmute);
  regs_.set_bits(R::GcpConfig, kGcpConfigSend);
  (void)regs_.update(R::MiscControl, kMiscControlPixelRep.mask(), kMiscControlPixelRep.place(rep - 1));
  regs_.write(R::ClockStop, 0);
}

void HdmiEncoder::write_csc() {
  if (bcm2835()) {
    const uint32_t order = reg::kVc4HdCscCtlOrder.place(reg::kVc4HdCscCtlOrderBgr);
    if (output_.limited_range) {
      for (uint32_t i = 0; i < 6; ++i) regs_.write(kCscRegs[i], kBcm2835Csc[i]);
      regs_.write(R::CscCtl, order | reg::kVc4HdCscCtlEnable | reg::kVc4HdCscCtlRgb2ycc | reg::kVc4HdCscCtlMode.place(reg::kVc4HdCscCtlModeCustom));
    } else {
      regs_.write(R::CscCtl, order);
    }
    return;
  }
  const HdmiCsc csc = hdmi_csc_for(output_);
  for (uint32_t r = 0; r < 3; ++r) {
    const uint16_t* row = csc.rows[csc.order[r]];
    regs_.write(kCscRegs[2 * r], uint32_t{row[1]} << 16 | row[0]);
    regs_.write(kCscRegs[2 * r + 1], uint32_t{row[3]} << 16 | row[2]);
  }
  const bool yuv422 = output_.format == HdmiFormat::Yuv422;
  uint32_t control = reg::kVc5MtCpCscCtlEnable | reg::kVc5MtCpCscCtlMode.place(reg::kVc4HdCscCtlModeCustom);
  if (yuv422)
    control |= reg::kVc5MtCpCscCtlFilterMode444To422.place(reg::kVc5MtCpCscCtlFilterMode444To422Standard) | reg::kVc5MtCpCscCtlUse444To422 |
               reg::kVc5MtCpCscCtlUseRngSuppression;
  regs_.write(R::VecInterfaceCfg, yuv422 ? reg::kVc5DvpHtVecInterfaceCfgSel422.place(reg::kVc5DvpHtVecInterfaceCfgSel422Format422Legacy) : 0);
  regs_.write(R::VecInterfaceXbar, csc.xbar);
  regs_.write(R::CscChannelCtl, yuv422 ? reg::kVc5MtCpChannelCtlOutputRemap.place(reg::kVc5MtCpChannelCtlOutputRemapLegacyStyle) : 0);
  regs_.write(R::CscCtl, control);
}

// --- ICrtcEncoder

bool HdmiEncoder::pre_configure(const DisplayMode& mode) {
  DisplayMode m = mode;
  if (check(m) != HdmiModeStatus::Ok) [[unlikely]] return fail(HdmiStatus::BadMode);
  if (!resources_) [[unlikely]] return fail(HdmiStatus::NoResources);
  const uint64_t tmds = hdmi_tmds_rate(m, output_);
  const bool phy_ok = bcm2835() || (bcm2712() ? bcm2712_phy_vco(tmds).has_value() : bcm2711_phy_vco(tmds).has_value());
  if (!phy_ok) [[unlikely]] return fail(HdmiStatus::PhyRefused);
  if (runtime_get() != HdmiStatus::Ok) [[unlikely]] return false;
  const HdmiStatus clocks = set_mode_clocks(tmds);
  if (clocks != HdmiStatus::Ok) [[unlikely]] {
    runtime_put();
    return fail(clocks);
  }
  tmds_hz_ = tmds;
  pixel_hz_ = uint64_t{m.clock_khz} * 1000;
  // 2: scrambling above 340 MHz (the check rejected such a mode when the sink cannot be reached).
  if (tmds > kHdmi14MaxTmdsHz) scrambling_enable();
  // 3, 4, 5/6
  if (!phy_.init(tmds)) [[unlikely]] {
    if (scrambling_) scrambling_disable();
    release_mode_clocks();
    runtime_put();
    return fail(HdmiStatus::PhyRefused);
  }
  regs_.set_bits(R::SchedulerControl, reg::kVc4HdmiSchedulerControlManualFormat | reg::kVc4HdmiSchedulerControlIgnoreVsyncPredicts);
  write_timings(m);
  status_ = HdmiStatus::Ok;
  return true;
}

bool HdmiEncoder::pre_enable(const DisplayMode&) {
  write_csc();
  regs_.write(R::FifoCtl, reg::kVc4HdmiFifoCtlMasterSlaveN);
  return true;
}

bool HdmiEncoder::post_enable(const DisplayMode& mode) {
  DisplayMode m = mode;
  if (check(m) != HdmiModeStatus::Ok) [[unlikely]] return fail(HdmiStatus::BadMode);
  using namespace reg;
  // 1, 2
  const uint32_t polarity = (m.vsync_negative ? kVc4HdVidCtlVsyncLow : 0) | (m.hsync_negative ? kVc4HdVidCtlHsyncLow : 0);
  const uint32_t on = kVc4HdVidCtlEnable | kVc4HdVidCtlClrrgb | kVc4HdVidCtlUnderflowEnable | kVc4HdVidCtlFrameCounterReset | kVc4HdVidCtlBlankInsertEn;
  (void)regs_.update(R::VidCtl, on | kVc4HdVidCtlVsyncLow | kVc4HdVidCtlHsyncLow, on | polarity);
  regs_.clear_bits(R::VidCtl, kVc4HdVidCtlBlankpix);
  running_ = true;
  // 3
  if (output_.hdmi_sink) {
    regs_.set_bits(R::SchedulerControl, kVc4HdmiSchedulerControlModeHdmi);
    if (!regs_.poll(R::SchedulerControl, kVc4HdmiSchedulerControlHdmiActive, kVc4HdmiSchedulerControlHdmiActive, time_, kHdmiActivePollUs, 1000))
        [[unlikely]]
      return fail(HdmiStatus::NotActive);
    // 4
    const HdmiStatus frames = write_infoframes(m);
    if (frames != HdmiStatus::Ok) [[unlikely]] return fail(frames);
  } else {
    regs_.clear_bits(R::SchedulerControl, kVc4HdmiSchedulerControlModeHdmi);
    if (!regs_.poll(R::SchedulerControl, kVc4HdmiSchedulerControlHdmiActive, 0, time_, kHdmiActivePollUs, 1000)) [[unlikely]]
      return fail(HdmiStatus::NotActive);
  }
  // An audio stream that is prepared follows the new pixel clock (12.9 step 8).
  if (output_.hdmi_sink && audio_rate_ != 0) (void)write_audio_clock_regeneration();
  // 5
  const HdmiStatus recentred = recenter_fifo();
  if (recentred != HdmiStatus::Ok) [[unlikely]] return fail(recentred);
  status_ = HdmiStatus::Ok;
  return true;
}

void HdmiEncoder::post_disable() {
  regs_.write(R::RamPacketConfig, reg::kVc4HdmiRamPacketEnable);
  regs_.set_bits(R::VidCtl, reg::kVc4HdVidCtlClrrgb | (bcm2712() ? reg::kVc4HdVidCtlBlankpix : 0));
  time_.delay_us(kHdmiPostDisableWaitUs);
  if (!bcm2712()) regs_.clear_bits(R::VidCtl, reg::kVc4HdVidCtlEnable);
  running_ = false;
}

void HdmiEncoder::power_down() {
  regs_.set_bits(R::VidCtl, reg::kVc4HdVidCtlBlankpix);
  phy_.disable();
  if (scrambling_) scrambling_disable();
  release_mode_clocks();
  tmds_hz_ = 0;
  pixel_hz_ = 0;
  runtime_put();
}

bool HdmiEncoder::take_over() {
  // The controller is running: count the clocks the hardware already uses (HSM and audio as runtime resume would, BVB as a mode does) without the
  // reset a resume runs, which would cut the output before the disable sequence (section 8 step 4).
  if (!resources_) [[unlikely]] return fail(HdmiStatus::NoResources);
  if (references_ == 0) {
    if (clock(kClockHsm, true) != ResourceStatus::Ok) [[unlikely]] return fail(HdmiStatus::ClockFailed);
    if (!bcm2835() && clock(kClockAudio, true) != ResourceStatus::Ok) [[unlikely]] {
      (void)clock(kClockHsm, false);
      return fail(HdmiStatus::ClockFailed);
    }
  }
  ++references_;
  if (!mode_clocks_) {
    if (clock(bcm2835() ? kClockPixel : kClockBvb, true) != ResourceStatus::Ok) [[unlikely]] {
      runtime_put();
      return fail(HdmiStatus::ClockFailed);
    }
    mode_clocks_ = true;
  }
  running_ = true;
  return true;
}

// --- infoframes

HdmiStatus HdmiEncoder::write_infoframe(const Infoframe& frame) {
  const uint32_t slot = frame.slot();
  if (slot >= 16 || frame.size == 0 || frame.size > kInfoframeMaxBytes) [[unlikely]] return HdmiStatus::BadMode;
  const uint32_t bit = 1u << slot;
  regs_.clear_bits(R::RamPacketConfig, bit);
  if (!regs_.poll(R::RamPacketStatus, bit, 0, time_, kHdmiPacketPollUs, 100)) [[unlikely]] return HdmiStatus::PacketTimeout;
  uint32_t words[kPacketSlotWords];
  (void)pack_infoframe(frame, words);
  for (uint32_t i = 0; i < kPacketSlotWords; ++i)
    if (!regs_.write_after(R::RamPacketStart, slot * kPacketSlotBytes + i * 4, words[i])) [[unlikely]] return HdmiStatus::BadMode;
  regs_.set_bits(R::RamPacketConfig, bit);
  if (!regs_.poll(R::RamPacketStatus, bit, bit, time_, kHdmiPacketPollUs, 100)) [[unlikely]] return HdmiStatus::PacketTimeout;
  return HdmiStatus::Ok;
}

HdmiStatus HdmiEncoder::stop_infoframe(uint8_t type) {
  const uint32_t slot = static_cast<uint8_t>(type - 0x80);
  if (slot >= 16) [[unlikely]] return HdmiStatus::BadMode;
  regs_.clear_bits(R::RamPacketConfig, 1u << slot);
  if (!regs_.poll(R::RamPacketStatus, 1u << slot, 0, time_, kHdmiPacketPollUs, 100)) [[unlikely]] return HdmiStatus::PacketTimeout;
  return HdmiStatus::Ok;
}

HdmiStatus HdmiEncoder::write_infoframes(const DisplayMode& mode) {
  Infoframe frame;
  avi_infoframe(mode, output_, frame);
  HdmiStatus status = write_infoframe(frame);
  if (status != HdmiStatus::Ok) [[unlikely]] return status;
  if (hdmi_vendor_infoframe(output_.hdmi_vic, frame)) {
    status = write_infoframe(frame);
    if (status != HdmiStatus::Ok) [[unlikely]] return status;
  }
  spd_infoframe(config_.spd_vendor, config_.spd_product, frame);
  status = write_infoframe(frame);
  if (status != HdmiStatus::Ok) [[unlikely]] return status;
  if (audio_rate_ != 0) {
    status = write_infoframe(audio_frame_);
    if (status != HdmiStatus::Ok) [[unlikely]] return status;
  }
  if (!bcm2835() && hdr_set_ && drm_infoframe(hdr_, frame)) {
    status = write_infoframe(frame);
    if (status != HdmiStatus::Ok) [[unlikely]] return status;
  }
  return HdmiStatus::Ok;
}

HdmiStatus HdmiEncoder::recenter_fifo() {
  const uint32_t drift = regs_.read(R::FifoCtl) & reg::kVc4HdmiFifoValidWriteMask;
  const uint32_t recenter = reg::kVc4HdmiFifoCtlRecenter;
  regs_.write(R::FifoCtl, drift & ~recenter);
  regs_.write(R::FifoCtl, drift | recenter);
  time_.delay_us(kHdmiRecenterWaitUs);
  regs_.write(R::FifoCtl, drift & ~recenter);
  regs_.write(R::FifoCtl, drift | recenter);
  if (!regs_.poll(R::FifoCtl, reg::kVc4HdmiFifoCtlRecenterDone, reg::kVc4HdmiFifoCtlRecenterDone, time_, kHdmiRecenterPollUs, 10)) [[unlikely]]
    return HdmiStatus::RecenterTimeout;
  return HdmiStatus::Ok;
}

// --- SCDC and scrambling

bool HdmiEncoder::scdc_read(uint8_t offset, uint8_t* value) {
  if (!ddc_) [[unlikely]] return false;
  II2cBus::Message messages[2];
  messages[0].address = kScdcAddress;
  messages[0].data = ByteView(&offset, 1);
  messages[1].address = kScdcAddress;
  messages[1].read = true;
  messages[1].data = ByteView(value, 1);
  return ddc_->transfer(ArrayView<II2cBus::Message>(messages, 2));
}

bool HdmiEncoder::scdc_write(uint8_t offset, uint8_t value) {
  if (!ddc_) [[unlikely]] return false;
  uint8_t bytes[2] = {offset, value};
  II2cBus::Message message;
  message.address = kScdcAddress;
  message.data = ByteView(bytes, 2);
  return ddc_->transfer(ArrayView<II2cBus::Message>(&message, 1));
}

bool HdmiEncoder::scdc_set_tmds_config(bool scrambled) {
  uint8_t config = 0;
  if (!scdc_read(kScdcTmdsConfig, &config)) config = 0;   // an unreadable register is written from scratch
  const uint8_t bits = kScdcScramblingEnable | kScdcHighTmdsRatio;
  config = static_cast<uint8_t>(scrambled ? (config | bits) : (config & ~bits));
  return scdc_write(kScdcTmdsConfig, config);
}

void HdmiEncoder::scrambling_enable() {
  (void)scdc_set_tmds_config(true);   // a failed write is retried by the 1000 ms check
  regs_.set_bits(R::ScramblerCtl, kScramblerCtlEnable);
  scrambling_ = true;
  scramble_check_at_ = time_.now_us() + kScramblingCheckUs;
}

void HdmiEncoder::scrambling_disable() {
  scramble_check_at_.reset();
  if (regs_.has(R::ScramblerCtl)) regs_.clear_bits(R::ScramblerCtl, kScramblerCtlEnable);
  (void)scdc_set_tmds_config(false);
  scrambling_ = false;
}

void HdmiEncoder::scrambling_poll() {
  if (!scramble_check_at_ || time_.now_us() < *scramble_check_at_) return;
  uint8_t status = 0;
  if (scdc_read(kScdcScramblerStatus, &status) && (status & kScdcScramblingStatus)) {
    scramble_check_at_.reset();
    return;
  }
  (void)scdc_set_tmds_config(true);
  scramble_check_at_ = time_.now_us() + kScramblingCheckUs;
}

// --- detection

HdmiConnection HdmiEncoder::detect() {
  if (runtime_get() != HdmiStatus::Ok) [[unlikely]] return HdmiConnection::Unknown;
  bool connected = false;
  bool edid_read = false;
  if (hotplug_) {
    connected = hotplug_->connected();
  } else if (!bcm2835()) {
    connected = (regs_.read(R::Hotplug) & reg::kVc4HdmiHotplugConnected) != 0;
  } else {
    // BCM2835 without hpd-gpios: a DDC probe first, then the controller's bit (Linux v5.4).
    edid_read = ddc_ && i2c_edid::read(*ddc_, &edid_);
    connected = edid_read || (regs_.read(R::Hotplug) & reg::kVc4HdmiHotplugConnected) != 0;
  }
  if (connected) {
    if (!edid_read && !(ddc_ && i2c_edid::read(*ddc_, &edid_))) edid_.clear();
    sink_ = hdmi_sink_caps(edid_.view());
  } else {
    edid_.clear();
    sink_ = HdmiSinkCaps{};
  }
  retrain_ = false;
  if (connected && running_ && tmds_hz_ > kHdmi14MaxTmdsHz) {
    uint8_t config = 0;
    retrain_ = scdc_read(kScdcTmdsConfig, &config) && (config & kScdcScramblingEnable) == 0;
  }
  runtime_put();
  return connected ? HdmiConnection::Connected : HdmiConnection::Disconnected;
}

}  // namespace hardware::vc4_display
