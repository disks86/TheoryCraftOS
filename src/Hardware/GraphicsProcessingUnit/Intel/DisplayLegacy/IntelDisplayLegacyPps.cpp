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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPps.hpp"
#include "Utility/Bounds.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kDelayMax = 0x1FFF;   // 13-bit delay fields
constexpr uint32_t kCycleMax = 0x1F;     // PP_DIVISOR 4:0
constexpr uint64_t kUnitUs = 100;

uint32_t larger(uint32_t a, uint32_t b) { return a > b ? a : b; }
uint32_t pick(uint32_t vbt, uint32_t registers, uint32_t spec) {
  const uint32_t value = larger(vbt, registers);
  return value == 0 ? spec : value;
}

}  // namespace

PpsDelays choose_edp_delays(const PpsDelays& vbt, const PpsDelays& registers) {
  PpsDelays d;
  d.power_up = pick(vbt.power_up, registers.power_up, kEdpSpecDelays.power_up);
  d.backlight_on = pick(vbt.backlight_on, registers.backlight_on, kEdpSpecDelays.backlight_on);
  d.backlight_off = pick(vbt.backlight_off, registers.backlight_off, kEdpSpecDelays.backlight_off);
  d.power_down = pick(vbt.power_down, registers.power_down, kEdpSpecDelays.power_down);
  d.power_cycle = pick(vbt.power_cycle, registers.power_cycle, kEdpSpecDelays.power_cycle);
  return d;
}

PpsDelays decode_pps_delays(uint32_t on_delays, uint32_t off_delays, uint32_t divisor) {
  PpsDelays d;
  d.power_up = reg::kPanelPowerUpDelayMask.take(on_delays);
  d.backlight_on = reg::kPanelLightOnDelayMask.take(on_delays);
  d.power_down = reg::kPanelPowerDownDelayMask.take(off_delays);
  d.backlight_off = reg::kPanelLightOffDelayMask.take(off_delays);
  const uint32_t cycle = reg::kPanelPowerCycleDelayMask.take(divisor);
  d.power_cycle = cycle == 0 ? 0 : (cycle - 1) * 1000;   // 100 ms units, value + 1
  return d;
}

Optional<PpsRegisters> encode_pps(Platform platform, PpsPort port, const PpsDelays& delays, uint32_t rawclk_khz) {
  uint32_t select = 0;
  if (is_vlv_or_chv(platform)) {
    if (port != PpsPort::DpB && port != PpsPort::DpC) [[unlikely]] return {};
    select = port == PpsPort::DpB ? 1u : 2u;
  } else if (is_pch_split(platform)) {
    switch (port) {
      case PpsPort::Lvds: select = 0; break;
      case PpsPort::DpA: select = 1; break;
      case PpsPort::DpC: select = 2; break;
      case PpsPort::DpD: select = 3; break;
      case PpsPort::DpB: return {};
    }
  } else if (port != PpsPort::Lvds) [[unlikely]] {
    return {};
  }
  if (delays.power_up > kDelayMax || delays.backlight_on > kDelayMax || delays.power_down > kDelayMax || delays.backlight_off > kDelayMax) [[unlikely]] {
    return {};
  }
  const uint32_t cycle = (delays.power_cycle + 999) / 1000 + 1;   // ceil(ms / 100) + 1, the delays being in 100 us units
  if (cycle > kCycleMax) [[unlikely]] return {};
  const uint32_t rawclk_mhz = rawclk_khz / 1000;
  if (rawclk_mhz == 0) [[unlikely]] return {};
  PpsRegisters r;
  r.on_delays = reg::kPanelPortSelectMask.place(select) | reg::kPanelPowerUpDelayMask.place(delays.power_up) |
                reg::kPanelLightOnDelayMask.place(delays.backlight_on);
  r.off_delays = reg::kPanelPowerDownDelayMask.place(delays.power_down) | reg::kPanelLightOffDelayMask.place(delays.backlight_off);
  r.divisor = reg::kPpReferenceDividerMask.place(100 * rawclk_mhz / 2 - 1) | reg::kPanelPowerCycleDelayMask.place(cycle);
  return r;
}

IntelDisplayLegacyPps::IntelDisplayLegacyPps(const DisplayIo& io, uint8_t instance) : io_(io), instance_(instance) {
  // Valleyview/Cherryview have one sequencer per pipe A/B; everything else one (index 0).
  const uint8_t instances = is_vlv_or_chv(io.platform()) ? 2 : 1;
  if (instance_ >= instances) [[unlikely]] bounds_violation("intel_display_legacy pps", instance_, instances);
}

PpsDelays IntelDisplayLegacyPps::read_delays() const {
  return decode_pps_delays(io_.read(reg::kPpOnDelays, instance_), io_.read(reg::kPpOffDelays, instance_), io_.read(reg::kPpDivisor, instance_));
}

