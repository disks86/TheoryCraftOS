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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rs780Dpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {

namespace {

namespace fv = rs780_pm;

// Fields the register companion does not name (section 4 gives their positions; the RV6xx engine uses the same ones).
inline constexpr Field kVddc3dOorPhc{0, 9};
inline constexpr Field kVddc3dOorSdc{9, 14};
inline constexpr Field kIntgfxMiscBiosPowerSaving{20, 12};   // 6.2 step 2: bits 31:20 of CG_INTGFX_MISC
inline constexpr Field kTwelveBits{0, 12};

// 6.2 constants.
inline constexpr uint32_t kVidCrt = 1000;                 // VID_CRT, written as a count
inline constexpr uint32_t kSlowClkFeedbackDiv = 110;
inline constexpr uint32_t kGpioPwmRange = 0x1A;
inline constexpr uint32_t kPwmUs0 = 0x2001, kPwmUs1 = 0x4003, kPwmDs0 = 0x2001, kPwmDs1 = 0x4003;
inline constexpr uint32_t kFbDivTimer = 0x2710;
inline constexpr uint32_t kMinimumCip = 0xF;
inline constexpr uint32_t kTrendCoefficient = 0x04010040;
inline constexpr uint32_t kFbUs0 = 0x1001, kFbUs1 = 0x2002, kFbDs0 = 0x4001, kFbDs1 = 0x00020010;
inline constexpr uint32_t kMaxFeedbackStep = 1;
inline constexpr uint32_t kTargetNumerator = 30'000'000, kCbScale = 1'000'000;
inline constexpr uint32_t kCbFactors[4] = {5, 10, 30, 50};
// 6.3 waits (us).
inline constexpr uint64_t kForceVoltageSettleUs = 5000, kBypassUs = 1, kFbdivSettleUs = 100, kVoltageScalingDelayUs = 100;

constexpr bool fits12(uint32_t v) { return v <= kTwelveBits.mask(); }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// 6.1

bool rs780_system_info(const amd_atom::AtomLegacyIntegratedInfo& in, AmdR600Rs780Info* out) {
  AmdR600Rs780Info r;
  r.revision = in.crev;
  switch (in.crev) {
    case 1:
      r.cycles_in_period = in.v1.cycles_in_period;
      r.boot_voltage = in.v1.starting_pwm_high_time;
      r.max_voltage = in.max_nb_voltage;
      r.min_voltage = in.min_nb_voltage;
      r.inter_voltage_low = in.v1.inter_nb_voltage_low;
      r.inter_voltage_high = in.v1.inter_nb_voltage_high;
      r.boot_mclk_10khz = uint32_t{in.v1.k8_memory_clock_mhz} * 100;
      r.pwm_voltage = false;
      break;
    case 2:
      r.cycles_in_period = in.v2.cycles_in_period;
      r.boot_voltage = in.boot_nb_voltage;
      r.max_voltage = in.max_nb_voltage;
      r.min_voltage = in.min_nb_voltage;
      r.system_config = in.system_config;
      r.pwm_voltage = amd_atom::nb_voltage_by_pwm(in.system_config);
      r.boot_mclk_10khz = in.boot_uma_clock_10khz;
      break;
    default:
      [[unlikely]] *out = AmdR600Rs780Info();
      return false;
  }
  r.invert_pwm = amd_atom::nb_pwm_inverted(r.cycles_in_period);
  r.voltage_control = true;
  if (r.min_voltage > r.max_voltage) r.voltage_control = false;
  if (r.cycles_in_period == 0 || r.max_voltage == 0) r.voltage_control = false;
  if (r.pwm_voltage && r.min_voltage == 0) r.voltage_control = false;
  r.gfx_clock_gating = true;
  *out = r;
  return true;
}

AmdR600Rs780PwmRanges rs780_pwm_ranges(uint16_t device, const AmdR600Rs780Info& info) {
  AmdR600Rs780PwmRanges r;
  if (device == 0x9614) {
    r.fb_div[0] = 0x8B, r.fb_div[1] = 0x8C, r.fb_div[2] = 0xB5;
  } else if (device == 0x9714 || device == 0x9715) {
    r.fb_div[0] = 0x8D, r.fb_div[1] = 0x8E, r.fb_div[2] = 0xBA;
  } else {
    r.fb_div[0] = 0x37, r.fb_div[1] = 0x4B, r.fb_div[2] = 0x8B;
  }
  if (info.pwm_voltage) {
    r.pwm[0] = r.pwm[1] = info.min_voltage;
    r.pwm[2] = r.pwm[3] = info.max_voltage;
  } else {
    const uint32_t low = info.invert_pwm ? 0 : kGpioPwmRange;
    const uint32_t high = info.invert_pwm ? kGpioPwmRange : 0;
    r.pwm[0] = r.pwm[1] = low;
    r.pwm[2] = r.pwm[3] = high;
  }
  return r;
}

AmdR600Rs780Targets rs780_targets(uint32_t refresh_hz) {
  const uint32_t rate = refresh_hz == 0 ? 60 : refresh_hz;
  AmdR600Rs780Targets t;
  t.target = kTargetNumerator / rate;
  for (uint32_t i = 0; i < 4; ++i) t.cb[i] = kCbScale * kCbFactors[i] / rate;
  return t;
}

uint32_t rs780_pwm_of(AmdR600Rs780Voltage voltage, const AmdR600Rs780Info& info) {
  return voltage == AmdR600Rs780Voltage::Low ? info.min_voltage : info.max_voltage;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

AmdR600DpmStatus AmdR600Rs780Dpm::init() {
  initialised_ = false;
  if (table_.engine() != AmdR600DpmEngine::Rs780 || table_.count() == 0) [[unlikely]] return AmdR600DpmStatus::WrongEngine;
  if (info_.voltage_control && (!fits12(info_.max_voltage) || !fits12(info_.min_voltage))) [[unlikely]] {
    return AmdR600DpmStatus::FieldOverflow;
  }
  current_ = table_.boot_state();
  initialised_ = true;
  return AmdR600DpmStatus::Ok;
}

// 6.2 step 4.
void AmdR600Rs780Dpm::init_parameters() {
  mmio_.write(r6::kCgBsp, r6::kCgBsp_Bsp.place(dpm_default::kRs780Bsp) | r6::kCgBsp_Bsu.place(dpm_default::kRs780Bsu));
  dpm_cg::activity_thresholds(mmio_, 0, 0);
  (void)mmio_.update(r6::kCgGit, r6::kCgGit_CgGicst.mask(), r6::kCgGit_CgGicst.place(dpm_default::kGicst));
  for (uint32_t i = 0; i < dpm_default::kTrendCoefficients; ++i) mmio_.write(r6::kCgFfct_0 + 4 * i, 0);
  mmio_.clear_bits(r6::kSclkPwrmgtCntl, r6::kSclkPwrmgtCntl_FirForceTrendSel.mask());   // auto trend
  mmio_.write(r6::kCgFtv, 0);
  (void)mmio_.update(r6::kCgTpc, r6::kCgTpc_Tpu.mask(), r6::kCgTpc_Tpu.place(dpm_default::kTpu));
  (void)mmio_.update(r6::kCgTpc, r6::kCgTpc_Tpcc.mask(), r6::kCgTpc_Tpcc.place(dpm_default::kTpc));
  (void)mmio_.update(r6::kCgSsp, r6::kCgSsp_CgSstu.mask(), r6::kCgSsp_CgSstu.place(dpm_default::kSstu));
  (void)mmio_.update(r6::kCgSsp, r6::kCgSsp_CgSst.mask(), r6::kCgSsp_CgSst.place(dpm_default::kSst));
  (void)mmio_.update(r6::kCgFcT, r6::kCgFcT_FcTu.mask(), r6::kCgFcT_FcTu.place(dpm_default::kFctu));
  (void)mmio_.update(r6::kCgFcT, r6::kCgFcT_FcT.mask(), r6::kCgFcT_FcT.place(dpm_default::kFct));
  (void)mmio_.update(r6::kCgVddc3dOor, kVddc3dOorPhc.mask(), kVddc3dOorPhc.place(dpm_default::kVddc3dOorPhc));
  (void)mmio_.update(r6::kCgVddc3dOor, kVddc3dOorSdc.mask(), kVddc3dOorSdc.place(dpm_default::kVddc3dOorSdc));
  (void)mmio_.update(r6::kCgVddc3dOor, r6::kCgVddc3dOor_Su.mask(), r6::kCgVddc3dOor_Su.place(dpm_default::kVddc3dOorSu));
  (void)mmio_.update(r6::kCgCtxCgtt3dR, r6::kCgCtxCgtt3dR_Phc.mask(), r6::kCgCtxCgtt3dR_Phc.place(dpm_default::kCtxCgtt3dRphc));
  (void)mmio_.update(r6::kCgCtxCgtt3dR, r6::kCgCtxCgtt3dR_Sdc.mask(), r6::kCgCtxCgtt3dR_Sdc.place(dpm_default::kCtxCgtt3dRsdc));
  (void)mmio_.update(r6::kVidRt, r6::kVidRt_VidCrtu.mask(), r6::kVidRt_VidCrtu.place(dpm_default::kVoltageResponseUnit));
  (void)mmio_.update(r6::kVidRt, r6::kVidRt_VidCrt.mask(), r6::kVidRt_VidCrt.place(kVidCrt));
  (void)mmio_.update(r6::kVidRt, r6::kVidRt_Sstu.mask(), r6::kVidRt_Sstu.place(dpm_default::kSpllStepUnit));
}

// 6.2 steps 5 and 6.
AmdR600DpmStatus AmdR600Rs780Dpm::init_power_state() {
  const AmdR600PowerState& boot = table_.boot_state();
  AmdR600EngineDividers d;
  if (!bios_.engine_dividers(boot.sclk_low, &d)) [[unlikely]] return AmdR600DpmStatus::NoDividers;
  const uint32_t post = (d.post_div_high << 4) | d.post_div_low;
  using P1 = Field;
  const P1 post_f = r6::kSclkFreqSettingStep_0Part1_Step_0SpllPostDiv, fb_f = r6::kSclkFreqSettingStep_0Part1_Step_0SpllFbDiv,
           ref_f = r6::kSclkFreqSettingStep_0Part1_Step_0SpllRefDiv, time_f = r6::kSclkFreqSettingStep_0Part1_Step_0SpllStepTime;
  if (d.ref_div > (ref_f.mask() >> ref_f.shift) || d.fb_div > (fb_f.mask() >> fb_f.shift) || post > (post_f.mask() >> post_f.shift))
      [[unlikely]] {
    return AmdR600DpmStatus::FieldOverflow;
  }
  const uint32_t part1 = sclk_step_part1(0), part2 = sclk_step_part2(0);
  (void)mmio_.update(part1, ref_f.mask(), ref_f.place(d.ref_div));
  (void)mmio_.update(part1, fb_f.mask(), fb_f.place(d.fb_div));
  (void)mmio_.update(part1, post_f.mask(), post_f.place(post));
  const uint32_t post_en = r6::kSclkFreqSettingStep_0Part2_Step_0PostDivEn.mask();
  (void)mmio_.update(part2, post_en, d.post_div_enabled ? post_en : 0);
  (void)mmio_.update(part1, time_f.mask(), time_f.place(dpm_default::kSst));
  mmio_.clear_bits(part2, r6::kSclkFreqSettingStep_0Part2_Step_0SpllStepEnable.mask());   // no pulse skipping
  mmio_.set_bits(part2, r6::kSclkFreqSettingStep_0Part2_Step_0SpllEntryValid.mask());
  AmdR600StepRange rest;
  rest.first = 1;
  rest.count = dpm_default::kEngineSteps - 1;
  dpm_cg::invalidate_steps(mmio_, rest);
  mmio_.set_bits(r6::kMclkPwrmgtCntl, r6::kMclkPwrmgtCntl_MpllPwrmgtOff.mask());   // memory clock control off
  dpm_cg::voltage_pin_mask(mmio_, 0);

  // Step 6.
  for (uint32_t level = kDpmLevelLow; level <= kDpmLevelHigh; ++level) {
    dpm_cg::level_voltage_index(mmio_, level, 0);
    dpm_cg::level_mclk_index(mmio_, level, 0);
    dpm_cg::level_sclk_index(mmio_, level, 0);
    dpm_cg::level_watermark(mmio_, level, true);
  }
  dpm_cg::level_enable(mmio_, kDpmLevelCtxsw, false);
  dpm_cg::level_enable(mmio_, kDpmLevelHigh, false);
  dpm_cg::level_enable(mmio_, kDpmLevelMedium, false);
  dpm_cg::level_enable(mmio_, kDpmLevelLow, true);
  dpm_cg::set_entry_level(mmio_, kDpmLevelLow);
  mmio_.write(r6::kCgFtv, dpm_default::kRs780CgFtv);
  return AmdR600DpmStatus::Ok;
}

// 6.2 step 9 (section 8: bits 12:5).
void AmdR600Rs780Dpm::preset_starting_fbdiv() {
  const uint32_t fb_div = fv::kCgSpllFuncCntl_SpllFbDiv.take(mmio_.read(fv::kCgSpllFuncCntl));
  (void)mmio_.update(fv::kFvthrotFbdivReg1, fv::kFvthrotFbdivReg1_StartingFeedbackDiv.mask(),
                     fv::kFvthrotFbdivReg1_StartingFeedbackDiv.place(fb_div));
  (void)mmio_.update(fv::kFvthrotFbdivReg2, fv::kFvthrotFbdivReg2_ForcedFeedbackDiv.mask(),
                     fv::kFvthrotFbdivReg2_ForcedFeedbackDiv.place(fb_div));
  mmio_.set_bits(fv::kFvthrotFbdivReg1, fv::kFvthrotFbdivReg1_ForceFeedbackDiv.mask());
}

void AmdR600Rs780Dpm::voltage_scaling(bool on) {
  (void)mmio_.update(fv::kFvthrotCntrlReg, fv::kFvthrotCntrlReg_EnableFvThrotIo.mask(), on ? fv::kFvthrotCntrlReg_EnableFvThrotIo.mask() : 0);
}

void AmdR600Rs780Dpm::clock_scaling(bool on) {
  const uint32_t bits = fv::kFvthrotCntrlReg_EnableFvThrot.mask() | fv::kFvthrotCntrlReg_EnableFvUpdate.mask();
  (void)mmio_.update(fv::kFvthrotCntrlReg, bits, on ? bits : 0);
}

// 6.2 step 10.
void AmdR600Rs780Dpm::voltage_scaling_init() {
  const AmdR600Rs780PwmRanges ranges = rs780_pwm_ranges(mmio_.chip().device_id(), info_);
  const uint32_t reg0 = fv::kFvthrotPwmCtrlReg0;
  (void)mmio_.update(reg0, fv::kFvthrotPwmCtrlReg0_StartingPwmHightime.mask(), fv::kFvthrotPwmCtrlReg0_StartingPwmHightime.place(info_.max_voltage));
  (void)mmio_.update(reg0, fv::kFvthrotPwmCtrlReg0_NumberOfCyclesInPeriod.mask(),
                     fv::kFvthrotPwmCtrlReg0_NumberOfCyclesInPeriod.place(info_.cycles_in_period));
  mmio_.set_bits(reg0, fv::kFvthrotPwmCtrlReg0_ForceStartingPwmHightime.mask());
  const uint32_t invert = fv::kFvthrotPwmCtrlReg0_InvertPwmWaveform.mask();
  (void)mmio_.update(reg0, invert, info_.invert_pwm ? invert : 0);
  voltage_scaling(true);
  mmio_.write(fv::kFvthrotPwmCtrlReg1,
              fv::kFvthrotPwmCtrlReg1_MinPwmHightime.place(info_.min_voltage) | fv::kFvthrotPwmCtrlReg1_MaxPwmHightime.place(info_.max_voltage));
  mmio_.write(fv::kFvthrotPwmUsReg0, kPwmUs0);
  mmio_.write(fv::kFvthrotPwmUsReg1, kPwmUs1);
  mmio_.write(fv::kFvthrotPwmDsReg0, kPwmDs0);
  mmio_.write(fv::kFvthrotPwmDsReg1, kPwmDs1);
  (void)mmio_.update(fv::kFvthrotPwmFeedbackDivReg1, fv::kFvthrotPwmFeedbackDivReg1_Range0PwmFeedbackDiv.mask(),
                     fv::kFvthrotPwmFeedbackDivReg1_Range0PwmFeedbackDiv.place(ranges.fb_div[0]));
  mmio_.write(fv::kFvthrotPwmFeedbackDivReg2, fv::kFvthrotPwmFeedbackDivReg2_Range1PwmFeedbackDiv.place(ranges.fb_div[1]) |
                                                  fv::kFvthrotPwmFeedbackDivReg2_Range2PwmFeedbackDiv.place(ranges.fb_div[2]));
  // Section 8: the ranges in order (the mainline code writes ranges 1 and 2 into both registers).
  mmio_.write(fv::kFvthrotPwmFeedbackDivReg3,
              fv::kFvthrotPwmFeedbackDivReg3_Range0Pwm.place(ranges.pwm[0]) | fv::kFvthrotPwmFeedbackDivReg3_Range1Pwm.place(ranges.pwm[1]));
  mmio_.write(fv::kFvthrotPwmFeedbackDivReg4,
              fv::kFvthrotPwmFeedbackDivReg4_Range2Pwm.place(ranges.pwm[2]) | fv::kFvthrotPwmFeedbackDivReg4_Range3Pwm.place(ranges.pwm[3]));
}

// 6.2 step 14.
void AmdR600Rs780Dpm::program_targets() {
  const AmdR600Rs780Targets t = rs780_targets(display_.refresh_hz);
  mmio_.write(fv::kFvthrotTargetReg, t.target);
  mmio_.write(fv::kFvthrotCb1, t.cb[0]);
  mmio_.write(fv::kFvthrotCb2, t.cb[1]);
  mmio_.write(fv::kFvthrotCb3, t.cb[2]);
  mmio_.write(fv::kFvthrotCb4, t.cb[3]);
}

AmdR600DpmStatus AmdR600Rs780Dpm::enable(const AmdR600Rs780Display& display) {
  if (!initialised_) [[unlikely]] return AmdR600DpmStatus::NotInitialised;
  // Step 1.
  display_ = display;
  if (display_.refresh_hz == 0) display_.refresh_hz = 60;
  // Step 2.
  (void)mmio_.update(fv::kCgIntgfxMisc, kIntgfxMiscBiosPowerSaving.mask(), 0);
  // Step 3.
  if (r6::kGeneralPwrmgt_GlobalPwrmgtEn.take(mmio_.read(r6::kGeneralPwrmgt)) != 0) [[unlikely]] return AmdR600DpmStatus::AlreadyRunning;
  // Steps 4 to 6.
  init_parameters();
  const AmdR600DpmStatus s = init_power_state();
  if (s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  // Step 7.
  timeouts_ += dpm_cg::start_sequencer(mmio_, false);
  // Step 8.
  (void)mmio_.update(fv::kFvthrotSlowClkFeedbackDivReg1,
                     fv::kFvthrotSlowClkFeedbackDivReg1_RangeSlowClkFeedbackDivEn.mask() |
                         fv::kFvthrotSlowClkFeedbackDivReg1_Range0SlowClkFeedbackDiv.mask(),
                     fv::kFvthrotSlowClkFeedbackDivReg1_RangeSlowClkFeedbackDivEn.mask() |
                         fv::kFvthrotSlowClkFeedbackDivReg1_Range0SlowClkFeedbackDiv.place(kSlowClkFeedbackDiv));
  // Step 9.
  preset_starting_fbdiv();
  // Step 10.
  if (info_.voltage_control) voltage_scaling_init();
  // Step 11.
  clock_scaling(true);
  // Step 12.
  (void)mmio_.update(fv::kFvthrotFbdivReg2, fv::kFvthrotFbdivReg2_FbDivTimerVal.mask(), fv::kFvthrotFbdivReg2_FbDivTimerVal.place(kFbDivTimer));
  (void)mmio_.update(fv::kFvthrotCntrlReg, fv::kFvthrotCntrlReg_RefreshRateDivisor.mask() | fv::kFvthrotCntrlReg_MinimumCip.mask(),
                     fv::kFvthrotCntrlReg_MinimumCip.place(kMinimumCip));
  // Step 13.
  for (uint32_t i = 0; i < 5; ++i) {
    mmio_.write(fv::kFvthrotUtc0 + 4 * i, kTrendCoefficient);
    mmio_.write(fv::kFvthrotDtc0 + 4 * i, kTrendCoefficient);
  }
  // Step 14.
  program_targets();
  // Step 15.
  mmio_.clear_bits(fv::kFvthrotCntrlReg, fv::kFvthrotCntrlReg_ForceTrendSel.mask() | fv::kFvthrotCntrlReg_TrendSelMode.mask());
  // Step 16.
  mmio_.write(fv::kFvthrotFbUsReg0, kFbUs0);
  mmio_.write(fv::kFvthrotFbUsReg1, kFbUs1);
  mmio_.write(fv::kFvthrotFbDsReg0, kFbDs0);
  mmio_.write(fv::kFvthrotFbDsReg1, kFbDs1);
  (void)mmio_.update(fv::kFvthrotFbdivReg1, fv::kFvthrotFbdivReg1_MaxFeedbackStep.mask(), fv::kFvthrotFbdivReg1_MaxFeedbackStep.place(kMaxFeedbackStep));
  // Step 17.
  if (info_.gfx_clock_gating) dpm_cg::gfx_clock_gating_on(mmio_);
  current_ = table_.boot_state();
  running_ = true;
  return AmdR600DpmStatus::Ok;
}

void AmdR600Rs780Dpm::enable_thermal_interrupt() {
  if (config_.thermal != AmdR600ThermalSource::Internal && config_.thermal != AmdR600ThermalSource::InternalAndExternal) return;
  dpm_cg::thermal_range(mmio_, dpm_default::kTempRangeMin, dpm_default::kTempRangeMax);
  host_.thermal_interrupt(true);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 6.3

void AmdR600Rs780Dpm::force_voltage(uint16_t pwm) {
  if (fixed_high(current_)) return;
  mmio_.set_bits(fv::kGfxMacroBypassCntl, fv::kGfxMacroBypassCntl_SpllBypassCntl.mask());
  mmio_.time().delay_us(kBypassUs);
  (void)mmio_.update(fv::kFvthrotPwmCtrlReg0, fv::kFvthrotPwmCtrlReg0_StartingPwmHightime.mask(),
                     fv::kFvthrotPwmCtrlReg0_StartingPwmHightime.place(pwm));
  mmio_.set_bits(fv::kFvthrotPwmCtrlReg0, fv::kFvthrotPwmCtrlReg0_ForceStartingPwmHightime.mask());
  mmio_.clear_bits(fv::kFvthrotPwmFeedbackDivReg1, fv::kFvthrotPwmFeedbackDivReg1_RangePwmFeedbackDivEn.mask());
  mmio_.time().delay_us(kBypassUs);
  mmio_.clear_bits(fv::kGfxMacroBypassCntl, fv::kGfxMacroBypassCntl_SpllBypassCntl.mask());
}

void AmdR600Rs780Dpm::force_fbdiv(uint32_t fb_div) {
  if (current_.sclk_high == current_.sclk_low) return;
  mmio_.set_bits(fv::kGfxMacroBypassCntl, fv::kGfxMacroBypassCntl_SpllBypassCntl.mask());
  (void)mmio_.update(fv::kFvthrotFbdivReg2, fv::kFvthrotFbdivReg2_ForcedFeedbackDiv.mask(), fv::kFvthrotFbdivReg2_ForcedFeedbackDiv.place(fb_div));
  (void)mmio_.update(fv::kFvthrotFbdivReg1, fv::kFvthrotFbdivReg1_StartingFeedbackDiv.mask(),
                     fv::kFvthrotFbdivReg1_StartingFeedbackDiv.place(fb_div));
  mmio_.set_bits(fv::kFvthrotFbdivReg1, fv::kFvthrotFbdivReg1_ForceFeedbackDiv.mask());
  mmio_.time().delay_us(kFbdivSettleUs);
  mmio_.clear_bits(fv::kGfxMacroBypassCntl, fv::kGfxMacroBypassCntl_SpllBypassCntl.mask());
}

// Step 3.
AmdR600DpmStatus AmdR600Rs780Dpm::engine_clock_scaling(const AmdR600PowerState& next) {
  if (next.sclk_high == current_.sclk_high && next.sclk_low == current_.sclk_low) return AmdR600DpmStatus::Ok;
  AmdR600EngineDividers low, high, old_high;
  if (!bios_.engine_dividers(next.sclk_low, &low) || !bios_.engine_dividers(next.sclk_high, &high) ||
      !bios_.engine_dividers(current_.sclk_high, &old_high)) [[unlikely]] {
    return AmdR600DpmStatus::NoDividers;
  }
  const auto post = [](const AmdR600EngineDividers& d) { return (d.post_div_high << 4) | d.post_div_low; };
  if (low.ref_div != high.ref_div || high.ref_div != old_high.ref_div || post(low) != post(high) || post(high) != post(old_high))
      [[unlikely]] {
    return AmdR600DpmStatus::DividerMismatch;
  }
  if (!fits12(low.fb_div) || !fits12(high.fb_div)) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;
  force_fbdiv(high.fb_div);
  if (high.fb_div > low.fb_div) {
    (void)mmio_.update(fv::kFvthrotFbdivReg0, fv::kFvthrotFbdivReg0_MinFeedbackDiv.mask() | fv::kFvthrotFbdivReg0_MaxFeedbackDiv.mask(),
                       fv::kFvthrotFbdivReg0_MinFeedbackDiv.place(low.fb_div) | fv::kFvthrotFbdivReg0_MaxFeedbackDiv.place(high.fb_div));
    mmio_.clear_bits(fv::kFvthrotFbdivReg1, fv::kFvthrotFbdivReg1_ForceFeedbackDiv.mask());
  }
  return AmdR600DpmStatus::Ok;
}

void AmdR600Rs780Dpm::vblank_select() {
  const uint32_t sel = fv::kCgIntgfxMisc_FvthrotVblankSel.mask();
  (void)mmio_.update(fv::kCgIntgfxMisc, sel, display_.crtc == 0 ? 0 : sel);
}

// Step 5.
void AmdR600Rs780Dpm::voltage_scaling_for(const AmdR600PowerState& next) {
  if (fixed_high(next)) return;
  const uint32_t high = rs780_pwm_of(next.max_voltage, info_);
  const uint32_t low = rs780_pwm_of(next.min_voltage, info_);
  mmio_.set_bits(fv::kGfxMacroBypassCntl, fv::kGfxMacroBypassCntl_SpllBypassCntl.mask());
  mmio_.time().delay_us(kBypassUs);
  if (high != low) {
    mmio_.set_bits(fv::kFvthrotPwmFeedbackDivReg1, fv::kFvthrotPwmFeedbackDivReg1_RangePwmFeedbackDivEn.mask());
    mmio_.clear_bits(fv::kFvthrotPwmCtrlReg0, fv::kFvthrotPwmCtrlReg0_ForceStartingPwmHightime.mask());
  } else if (high != info_.max_voltage) {
    (void)mmio_.update(fv::kFvthrotPwmCtrlReg0, fv::kFvthrotPwmCtrlReg0_StartingPwmHightime.mask(),
                       fv::kFvthrotPwmCtrlReg0_StartingPwmHightime.place(high));
    mmio_.set_bits(fv::kFvthrotPwmCtrlReg0, fv::kFvthrotPwmCtrlReg0_ForceStartingPwmHightime.mask());
  }
  mmio_.clear_bits(fv::kGfxMacroBypassCntl, fv::kGfxMacroBypassCntl_SpllBypassCntl.mask());
}

AmdR600DpmStatus AmdR600Rs780Dpm::uvd_clocks(const AmdR600PowerState& next) {
  if (next.vclk == current_.vclk && next.dclk == current_.dclk) return AmdR600DpmStatus::Ok;
  if (!host_.set_uvd_clocks(next.vclk, next.dclk)) [[unlikely]] return AmdR600DpmStatus::UvdClocks;
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus AmdR600Rs780Dpm::set_state(const AmdR600PowerState& next, const AmdR600Rs780Display& display) {
  if (!running_) [[unlikely]] return AmdR600DpmStatus::NotRunning;
  if (next.sclk_low == 0 || next.sclk_high == 0) [[unlikely]] return AmdR600DpmStatus::BadState;
  // Step 1.
  display_ = display;
  if (display_.refresh_hz == 0) display_.refresh_hz = 60;
  const bool lowers = next.sclk_high < current_.sclk_high;
  if (lowers) {
    const AmdR600DpmStatus s = uvd_clocks(next);
    if (s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  }
  // Step 2.
  if (info_.voltage_control) {
    force_voltage(info_.max_voltage);
    mmio_.time().delay_us(kForceVoltageSettleUs);
  }
  // Step 3.
  const AmdR600DpmStatus s = engine_clock_scaling(next);
  if (s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  // Step 4.
  const bool changed = next.sclk_high != current_.sclk_high || next.sclk_low != current_.sclk_low;
  if (changed) {
    vblank_select();
    if (next.sclk_low != next.sclk_high) clock_scaling(true);
  }
  // Step 5.
  if (info_.voltage_control) {
    mmio_.time().delay_us(kVoltageScalingDelayUs);
    voltage_scaling_for(next);
  }
  // Step 6.
  if (!lowers) {
    const AmdR600DpmStatus u = uvd_clocks(next);
    current_ = next;
    return u;
  }
  current_ = next;
  return AmdR600DpmStatus::Ok;
}

void AmdR600Rs780Dpm::display_configuration(const AmdR600Rs780Display& display) {
  display_ = display;
  if (display_.refresh_hz == 0) display_.refresh_hz = 60;
  program_targets();
}

AmdR600DpmStatus AmdR600Rs780Dpm::disable() {
  if (!running_) [[unlikely]] return AmdR600DpmStatus::NotRunning;
  mmio_.clear_bits(r6::kGeneralPwrmgt, r6::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
  clock_scaling(false);
  voltage_scaling(false);
  AmdR600DpmStatus result = AmdR600DpmStatus::Ok;
  if (info_.gfx_clock_gating && !dpm_cg::gfx_clock_gating_off(mmio_)) [[unlikely]] result = AmdR600DpmStatus::Timeout;
  host_.thermal_interrupt(false);
  running_ = false;
  current_ = table_.boot_state();
  return result;
}

uint32_t AmdR600Rs780Dpm::current_engine_clock() {
  const uint32_t f = fv::kFvthrotStatusReg0_CurrentFeedbackDivMask.take(mmio_.read(fv::kFvthrotStatusReg0));
  const uint32_t func = mmio_.read(fv::kCgSpllFuncCntl);
  const uint32_t r = fv::kCgSpllFuncCntl_SpllRefDiv.take(func) + 1;
  const uint32_t p = (fv::kCgSpllFuncCntl_SpllSwHilen.take(func) + 1) + (fv::kCgSpllFuncCntl_SpllSwLolen.take(func) + 1);
  return static_cast<uint32_t>(uint64_t{config_.sclk_reference_10khz} * f / (uint64_t{p} * r));
}

}  // namespace hardware::amd_r600
