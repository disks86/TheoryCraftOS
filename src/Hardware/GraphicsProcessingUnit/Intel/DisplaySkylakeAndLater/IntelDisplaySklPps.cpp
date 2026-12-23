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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPps.hpp"

namespace hardware::intel_display_skl {

const char* pps_status_name(PpsStatus status) {
  switch (status) {
    case PpsStatus::Ok: return "ok";
    case PpsStatus::NoInstance: return "no such panel power sequencer";
    case PpsStatus::Timeout: return "panel power sequence time-out";
    case PpsStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t max_of(uint32_t a, uint32_t b) { return a > b ? a : b; }
}  // namespace

uint8_t IntelDisplaySklPps::instance_count(const DisplayInfo& info, PchType pch) {
  if (info.platform == Platform::Broxton || info.platform == Platform::GeminiLake) return 2;
  switch (pch) {
    case PchType::Icp:
    case PchType::Mcc:
    case PchType::Tgp:
    case PchType::Adp:
    case PchType::Mtl:
    case PchType::Lnl: return 2;
    case PchType::Spt:
    case PchType::Cnp:
    case PchType::Dg1:
    case PchType::Dg2: return 1;
    case PchType::None: return 0;
  }
  return 0;
}

uint32_t IntelDisplaySklPps::cycle_field(uint32_t t11_t12) {
  // 12.16.4 step 3: ceil(ms / 100) + 1; t11_t12 is in 100 µs, so 1000 of them make 100 ms. The field has 5 bits.
  const uint32_t field = (t11_t12 + 999) / 1000 + 1;
  return field > 0x1F ? 0x1F : field;
}

PpsStatus IntelDisplaySklPps::init(const PpsDelays& vbt, bool long_cycle_quirk, uint32_t rawclk_khz) {
  if (!exists()) [[unlikely]] return PpsStatus::NoInstance;
  kernel::ScopedMutex hold(mutex_);
  const bool spt = pch_ == PchType::Spt;
  // Instance 1 on Ice Point to Alder Point: its IO is routed only with SOUTH_CHICKEN1 bit 2.
  if (instance_ == 1 && (pch_ == PchType::Icp || pch_ == PchType::Mcc || pch_ == PchType::Tgp || pch_ == PchType::Adp)) {
    if (!(r_.read32(kSouthChicken1) & kSecondPpsIo)) r_.set_bits32(kSouthChicken1, kSecondPpsIo);
  }
  const uint32_t status = r_.read32(reg(kStatus));
  if (status == kAllOnes) [[unlikely]] return PpsStatus::DeviceNotAnswering;
  // The firmware's values.
  const uint32_t on = r_.read32(reg(kOnDelays)), off = r_.read32(reg(kOffDelays));
  const uint32_t control = r_.read32(reg(kControl));
  const uint32_t cycle = spt ? r_.read32(reg(kDivisor)) & 0x1Fu : (control & kCycleMask) >> kCycleShift;
  firmware_.t1_t3 = (on >> 16) & kDelayMask;
  firmware_.t8 = on & kDelayMask;
  firmware_.t10 = (off >> 16) & kDelayMask;
  firmware_.t9 = off & kDelayMask;
  firmware_.t11_t12 = cycle ? (cycle - 1) * 1000u : 0u;   // the inverse of cycle_field
  // Step 1 and 2: the larger of the two, else the eDP limit (a panel quirk raising T11+T12).
  auto pick = [](uint32_t fw, uint32_t from_vbt, uint32_t limit) {
    const uint32_t value = max_of(fw, from_vbt);
    return value ? value : limit;
  };
  delays_.t1_t3 = pick(firmware_.t1_t3, vbt.t1_t3, kSpecLimits.t1_t3);
  delays_.t8 = pick(firmware_.t8, vbt.t8, kSpecLimits.t8);
  delays_.t9 = pick(firmware_.t9, vbt.t9, kSpecLimits.t9);
  delays_.t10 = pick(firmware_.t10, vbt.t10, kSpecLimits.t10);
  delays_.t11_t12 = pick(firmware_.t11_t12, vbt.t11_t12, long_cycle_quirk ? kLongCycleQuirk : kSpecLimits.t11_t12);
  if (long_cycle_quirk && delays_.t11_t12 < kLongCycleQuirk) delays_.t11_t12 = kLongCycleQuirk;
  const uint32_t clamp = kDelayMask;
  delays_.t1_t3 = delays_.t1_t3 > clamp ? clamp : delays_.t1_t3;
  delays_.t10 = delays_.t10 > clamp ? clamp : delays_.t10;
  // Step 4: the hardware gets 1 for the backlight steps; T8 and T9 are timed here.
  r_.write32(reg(kOnDelays), delays_.t1_t3 << 16 | 1u);
  r_.write32(reg(kOffDelays), delays_.t10 << 16 | 1u);
  // Step 3: the power cycle.
  const uint32_t field = cycle_field(delays_.t11_t12);
  if (spt) {
    const uint32_t divider = (rawclk_khz / 1000u) * 100u / 2u - 1u;
    r_.write32(reg(kDivisor), divider << 8 | field);
  } else {
    r_.write32(reg(kControl), (control & ~kCycleMask) | field << kCycleShift);
  }
  // The panel's history is unknown: a panel that is off is taken as just switched off, so the first power-up waits a whole cycle.
  const uint64_t now = time_.now_us();
  power_off_us_ = now;
  power_on_us_ = (status & kOn) ? now : 0;
  backlight_off_us_ = now;
  return PpsStatus::Ok;
}

PpsStatus IntelDisplaySklPps::wait_status(uint32_t mask, uint32_t value) {
  uint32_t last = 0;
  if (r_.poll32(reg(kStatus), mask, value, time_, kStatusTimeoutUs, kStatusPollUs, &last)) return PpsStatus::Ok;
  return last == kAllOnes ? PpsStatus::DeviceNotAnswering : PpsStatus::Timeout;
}

void IntelDisplaySklPps::wait_since(uint64_t since_us, uint64_t delay_us) {
  const uint64_t spent = time_.now_us() - since_us;
  if (spent < delay_us) time_.delay_us(delay_us - spent);
}

PpsStatus IntelDisplaySklPps::wait_power_cycle() {
  // The rest of T11+T12 since power-off, then the sequencer idle and off (no cycle delay running).
  wait_since(power_off_us_, power_cycle_us());
  return wait_status(kOn | kSequenceMask | kCycleActive | kStateMask, 0);
}

PpsStatus IntelDisplaySklPps::vdd_get() {
  if (!exists()) [[unlikely]] return PpsStatus::NoInstance;
  kernel::ScopedMutex hold(mutex_);
  vdd_release_pending_ = false;
  if (vdd_users_++ != 0) return PpsStatus::Ok;
  const uint32_t control = r_.read32(reg(kControl));
  if (control == kAllOnes) [[unlikely]] {
    --vdd_users_;
    return PpsStatus::DeviceNotAnswering;
  }
  if (control & kForceVdd) return PpsStatus::Ok;   // still forced from the last use (its release was pending)
  const bool panel_off = !(r_.read32(reg(kStatus)) & kOn);
  if (panel_off) {
    const PpsStatus status = wait_power_cycle();
    if (status != PpsStatus::Ok) [[unlikely]] {
      --vdd_users_;
      return status;
    }
  }
  r_.write32(reg(kControl), control | kForceVdd);
  if (panel_off) time_.delay_us(uint64_t(delays_.t1_t3) * 100);   // the power-up delay
  return PpsStatus::Ok;
}

void IntelDisplaySklPps::vdd_put() {
  kernel::ScopedMutex hold(mutex_);
  if (vdd_users_ == 0) [[unlikely]] return;
  if (--vdd_users_ != 0) return;
  vdd_release_pending_ = true;
  vdd_release_at_us_ = time_.now_us() + kVddLingerCycles * power_cycle_us();
}

void IntelDisplaySklPps::vdd_release_locked() {
  vdd_release_pending_ = false;
  const uint32_t control = r_.read32(reg(kControl));
  if (control == kAllOnes || !(control & kForceVdd)) return;
  r_.write32(reg(kControl), control & ~kForceVdd);
  // VDD dropping with the panel off starts a power cycle (T12 counts from it).
  if (!(r_.read32(reg(kStatus)) & kOn)) power_off_us_ = time_.now_us();
}

void IntelDisplaySklPps::run_deferred(bool now, uint64_t* due_in_us) {
  kernel::ScopedMutex hold(mutex_);
  if (due_in_us) *due_in_us = 0;
  if (!vdd_release_pending_ || vdd_users_ != 0) return;
  const uint64_t t = time_.now_us();
  if (now || t >= vdd_release_at_us_) {
    vdd_release_locked();
    return;
  }
  if (due_in_us) *due_in_us = vdd_release_at_us_ - t;
}

PpsStatus IntelDisplaySklPps::panel_on() {
  if (!exists()) [[unlikely]] return PpsStatus::NoInstance;
  kernel::ScopedMutex hold(mutex_);
  const uint32_t control = r_.read32(reg(kControl));
  if (control == kAllOnes) [[unlikely]] return PpsStatus::DeviceNotAnswering;
  if (control & kPowerOn) return PpsStatus::Ok;
  // Step 1 (with VDD forced the cycle was waited out when VDD came on, so only the idle check is left).
  const PpsStatus idle = wait_power_cycle();
  if (idle != PpsStatus::Ok) [[unlikely]] return idle;
  const bool gate = info_.version == 13 || info_.version == 14;   // step 2
  if (gate) r_.set_bits32(kSouthDspclkGateD, kDplsGateDisable);
  r_.write32(reg(kControl), control | kPowerOn | kReset);              // step 3
  const PpsStatus status = wait_status(kOn | kSequenceMask | kStateMask, kOn | kStateOnIdle);   // step 4
  if (gate) r_.clear_bits32(kSouthDspclkGateD, kDplsGateDisable);      // step 5
  power_on_us_ = time_.now_us();
  return status;
}

PpsStatus IntelDisplaySklPps::panel_off() {
  if (!exists()) [[unlikely]] return PpsStatus::NoInstance;
  kernel::ScopedMutex hold(mutex_);
  const uint32_t control = r_.read32(reg(kControl));
  if (control == kAllOnes) [[unlikely]] return PpsStatus::DeviceNotAnswering;
  wait_since(backlight_off_us_, uint64_t(delays_.t9) * 100);   // the backlight-off delay
  // Step 1: power, reset, force VDD and backlight off together.
  r_.write32(reg(kControl), control & ~(kPowerOn | kReset | kForceVdd | kBacklightEnable));
  vdd_release_pending_ = false;
  const PpsStatus status = wait_status(kOn | kSequenceMask, 0);   // step 2
  power_off_us_ = time_.now_us();                                   // step 3
  return status;
}

void IntelDisplaySklPps::backlight_on() {
  kernel::ScopedMutex hold(mutex_);
  wait_since(power_on_us_, uint64_t(delays_.t8) * 100);
  r_.set_bits32(reg(kControl), kBacklightEnable);
}

void IntelDisplaySklPps::backlight_off() {
  kernel::ScopedMutex hold(mutex_);
  r_.clear_bits32(reg(kControl), kBacklightEnable);
  backlight_off_us_ = time_.now_us();
}

bool IntelDisplaySklPps::panel_powered() {
  kernel::ScopedMutex hold(mutex_);
  const uint32_t status = r_.read32(reg(kStatus));
  return status != kAllOnes && (status & kOn);
}

bool IntelDisplaySklPps::vdd_forced() {
  kernel::ScopedMutex hold(mutex_);
  const uint32_t control = r_.read32(reg(kControl));
  return control != kAllOnes && (control & kForceVdd);
}

}  // namespace hardware::intel_display_skl
