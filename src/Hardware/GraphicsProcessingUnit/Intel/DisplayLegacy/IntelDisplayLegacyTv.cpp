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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTv.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVblank.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbtTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Bounds.hpp"

namespace hardware::intel_display_legacy {

namespace {

bool tv_platform(Platform p) {
  return p == Platform::I915GM || p == Platform::I945GM || p == Platform::I965GM || p == Platform::GM45;
}

// Places `value` in a register field; `ok` turns false when the value does not fit the field.
uint32_t put(uint32_t value, uint32_t shift, uint32_t mask, bool& ok) {
  const uint64_t placed = static_cast<uint64_t>(value) << shift;
  ok = ok & ((placed & ~static_cast<uint64_t>(mask)) == 0);
  return static_cast<uint32_t>(placed) & mask;
}

// TV_CTL oversample codes (bits 19:18): 8x = 3, 4x = 0, 2x = 1, none = 2.
uint32_t oversample_bits(uint32_t oversample) {
  switch (oversample) {
    case 8: return tv::kOversample8X;
    case 4: return tv::kOversample4X;
    case 2: return tv::kOversample2X;
    default: return tv::kOversampleNone;
  }
}

// The vertical burst end values of the 625-line modes (285, 286) do not fit the 8-bit TV_VBURST_END_Fn_MASK of DisplayLegacy.Tv.md
// table 4; the register formula of step 2 writes them whole, so the field is taken to run up to the start field (bit 16).
constexpr uint32_t kVburstEndRoom = 0x0000FFFFu;

constexpr uint32_t kSenseControls = tv::kTvdacStateChgEn | tv::kTvdacASenseCtl | tv::kTvdacBSenseCtl | tv::kTvdacCSenseCtl;

}  // namespace

const char* tv_check_name(TvCheck check) {
  switch (check) {
    case TvCheck::Ok: return "ok";
    case TvCheck::WrongPlatform: return "wrong platform";
    case TvCheck::StandardUnsupported: return "standard unsupported";
    case TvCheck::ConnectorMismatch: return "connector mismatch";
    case TvCheck::RefreshMismatch: return "refresh mismatch";
    case TvCheck::BadMargins: return "bad margins";
    case TvCheck::BadSize: return "bad size";
    case TvCheck::SourceTooTall: return "source too tall";
  }
  return "unknown";
}

const tv::TvMode& tv_mode(TvStandard standard) {
  const uint32_t index = static_cast<uint32_t>(standard);
  if (index >= kTvStandardCount) [[unlikely]] bounds_violation("intel_display_legacy TV standard", index, kTvStandardCount);
  return tv::kTvModes[index];
}

bool tv_standard_supported(Platform platform, TvStandard standard) {
  if (!tv_platform(platform) || static_cast<uint32_t>(standard) >= kTvStandardCount) [[unlikely]] return false;
  // The oversample-1 modes (1080p@50/60) are not offered on Gen3.
  return !(is_gen3(platform) && tv_mode(standard).oversample == 1);
}

uint32_t tv_vdisplay(const tv::TvMode& mode) {
  return mode.progressive ? mode.nbr_end + 1 : 2 * (mode.nbr_end + 1);
}

DisplayMode tv_native_mode(const tv::TvMode& tv) {
  DisplayMode m;
  // Step 1: the pipe runs at the TV clock over the oversampling (halved for an interlaced mode, whose two fields make one frame).
  const uint32_t divisor = tv.progressive ? tv.oversample : tv.oversample >> 1;
  m.clock_khz = divisor != 0 ? tv.clock / divisor : 0;
  m.hdisplay = static_cast<uint16_t>(tv.hblank_start - tv.hblank_end);
  m.hsync_start = static_cast<uint16_t>(m.hdisplay + tv.htotal - tv.hblank_start);
  m.hsync_end = static_cast<uint16_t>(m.hsync_start + tv.hsync_end);
  m.htotal = static_cast<uint16_t>(tv.htotal + 1);
  // Step 2.
  m.vdisplay = static_cast<uint16_t>(tv_vdisplay(tv));
  if (tv.progressive) {
    m.vsync_start = static_cast<uint16_t>(m.vdisplay + tv.vsync_start_f1 + 1);
    m.vsync_end = static_cast<uint16_t>(m.vsync_start + tv.vsync_len);
    m.vtotal = static_cast<uint16_t>(m.vdisplay + tv.vi_end_f1 + 1);
  } else {
    m.vsync_start = static_cast<uint16_t>(m.vdisplay + tv.vsync_start_f1 + 1 + tv.vsync_start_f2 + 1);
    m.vsync_end = static_cast<uint16_t>(m.vsync_start + 2 * tv.vsync_len);
    m.vtotal = static_cast<uint16_t>(m.vdisplay + tv.vi_end_f1 + 1 + tv.vi_end_f2 + 1);
  }
  return m;
}

uint32_t mode_refresh_hz(const DisplayMode& mode) {
  const uint64_t pixels = static_cast<uint64_t>(mode.htotal) * mode.vtotal;
  if (pixels == 0) [[unlikely]] return 0;
  uint64_t hz = (static_cast<uint64_t>(mode.clock_khz) * 1000 + pixels / 2) / pixels;
  if (mode.interlace) hz *= 2;
  return static_cast<uint32_t>(hz);
}

bool tv_refresh_accepted(const tv::TvMode& tv, const DisplayMode& requested) {
  const uint64_t requested_mhz = static_cast<uint64_t>(mode_refresh_hz(requested)) * 1000;
  const uint64_t difference = requested_mhz > tv.refresh ? requested_mhz - tv.refresh : tv.refresh - requested_mhz;
  return requested_mhz != 0 && difference < 1000;
}

Optional<TvPlan> plan_tv(Platform platform, const TvSettings& settings, const DisplayMode& requested, TvCheck* why) {
  const auto fail = [why](TvCheck check) -> Optional<TvPlan> {
    if (why) *why = check;
    return {};
  };
  if (!tv_platform(platform)) [[unlikely]] return fail(TvCheck::WrongPlatform);
  if (!tv_standard_supported(platform, settings.standard)) [[unlikely]] return fail(TvCheck::StandardUnsupported);
  const tv::TvMode& tv = tv_mode(settings.standard);
  if (tv.component_only && settings.connector != TvConnector::Component) [[unlikely]] return fail(TvCheck::ConnectorMismatch);
  if (requested.hdisplay == 0 || requested.vdisplay == 0) [[unlikely]] return fail(TvCheck::BadSize);
  if (!tv_refresh_accepted(tv, requested)) [[unlikely]] return fail(TvCheck::RefreshMismatch);

  TvPlan plan;
  plan.settings = settings;
  plan.port_clock_khz = tv.clock;
  plan.margins = settings.margins;
  const TvMargins& m = settings.margins;
  DisplayMode native = tv_native_mode(tv);
  const uint32_t tv_width = native.hdisplay;
  const uint32_t tv_height = native.vdisplay;
  if (uint32_t{m.left} + m.right >= tv_width || uint32_t{m.top} + m.bottom >= tv_height) [[unlikely]] return fail(TvCheck::BadMargins);

  // Step 3: the vertical filter is bypassed for a source wider than 1024 on Gen3 or one that needs no vertical scaling; the spare lines
  // are then split between top and bottom in the ratio of the configured margins, and an interlaced TV mode runs the pipe interlaced
  // at half the clock.
  const uint32_t width = requested.hdisplay;
  const uint32_t height = requested.vdisplay;
  const bool too_wide = is_gen3(platform) && width > 1024;
  const bool no_vertical_scaling = tv_height - m.top - m.bottom == height;
  if (too_wide || no_vertical_scaling) {
    if (height > tv_height) [[unlikely]] return fail(TvCheck::SourceTooTall);
    const uint32_t extra = tv_height - height;
    const uint32_t margin_sum = uint32_t{m.top} + m.bottom;
    const uint32_t top = margin_sum != 0 ? extra * m.top / margin_sum : extra / 2;
    plan.margins.top = static_cast<uint16_t>(top);
    plan.margins.bottom = static_cast<uint16_t>(extra - top);
    plan.vfilter_bypass = true;
    if (!tv.progressive) {
      native.clock_khz /= 2;
      native.interlace = true;
    }
  }

  // Step 4: scale horizontally to the source width (left and right margins), then vertically (top and bottom margins); the clock grows
  // with each total, the syncs keep their place after the right (bottom) margin, stretched by the same ratio.
  DisplayMode out = native;
  uint64_t clock = native.clock_khz;
  {
    const uint32_t visible = tv_width - m.left - m.right;
    const uint64_t hsync_start = uint64_t{native.hsync_start} - native.hdisplay + m.right;
    const uint64_t hsync_end = uint64_t{native.hsync_end} - native.hdisplay + m.right;
    const uint64_t htotal = native.htotal;
    const uint64_t new_htotal = htotal * width / visible;
    if (new_htotal == 0) [[unlikely]] return fail(TvCheck::BadSize);
    clock = clock * new_htotal / htotal;
    const uint64_t new_hsync_start = width + hsync_start * new_htotal / htotal;
    const uint64_t new_hsync_end = width + hsync_end * new_htotal / htotal;
    if (new_htotal > 0xFFFF || new_hsync_end > 0xFFFF) [[unlikely]] return fail(TvCheck::BadSize);
    out.hdisplay = static_cast<uint16_t>(width);
    out.hsync_start = static_cast<uint16_t>(new_hsync_start);
    out.hsync_end = static_cast<uint16_t>(new_hsync_end);
    out.htotal = static_cast<uint16_t>(new_htotal);
  }
  {
    const uint32_t top = plan.margins.top;
    const uint32_t bottom = plan.margins.bottom;
    const uint32_t visible = tv_height - top - bottom;
    if (visible == 0) [[unlikely]] return fail(TvCheck::BadMargins);
    const uint64_t vsync_start = uint64_t{native.vsync_start} - native.vdisplay + bottom;
    const uint64_t vsync_end = uint64_t{native.vsync_end} - native.vdisplay + bottom;
    const uint64_t vtotal = native.vtotal;
    const uint64_t new_vtotal = vtotal * height / visible;
    if (new_vtotal == 0) [[unlikely]] return fail(TvCheck::BadSize);
    clock = clock * new_vtotal / vtotal;
    const uint64_t new_vsync_start = height + vsync_start * new_vtotal / vtotal;
    const uint64_t new_vsync_end = height + vsync_end * new_vtotal / vtotal;
    if (new_vtotal > 0xFFFF || new_vsync_end > 0xFFFF) [[unlikely]] return fail(TvCheck::BadSize);
    out.vdisplay = static_cast<uint16_t>(height);
    out.vsync_start = static_cast<uint16_t>(new_vsync_start);
    out.vsync_end = static_cast<uint16_t>(new_vsync_end);
    out.vtotal = static_cast<uint16_t>(new_vtotal);
  }
  if (clock == 0 || clock > 0xFFFFFFFFu) [[unlikely]] return fail(TvCheck::BadSize);
  out.clock_khz = static_cast<uint32_t>(clock);
  // The TV encoder has its own sync; the pipe's polarities stay at their defaults.
  out.hsync_positive = false;
  out.vsync_positive = false;
  plan.pipe_mode = out;
  if (why) *why = TvCheck::Ok;
  return plan;
}

Optional<TvRegisters> tv_registers(Platform platform, uint8_t pipe, const TvPlan& plan, uint32_t tv_ctl_now) {
  if (!tv_platform(platform) || pipe > 1 || static_cast<uint32_t>(plan.settings.standard) >= kTvStandardCount) [[unlikely]] return {};
  const tv::TvMode& tv = tv_mode(plan.settings.standard);
  TvRegisters r;
  bool ok = true;

  // Step 1: TV_CTL, the levels and the colour conversion of the connector.
  const tv::TvLevels* levels = nullptr;
  const tv::TvCsc* csc = nullptr;
  bool burst = tv.burst_ena;
  uint32_t ctl = tv_ctl_now & tv::kCtlSave;
  switch (plan.settings.connector) {
    case TvConnector::Composite:
      ctl |= tv::kEncOutputComposite;
      levels = tv.composite_levels;
      csc = tv.composite_color;
      break;
    case TvConnector::SVideo:
      ctl |= tv::kEncOutputSvideo;
      levels = tv.svideo_levels;
      csc = tv.svideo_color;
      break;
    case TvConnector::Component:
      ctl |= tv::kEncOutputComponent;
      levels = &tv::kComponentLevels;
      csc = tv.burst_ena ? &tv::kSdtvCscYprpb : &tv::kHdtvCscYprpb;
      burst = false;
      break;
  }
  if (levels == nullptr || csc == nullptr) [[unlikely]] return {};   // a component-only mode on another connector
  ctl |= put(pipe, tv::kEncPipeSelShift, tv::kEncPipeSelMask, ok);
  ctl |= oversample_bits(tv.oversample);
  if (tv.progressive) ctl |= tv::kProgressive;
  if (tv.trilevel_sync) ctl |= tv::kTrilevelSync;
  if (tv.pal_burst) ctl |= tv::kPalBurst;
  if (platform == Platform::I915GM) ctl |= tv::kEncC0Fix | tv::kEncSdpFix;
  r.ctl = ctl;

  // Step 2: the timing registers (DisplayLegacy.Tv.md table 4).
  r.h_ctl[0] = put(tv.hsync_end, tv::kHsyncEndShift, tv::kHsyncEndMask, ok) | put(tv.htotal, tv::kHtotalShift, tv::kHtotalMask, ok);
  r.h_ctl[1] = (burst ? tv::kBurstEna : 0) | put(tv.hburst_start, tv::kHburstStartShift, tv::kHburstStartMask, ok) |
               put(tv.hburst_len, tv::kHburstLenShift, tv::kHburstLenMask, ok);
  r.h_ctl[2] = put(tv.hblank_end, tv::kHblankEndShift, tv::kHblankEndMask, ok) |
               put(tv.hblank_start, tv::kHblankStartShift, tv::kHblankStartMask, ok);
  r.v_ctl[0] = put(tv.nbr_end, tv::kNbrEndShift, tv::kNbrEndMask, ok) | put(tv.vi_end_f1, tv::kViEndF1Shift, tv::kViEndF1Mask, ok) |
               put(tv.vi_end_f2, tv::kViEndF2Shift, tv::kViEndF2Mask, ok);
  r.v_ctl[1] = put(tv.vsync_len, tv::kVsyncLenShift, tv::kVsyncLenMask, ok) |
               put(tv.vsync_start_f1, tv::kVsyncStartF1Shift, tv::kVsyncStartF1Mask, ok) |
               put(tv.vsync_start_f2, tv::kVsyncStartF2Shift, tv::kVsyncStartF2Mask, ok);
  r.v_ctl[2] = (tv.veq_ena ? tv::kEqualEna : 0) | put(tv.veq_len, tv::kVeqLenShift, tv::kVeqLenMask, ok) |
               put(tv.veq_start_f1, tv::kVeqStartF1Shift, tv::kVeqStartF1Mask, ok) |
               put(tv.veq_start_f2, tv::kVeqStartF2Shift, tv::kVeqStartF2Mask, ok);
  r.v_ctl[3] = put(tv.vburst_start_f1, tv::kVburstStartF1Shift, tv::kVburstStartF1Mask, ok) |
               put(tv.vburst_end_f1, 0, kVburstEndRoom, ok);
  r.v_ctl[4] = put(tv.vburst_start_f2, tv::kVburstStartF2Shift, tv::kVburstStartF2Mask, ok) |
               put(tv.vburst_end_f2, 0, kVburstEndRoom, ok);
  r.v_ctl[5] = put(tv.vburst_start_f3, tv::kVburstStartF3Shift, tv::kVburstStartF3Mask, ok) |
               put(tv.vburst_end_f3, 0, kVburstEndRoom, ok);
  r.v_ctl[6] = put(tv.vburst_start_f4, tv::kVburstStartF4Shift, tv::kVburstStartF4Mask, ok) |
               put(tv.vburst_end_f4, 0, kVburstEndRoom, ok);

  // Step 3: the subcarrier DDAs, each enabled when its increment is non-zero.
  r.sc_ctl[0] = (tv.dda1_inc != 0 ? tv::kScDda1En : 0) | (tv.dda2_inc != 0 ? tv::kScDda2En : 0) | (tv.dda3_inc != 0 ? tv::kScDda3En : 0) |
                put(tv.sc_reset, 24, tv::kScResetNever, ok) | put(levels->burst, tv::kBurstLevelShift, tv::kBurstLevelMask, ok) |
                put(tv.dda1_inc, tv::kScdda1IncShift, tv::kScdda1IncMask, ok);
  r.sc_ctl[1] = put(tv.dda2_size, tv::kScdda2SizeShift, tv::kScdda2SizeMask, ok) | put(tv.dda2_inc, tv::kScdda2IncShift, tv::kScdda2IncMask, ok);
  r.sc_ctl[2] = put(tv.dda3_size, tv::kScdda3SizeShift, tv::kScdda3SizeMask, ok) | put(tv.dda3_inc, tv::kScdda3IncShift, tv::kScdda3IncMask, ok);

  // Step 4: the colour conversion, the knobs and the levels.
  r.csc[0] = put(csc->ry, tv::kRyShift, tv::kRyMask, ok) | put(csc->gy, tv::kGyShift, tv::kGyMask, ok);
  r.csc[1] = put(csc->by, tv::kByShift, tv::kByMask, ok) | put(csc->ay, tv::kAyShift, tv::kAyMask, ok);
  r.csc[2] = put(csc->ru, tv::kRuShift, tv::kRuMask, ok) | put(csc->gu, tv::kGuShift, tv::kGuMask, ok);
  r.csc[3] = put(csc->bu, tv::kBuShift, tv::kBuMask, ok) | put(csc->au, tv::kAuShift, tv::kAuMask, ok);
  r.csc[4] = put(csc->rv, tv::kRvShift, tv::kRvMask, ok) | put(csc->gv, tv::kGvShift, tv::kGvMask, ok);
  r.csc[5] = put(csc->bv, tv::kBvShift, tv::kBvMask, ok) | put(csc->av, tv::kAvShift, tv::kAvMask, ok);
  r.clr_knobs = is_gen4(platform) ? 0x00404000u : 0x00606000u;
  r.clr_level = put(levels->black, tv::kBlackLevelShift, tv::kBlackLevelMask, ok) | put(levels->blank, tv::kBlankLevelShift, tv::kBlankLevelMask, ok);

  // Steps 5 and 6: the filter control and the window inside the TV mode's active area.
  r.filter_ctl_1 = tv::kAutoScale | (plan.vfilter_bypass ? tv::kVFilterBypass : 0);
  const TvMargins& m = plan.margins;
  const uint32_t tv_width = tv.hblank_start - tv.hblank_end;
  const uint32_t tv_height = tv_vdisplay(tv);
  if (uint32_t{m.left} + m.right >= tv_width || uint32_t{m.top} + m.bottom >= tv_height) [[unlikely]] return {};
  r.win_pos = put(m.left, tv::kXposShift, tv::kXposMask, ok) | put(m.top, tv::kYposShift, tv::kYposMask, ok);
  r.win_size = put(tv_width - m.left - m.right, tv::kXsizeShift, tv::kXsizeMask, ok) |
               put(tv_height - m.top - m.bottom, tv::kYsizeShift, tv::kYsizeMask, ok);
  if (!ok) [[unlikely]] return {};
  return r;
}

bool vbt_tv_present(const VbtInfo& vbt) {
  if (!vbt.int_tv_support) return false;
  if (vbt.child_count == 0) return true;   // no child list: the encoder is probed
  for (const VbtChild& child : vbt.child_view()) {
    const uint32_t type = child.device_type;
    if (type == vbt::kDeviceTypeIntTv || type == vbt::kDeviceTypeTv || type == vbt::kDeviceTypeTvSvideoComposite) return true;
  }
  return false;
}

bool IntelDisplayLegacyTv::exists() const {
  return tv_platform(io_.platform()) && (capabilities(io_.chip()).outputs & kOutputTv) != 0;
}

DisplayStatus IntelDisplayLegacyTv::probe(bool vbt_tv, bool* present) const {
  if (present == nullptr) [[unlikely]] return DisplayStatus::InvalidArgument;
  *present = false;
  if (!exists()) [[unlikely]] return DisplayStatus::WrongPlatform;
  if ((io_.read(reg::kTvCtl) & tv::kFuseStateMask) == tv::kFuseStateDisabled) return DisplayStatus::Ok;
  if (!vbt_tv) return DisplayStatus::Ok;
  // The DAC register must hold the state-change enable bit as written: set, then clear, then the saved value back.
  const uint32_t saved = io_.read(reg::kTvDac);
  io_.write(reg::kTvDac, saved | tv::kTvdacStateChgEn);
  const uint32_t on = io_.read(reg::kTvDac);
  io_.write(reg::kTvDac, saved & ~tv::kTvdacStateChgEn);
  const uint32_t off = io_.read(reg::kTvDac);
  io_.write(reg::kTvDac, saved);
  *present = (on & tv::kTvdacStateChgEn) != 0 && (off & tv::kTvdacStateChgEn) == 0;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyTv::pre_enable(uint8_t pipe, const TvPlan& plan) {
  if (!exists()) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  if ((io_.read(reg::kTransconf, pipe) & reg::kTransconfEnable) != 0) [[unlikely]] return DisplayStatus::WrongState;
  const Optional<TvRegisters> values = tv_registers(io_.platform(), pipe, plan, io_.read(reg::kTvCtl));
  if (!values.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  const TvRegisters& r = values.value();
  prepared_ = false;
  // Step 2.
  io_.write(reg::kTvHCtl1, r.h_ctl[0]);
  io_.write(reg::kTvHCtl2, r.h_ctl[1]);
  io_.write(reg::kTvHCtl3, r.h_ctl[2]);
  const reg::Reg* const vertical[7] = {&reg::kTvVCtl1, &reg::kTvVCtl2, &reg::kTvVCtl3, &reg::kTvVCtl4,
                                       &reg::kTvVCtl5, &reg::kTvVCtl6, &reg::kTvVCtl7};
  uint32_t i = 0;
  for (const reg::Reg* v : vertical) io_.write(*v, r.v_ctl[i++]);
  // Step 3.
  io_.write(reg::kTvScCtl1, r.sc_ctl[0]);
  io_.write(reg::kTvScCtl2, r.sc_ctl[1]);
  io_.write(reg::kTvScCtl3, r.sc_ctl[2]);
  // Step 4.
  const reg::Reg* const csc[6] = {&reg::kTvCscY, &reg::kTvCscY2, &reg::kTvCscU, &reg::kTvCscU2, &reg::kTvCscV, &reg::kTvCscV2};
  i = 0;
  for (const reg::Reg* c : csc) io_.write(*c, r.csc[i++]);
  io_.write(reg::kTvClrKnobs, r.clr_knobs);
  io_.write(reg::kTvClrLevel, r.clr_level);
  // Step 5 (before the window size), step 6.
  io_.write(reg::kTvFilterCtl1, r.filter_ctl_1);
  io_.write(reg::kTvWinPos, r.win_pos);
  io_.write(reg::kTvWinSize, r.win_size);
  // Step 7: the 206 filter dwords, in order through the four tables.
  const tv::TvMode& mode = tv_mode(plan.settings.standard);
  const ArrayView<const uint32_t> filter(mode.filter_table, kFilterDwords);
  const struct {
    const reg::Reg* table;
    uint32_t count;
  } parts[4] = {{&reg::kTvHLuma, tv::kFilterHorizontalLuma},
                {&reg::kTvHChroma, tv::kFilterHorizontalChroma},
                {&reg::kTvVLuma, tv::kFilterVerticalLuma},
                {&reg::kTvVChroma, tv::kFilterVerticalChroma}};
  static_assert(tv::kFilterHorizontalLuma + tv::kFilterHorizontalChroma + tv::kFilterVerticalLuma + tv::kFilterVerticalChroma == kFilterDwords);
  uint32_t next = 0;
  for (const auto& part : parts) {
    for (uint32_t element = 0; element < part.count; ++element) io_.write(*part.table, filter[next++], 0, element);
  }
  // Step 8.
  io_.write(reg::kTvDac, io_.read(reg::kTvDac) & tv::kDacSave);
  io_.write(reg::kTvCtl, r.ctl);
  io_.post(reg::kTvCtl);
  prepared_ = true;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyTv::enable(uint8_t pipe, const DisplayMode& pipe_mode) {
  if (!exists()) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!prepared_) [[unlikely]] return DisplayStatus::WrongState;
  const DisplayStatus status = wait_vblanks(io_, pipe, pipe_mode, 1);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  (void)io_.modify(reg::kTvCtl, 0, tv::kEncEnable);
  io_.post(reg::kTvCtl);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyTv::disable() {
  if (!exists()) [[unlikely]] return DisplayStatus::WrongPlatform;
  (void)io_.modify(reg::kTvCtl, tv::kEncEnable, 0);
  io_.post(reg::kTvCtl);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyTv::detect(uint8_t pipe, const DisplayMode& pipe_mode, DisplayInterrupts* interrupts,
                                           Optional<TvConnector>* connector) {
  if (connector == nullptr) [[unlikely]] return DisplayStatus::InvalidArgument;
  connector->reset();
  if (!exists()) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  if ((io_.read(reg::kTransconf, pipe) & reg::kTransconfEnable) == 0) [[unlikely]] return DisplayStatus::WrongState;

  // The TV hotplug event stays out of the way while the DAC senses.
  const uint16_t tv_pin = static_cast<uint16_t>(1u << kHotplugTv);
  const uint16_t pins = interrupts != nullptr ? interrupts->hotplug_pins() : 0;
  const bool masked = (pins & tv_pin) != 0;
  if (masked) {
    const DisplayStatus off = interrupts->set_hotplug_pins(static_cast<uint16_t>(pins & ~tv_pin));
    if (off != DisplayStatus::Ok) [[unlikely]] return off;
  }

  // Step 1.
  const uint32_t saved_dac = io_.read(reg::kTvDac);
  const uint32_t saved_ctl = io_.read(reg::kTvCtl);
  uint32_t ctl = saved_ctl & ~(tv::kEncEnable | tv::kEncPipeSelMask | tv::kTestModeMask);
  ctl |= tv::kTestModeMonitorDetect | (static_cast<uint32_t>(pipe) << tv::kEncPipeSelShift);
  // Step 2.
  uint32_t dac = saved_dac & ~(tv::kTvdacSenseMask | tv::kDacAMask | tv::kDacBMask | tv::kDacCMask);
  dac |= kSenseControls | tv::kDacCtlOverride | tv::kDacA07V | tv::kDacB07V | tv::kDacC07V;
  if (io_.platform() == Platform::GM45) dac &= ~kSenseControls;   // a hardware requirement on GM45
  // Step 3.
  io_.write(reg::kTvCtl, ctl);
  io_.write(reg::kTvDac, dac);
  io_.post(reg::kTvDac);
  DisplayStatus status = wait_vblanks(io_, pipe, pipe_mode, 1);
  const uint32_t sense = io_.read(reg::kTvDac) & tv::kTvdacSenseMask;
  if (status == DisplayStatus::Ok) {
    if (sense == (tv::kTvdacBSense | tv::kTvdacCSense)) *connector = TvConnector::Composite;
    else if ((sense & (tv::kTvdacASense | tv::kTvdacBSense)) == tv::kTvdacASense) *connector = TvConnector::SVideo;
    else if (sense == 0) *connector = TvConnector::Component;
  }
  // Step 4: restore, and one more vblank (the hardware misbehaves without it).
  io_.write(reg::kTvDac, saved_dac & ~tv::kTvdacStateChgEn);
  io_.write(reg::kTvCtl, saved_ctl);
  io_.post(reg::kTvCtl);
  const DisplayStatus settle = wait_vblanks(io_, pipe, pipe_mode, 1);
  if (status == DisplayStatus::Ok) status = settle;
  if (masked) {
    const DisplayStatus back = interrupts->set_hotplug_pins(pins);
    if (status == DisplayStatus::Ok) status = back;
  }
  if (status != DisplayStatus::Ok) [[unlikely]] connector->reset();
  return status;
}

DisplayStatus IntelDisplayLegacyTvEncoder::pre_enable(const EncoderContext& context) {
  return tv_.pre_enable(context.pipe, plan_);
}

DisplayStatus IntelDisplayLegacyTvEncoder::enable(const EncoderContext& context) {
  return tv_.enable(context.pipe, context.mode);
}

DisplayStatus IntelDisplayLegacyTvEncoder::disable(const EncoderContext&) {
  return tv_.disable();
}

DisplayStatus IntelDisplayLegacyTvEncoder::post_disable(const EncoderContext&) {
  return DisplayStatus::Ok;
}

GmchPipeRequest gmch_tv_request(const TvPlan& plan, uint8_t pipe) {
  GmchPipeRequest r;
  r.pipe = pipe;
  r.mode = plan.pipe_mode;
  r.bpc = 8;
  r.port_clock_khz = plan.port_clock_khz;
  r.reference = PllReference::Dref;
  return r;
}

bool tv_needs_scanline_counter(Platform platform) {
  return platform == Platform::I965GM;
}

DisplayStatus detect_tv_connector(IntelDisplayLegacyGmchModeSet& mode_set, IntelDisplayLegacyTvEncoder& encoder, DisplayInterrupts* interrupts,
                                  Optional<TvConnector>* connector) {
  if (connector == nullptr) [[unlikely]] return DisplayStatus::InvalidArgument;
  connector->reset();
  const uint8_t pipes = mode_set.pipe_count() < 2 ? mode_set.pipe_count() : 2;
  for (uint8_t pipe = 0; pipe < pipes; ++pipe) {
    if (mode_set.encoder(pipe) == &encoder) return encoder.tv().detect(pipe, mode_set.plan(pipe)->request.mode, interrupts, connector);
  }
  // A free pipe: one the mode set does not use and whose transcoder is off (a pipe a previous driver still runs is not borrowed).
  uint8_t free = pipes;
  const DisplayIo& io = encoder.tv().io();
  for (uint8_t pipe = 0; pipe < pipes && free == pipes; ++pipe) {
    if (!mode_set.pipe_in_use(pipe) && (io.read(reg::kTransconf, pipe) & reg::kTransconfEnable) == 0) free = pipe;
  }
  if (free == pipes) [[unlikely]] return DisplayStatus::WrongState;
  const Optional<GmchPipePlan> plan = plan_gmch_pipe(encoder.tv().chip(), gmch_tv_request(encoder.plan(), free), encoder);
  if (!plan.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  DisplayStatus status = mode_set.enable_pipe(plan.value(), encoder);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  status = encoder.tv().detect(free, plan->request.mode, interrupts, connector);
  const DisplayStatus off = mode_set.disable_pipe(free);
  return status != DisplayStatus::Ok ? status : off;
}

}  // namespace hardware::intel_display_legacy