DisplayStatus IntelDisplayLegacyPps::program(PpsPort port, const PpsDelays& delays, uint32_t rawclk_khz) {
  const Optional<PpsRegisters> r = encode_pps(io_.platform(), port, delays, rawclk_khz);
  if (!r) [[unlikely]] return DisplayStatus::InvalidArgument;
  io_.write(reg::kPpOnDelays, r->on_delays, instance_);
  io_.write(reg::kPpOffDelays, r->off_delays, instance_);
  io_.write(reg::kPpDivisor, r->divisor, instance_);
  delays_ = delays;
  lvds_values_ = false;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyPps::adopt_lvds_firmware_values() {
  const Platform p = io_.platform();
  if (is_vlv_or_chv(p)) [[unlikely]] return DisplayStatus::WrongPlatform;   // no LVDS
  saved_.on_delays = io_.read(reg::kPpOnDelays, instance_);
  saved_.off_delays = io_.read(reg::kPpOffDelays, instance_);
  saved_.divisor = io_.read(reg::kPpDivisor, instance_);
  PpsDelays d = decode_pps_delays(saved_.on_delays, saved_.off_delays, saved_.divisor);
  const bool all_zero = (d.power_up | d.backlight_on | d.power_down | d.backlight_off) == 0;
  if (all_zero && is_gmch(p)) {
    const PpsDelays fallback = kLegacyLvdsDelays;
    d.power_up = fallback.power_up;
    d.backlight_on = fallback.backlight_on;
    d.power_down = fallback.power_down;
    d.backlight_off = fallback.backlight_off;
    saved_.on_delays = (saved_.on_delays & reg::kPanelPortSelectMask.mask()) | reg::kPanelPowerUpDelayMask.place(d.power_up) |
                       reg::kPanelLightOnDelayMask.place(d.backlight_on);
    saved_.off_delays = reg::kPanelPowerDownDelayMask.place(d.power_down) | reg::kPanelLightOffDelayMask.place(d.backlight_off);
  }
  delays_ = d;
  lvds_values_ = true;
  return DisplayStatus::Ok;
}

bool IntelDisplayLegacyPps::panel_on() const { return (control() & reg::kPanelPowerOn) != 0; }
bool IntelDisplayLegacyPps::vdd_on() const { return (control() & reg::kEdpForceVdd) != 0; }

void IntelDisplayLegacyPps::write_control(uint32_t value) {
  io_.write(reg::kPpControl, pp_control_write_value(is_ddi(io_.platform()), value), instance_);
  io_.post(reg::kPpControl, instance_);
}

void IntelDisplayLegacyPps::wait_since(uint64_t since_us, uint32_t delay_100us) {
  if (since_us == kNever) return;   // nothing happened yet that the delay counts from
  const uint64_t wanted = static_cast<uint64_t>(delay_100us) * kUnitUs;
  const uint64_t passed = io_.time().now_us() - since_us;
  if (passed < wanted) io_.delay_us(wanted - passed);
}

void IntelDisplayLegacyPps::vdd_enable() {
  const uint32_t value = control();
  if (value & reg::kEdpForceVdd) return;
  const bool was_off = !(value & reg::kPanelPowerOn);
  if (was_off) wait_since(last_off_us_, delays_.power_cycle);
  write_control(value | reg::kEdpForceVdd);
  if (was_off) io_.delay_us(static_cast<uint64_t>(delays_.power_up) * kUnitUs);
}

void IntelDisplayLegacyPps::vdd_disable() {
  const uint32_t value = control();
  if (!(value & reg::kEdpForceVdd)) return;
  write_control(value & ~reg::kEdpForceVdd);
  if (!(value & reg::kPanelPowerOn)) last_off_us_ = io_.time().now_us();
}

DisplayStatus IntelDisplayLegacyPps::power_on() {
  const Platform p = io_.platform();
  if (lvds_values_) {   // the firmware's values, written back before enabling
    io_.write(reg::kPpOnDelays, saved_.on_delays, instance_);
    io_.write(reg::kPpOffDelays, saved_.off_delays, instance_);
    io_.write(reg::kPpDivisor, saved_.divisor, instance_);
  }
  wait_since(last_off_us_, delays_.power_cycle);
  uint32_t value = control();
  if (p == Platform::Ironlake) {
    value &= ~reg::kPanelPowerReset;
    write_control(value);
  }
  // PANEL_POWER_RESET (power down on reset) belongs to the eDP sequencers (PCH, Valleyview/Cherryview); the GMCH LVDS sequence sets
  // PANEL_POWER_ON alone. Ironlake sets it only once the panel is on (the workaround above).
  const bool reset_bit = (!is_gmch(p) || is_vlv_or_chv(p)) && p != Platform::Ironlake;
  value |= reg::kPanelPowerOn | (reset_bit ? reg::kPanelPowerReset : 0u);
  write_control(value);
  const uint32_t mask = reg::kPpOn | reg::kPpSequenceMask.mask() | reg::kPpSequenceStateMask.mask();
  const uint32_t on_idle = reg::kPpOn | reg::kPpSequenceNone | reg::kPpSequenceStateOnIdle;
  if (!io_.wait(reg::kPpStatus, mask, on_idle, kPanelOnTimeoutUs, kPollUs, instance_)) [[unlikely]] {
    write_control(control() & ~(reg::kPanelPowerOn | reg::kPanelPowerReset));
    last_off_us_ = io_.time().now_us();
    return DisplayStatus::Timeout;
  }
  if (p == Platform::Ironlake) write_control(control() | reg::kPanelPowerReset);
  last_on_us_ = io_.time().now_us();
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyPps::power_off() {
  wait_since(last_backlight_off_us_, delays_.backlight_off);
  write_control(control() & ~(reg::kPanelPowerOn | reg::kPanelPowerReset | reg::kEdpForceVdd | reg::kEdpBlcEnable));
  const uint32_t mask = reg::kPpOn | reg::kPpSequenceMask.mask();
  const bool off = io_.wait(reg::kPpStatus, mask, 0, kPanelOnTimeoutUs, kPollUs, instance_);
  last_off_us_ = io_.time().now_us();
  return off ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

void IntelDisplayLegacyPps::backlight_enable() {
  wait_since(last_on_us_, delays_.backlight_on);
  write_control(control() | reg::kEdpBlcEnable);
}

void IntelDisplayLegacyPps::backlight_disable() {
  write_control(control() & ~reg::kEdpBlcEnable);
  last_backlight_off_us_ = io_.time().now_us();
}

}  // namespace hardware::intel_display_legacy
