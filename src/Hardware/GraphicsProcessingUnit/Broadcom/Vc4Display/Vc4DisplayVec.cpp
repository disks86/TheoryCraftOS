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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayVec.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"

namespace hardware::vc4_display {

namespace {

using driver::ResourceStatus;
using namespace reg;

constexpr const char* kClockVec = "";   // the VEC's only clock has no name (section 4)

constexpr uint32_t kCvbs = kVecConfig1OutputMode.place(7);   // C_CVBS_CVBS (7 << 10)
constexpr uint32_t kNtscFrequency443 = 0x2a098acb;
constexpr uint32_t kSecamFrequency = 0x29c71c72;

// 12.13 TV standard table, in TvStandard order.
constexpr TvStandardInfo kStandards[kTvStandardCount] = {
    {858, kVecConfig0NtscStd | kVecConfig0Pden, kCvbs, 0},                                       // NTSC
    {858, kVecConfig0NtscStd, kCvbs | kVecConfig1CustomFreq, kNtscFrequency443},                 // NTSC-4.43
    {858, kVecConfig0NtscStd, kCvbs, 0},                                                         // NTSC-J
    {864, kVecConfig0PalBdghiStd, kCvbs, 0},                                                     // PAL
    {858, kVecConfig0PalMStd, kCvbs | kVecConfig1CustomFreq, kNtscFrequency443},                 // PAL-60
    {858, kVecConfig0PalMStd, kCvbs, 0},                                                         // PAL-M
    {864, kVecConfig0PalNStd, kCvbs, 0},                                                         // PAL-N
    {864, kVecConfig0SecamStd, kCvbs | kVecConfig1CustomFreq, kSecamFrequency},                  // SECAM
    {864, kVecConfig0PalBdghiStd | kVecConfig0Burdis | kVecConfig0Chrdis, kCvbs, 0},             // Mono 50 Hz
    {858, kVecConfig0PalMStd | kVecConfig0Burdis | kVecConfig0Chrdis, kCvbs, 0},                 // Mono 60 Hz
};

// 12.13 step 8 (DAC_CTRL [7:0], DRIVER_CTRL from bit 16, LDO_BIAS_CTRL from bit 24).
constexpr uint32_t dac_config(uint32_t dac_ctrl, uint32_t driver_ctrl, uint32_t ldo_bias_ctrl) {
  return dac_ctrl | (driver_ctrl << 16) | (ldo_bias_ctrl << 24);
}

// The per-field limits of the two line systems.
struct LineSystem {
  uint32_t max_vtotal, max_vdisplay, lines_after_vsync;
};
constexpr LineSystem k525{262, 253, 4};
constexpr LineSystem k625{312, 305, 2};
constexpr uint32_t kVsyncLines = 3;

}  // namespace

const char* tv_standard_name(TvStandard standard) {
  static constexpr const char* kNames[kTvStandardCount] = {"NTSC",  "NTSC-443", "NTSC-J", "PAL",          "PAL-60",
                                                           "PAL-M", "PAL-N",    "SECAM",  "Mono (50 Hz)", "Mono (60 Hz)"};
  const uint32_t index = static_cast<uint32_t>(standard);
  return index < kTvStandardCount ? kNames[index] : "?";
}

const TvStandardInfo& tv_standard_info(TvStandard standard) {
  const uint32_t index = static_cast<uint32_t>(standard);
  return kStandards[index < kTvStandardCount ? index : 0];
}

const char* vec_status_name(VecStatus status) {
  switch (status) {
    case VecStatus::Ok: return "ok";
    case VecStatus::BadHtotal: return "htotal does not match the TV standard";
    case VecStatus::BadHdisplay: return "hdisplay not a multiple of 4";
    case VecStatus::NoHsync: return "no horizontal sync";
    case VecStatus::BadVtotal: return "too many lines per field";
    case VecStatus::BadVdisplay: return "active lines out of range";
    case VecStatus::BadVsync: return "vertical sync not representable";
    case VecStatus::BadOrder: return "mode values out of order";
    case VecStatus::ClockFailed: return "clock or power domain failed";
  }
  return "?";
}

VecStatus vec_check_mode(const DisplayMode& mode, TvStandard standard) {
  if (!mode_is_ordered(mode)) [[unlikely]] return VecStatus::BadOrder;
  if (mode.htotal != tv_standard_info(standard).htotal) [[unlikely]] return VecStatus::BadHtotal;
  if (mode.hdisplay % 4 != 0) [[unlikely]] return VecStatus::BadHdisplay;
  if (mode.hsync_end == mode.hsync_start) [[unlikely]] return VecStatus::NoHsync;
  const LineSystem& lines = mode.htotal == 858 ? k525 : k625;
  const FieldTiming field = field_timing(mode);
  if (field.vtotal > lines.max_vtotal) [[unlikely]] return VecStatus::BadVtotal;
  if (field.vdisplay < 1 || field.vdisplay > lines.max_vdisplay) [[unlikely]] return VecStatus::BadVdisplay;
  // field_timing keeps the order of an ordered mode, so these differences cannot wrap.
  if (field.vsync_start == field.vdisplay || field.vsync_end - field.vsync_start != kVsyncLines ||
      field.vtotal - field.vsync_end < lines.lines_after_vsync) [[unlikely]]
    return VecStatus::BadVsync;
  return VecStatus::Ok;
}

uint32_t vec_dac_config(Generation generation) {
  return generation == Generation::Gen4 ? dac_config(0x0c, 0x0c, 0x46) : dac_config(0x00, 0x80, 0x61);
}

Vec::Vec(driver::IRegisterSpace& regs, driver::IResourceControl& resources, const driver::PlatformDevice& device, Generation generation)
    : regs_(regs), resources_(resources), device_(device), generation_(generation) {
  has_domain_ = device.reference(driver::PlatformReferenceKind::PowerDomain, StringView()) != nullptr;
}

Vec::~Vec() {
  post_disable();
  power_down();
}

VecStatus Vec::power_up() {
  if (powered_) return VecStatus::Ok;
  // Section 15: the BCM2835/6/7 VEC power domain before the block is touched (the BCM2711 DT gives it none).
  if (has_domain_ && resources_.power_on(device_, StringView()) != ResourceStatus::Ok) [[unlikely]] return VecStatus::ClockFailed;
  // 1: 108 MHz, then on.
  if (resources_.clock_set_rate(device_, kClockVec, kVecClockHz) != ResourceStatus::Ok ||
      resources_.clock_enable(device_, kClockVec) != ResourceStatus::Ok) [[unlikely]] {
    if (has_domain_) (void)resources_.power_off(device_, StringView());
    return VecStatus::ClockFailed;
  }
  powered_ = true;
  return VecStatus::Ok;
}

void Vec::write_enable(const DisplayMode& mode, const TvStandardInfo& info) {
  // 2 .. 13
  regs_.write32(kVecWseReset, 1);
  regs_.write32(kVecSoftReset, 1);
  regs_.write32(kVecWseControl, 0);
  regs_.write32(kVecSchph, kVecSubcarrierPhase);
  regs_.write32(kVecClmp0Start, kVecClamp0Start);
  regs_.write32(kVecClmp0End, kVecClamp0End);
  regs_.write32(kVecConfig2, kVecConfig2UvDigDis | kVecConfig2RgbDigDis | (mode.interlaced ? 0 : kVecConfig2ProgScan));
  regs_.write32(kVecConfig3, 0);   // HORIZ_LEN_STD
  regs_.write32(kVecDacConfig, vec_dac_config(generation_));
  regs_.write32(kVecMask0, 0);
  regs_.write32(kVecConfig0, info.config0);
  regs_.write32(kVecConfig1, info.config1);
  if (info.config1 & kVecConfig1CustomFreq) {
    // High half to FREQ3_2, as both drivers do (the headers' description says the opposite; section 19).
    regs_.write32(kVecFreq32, info.custom_frequency >> 16);
    regs_.write32(kVecFreq10, info.custom_frequency & 0xffff);
  }
  regs_.write32(kVecDacMisc, kVecDacMiscVidAct | kVecDacMiscDacRstN);
  regs_.write32(kVecCfg, kVecCfgVecEn);
}

bool Vec::pre_configure(const DisplayMode& mode) {
  const VecStatus checked = vec_check_mode(mode, standard_);
  if (checked != VecStatus::Ok) [[unlikely]] {
    status_ = checked;
    return false;
  }
  const VecStatus power = power_up();
  if (power != VecStatus::Ok) [[unlikely]] {
    status_ = power;
    return false;
  }
  write_enable(mode, tv_standard_info(standard_));
  output_on_ = true;
  status_ = VecStatus::Ok;
  return true;
}

void Vec::post_disable() {
  if (!output_on_) return;
  regs_.write32(kVecCfg, 0);
  regs_.write32(kVecDacMisc, kVecDacMiscVcdPwrdn | kVecDacMiscBiasPwrdn | kVecDacMiscDacPwrdn | kVecDacMiscLdoPwrdn);
  output_on_ = false;
}

void Vec::power_down() {
  if (!powered_) return;
  // The CRTC powers down without a post-disable when the pixel valve refuses the mode after pre-configure: the output goes off first then.
  post_disable();
  (void)resources_.clock_disable(device_, kClockVec);
  if (has_domain_) (void)resources_.power_off(device_, StringView());
  powered_ = false;
}

}  // namespace hardware::vc4_display
