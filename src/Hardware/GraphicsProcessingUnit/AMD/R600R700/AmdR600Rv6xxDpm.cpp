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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv6xxDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {

namespace {

namespace pm = rv6xx_pm;

// Fields the register companion does not name (section 4 gives their positions).
inline constexpr Field kVddc3dOorPhc{0, 9};             // CG_VDDC3D_OOR PHC (the PHC/SDC macros CG_CTX_CGTT3D_R uses)
inline constexpr Field kVddc3dOorSdc{9, 14};
inline constexpr Field kCgRlcRsp{4, 4};                 // CG_RLC_REQ_AND_RSP response, bits 7:4
inline constexpr Field kVidUpperGpioValues{0, 3};       // one 3-bit field per slot, at 3 x slot
inline constexpr uint32_t kCgRlcRequest = 2, kCgRlcAcknowledge = 1;
inline constexpr uint32_t kGapVblankOrWatermark = 0, kGapVblank = 1, kGapIgnore = 3;
inline constexpr uint32_t kThermalSourceExternal = 1, kThermalSourceDigital = 2, kThermalSourceDigitalOrExternal = 4;
inline constexpr uint32_t kVbiTimerCount = 0x3FFF, kVbiTimerUnit = 7;
inline constexpr uint32_t kL0sInactivity = 3, kL1Inactivity = 4, kL1InactivityPllOff = 8;
inline constexpr uint32_t kSampleIntervalUs = dpm_default::kR600Asi;
inline constexpr uint32_t kThresholdStop = 0xFFFF;

constexpr bool fits(const Field& f, uint64_t value) { return value <= (f.mask() >> f.shift); }

// Polls `done` every microsecond for at most `timeout_us`.
template <typename Done>
bool poll(AmdR600Mmio& mmio, uint64_t timeout_us, Done done) {
  driver::ITimeSource& time = mmio.time();
  const uint64_t start = time.now_us();
  for (;;) {
    if (done()) return true;
    if (time.now_us() - start >= timeout_us) [[unlikely]] return done();
    time.delay_us(1);
  }
}

uint32_t engine_ss_register(uint32_t level) { return pm::kCgSpllSpreadSpectrumLow + 4 * level; }

}  // namespace

const char* dpm_status_name(AmdR600DpmStatus status) {
  switch (status) {
    case AmdR600DpmStatus::Ok: return "ok";
    case AmdR600DpmStatus::WrongEngine: return "power table of another DPM engine";
    case AmdR600DpmStatus::NotInitialised: return "not initialised";
    case AmdR600DpmStatus::AlreadyRunning: return "already running";
    case AmdR600DpmStatus::NotRunning: return "not running";
    case AmdR600DpmStatus::BadState: return "state with a zero clock";
    case AmdR600DpmStatus::NoDividers: return "no PLL dividers from ATOM";
    case AmdR600DpmStatus::NoVoltageGpio: return "no voltage GPIO setting from ATOM";
    case AmdR600DpmStatus::StepTableFull: return "engine step table full";
    case AmdR600DpmStatus::FieldOverflow: return "value does not fit its field";
    case AmdR600DpmStatus::BiosFailed: return "ATOM call failed";
    case AmdR600DpmStatus::UvdClocks: return "UVD clocks not set";
    case AmdR600DpmStatus::Timeout: return "level not reached";
    case AmdR600DpmStatus::DividerMismatch: return "engine clocks need different reference or post dividers";
    case AmdR600DpmStatus::BadDividers: return "ATOM dividers outside the accepted range";
    case AmdR600DpmStatus::VoltageNotInTable: return "voltage above the VDDC table";
    case AmdR600DpmStatus::SmcFailed: return "SMC refused";
    case AmdR600DpmStatus::NoSmcImage: return "no SMC firmware";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Section 4 primitives

namespace dpm_cg {

void level_enable(AmdR600Mmio& mmio, uint32_t level, bool on) {
  const uint32_t bit = r6::kCtxswProfileIndex_CtxswFreqStateEnable.mask();
  (void)mmio.update(profile_register(level), bit, on ? bit : 0);
}

bool level_enabled(AmdR600Mmio& mmio, uint32_t level) {
  return r6::kCtxswProfileIndex_CtxswFreqStateEnable.take(mmio.read(profile_register(level))) != 0;
}

void level_voltage_index(AmdR600Mmio& mmio, uint32_t level, uint32_t index) {
  const Field f = r6::kCtxswProfileIndex_CtxswFreqVidsCfgIndex;
  (void)mmio.update(profile_register(level), f.mask(), f.place(index));
}

void level_mclk_index(AmdR600Mmio& mmio, uint32_t level, uint32_t index) {
  const Field f = r6::kCtxswProfileIndex_CtxswFreqMclkCfgIndex;
  (void)mmio.update(profile_register(level), f.mask(), f.place(index));
}

void level_sclk_index(AmdR600Mmio& mmio, uint32_t level, uint32_t index) {
  const Field f = r6::kCtxswProfileIndex_CtxswFreqSclkCfgIndex;
  (void)mmio.update(profile_register(level), f.mask(), f.place(index));
}

void level_watermark(AmdR600Mmio& mmio, uint32_t level, bool high) {
  const uint32_t bit = r6::kCtxswProfileIndex_CtxswFreqDisplayWatermark.mask();
  (void)mmio.update(profile_register(level), bit, high ? bit : 0);
}

void level_pcie_gen2(AmdR600Mmio& mmio, uint32_t level, bool on) {
  const uint32_t bit = r6::kCtxswProfileIndex_CtxswFreqGen2pcieVolt.mask();
  (void)mmio.update(profile_register(level), bit, on ? bit : 0);
}

bool level_pcie_gen2(AmdR600Mmio& mmio, uint32_t level) {
  return r6::kCtxswProfileIndex_CtxswFreqGen2pcieVolt.take(mmio.read(profile_register(level))) != 0;
}

void set_entry_level(AmdR600Mmio& mmio, uint32_t level) {
  const Field f = pm::kTargetAndCurrentProfileIndex_DynPwrEnterIndex;
  (void)mmio.update(pm::kTargetAndCurrentProfileIndex, f.mask(), f.place(level));
}

bool wait_level(AmdR600Mmio& mmio, uint32_t level, uint64_t timeout_us) {
  const auto field = [&](const Field& f) { return f.take(mmio.read(pm::kTargetAndCurrentProfileIndex)); };
  if (!poll(mmio, timeout_us, [&] { return field(pm::kTargetAndCurrentProfileIndex_TargetProfileIndexMask) == level; })) [[unlikely]] {
    return false;
  }
  return poll(mmio, timeout_us, [&] { return field(pm::kTargetAndCurrentProfileIndex_CurrentProfileIndexMask) == level; });
}

bool wait_level_left(AmdR600Mmio& mmio, uint32_t level, uint64_t timeout_us) {
  return poll(mmio, timeout_us, [&] {
    return pm::kTargetAndCurrentProfileIndex_CurrentProfileIndexMask.take(mmio.read(pm::kTargetAndCurrentProfileIndex)) != level;
  });
}

void voltage_pins(AmdR600Mmio& mmio, uint32_t entry, uint64_t pins) {
  const uint32_t s = slot(entry);
  mmio.write(r6::kCtxswVidLowerGpioCntl + 4 * s, static_cast<uint32_t>(pins));
  const uint32_t mask = kVidUpperGpioValues.mask() << (3 * s);
  (void)mmio.update(pm::kVidUpperGpioCntl, mask, (static_cast<uint32_t>(pins >> 32) << (3 * s)) & mask);
}

void voltage_pin_mask(AmdR600Mmio& mmio, uint64_t mask) {
  mmio.write(r6::kLowerGpioEnable, static_cast<uint32_t>(mask));
  mmio.write(r6::kUpperGpioEnable, static_cast<uint32_t>(mask >> 32));
}

void release_static_pins(AmdR600Mmio& mmio, uint64_t mask) {
  const uint32_t low = static_cast<uint32_t>(mask);
  (void)mmio.update(r6::kGpiopadMask, low, 0);
  (void)mmio.update(r6::kGpiopadEn, low, 0);
  (void)mmio.update(r6::kGpiopadA, low, 0);
}

void backbias_level(AmdR600Mmio& mmio, uint32_t level, bool on) {
  const Field f = level == kDpmLevelLow      ? pm::kVidUpperGpioCntl_LowBackbiasValue
                  : level == kDpmLevelMedium ? pm::kVidUpperGpioCntl_MediumBackbiasValue
                                             : pm::kVidUpperGpioCntl_HighBackbiasValue;
  (void)mmio.update(pm::kVidUpperGpioCntl, f.mask(), on ? f.mask() : 0);
}

void write_step(AmdR600Mmio& mmio, uint32_t entry, const AmdR600StepEntry& step) {
  mmio.write(sclk_step_part1(entry), step.part1);
  mmio.write(sclk_step_part2(entry), step.part2);
}

void invalidate_steps(AmdR600Mmio& mmio, const AmdR600StepRange& range) {
  const uint32_t valid = r6::kSclkFreqSettingStep_0Part2_Step_0SpllEntryValid.mask();
  for (uint32_t i = 0; i < range.count; ++i) (void)mmio.update(sclk_step_part2(range.first + i), valid, 0);
}

void activity_thresholds(AmdR600Mmio& mmio, uint32_t cg_rt, uint32_t cg_lt) {
  mmio.write(r6::kCgRt, cg_rt);
  mmio.write(r6::kCgLt, cg_lt);
}

void stop_moving(AmdR600Mmio& mmio) {
  const uint32_t both = kThresholdStop | (kThresholdStop << 16);
  activity_thresholds(mmio, both, both);
}

void trend_defaults(AmdR600Mmio& mmio) {
  for (uint32_t i = 0; i < dpm_default::kTrendCoefficients; ++i) mmio.write(r6::kCgFfct_0 + 4 * i, dpm_trend_coefficient(i));
  mmio.clear_bits(r6::kSclkPwrmgtCntl, r6::kSclkPwrmgtCntl_FirForceTrendSel.mask());   // auto trend detection
}

uint32_t start_sequencer(AmdR600Mmio& mmio, bool memory) {
  using namespace display_reg;
  uint32_t timeouts = 0;
  mmio.set_bits(r6::kSclkPwrmgtCntl, r6::kSclkPwrmgtCntl_SclkPwrmgtOff.mask());
  mmio.set_bits(r6::kMclkPwrmgtCntl, r6::kMclkPwrmgtCntl_MpllPwrmgtOff.mask());
  mmio.set_bits(r6::kGeneralPwrmgt, r6::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
  for (uint32_t crtc = 0; crtc < 2; ++crtc) {
    const uint32_t offset = crtc * kCrtc2Offset;
    if ((mmio.read(kD1CrtcControl + offset) & kCrtcEn) == 0) continue;   // a CRTC that is off never blanks
    if (!poll(mmio, kVblankWaitUs, [&] { return (mmio.read(kD1CrtcStatus + offset) & kCrtcStatusVblank) != 0; })) [[unlikely]] ++timeouts;
  }
  const uint32_t bypass = r6::kCgSpllFuncCntl_SpllBypassEn.mask();
  const uint32_t changed = r6::kCgSpllFuncCntl_SpllChgStatus.mask();
  // On, off, on, off: the toggle and its repetition.
  for (uint32_t write = 0; write < 4; ++write) {
    {
      const bool on = (write & 1) == 0;
      (void)mmio.update(r6::kCgSpllFuncCntl, bypass, on ? bypass : 0);
      if (!poll(mmio, kDefaultTimeoutUs, [&] { return (mmio.read(r6::kCgSpllFuncCntl) & changed) != 0; })) [[unlikely]] ++timeouts;
    }
  }
  mmio.clear_bits(r6::kSclkPwrmgtCntl, r6::kSclkPwrmgtCntl_SclkPwrmgtOff.mask());
  if (memory) mmio.clear_bits(r6::kMclkPwrmgtCntl, r6::kMclkPwrmgtCntl_MpllPwrmgtOff.mask());
  return timeouts;
}

void stop_sequencer(AmdR600Mmio& mmio) {
  mmio.clear_bits(r6::kGeneralPwrmgt, r6::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
  mmio.set_bits(r6::kSclkPwrmgtCntl, r6::kSclkPwrmgtCntl_SclkPwrmgtOff.mask());
  mmio.set_bits(r6::kMclkPwrmgtCntl, r6::kMclkPwrmgtCntl_MpllPwrmgtOff.mask());
}

void gfx_clock_gating_on(AmdR600Mmio& mmio) { mmio.set_bits(r6::kSclkPwrmgtCntl, r6::kSclkPwrmgtCntl_DynGfxClkOffEn.mask()); }

bool gfx_clock_gating_off(AmdR600Mmio& mmio) {
  mmio.clear_bits(r6::kSclkPwrmgtCntl, r6::kSclkPwrmgtCntl_DynGfxClkOffEn.mask());
  mmio.write(r6::kCgRlcReqAndRsp, kCgRlcRequest);
  const bool answered = poll(mmio, kDefaultTimeoutUs, [&] { return kCgRlcRsp.take(mmio.read(r6::kCgRlcReqAndRsp)) == kCgRlcAcknowledge; });
  mmio.write(r6::kCgRlcReqAndRsp, 0);
  mmio.write(r6::kGrbmPwrCntl, 1);
  mmio.posting_read(r6::kGrbmPwrCntl);
  return answered;
}

void thermal_range(AmdR600Mmio& mmio, int32_t low_mc, int32_t high_mc) {
  const auto degrees = [](int32_t mc) {
    const int32_t c = mc / 1000;
    return static_cast<uint32_t>(c < 0 ? 0 : c > 255 ? 255 : c);
  };
  const uint32_t low = degrees(low_mc), high = degrees(high_mc);
  (void)mmio.update(r6::kCgThermalInt, r6::kCgThermalInt_DigThermInth.mask() | r6::kCgThermalInt_DigThermIntl.mask(),
                    r6::kCgThermalInt_DigThermInth.place(high) | r6::kCgThermalInt_DigThermIntl.place(low));
  (void)mmio.update(r6::kCgThermalCtrl, r6::kCgThermalCtrl_DigThermDpm.mask(), r6::kCgThermalCtrl_DigThermDpm.place(high));
}

void thermal_source(AmdR600Mmio& mmio, AmdR600ThermalSource source) {
  uint32_t code = 0;
  switch (source) {
    case AmdR600ThermalSource::None:
      mmio.set_bits(r6::kGeneralPwrmgt, r6::kGeneralPwrmgt_ThermalProtectionDis.mask());
      return;
    case AmdR600ThermalSource::Internal: code = kThermalSourceDigital; break;
    case AmdR600ThermalSource::External: code = kThermalSourceExternal; break;
    case AmdR600ThermalSource::InternalAndExternal: code = kThermalSourceDigitalOrExternal; break;
  }
  (void)mmio.update(pm::kCgThermalCtrl, pm::kCgThermalCtrl_DpmEventSrc.mask(), pm::kCgThermalCtrl_DpmEventSrc.place(code));
  mmio.clear_bits(r6::kGeneralPwrmgt, r6::kGeneralPwrmgt_ThermalProtectionDis.mask());
}

void thermal_protection(AmdR600Mmio& mmio, bool on) {
  const uint32_t bit = r6::kGeneralPwrmgt_ThermalProtectionDis.mask();
  (void)mmio.update(r6::kGeneralPwrmgt, bit, on ? 0 : bit);
}

}  // namespace dpm_cg

// ---------------------------------------------------------------------------------------------------------------------------------------
// 5.2 / 5.3 arithmetic

uint32_t rv6xx_vco(uint32_t reference_10khz, uint32_t fb_div, uint32_t ref_div, uint32_t fb_scale) {
  if (fb_scale > 31) [[unlikely]] return 0;
  const uint64_t vco = uint64_t{reference_10khz} * (uint64_t{fb_div & ~1u} << fb_scale) / (uint64_t{ref_div} + 1);
  return vco > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(vco);
}

bool rv6xx_spread_spectrum(uint32_t vco, uint32_t per_ref, const AmdR600SpreadSpectrum& ss, uint32_t fb_scale, AmdR600SsValues* out) {
  *out = AmdR600SsValues();
  if (per_ref == 0 || ss.rate == 0 || fb_scale > 12) [[unlikely]] return false;
  const uint64_t fb = vco / per_ref;
  const uint64_t denominator = 5375 * ((uint64_t{vco} * 10) / (4096u >> fb_scale));
  if (denominator == 0) [[unlikely]] return false;
  const uint64_t clk_v = uint64_t{ss.percentage} * ss.rate * 4 * (fb * fb) / denominator;
  const uint64_t s = uint64_t{per_ref} * 10 / (uint64_t{ss.rate} * 2);
  if (s == 0) [[unlikely]] return false;
  const uint64_t clk_s = (s - 1) / 4;
  if (!fits(pm::kCgSpllSpreadSpectrumLow_Clkv, clk_v) || !fits(pm::kCgSpllSpreadSpectrumLow_Clks, clk_s)) [[unlikely]] return false;
  out->clk_v = static_cast<uint32_t>(clk_v);
  out->clk_s = static_cast<uint32_t>(clk_s);
  return true;
}

AmdR600Rv6xxLevels rv6xx_levels(const AmdR600PowerState& state) {
  AmdR600Rv6xxLevels h;
  const AmdR600PowerLevel& l = state.levels[kDpmLevelLow];
  const AmdR600PowerLevel& m = state.levels[kDpmLevelMedium];
  const AmdR600PowerLevel& hi = state.levels[kDpmLevelHigh];
  for (uint32_t i = 0; i < 3; ++i) {
    h.sclk[i] = state.levels[i].sclk;
    h.backbias[i] = (state.levels[i].flags & dpm_flags::kBackBias) != 0;
    h.gen2[i] = (state.levels[i].flags & dpm_flags::kPcieGen2) != 0;
  }
  h.mclk_entries[0] = l.mclk;
  h.mclk_entries[1] = m.mclk;
  h.mclk_entries[2] = h.mclk_entries[3] = hi.mclk;
  h.mclk_index[kDpmLevelHigh] = kDpmLevelHigh;
  h.mclk_index[kDpmLevelMedium] = m.mclk == hi.mclk ? kDpmLevelHigh : kDpmLevelMedium;
  h.mclk_index[kDpmLevelLow] = l.mclk == m.mclk ? h.mclk_index[kDpmLevelMedium] : kDpmLevelLow;

  h.vddc_entries[0] = l.vddc;
  h.vddc_entries[1] = m.vddc;
  h.vddc_entries[2] = h.vddc_entries[3] = hi.vddc;
  const auto same = [&](uint32_t a, uint32_t b) {
    return state.levels[a].vddc == state.levels[b].vddc && h.backbias[a] == h.backbias[b];
  };
  h.vddc_index[kDpmLevelHigh] = kDpmLevelHigh;
  h.vddc_index[kDpmLevelMedium] = same(kDpmLevelMedium, kDpmLevelHigh) ? kDpmLevelHigh : kDpmLevelMedium;
  // The evident intent of the reference (section 8): the low level takes the low entry when its voltage differs.
  h.vddc_index[kDpmLevelLow] = same(kDpmLevelLow, kDpmLevelMedium) ? h.vddc_index[kDpmLevelMedium] : kDpmLevelLow;
  return h;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The driver

AmdR600DpmStatus AmdR600Rv6xxDpm::check_state(const AmdR600PowerState& s) const {
  for (const AmdR600PowerLevel& level : s.levels) {
    if (level.sclk == 0 || level.mclk == 0) [[unlikely]] return AmdR600DpmStatus::BadState;
  }
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus AmdR600Rv6xxDpm::init() {
  initialised_ = false;
  const AmdR600Chip& chip = mmio_.chip();
  if (table_.engine() != AmdR600DpmEngine::Rv6xx || dpm_engine(chip) != AmdR600DpmEngine::Rv6xx || table_.count() == 0) [[unlikely]] {
    return AmdR600DpmStatus::WrongEngine;
  }
  if (const AmdR600DpmStatus s = check_state(table_.boot_state()); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  if (config_.sclk_reference_10khz == 0 || config_.mclk_reference_10khz == 0) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;

  // 5.1 step 2 (the evident intent, section 8): ATOM's reference divider + 1, the default only when ATOM has no answer.
  AmdR600EngineDividers engine;
  sclk_ref_div_ = bios_.engine_dividers(0, &engine) ? engine.ref_div + 1 : dpm_default::kReferenceDivider;
  AmdR600MemoryDividers memory;
  mclk_ref_div_ = bios_.memory_dividers(0, &memory) ? memory.ref_div + 1 : dpm_default::kReferenceDivider;
  // Step 3.
  fb_scale_ = chip.at_least(Family::RV670) ? 1 : 0;
  // Step 4.
  voltage_control_ = bios_.voltage_is_gpio(AmdR600VoltageType::Vddc);
  AmdR600SpreadSpectrum ss;
  sclk_ss_ = config_.engine_spread_spectrum && bios_.internal_ss(AmdR600SsClock::Engine, 0, &ss);
  mclk_ss_ = bios_.internal_ss(AmdR600SsClock::Memory, 0, &ss);
  dynamic_ss_ = sclk_ss_ || mclk_ss_;
  thermal_protection_ = config_.thermal != AmdR600ThermalSource::None;
  backbias_ = table_.has_cap(dpm_caps::kBackBias);
  // STEPVDDC needs the regulator's step and range to walk the voltage (5.6 step 8); without them the capability cannot be honoured.
  uint16_t step = 0, low = 0, high = 0;
  step_vddc_ = table_.has_cap(dpm_caps::kStepVddc) && voltage_control_ && bios_.voltage_step(AmdR600VoltageType::Vddc, &step) &&
               bios_.voltage_range(AmdR600VoltageType::Vddc, &low, &high) && step != 0;
  current_ = table_.boot_state();
  forced_ = AmdR600ForcedLevel::Auto;
  running_ = false;
  initialised_ = true;
  return AmdR600DpmStatus::Ok;
}

void AmdR600Rv6xxDpm::setup_asic() {
  mmio_.set_bits(r6::kGeneralPwrmgt, r6::kGeneralPwrmgt_StaticPmEn.mask());   // ACPI power management
  if (!config_.aspm || !mmio_.chip().pcie()) return;
  if (table_.has_cap(dpm_caps::kAspmL0s)) {
    (void)mmio_.pcie_port_update(pm::kPcieLcCntl, pm::kPcieLcCntl_LcL0sInactivity.mask(), pm::kPcieLcCntl_LcL0sInactivity.place(kL0sInactivity));
  }
  if (table_.has_cap(dpm_caps::kAspmL1)) {
    (void)mmio_.pcie_port_update(pm::kPcieLcCntl,
                                 pm::kPcieLcCntl_LcL1Inactivity.mask() | pm::kPcieLcCntl_LcPmiToL1Dis.mask() | pm::kPcieLcCntl_LcAspmToL1Dis.mask(),
                                 pm::kPcieLcCntl_LcL1Inactivity.place(kL1Inactivity));
  }
  if (table_.has_cap(dpm_caps::kTurnOffPllAspmL1)) {
    (void)mmio_.pcie_port_update(pm::kPcieLcCntl, pm::kPcieLcCntl_LcL1Inactivity.mask(), pm::kPcieLcCntl_LcL1Inactivity.place(kL1InactivityPllOff));
    const uint32_t set = pm::kPciePCntl_PPllPwrdnInL1l23.mask() | pm::kPciePCntl_PAllowPrxFrontendShutoff.mask();
    const uint32_t clear = pm::kPciePCntl_PPllBufPdnb.mask() | pm::kPciePCntl_PPllPdnb.mask();
    (void)mmio_.radeon().indexed_update(amd_radeon::IndexSpace::Pcie, pm::kPciePCntl, set | clear, set);
  }
}

AmdR600DpmStatus AmdR600Rv6xxDpm::sclk_pair_of(uint32_t clock, AmdR600SclkPair* out) {
  AmdR600EngineDividers dividers;
  if (!bios_.engine_dividers(clock, &dividers)) [[unlikely]] return AmdR600DpmStatus::NoDividers;
  *out = sclk_pair(clock, dividers);
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus AmdR600Rv6xxDpm::write_pair(uint32_t entry, const AmdR600SclkPair& pair) {
  AmdR600StepContext context;
  context.ref_div = sclk_ref_div_;
  context.reference_10khz = config_.sclk_reference_10khz;
  context.fb_scale = fb_scale_;
  AmdR600StepEntry step;
  if (!encode_sclk_step(pair, context, &step)) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;
  dpm_cg::write_step(mmio_, entry, step);
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus AmdR600Rv6xxDpm::write_steps(uint32_t from_clock, uint32_t to_clock, uint32_t start, uint32_t* last) {
  AmdR600SclkPair from, to;
  if (const AmdR600DpmStatus s = sclk_pair_of(from_clock, &from); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  if (const AmdR600DpmStatus s = sclk_pair_of(to_clock, &to); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  AmdR600StepList list;
  if (!generate_sclk_steps(from, to, start, &list)) [[unlikely]] return AmdR600DpmStatus::StepTableFull;
  for (uint32_t i = 0; i < list.count; ++i) {
    if (const AmdR600DpmStatus s = write_pair(list.start + i, list.pairs[i]); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  }
  *last = list.last_entry();
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus AmdR600Rv6xxDpm::stepping_table() {
  uint32_t medium = 0, high = 0;
  if (const AmdR600DpmStatus s = write_steps(hw_.sclk[kDpmLevelLow], hw_.sclk[kDpmLevelMedium], 0, &medium); s != AmdR600DpmStatus::Ok)
      [[unlikely]] {
    return s;
  }
  if (const AmdR600DpmStatus s = write_steps(hw_.sclk[kDpmLevelMedium], hw_.sclk[kDpmLevelHigh], medium, &high); s != AmdR600DpmStatus::Ok)
      [[unlikely]] {
    return s;
  }
  hw_.sclk_index[kDpmLevelLow] = 0;
  hw_.sclk_index[kDpmLevelMedium] = static_cast<uint8_t>(medium);
  hw_.sclk_index[kDpmLevelHigh] = static_cast<uint8_t>(high);
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus AmdR600Rv6xxDpm::mclk_entry(uint32_t entry, uint32_t clock) {
  AmdR600MemoryDividers d;
  if (!bios_.memory_dividers(clock, &d)) [[unlikely]] return AmdR600DpmStatus::NoDividers;
  if (!fits(pm::kMpllFreqLevel_0_Level0MpllPostDiv, d.post_div) || !fits(pm::kMpllFreqLevel_0_Level0MpllFbDiv, d.fb_div) ||
      !fits(pm::kMpllFreqLevel_0_Level0MpllRefDiv, d.ref_div)) [[unlikely]] {
    return AmdR600DpmStatus::FieldOverflow;
  }
  const uint32_t mask = pm::kMpllFreqLevel_0_Level0MpllPostDiv.mask() | pm::kMpllFreqLevel_0_Level0MpllFbDiv.mask() |
                        pm::kMpllFreqLevel_0_Level0MpllRefDiv.mask() | pm::kMpllFreqLevel_0_Level0MpllDivEn.mask();
  const uint32_t value = pm::kMpllFreqLevel_0_Level0MpllPostDiv.place(d.post_div) | pm::kMpllFreqLevel_0_Level0MpllFbDiv.place(d.fb_div) |
                         pm::kMpllFreqLevel_0_Level0MpllRefDiv.place(d.ref_div) |
                         pm::kMpllFreqLevel_0_Level0MpllDivEn.place(d.post_div_enabled ? 1 : 0);
  (void)mmio_.update(pm::kMpllFreqLevel_0 + 4 * entry, mask, value);
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus AmdR600Rv6xxDpm::voltage_entry(uint32_t entry, uint16_t mv) {
  AmdR600VoltageGpio gpio;
  if (!bios_.voltage_gpio(AmdR600VoltageType::Vddc, mv, &gpio)) [[unlikely]] return AmdR600DpmStatus::NoVoltageGpio;
  dpm_cg::voltage_pins(mmio_, entry, gpio.value);
  return AmdR600DpmStatus::Ok;
}

void AmdR600Rv6xxDpm::backbias_entries() {
  for (uint32_t level = 0; level < 3; ++level) dpm_cg::backbias_level(mmio_, level, hw_.backbias[level]);
}

void AmdR600Rv6xxDpm::engine_ss(uint32_t level) {
  const uint32_t reg = engine_ss_register(level);
  mmio_.clear_bits(reg, pm::kCgSpllSpreadSpectrumLow_Ssen.mask());
  const uint32_t clock = hw_.sclk[level];
  if (!sclk_ss_ || clock == 0) return;
  AmdR600EngineDividers d;
  if (!bios_.engine_dividers(clock, &d)) return;   // no dividers: spread spectrum stays off for the level
  const uint32_t vco = rv6xx_vco(config_.sclk_reference_10khz, d.fb_div, d.ref_div, fb_scale_);
  AmdR600SpreadSpectrum ss;
  if (!bios_.internal_ss(AmdR600SsClock::Engine, vco, &ss)) return;
  AmdR600SsValues v;
  if (!rv6xx_spread_spectrum(vco, config_.sclk_reference_10khz / (d.ref_div + 1), ss, fb_scale_, &v)) [[unlikely]] return;
  (void)mmio_.update(reg, pm::kCgSpllSpreadSpectrumLow_Clkv.mask() | pm::kCgSpllSpreadSpectrumLow_Clks.mask() | pm::kCgSpllSpreadSpectrumLow_Ssen.mask(),
                     pm::kCgSpllSpreadSpectrumLow_Clkv.place(v.clk_v) | pm::kCgSpllSpreadSpectrumLow_Clks.place(v.clk_s) |
                         pm::kCgSpllSpreadSpectrumLow_Ssen.mask());
}

void AmdR600Rv6xxDpm::memory_ss() {
  mmio_.clear_bits(pm::kCgMpllSpreadSpectrum, pm::kCgSpllSpreadSpectrumLow_Ssen.mask());
  if (!mclk_ss_) return;
  // The memory level (high, medium, low) whose dividers give the highest VCO.
  uint32_t best_vco = 0, best_ref_div = 0;
  constexpr uint32_t kOrder[3] = {kDpmLevelHigh, kDpmLevelMedium, kDpmLevelLow};
  for (const uint32_t level : kOrder) {
    AmdR600MemoryDividers d;
    if (!bios_.memory_dividers(hw_.mclk_entries[hw_.mclk_index[level]], &d)) continue;
    const uint32_t vco = rv6xx_vco(config_.mclk_reference_10khz, d.fb_div, d.ref_div, fb_scale_);
    if (vco > best_vco) {
      best_vco = vco;
      best_ref_div = d.ref_div;
    }
  }
  if (best_vco == 0) return;
  AmdR600SpreadSpectrum ss;
  if (!bios_.internal_ss(AmdR600SsClock::Memory, best_vco, &ss)) return;
  AmdR600SsValues v;
  if (!rv6xx_spread_spectrum(best_vco, config_.mclk_reference_10khz / (best_ref_div + 1), ss, fb_scale_, &v)) [[unlikely]] return;
  (void)mmio_.update(pm::kCgMpllSpreadSpectrum,
                     pm::kCgSpllSpreadSpectrumLow_Clkv.mask() | pm::kCgSpllSpreadSpectrumLow_Clks.mask() | pm::kCgSpllSpreadSpectrumLow_Ssen.mask(),
                     pm::kCgSpllSpreadSpectrumLow_Clkv.place(v.clk_v) | pm::kCgSpllSpreadSpectrumLow_Clks.place(v.clk_s) |
                         pm::kCgSpllSpreadSpectrumLow_Ssen.mask());
}

AmdR600DpmStatus AmdR600Rv6xxDpm::memory_timing() {
  AmdR600MemoryTiming t;
  if (!rv6xx_memory_timing(hw_.sclk, mmio_.read(pm::kRamcfg), mmio_.read(pm::kMcSeqReserveM), &t)) [[unlikely]] {
    return AmdR600DpmStatus::FieldOverflow;
  }
  if (!bios_.engine_dram_timings(t.high_clock, 0)) [[unlikely]] return AmdR600DpmStatus::BiosFailed;
  mmio_.write(pm::kSqmRatio, t.sqm_ratio);
  mmio_.write(pm::kArbRfshRate, t.refresh_rate);
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus AmdR600Rv6xxDpm::entries(bool except_lowest) {
  const uint32_t first = except_lowest ? 1 : 0;
  for (uint32_t entry = first; entry < dpm_default::kMemoryEntries; ++entry) {
    if (hw_.mclk_entries[entry] == 0) continue;
    if (const AmdR600DpmStatus s = mclk_entry(entry, hw_.mclk_entries[entry]); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  }
  if (voltage_control_) {
    for (uint32_t entry = first; entry < dpm_default::kVoltageEntries; ++entry) {
      if (hw_.vddc_entries[entry] == 0) continue;
      if (const AmdR600DpmStatus s = voltage_entry(entry, hw_.vddc_entries[entry]); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
    }
  }
  backbias_entries();
  for (uint32_t level = first; level < 3; ++level) engine_ss(level);
  memory_ss();
  return memory_timing();
}

void AmdR600Rv6xxDpm::program_level(uint32_t level) {
  dpm_cg::level_voltage_index(mmio_, level, hw_.vddc_index[level]);
  dpm_cg::level_mclk_index(mmio_, level, hw_.mclk_index[level]);
  dpm_cg::level_sclk_index(mmio_, level, hw_.sclk_index[level]);
  dpm_cg::level_watermark(mmio_, level, level == kDpmLevelHigh);
  dpm_cg::level_pcie_gen2(mmio_, level, hw_.gen2[level]);
}

void AmdR600Rv6xxDpm::program_vid_rt_and_timers() {
  mmio_.write(r6::kCgGit, r6::kCgGit_CgGicst.place(dpm_default::kGicst));
  dpm_cg::trend_defaults(mmio_);
  mmio_.write(r6::kCgTpc, r6::kCgTpc_Tpcc.place(dpm_default::kTpc) | r6::kCgTpc_Tpu.place(dpm_default::kTpu));
  mmio_.write(r6::kCgSsp, r6::kCgSsp_CgSst.place(dpm_default::kSst) | r6::kCgSsp_CgSstu.place(dpm_default::kSstu));
  mmio_.write(r6::kCgFcT, r6::kCgFcT_FcT.place(dpm_default::kFct) | r6::kCgFcT_FcTu.place(dpm_default::kFctu));
  mmio_.write(r6::kCgVddc3dOor, kVddc3dOorPhc.place(dpm_default::kVddc3dOorPhc) | kVddc3dOorSdc.place(dpm_default::kVddc3dOorSdc) |
                                    r6::kCgVddc3dOor_Su.place(dpm_default::kVddc3dOorSu));
  mmio_.write(r6::kCgCtxCgtt3dR, r6::kCgCtxCgtt3dR_Phc.place(dpm_default::kCtxCgtt3dRphc) | r6::kCgCtxCgtt3dR_Sdc.place(dpm_default::kCtxCgtt3dRsdc));
}

void AmdR600Rv6xxDpm::program_thresholds() {
  thresholds_ = rv6xx_activity_thresholds(hw_.sclk[kDpmLevelLow], hw_.sclk[kDpmLevelMedium], hw_.sclk[kDpmLevelHigh]);
  dpm_cg::activity_thresholds(mmio_, thresholds_.cg_rt(bsp_), thresholds_.cg_lt(bsp_));
}

void AmdR600Rv6xxDpm::display_gap(bool on) {
  if (on) {
    const uint32_t value = pm::kCgDisplayGapCntl_Disp1Gap.place(kGapVblankOrWatermark) | pm::kCgDisplayGapCntl_Disp2Gap.place(kGapVblankOrWatermark) |
                           pm::kCgDisplayGapCntl_VbiTimerCount.place(kVbiTimerCount) | pm::kCgDisplayGapCntl_VbiTimerUnit.place(kVbiTimerUnit) |
                           pm::kCgDisplayGapCntl_Disp1GapMchg.place(kGapIgnore) | pm::kCgDisplayGapCntl_Disp2GapMchg.place(kGapIgnore);
    mmio_.write(pm::kCgDisplayGapCntl, value);
    mmio_.set_bits(r6::kMclkPwrmgtCntl, r6::kMclkPwrmgtCntl_UseDisplayGap.mask());
  } else {
    mmio_.clear_bits(r6::kMclkPwrmgtCntl, r6::kMclkPwrmgtCntl_UseDisplayGap.mask());
  }
}

void AmdR600Rv6xxDpm::force_pcie_gen1() {
  // Section 8: clear LC_GEN2_EN and keep the other bits (the reference keeps only LC_GEN2_EN).
  uint32_t v = mmio_.pcie_port_read(pm::kPcieLcSpeedCntl) & ~pm::kPcieLcSpeedCntl_LcGen2En.mask();
  mmio_.pcie_port_write(pm::kPcieLcSpeedCntl, v);
  v |= pm::kPcieLcSpeedCntl_LcInitiateLinkSpeedChange.mask();
  mmio_.pcie_port_write(pm::kPcieLcSpeedCntl, v);
  if (!poll(mmio_, kDefaultTimeoutUs,
            [&] { return pm::kPcieLcSpeedCntl_LcCurrentDataRate.take(mmio_.pcie_port_read(pm::kPcieLcSpeedCntl)) == 0; })) [[unlikely]] {
    ++timeouts_;
  }
  v &= ~pm::kPcieLcSpeedCntl_LcInitiateLinkSpeedChange.mask();
  mmio_.pcie_port_write(pm::kPcieLcSpeedCntl, v);
}

void AmdR600Rv6xxDpm::pcie_gen2_support() {
  const uint32_t v = mmio_.pcie_port_read(pm::kPcieLcSpeedCntl);
  const uint32_t other = pm::kPcieLcSpeedCntl_LcOtherSideEverSentGen2.mask() | pm::kPcieLcSpeedCntl_LcOtherSideSupportsGen2.mask();
  if ((v & other) != 0) mmio_.pcie_port_write(pm::kPcieLcSpeedCntl, v | pm::kPcieLcSpeedCntl_LcGen2En.mask());
}

void AmdR600Rv6xxDpm::bif_dynamic_gen2(bool on) {
  (void)mmio_.pcie_port_update(pm::kPcieLcSpeedCntl, pm::kPcieLcSpeedCntl_LcHwVoltageIfControl.mask(),
                               pm::kPcieLcSpeedCntl_LcHwVoltageIfControl.place(on ? 1 : 0));
}

void AmdR600Rv6xxDpm::dynamic_pcie_gen2(const AmdR600PowerState& state, bool on) {
  if (!mmio_.chip().pcie()) return;   // AGP boards have no PCIe link to manage
  if (on) {
    bif_dynamic_gen2(true);
    pcie_gen2_support();
    mmio_.set_bits(r6::kGeneralPwrmgt, r6::kGeneralPwrmgt_EnableGen2pcie.mask());
  } else {
    if ((state.levels[kDpmLevelLow].flags & dpm_flags::kPcieGen2) == 0) force_pcie_gen1();
    bif_dynamic_gen2(false);
    mmio_.clear_bits(r6::kGeneralPwrmgt, r6::kGeneralPwrmgt_EnableGen2pcie.mask());
  }
}

AmdR600DpmStatus AmdR600Rv6xxDpm::enable() {
  if (!initialised_) [[unlikely]] return AmdR600DpmStatus::NotInitialised;
  // Step 1.
  if (r6::kGeneralPwrmgt_GlobalPwrmgtEn.take(mmio_.read(r6::kGeneralPwrmgt)) != 0) [[unlikely]] return AmdR600DpmStatus::AlreadyRunning;
  const AmdR600PowerState& boot = table_.boot_state();
  // Everything that can be refused is computed before the first write.
  AmdR600DpmPeriod period;
  if (!dpm_period(kSampleIntervalUs, config_.sclk_reference_10khz, &period)) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;
  uint32_t vid_rt = 0;
  if (!dpm_vid_rt(table_.voltage_response_us(), table_.backbias_response_us(), config_.sclk_reference_10khz, &vid_rt)) [[unlikely]] {
    return AmdR600DpmStatus::FieldOverflow;
  }
  const uint64_t lock_time = uint64_t{dpm_default::kMpllLockTime} * mclk_ref_div_;
  if (!fits(r6::kMpllTime_MpllLockTime, lock_time)) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;
  hw_ = rv6xx_levels(boot);
  pin_mask_ = 0;
  if (voltage_control_) {
    for (const uint16_t mv : hw_.vddc_entries) {
      AmdR600VoltageGpio gpio;
      if (!bios_.voltage_gpio(AmdR600VoltageType::Vddc, mv, &gpio)) [[unlikely]] return AmdR600DpmStatus::NoVoltageGpio;
      pin_mask_ |= gpio.mask;
    }
  }

  // Steps 2 and 3.
  if (backbias_) mmio_.set_bits(r6::kGeneralPwrmgt, pm::kGeneralPwrmgt_BackbiasPadEn.mask() | pm::kGeneralPwrmgt_BackbiasDpmCntl.mask());
  if (dynamic_ss_) mmio_.set_bits(r6::kGeneralPwrmgt, pm::kGeneralPwrmgt_DynSpreadSpectrumEn.mask());
  // Step 4.
  mmio_.write(r6::kMpllTime, r6::kMpllTime_MpllLockTime.place(static_cast<uint32_t>(lock_time)) |
                                 r6::kMpllTime_MpllResetTime.place(dpm_default::kMpllResetTime));
  // Step 5.
  mmio_.write(r6::kCgBsp, period.register_value());
  bsp_ = period.bsp;
  // Step 6.
  program_vid_rt_and_timers();
  (void)mmio_.update(pm::kVidRt, pm::kVidRt_VidCrtMask.mask() | pm::kVidRt_VidCrtuMask.mask() | pm::kVidRt_BrtMask.mask() | pm::kVidRt_SstuMask.mask(),
                     vid_rt | pm::kVidRt_Sstu.place(dpm_default::kSpllStepUnit));
  mmio_.set_bits(pm::kSpllCntlMode, pm::kSpllCntlMode_SpllDivSync.mask());
  // Steps 7 and 8.
  display_gap(true);
  dpm_cg::set_entry_level(mmio_, kDpmLevelMedium);
  // Step 9.
  if (voltage_control_) dpm_cg::voltage_pin_mask(mmio_, pin_mask_);
  if (const AmdR600DpmStatus s = stepping_table(); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  if (const AmdR600DpmStatus s = entries(false); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  for (uint32_t level = 0; level < 3; ++level) program_level(level);
  // Step 10.
  mmio_.write(r6::kCgFtv, dpm_default::kR600Vrc);
  program_thresholds();
  // Step 11.
  for (uint32_t level = 0; level < 3; ++level) dpm_cg::level_enable(mmio_, level, true);
  dpm_cg::thermal_source(mmio_, config_.thermal);
  timeouts_ += dpm_cg::start_sequencer(mmio_, true);
  // Step 12.
  if (voltage_control_) dpm_cg::release_static_pins(mmio_, pin_mask_);
  // Step 13.
  dynamic_pcie_gen2(boot, true);
  dpm_cg::gfx_clock_gating_on(mmio_);
  current_ = boot;
  forced_ = AmdR600ForcedLevel::Auto;
  running_ = true;
  return AmdR600DpmStatus::Ok;
}

void AmdR600Rv6xxDpm::enable_thermal_interrupt() {
  if (config_.thermal != AmdR600ThermalSource::Internal && config_.thermal != AmdR600ThermalSource::InternalAndExternal) return;
  dpm_cg::thermal_range(mmio_, dpm_default::kTempRangeMin, dpm_default::kTempRangeMax);
  host_.thermal_interrupt(true);
}

AmdR600DpmStatus AmdR600Rv6xxDpm::switch_to_low() {
  mmio_.write(r6::kCgFtv, 0);
  dpm_cg::level_enable(mmio_, kDpmLevelLow, true);
  dpm_cg::stop_moving(mmio_);
  if (!dpm_cg::wait_level(mmio_, kDpmLevelLow, config_.level_timeout_us)) [[unlikely]] return AmdR600DpmStatus::Timeout;
  dpm_cg::level_enable(mmio_, kDpmLevelHigh, false);
  dpm_cg::level_enable(mmio_, kDpmLevelMedium, false);
  return AmdR600DpmStatus::Ok;
}

void AmdR600Rv6xxDpm::voltage_wait() {
  const uint64_t ms = (uint64_t{table_.voltage_response_us()} + 999) / 1000;
  mmio_.time().delay_us(ms * 1000);
}

AmdR600DpmStatus AmdR600Rv6xxDpm::step_voltage(uint16_t from, uint16_t to) {
  uint16_t step = 0, low = 0, high = 0;
  if (!bios_.voltage_step(AmdR600VoltageType::Vddc, &step) || !bios_.voltage_range(AmdR600VoltageType::Vddc, &low, &high)) [[unlikely]] {
    return AmdR600DpmStatus::BiosFailed;
  }
  uint16_t current = 0, target = 0;
  if (!round_voltage(from, low, high, step, &current) || !round_voltage(to, low, high, step, &target)) [[unlikely]] {
    return AmdR600DpmStatus::BiosFailed;
  }
  // One regulator step at a time; the last step lands on the target even when the range's end is off the step grid.
  while (current != target) {
    if (current < target) {
      current = static_cast<uint16_t>(target - current > step ? current + step : target);
    } else {
      current = static_cast<uint16_t>(current - target > step ? current - step : target);
    }
    if (const AmdR600DpmStatus s = voltage_entry(kDpmLevelCtxsw, current); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
    voltage_wait();
  }
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus AmdR600Rv6xxDpm::set_state(const AmdR600PowerState& next) {
  if (!running_) [[unlikely]] return AmdR600DpmStatus::NotRunning;
  if (const AmdR600DpmStatus s = check_state(next); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  const AmdR600PowerState old = current_;
  const AmdR600PowerLevel& old_low = old.levels[kDpmLevelLow];
  const AmdR600PowerLevel& new_low = next.levels[kDpmLevelLow];
  const bool uvd_change = old.vclk != next.vclk || old.dclk != next.dclk;
  const bool lowers_high = next.levels[kDpmLevelHigh].sclk < old.levels[kDpmLevelHigh].sclk;

  // Step 1.
  forced_ = AmdR600ForcedLevel::Auto;
  if (lowers_high && uvd_change && !host_.set_uvd_clocks(next.vclk, next.dclk)) [[unlikely]] return AmdR600DpmStatus::UvdClocks;
  // Step 2.
  if (thermal_protection_) dpm_cg::thermal_protection(mmio_, false);
  if (const AmdR600DpmStatus s = switch_to_low(); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  // Step 3: the transition steps from the old to the new low engine clock, run by the medium level.
  uint32_t medium = 0;
  if (const AmdR600DpmStatus s = write_steps(old_low.sclk, new_low.sclk, 0, &medium); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  if (const AmdR600DpmStatus s = mclk_entry(kDpmLevelCtxsw, old_low.mclk); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  dpm_cg::level_voltage_index(mmio_, kDpmLevelMedium, 1);
  dpm_cg::level_mclk_index(mmio_, kDpmLevelMedium, kDpmLevelCtxsw);
  dpm_cg::level_sclk_index(mmio_, kDpmLevelMedium, medium);
  dpm_cg::level_watermark(mmio_, kDpmLevelMedium, false);
  mmio_.clear_bits(engine_ss_register(kDpmLevelMedium), pm::kCgSpllSpreadSpectrumLow_Ssen.mask());
  dpm_cg::level_pcie_gen2(mmio_, kDpmLevelMedium, dpm_cg::level_pcie_gen2(mmio_, kDpmLevelLow));
  // Step 4.
  if (voltage_control_) {
    const uint16_t safe = step_vddc_ ? old_low.vddc : (old_low.vddc > new_low.vddc ? old_low.vddc : new_low.vddc);
    if (const AmdR600DpmStatus s = voltage_entry(kDpmLevelCtxsw, safe); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
    (void)mmio_.update(r6::kGeneralPwrmgt, pm::kGeneralPwrmgt_SwGpioIndexMask.mask(), pm::kGeneralPwrmgt_SwGpioIndex.place(kDpmLevelCtxsw));
  }
  // Step 5.
  const bool both_backbias = (old_low.flags & new_low.flags & dpm_flags::kBackBias) != 0;
  (void)mmio_.update(r6::kGeneralPwrmgt, pm::kGeneralPwrmgt_BackbiasValue.mask(), both_backbias ? pm::kGeneralPwrmgt_BackbiasValue.mask() : 0);
  // Step 6.
  if (mmio_.chip().pcie() && ((old_low.flags ^ new_low.flags) & dpm_flags::kPcieGen2) != 0) force_pcie_gen1();
  // Step 7.
  mmio_.clear_bits(r6::kGeneralPwrmgt, r6::kGeneralPwrmgt_VoltPwrmgtEn.mask() | pm::kGeneralPwrmgt_BackbiasDpmCntl.mask());
  // Step 8.
  if (voltage_control_) {
    if (step_vddc_ && new_low.vddc > old_low.vddc) {
      if (const AmdR600DpmStatus s = step_voltage(old_low.vddc, new_low.vddc); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
    }
    voltage_wait();
  }
  // Step 9.
  dpm_cg::level_enable(mmio_, kDpmLevelMedium, true);
  dpm_cg::level_enable(mmio_, kDpmLevelLow, false);
  if (!dpm_cg::wait_level_left(mmio_, kDpmLevelLow, config_.level_timeout_us)) [[unlikely]] return AmdR600DpmStatus::Timeout;
  // Step 10: the new low level.
  AmdR600SclkPair low_pair;
  if (const AmdR600DpmStatus s = sclk_pair_of(new_low.sclk, &low_pair); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  if (const AmdR600DpmStatus s = write_pair(0, low_pair); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  dpm_cg::invalidate_steps(mmio_, sclk_steps_to_invalidate(0, medium));
  hw_ = rv6xx_levels(next);
  if (const AmdR600DpmStatus s = mclk_entry(0, hw_.mclk_entries[0]); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  if (voltage_control_) {
    if (const AmdR600DpmStatus s = voltage_entry(0, hw_.vddc_entries[0]); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  }
  dpm_cg::backbias_level(mmio_, kDpmLevelLow, hw_.backbias[kDpmLevelLow]);
  engine_ss(kDpmLevelLow);
  dpm_cg::level_voltage_index(mmio_, kDpmLevelLow, 0);
  dpm_cg::level_mclk_index(mmio_, kDpmLevelLow, 0);
  dpm_cg::level_sclk_index(mmio_, kDpmLevelLow, 0);
  // Step 11.
  dpm_cg::level_enable(mmio_, kDpmLevelLow, true);
  if (!dpm_cg::wait_level(mmio_, kDpmLevelLow, config_.level_timeout_us)) [[unlikely]] return AmdR600DpmStatus::Timeout;
  dpm_cg::level_enable(mmio_, kDpmLevelMedium, false);
  // Step 12.
  if (voltage_control_ && step_vddc_ && new_low.vddc < old_low.vddc) {
    if (const AmdR600DpmStatus s = step_voltage(old_low.vddc, new_low.vddc); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  }
  mmio_.set_bits(r6::kGeneralPwrmgt, r6::kGeneralPwrmgt_VoltPwrmgtEn.mask());
  if (backbias_) mmio_.set_bits(r6::kGeneralPwrmgt, pm::kGeneralPwrmgt_BackbiasDpmCntl.mask());
  dynamic_pcie_gen2(next, true);
  // Step 13: pulse the LVTM data synchronisation.
  const uint32_t lvtm = mmio_.chip().display() != AmdR600Display::Dce2 ? pm::kDce3LvtmaDataSynchronization : pm::kLvtmaDataSynchronization;
  mmio_.set_bits(lvtm, pm::kLvtmaDataSynchronization_LvtmaPfreqchg.mask());
  mmio_.clear_bits(lvtm, pm::kLvtmaDataSynchronization_LvtmaPfreqchg.mask());
  // Step 14: the whole new state.
  if (const AmdR600DpmStatus s = stepping_table(); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  if (const AmdR600DpmStatus s = entries(true); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  for (uint32_t level = 0; level < 3; ++level) program_level(level);
  enable_levels_after_switch();
  if (thermal_protection_) dpm_cg::thermal_protection(mmio_, true);
  mmio_.write(r6::kCgFtv, dpm_default::kR600Vrc);
  program_thresholds();
  // Step 15.
  if (!lowers_high && uvd_change && !host_.set_uvd_clocks(next.vclk, next.dclk)) [[unlikely]] {
    current_ = next;
    return AmdR600DpmStatus::UvdClocks;
  }
  current_ = next;
  return AmdR600DpmStatus::Ok;
}

void AmdR600Rv6xxDpm::enable_levels_after_switch() {
  // Auto: medium and high. High: only high (the low level goes once the switch is done). Low: the low level alone.
  if (forced_ == AmdR600ForcedLevel::Auto) dpm_cg::level_enable(mmio_, kDpmLevelMedium, true);
  if (forced_ != AmdR600ForcedLevel::Low) dpm_cg::level_enable(mmio_, kDpmLevelHigh, true);
}

AmdR600DpmStatus AmdR600Rv6xxDpm::force_level(AmdR600ForcedLevel level) {
  if (!running_) [[unlikely]] return AmdR600DpmStatus::NotRunning;
  forced_ = level;
  // Step 2 of 5.6 without touching the thermal protection, which the switch does not need (status file).
  if (const AmdR600DpmStatus s = switch_to_low(); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  enable_levels_after_switch();
  if (level == AmdR600ForcedLevel::High) dpm_cg::level_enable(mmio_, kDpmLevelLow, false);
  mmio_.write(r6::kCgFtv, dpm_default::kR600Vrc);
  program_thresholds();
  return AmdR600DpmStatus::Ok;
}

void AmdR600Rv6xxDpm::display_configuration(uint32_t active_crtcs) {
  uint32_t gap1 = kGapIgnore, gap2 = kGapIgnore;
  if (active_crtcs & 1) {
    gap1 = kGapVblank;
  } else if (active_crtcs & 2) {
    gap2 = kGapVblank;
  }
  (void)mmio_.update(pm::kCgDisplayGapCntl, pm::kCgDisplayGapCntl_Disp1GapMchg.mask() | pm::kCgDisplayGapCntl_Disp2GapMchg.mask(),
                     pm::kCgDisplayGapCntl_Disp1GapMchg.place(gap1) | pm::kCgDisplayGapCntl_Disp2GapMchg.place(gap2));
}

AmdR600DpmStatus AmdR600Rv6xxDpm::disable() {
  if (!running_ || r6::kGeneralPwrmgt_GlobalPwrmgtEn.take(mmio_.read(r6::kGeneralPwrmgt)) == 0) [[unlikely]] {
    running_ = false;
    return AmdR600DpmStatus::NotRunning;
  }
  const AmdR600PowerState& boot = table_.boot_state();
  AmdR600DpmStatus result = AmdR600DpmStatus::Ok;
  // Step 1.
  dpm_cg::level_enable(mmio_, kDpmLevelLow, true);
  dpm_cg::level_enable(mmio_, kDpmLevelMedium, true);
  display_gap(false);
  mmio_.write(r6::kCgFtv, 0);
  dpm_cg::stop_moving(mmio_);
  dpm_cg::thermal_protection(mmio_, false);
  if (!dpm_cg::wait_level(mmio_, kDpmLevelLow, config_.level_timeout_us)) [[unlikely]] result = AmdR600DpmStatus::Timeout;   // go on: stop it anyway
  dpm_cg::level_enable(mmio_, kDpmLevelHigh, false);
  dpm_cg::level_enable(mmio_, kDpmLevelMedium, false);
  // Step 2.
  mmio_.clear_bits(r6::kGeneralPwrmgt,
                   pm::kGeneralPwrmgt_BackbiasValue.mask() | pm::kGeneralPwrmgt_BackbiasPadEn.mask() | pm::kGeneralPwrmgt_BackbiasDpmCntl.mask());
  for (uint32_t level = 0; level < 3; ++level) mmio_.clear_bits(engine_ss_register(level), pm::kCgSpllSpreadSpectrumLow_Ssen.mask());
  mmio_.clear_bits(r6::kGeneralPwrmgt, pm::kGeneralPwrmgt_DynSpreadSpectrumEn.mask());
  mmio_.clear_bits(pm::kCgMpllSpreadSpectrum, pm::kCgSpllSpreadSpectrumLow_Ssen.mask());
  // Step 3.
  if (voltage_control_ && !bios_.set_voltage(AmdR600VoltageType::Vddc, boot.levels[kDpmLevelLow].vddc) && result == AmdR600DpmStatus::Ok)
      [[unlikely]] {
    result = AmdR600DpmStatus::BiosFailed;
  }
  // Step 4.
  dynamic_pcie_gen2(boot, false);
  host_.thermal_interrupt(false);
  if (!dpm_cg::gfx_clock_gating_off(mmio_)) [[unlikely]] ++timeouts_;
  dpm_cg::stop_sequencer(mmio_);
  running_ = false;
  forced_ = AmdR600ForcedLevel::Auto;
  current_ = boot;
  return result;
}

}  // namespace hardware::amd_r600
