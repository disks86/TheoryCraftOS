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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDcStates.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWells.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr bool skylake_class(Platform p) {
  return p == Platform::Skylake || p == Platform::KabyLake || p == Platform::CoffeeLake || p == Platform::CometLake;
}
constexpr bool broxton_class(Platform p) { return p == Platform::Broxton || p == Platform::GeminiLake; }

}  // namespace

const char* dc_status_name(DcStatus status) {
  switch (status) {
    case DcStatus::Ok: return "ok";
    case DcStatus::NotSupported: return "DC state not supported on this platform";
    case DcStatus::DmcNotLoaded: return "DMC firmware not loaded";
    case DcStatus::PowerGateOn: return "a power gate that must be off for DC5 is on";
    case DcStatus::UtilityPinPwm: return "backlight PWM on the utility pin blocks DC6";
    case DcStatus::DeepStateOn: return "DC5/DC6/DC3CO still allowed";
    case DcStatus::WriteDidNotStick: return "DC_STATE_EN write did not stick";
    case DcStatus::Wakelock: return "DMC wakelock failed";
    case DcStatus::RestoreMismatch: return "state after DC exit differs from the programmed one";
    case DcStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

DcCaps dc_caps(const DisplayInfo& info) {
  DcCaps caps;
  if (skylake_class(info.platform)) {
    caps.dc5 = caps.dc6 = true;
    caps.default_level = 2;
  } else if (broxton_class(info.platform)) {
    caps.dc5 = caps.dc9 = true;
    caps.default_level = 1;
  } else if (info.version == 11) {
    caps.dc5 = caps.dc6 = caps.dc9 = true;
    caps.default_level = 2;
  } else if (info.version >= 12) {
    caps.dc5 = caps.dc6 = caps.dc3co = caps.dc9 = true;
    if (info.version >= 35) caps.default_level = 4;
    else if (info.version >= 20) caps.default_level = 2;
    else if (info.platform == Platform::Dg2) caps.default_level = 1;
    else if (info.platform == Platform::Dg1) caps.default_level = 3;
    else caps.default_level = 4;   // 12-13 integrated; version 14 (Meteor Lake, Battlemage) as the "12 and later" rule
  }
  return caps;
}

uint32_t dc_allowed_mask(const DisplayInfo& info, uint8_t level) {
  const DcCaps caps = dc_caps(info);
  uint32_t mask = caps.dc9 ? IntelDisplaySklDcStates::kDc9 : 0u;
  // Levels: 1 DC5, 2 DC5 + DC6, 3 DC5 + DC3CO, 4 DC5 + DC6 + DC3CO. The bits are the [1:0] values as a set: bit 4 + value.
  const bool dc5 = level >= 1 && caps.dc5;
  const bool dc6 = (level == 2 || level == 4) && caps.dc6;
  const bool dc3co = level >= 3 && caps.dc3co;
  mask |= (dc5 ? 1u << (4 + reg::kDcStateEnUptoDc5) : 0u) | (dc6 ? 1u << (4 + reg::kDcStateEnUptoDc6) : 0u) |
          (dc3co ? 1u << (4 + reg::kDcStateEnUptoDc3co) : 0u);
  return mask;
}

DcTarget dc_choose_target(const DisplayInfo& info, uint32_t allowed, const DcTargetInputs& in) {
  const bool dc6 = (allowed >> (4 + reg::kDcStateEnUptoDc6)) & 1u;
  const bool dc5 = (allowed >> (4 + reg::kDcStateEnUptoDc5)) & 1u;
  const bool dc3co = (allowed >> (4 + reg::kDcStateEnUptoDc3co)) & 1u;
  if (dc3co && info.version >= 35 && __builtin_popcount(in.active_pipes) == 1 && in.edp && !in.joiner && !in.psr2_deep_sleep &&
      in.dc3co_trigger && !in.as_sdp_frame_skip) {
    // Version 35: pipe/port A/A or B/B; other versions: both A or B (only reached from version 35 on, kept for the rule's shape).
    const bool pair_ok = info.version >= 35 ? (in.pipe == in.port && in.pipe <= kPipeB) : (in.pipe <= kPipeB && in.port <= kPortB);
    if (pair_ok && ((in.active_pipes >> in.pipe) & 1u)) return DcTarget::Dc3co;
  }
  if (dc6) return DcTarget::Dc6;
  if (dc5) return DcTarget::Dc5;
  return DcTarget::None;
}

IntelDisplaySklDcStates::IntelDisplaySklDcStates(driver::IRegisterSpace& raw, driver::ITimeSource& time, const DisplayInfo& info,
                                                 IntelDisplaySklWakelock& wakelock, IDcStateHooks& hooks, uint8_t level)
    : r_(raw), time_(time), info_(info), wakelock_(wakelock), hooks_(hooks), allowed_(dc_allowed_mask(info, level)) {
  set_target(dc_choose_target(info_, allowed_, DcTargetInputs{}));
}

void IntelDisplaySklDcStates::set_target(DcTarget target) {
  const uint32_t value = target == DcTarget::Dc5 ? reg::kDcStateEnUptoDc5 : target == DcTarget::Dc6 ? reg::kDcStateEnUptoDc6
                         : target == DcTarget::Dc3co ? reg::kDcStateEnUptoDc3co : 0u;
  const bool ok = value == 0 || ((allowed_ >> (4 + value)) & 1u);
  target_ = ok ? target : DcTarget::None;
}

DcStatus IntelDisplaySklDcStates::sync() {
  const uint32_t value = r_.read32(reg::kDcStateEn);
  if (value == 0xFFFFFFFFu) [[unlikely]] return DcStatus::DeviceNotAnswering;
  saved_ = value & (kStateMask | kDc9);
  return DcStatus::Ok;
}

DcStatus IntelDisplaySklDcStates::set_state(uint32_t state) {
  state &= kStateMask | kDc9;
  const uint32_t before = r_.read32(reg::kDcStateEn);
  if (before == 0xFFFFFFFFu) [[unlikely]] return DcStatus::DeviceNotAnswering;
  if ((before & (kStateMask | kDc9)) != saved_) ++mismatches_;   // the DMC ignored (or undid) the previous request: reported, not fatal
  const uint32_t value = (before & ~(kStateMask | kDc9 | kReadOnlyBits)) | state;
  r_.write32(reg::kDcStateEn, value);
  uint32_t matching = 0, rewrites = 0, last = value;
  while (matching < kMatchingReads) {
    last = r_.read32(reg::kDcStateEn);
    if ((last & ~kReadOnlyBits) == value) {
      ++matching;
      continue;
    }
    if (rewrites == kMaxRewrites) break;
    r_.write32(reg::kDcStateEn, value);
    ++rewrites;
    matching = 0;
  }
  saved_ = last & (kStateMask | kDc9);
  if ((last & ~kReadOnlyBits) != value) [[unlikely]] return last == 0xFFFFFFFFu ? DcStatus::DeviceNotAnswering : DcStatus::WriteDidNotStick;
  return DcStatus::Ok;
}

bool IntelDisplaySklDcStates::power_gate_on() const {
  // 15.2 enable step 1: PG2 must be off (version 12: PG3). The driver's view: DRIVER request and state.
  const power::WellId id = info_.version == 12 ? power::WellId::Pw3 : power::WellId::Pw2;
  for (const power::WellDesc& well : power::wells_of(well_list_of(info_))) {
    if (well.id != id) continue;
    const uint32_t bits = reg::HswPwrWellCtlReq(well.index) | reg::HswPwrWellCtlState(well.index);
    return (r_.read32(IntelDisplaySklPowerWells::kMainDriver) & bits) == bits;
  }
  return false;
}

DcStatus IntelDisplaySklDcStates::enable_dc(uint32_t value) {
  if (!((allowed_ >> (4 + value)) & 1u)) [[unlikely]] return DcStatus::NotSupported;
  if (!dmc_loaded_) [[unlikely]] return DcStatus::DmcNotLoaded;
  if (power_gate_on()) [[unlikely]] return DcStatus::PowerGateOn;
  if (value == reg::kDcStateEnUptoDc6) {
    const uint32_t pin = r_.read32(reg::kUtilPinCtl);
    const uint32_t pwm = reg::kUtilPinEnable.mask() | reg::kUtilPinModePwm.mask();
    if ((pin & (reg::kUtilPinEnable.mask() | reg::kUtilPinModeMask.mask())) == pwm) [[unlikely]] return DcStatus::UtilityPinPwm;
  }
  if (skylake_class(info_.platform)) r_.set_bits32(reg::kGen8ChickenDcpr1, reg::kSklSelectAlternateDcExit.mask());   // Wa #1183
  if (wakelock_.before_dc_enable(value) != WakelockStatus::Ok) [[unlikely]] return DcStatus::Wakelock;
  const DcStatus status = set_state(value);
  if (status != DcStatus::Ok) [[unlikely]] {
    // Leave DC states off rather than half-allowed (best effort: the first failure is the one reported).
    if (wakelock_.begin_dc_disable() == WakelockStatus::Ok) (void)set_state(reg::kDcStateEnDisable);
    (void)wakelock_.end_dc_disable();
    return status;
  }
  if (value != reg::kDcStateEnUptoDc3co) hooks_.psr_dc_possible(true);
  return DcStatus::Ok;
}

DcStatus IntelDisplaySklDcStates::enable_dc5() { return enable_dc(reg::kDcStateEnUptoDc5); }
DcStatus IntelDisplaySklDcStates::enable_dc6() { return enable_dc(reg::kDcStateEnUptoDc6); }
DcStatus IntelDisplaySklDcStates::enable_dc3co() {
  if (info_.version < 35) [[unlikely]] return DcStatus::NotSupported;
  return enable_dc(reg::kDcStateEnUptoDc3co);
}

DcStatus IntelDisplaySklDcStates::disable() {
  const uint32_t old = saved_ & kStateMask;
  if (wakelock_.begin_dc_disable() != WakelockStatus::Ok) [[unlikely]] return DcStatus::Wakelock;
  const DcStatus status = set_state(reg::kDcStateEnDisable);
  const WakelockStatus released = wakelock_.end_dc_disable();
  if (status != DcStatus::Ok) [[unlikely]] return status;
  if (released != WakelockStatus::Ok) [[unlikely]] return DcStatus::Wakelock;
  if (old == reg::kDcStateEnUptoDc5 || old == reg::kDcStateEnUptoDc6) hooks_.psr_dc_possible(false);
  // DC3CO keeps the context; after DC5/DC6 (or an unknown previous state) the restored state is checked.
  if (old != reg::kDcStateEnUptoDc3co && !hooks_.verify_after_dc_exit()) [[unlikely]] return DcStatus::RestoreMismatch;
  return DcStatus::Ok;
}

DcStatus IntelDisplaySklDcStates::enable_dc9() {
  if (!(allowed_ & kDc9)) [[unlikely]] return DcStatus::NotSupported;
  const uint32_t now = r_.read32(reg::kDcStateEn);
  if (now == 0xFFFFFFFFu) [[unlikely]] return DcStatus::DeviceNotAnswering;
  if ((now & kStateMask) != 0 || (saved_ & kStateMask) != 0) [[unlikely]] return DcStatus::DeepStateOn;
  if (broxton_class(info_.platform)) hooks_.pps_reset_all();
  return set_state(kDc9);
}

DcStatus IntelDisplaySklDcStates::disable_dc9() {
  if (!(allowed_ & kDc9)) [[unlikely]] return DcStatus::NotSupported;
  const DcStatus status = set_state(reg::kDcStateEnDisable);
  if (status != DcStatus::Ok) [[unlikely]] return status;
  if (broxton_class(info_.platform)) hooks_.pps_unlock();
  return DcStatus::Ok;
}

DcStatus IntelDisplaySklDcStates::well_on() {
  pending_ = false;
  if ((saved_ & kStateMask) == 0) return DcStatus::Ok;
  return disable();
}

void IntelDisplaySklDcStates::well_off() {
  if (target_ == DcTarget::None || !dmc_loaded_) return;
  pending_ = true;
  pending_at_us_ = time_.now_us() + (target_ == DcTarget::Dc3co ? kDc3coAllowDelayUs : kDc6AllowDelayUs);
}

DcStatus IntelDisplaySklDcStates::run_pending(uint64_t* due_in_us) {
  if (due_in_us) *due_in_us = 0;
  if (!pending_) return DcStatus::Ok;
  const uint64_t now = time_.now_us();
  if (now < pending_at_us_) {
    if (due_in_us) *due_in_us = pending_at_us_ - now;
    return DcStatus::Ok;
  }
  pending_ = false;
  return allow_target();
}

DcStatus IntelDisplaySklDcStates::allow_target() {
  if (!dmc_loaded_) return DcStatus::Ok;   // 15.2: without the DMC no DC state is allowed; the display simply stays out of them
  switch (target_) {
    case DcTarget::None: return DcStatus::Ok;
    case DcTarget::Dc5: return enable_dc5();
    case DcTarget::Dc6: return enable_dc6();
    case DcTarget::Dc3co: return enable_dc3co();
  }
  return DcStatus::NotSupported;
}

bool IntelDisplaySklDcStates::program_exit_line(uint8_t transcoder, uint32_t line_time_ns, bool enable) {
  const uint32_t offset = reg::TransExitline(transcoder);
  if (offset == reg::kNoRegister || !info_.has_transcoder(transcoder)) [[unlikely]] return false;
  const uint32_t line = dc3co_exit_line(line_time_ns);
  if (enable && (line == 0 || line > reg::kExitlineMask.mask())) [[unlikely]] return false;
  r_.update32(offset, reg::kExitlineEnable.mask() | reg::kExitlineMask.mask(),
              enable ? reg::kExitlineEnable.mask() | reg::kExitlineMask.place(line) : 0u);
  return true;
}

}  // namespace hardware::intel_display_skl
