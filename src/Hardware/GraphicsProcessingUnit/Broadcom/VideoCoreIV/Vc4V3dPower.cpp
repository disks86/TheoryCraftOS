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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRegisters.hpp"

namespace hardware::vc4_v3d {

using driver::ResourceStatus;

namespace {

constexpr uint32_t kValueBits = 0x00ffffff;   // below the password byte
constexpr uint64_t kPollIntervalUs = 1;

constexpr uint32_t kPowup = reg::kPmGrafx_Powup.mask(), kPowok = reg::kPmGrafx_Powok.mask(), kIspow = reg::kPmGrafx_Ispow.mask();
constexpr uint32_t kMemrep = reg::kPmGrafx_Memrep.mask(), kMrdone = reg::kPmGrafx_Mrdone.mask(), kIsfunc = reg::kPmGrafx_Isfunc.mask();
constexpr uint32_t kV3dRstn = reg::kPmGrafx_V3drstn.mask(), kInrush = reg::kPmGrafx_Inrush.mask();
constexpr uint32_t kInrushSteps = 4;   // 3.5, 5, 10, 20 mA

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------- PM block

const char* Vc4V3dPmBlock::status_name(Status status) {
  switch (status) {
    case Status::Ok: return "ok";
    case Status::PowerTimeout: return "GRAFX power did not become good";
    case Status::RepairTimeout: return "GRAFX memory repair did not finish";
    case Status::BridgeTimeout: return "an ASB bridge did not acknowledge";
    case Status::ClockFailed: return "the V3D clock could not be switched";
  }
  return "?";
}

uint32_t Vc4V3dPmBlock::pm_read() { return pm_.read32(reg::kPmGrafx) & kValueBits; }
void Vc4V3dPmBlock::pm_write(uint32_t value) { pm_.write32(reg::kPmGrafx, reg::kPmPassword | (value & kValueBits)); }
void Vc4V3dPmBlock::pm_update(uint32_t mask, uint32_t value) { pm_write((pm_read() & ~mask) | (value & mask)); }

void Vc4V3dPmBlock::asb_update(uint32_t offset, uint32_t mask, uint32_t value) {
  const uint32_t old = asb_.read32(offset) & kValueBits;
  asb_.write32(offset, reg::kPmPassword | (((old & ~mask) | (value & mask)) & kValueBits));
}

bool Vc4V3dPmBlock::bridge_present() { return asb_.read32(reg::kAsbBridgeId) == reg::kAsbBridgeIdValue; }

bool Vc4V3dPmBlock::bridge_release(uint32_t offset) {
  asb_update(offset, reg::kAsbRequestStop, 0);
  return asb_.poll32(offset, reg::kAsbAcknowledge, 0, time_, kBridgeTimeoutUs, kPollIntervalUs);
}

bool Vc4V3dPmBlock::bridge_stop(uint32_t offset) {
  asb_update(offset, reg::kAsbRequestStop, reg::kAsbRequestStop);
  return asb_.poll32(offset, reg::kAsbAcknowledge, reg::kAsbAcknowledge, time_, kBridgeTimeoutUs, kPollIntervalUs);
}

bool Vc4V3dPmBlock::grafx_powered() { return (pm_read() & kPowup) != 0; }

Vc4V3dPmBlock::Status Vc4V3dPmBlock::grafx_on() {
  if (pm_read() & kPowup) {
    grafx_switched_on_ = false;   // left on by the firmware: not this driver's to switch off
    return Status::Ok;
  }
  // Lowest inrush current first. Linux steps through all four settings and judges by the poll after the last; so does this.
  bool good = false;
  for (uint32_t step = 0; step < kInrushSteps; ++step) {
    pm_update(kInrush | kPowup, reg::kPmGrafx_Inrush.place(step) | kPowup);
    good = pm_.poll32(reg::kPmGrafx, kPowok, kPowok, time_, kPowerGoodTimeoutUs, kPollIntervalUs);
  }
  if (!good) [[unlikely]] {
    pm_update(kPowup | kInrush, 0);
    return Status::PowerTimeout;
  }
  pm_update(kIspow, kIspow);
  pm_update(kMemrep, kMemrep);
  if (!pm_.poll32(reg::kPmGrafx, kMrdone, kMrdone, time_, kRepairTimeoutUs, kPollIntervalUs)) [[unlikely]] {
    pm_update(kIspow, 0);
    pm_update(kPowup | kInrush, 0);
    return Status::RepairTimeout;
  }
  pm_update(kIsfunc, kIsfunc);
  grafx_switched_on_ = true;
  return Status::Ok;
}

void Vc4V3dPmBlock::grafx_off() {
  if (!grafx_switched_on_) return;
  grafx_switched_on_ = false;
  pm_update(kIsfunc, 0);   // functional isolation on
  pm_update(kIspow, 0);    // electrical isolation on
  pm_update(kPowup, 0);    // power switches open
}

Vc4V3dPmBlock::Status Vc4V3dPmBlock::v3d_on(IV3dClock& clock) {
  // Run the clock for a moment so that the reset propagates.
  if (clock.enable() != ResourceStatus::Ok) [[unlikely]] return Status::ClockFailed;
  time_.delay_us(kResetPulseUs);
  if (clock.disable() != ResourceStatus::Ok) [[unlikely]] return Status::ClockFailed;
  pm_update(kV3dRstn, kV3dRstn);
  if (clock.enable() != ResourceStatus::Ok) [[unlikely]] {
    pm_update(kV3dRstn, 0);
    return Status::ClockFailed;
  }
  if (!bridge_release(reg::kAsbV3dMasterCtrl)) [[unlikely]] {
    (void)bridge_stop(reg::kAsbV3dMasterCtrl);
    (void)clock.disable();
    pm_update(kV3dRstn, 0);
    return Status::BridgeTimeout;
  }
  if (!bridge_release(reg::kAsbV3dSlaveCtrl)) [[unlikely]] {
    (void)bridge_stop(reg::kAsbV3dSlaveCtrl);
    (void)bridge_stop(reg::kAsbV3dMasterCtrl);
    (void)clock.disable();
    pm_update(kV3dRstn, 0);
    return Status::BridgeTimeout;
  }
  return Status::Ok;
}

Vc4V3dPmBlock::Status Vc4V3dPmBlock::v3d_off(IV3dClock& clock) {
  const bool slave = bridge_stop(reg::kAsbV3dSlaveCtrl);
  const bool master = bridge_stop(reg::kAsbV3dMasterCtrl);
  const bool clock_off = clock.disable() == ResourceStatus::Ok;
  pm_update(kV3dRstn, 0);
  if (!slave || !master) [[unlikely]] return Status::BridgeTimeout;
  if (!clock_off) [[unlikely]] return Status::ClockFailed;
  return Status::Ok;
}

Vc4V3dPmBlock::Status Vc4V3dPmBlock::reset(IV3dClock& clock) {
  const Status off = v3d_off(clock);
  const Status on = v3d_on(clock);
  return on != Status::Ok ? on : off;
}

bool Vc4V3dPmBlock::reset_asserted() { return (pm_read() & kV3dRstn) == 0; }

// ---------------------------------------------------------------------------------------------------------------------------------- firmware

bool Vc4V3dFirmware::domains_available() {
  if (probed_) return available_;
  probed_ = true;
  const uint32_t request[2] = {kDomainArm, kProbeState};
  uint32_t answer[2] = {};
  available_ = mailbox_.call(kTagGetDomainState, ArrayView<const uint32_t>(request), ArrayView<uint32_t>(answer)) && answer[1] != kProbeState;
  return available_;
}

bool Vc4V3dFirmware::set_domain(bool on) {
  if (!domains_available()) [[unlikely]] return false;
  const uint32_t state = on ? 1u : 0u;
  const uint32_t request[2] = {kDomainV3d, state};
  uint32_t answer[2] = {};
  if (!mailbox_.call(kTagSetDomainState, ArrayView<const uint32_t>(request), ArrayView<uint32_t>(answer))) [[unlikely]] return false;
  return answer[0] == kDomainV3d && answer[1] == state;
}

bool Vc4V3dFirmware::set_clock(bool on) {
  const uint32_t request[2] = {kClockV3d, on ? 1u : 0u};
  uint32_t answer[2] = {};
  if (!mailbox_.call(vc_tag::kSetClockState, ArrayView<const uint32_t>(request), ArrayView<uint32_t>(answer))) [[unlikely]] return false;
  // Bit 0: the state; bit 1: "the clock does not exist".
  return answer[0] == kClockV3d && (answer[1] & 2) == 0 && ((answer[1] & 1) != 0) == on;
}

bool Vc4V3dFirmware::get_clock(uint32_t tag, uint32_t* hz) {
  const uint32_t request[1] = {kClockV3d};
  uint32_t answer[2] = {};
  if (!mailbox_.call(tag, ArrayView<const uint32_t>(request), ArrayView<uint32_t>(answer))) [[unlikely]] return false;
  if (answer[0] != kClockV3d) [[unlikely]] return false;
  *hz = answer[1];
  return true;
}

bool Vc4V3dFirmware::clock_rate(uint32_t* hz) { return get_clock(vc_tag::kGetClockRate, hz); }
bool Vc4V3dFirmware::max_clock_rate(uint32_t* hz) { return get_clock(vc_tag::kGetMaxClockRate, hz); }
bool Vc4V3dFirmware::min_clock_rate(uint32_t* hz) { return get_clock(vc_tag::kGetMinClockRate, hz); }

bool Vc4V3dFirmware::set_clock_rate(uint32_t hz, uint32_t* actual_hz) {
  const uint32_t request[3] = {kClockV3d, hz, 0};
  uint32_t answer[2] = {};
  if (!mailbox_.call(vc_tag::kSetClockRate, ArrayView<const uint32_t>(request), ArrayView<uint32_t>(answer))) [[unlikely]] return false;
  if (answer[0] != kClockV3d) [[unlikely]] return false;
  if (actual_hz) *actual_hz = answer[1];
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------- resources

ResourceStatus Vc4V3dPower::from_pm(Vc4V3dPmBlock::Status status) {
  switch (status) {
    case Vc4V3dPmBlock::Status::Ok: return ResourceStatus::Ok;
    case Vc4V3dPmBlock::Status::ClockFailed: return ResourceStatus::Failed;
    default: return ResourceStatus::Timeout;
  }
}

ResourceStatus Vc4V3dPower::FirmwareClock::enable() {
  if (!power_.parts_.firmware) [[unlikely]] return ResourceStatus::Unsupported;
  return power_.parts_.firmware->set_clock(true) ? ResourceStatus::Ok : ResourceStatus::Failed;
}

ResourceStatus Vc4V3dPower::FirmwareClock::disable() {
  if (!power_.parts_.firmware) [[unlikely]] return ResourceStatus::Unsupported;
  return power_.parts_.firmware->set_clock(false) ? ResourceStatus::Ok : ResourceStatus::Failed;
}

ResourceStatus Vc4V3dPower::power_on(const driver::PlatformDevice&, StringView name) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  kernel::ScopedMutex guard(mutex_);
  if (power_count_ > 0) {
    ++power_count_;
    return ResourceStatus::Ok;
  }
  if (parts_.firmware && parts_.firmware->domains_available()) {
    if (!parts_.firmware->set_domain(true)) [[unlikely]] return ResourceStatus::Failed;
    path_ = DomainPath::Firmware;
  } else if (parts_.pm) {
    // The PM sequence pulses the V3D clock, which only the firmware can switch here.
    if (!parts_.firmware) [[unlikely]] return ResourceStatus::Unsupported;
    const Vc4V3dPmBlock::Status grafx = parts_.pm->grafx_on();
    if (grafx != Vc4V3dPmBlock::Status::Ok) [[unlikely]] return from_pm(grafx);
    const Vc4V3dPmBlock::Status v3d = parts_.pm->v3d_on(clock_);
    if (v3d != Vc4V3dPmBlock::Status::Ok) [[unlikely]] {
      parts_.pm->grafx_off();
      return from_pm(v3d);
    }
    path_ = DomainPath::PmBlock;
  } else {
    return ResourceStatus::Unsupported;
  }
  power_count_ = 1;
  return ResourceStatus::Ok;
}

ResourceStatus Vc4V3dPower::power_off(const driver::PlatformDevice&, StringView name) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  kernel::ScopedMutex guard(mutex_);
  if (power_count_ == 0) [[unlikely]] return ResourceStatus::Failed;   // nothing this object switched on
  if (--power_count_ > 0) return ResourceStatus::Ok;
  const DomainPath path = path_;
  path_ = DomainPath::None;
  if (path == DomainPath::Firmware) return parts_.firmware->set_domain(false) ? ResourceStatus::Ok : ResourceStatus::Failed;
  const Vc4V3dPmBlock::Status v3d = parts_.pm->v3d_off(clock_);
  parts_.pm->grafx_off();
  return from_pm(v3d);
}

ResourceStatus Vc4V3dPower::clock_enable(const driver::PlatformDevice&, StringView name) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  if (!parts_.firmware) [[unlikely]] return ResourceStatus::Unsupported;
  kernel::ScopedMutex guard(mutex_);
  if (clock_count_ == 0 && !parts_.firmware->set_clock(true)) [[unlikely]] return ResourceStatus::Failed;
  ++clock_count_;
  return ResourceStatus::Ok;
}

ResourceStatus Vc4V3dPower::clock_disable(const driver::PlatformDevice&, StringView name) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  if (!parts_.firmware) [[unlikely]] return ResourceStatus::Unsupported;
  kernel::ScopedMutex guard(mutex_);
  if (clock_count_ == 0) [[unlikely]] return ResourceStatus::Failed;
  if (--clock_count_ > 0) return ResourceStatus::Ok;
  return parts_.firmware->set_clock(false) ? ResourceStatus::Ok : ResourceStatus::Failed;
}

ResourceStatus Vc4V3dPower::clock_set_rate(const driver::PlatformDevice&, StringView name, uint64_t hertz) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  if (!parts_.firmware) [[unlikely]] return ResourceStatus::Unsupported;
  if (hertz == 0 || hertz > UINT32_MAX) [[unlikely]] return ResourceStatus::Unsupported;
  kernel::ScopedMutex guard(mutex_);
  uint32_t actual = 0;
  return parts_.firmware->set_clock_rate(static_cast<uint32_t>(hertz), &actual) ? ResourceStatus::Ok : ResourceStatus::Failed;
}

uint64_t Vc4V3dPower::clock_rate(const driver::PlatformDevice&, StringView name) {
  if (!name.empty() || !parts_.firmware) [[unlikely]] return 0;
  kernel::ScopedMutex guard(mutex_);
  uint32_t hz = 0;
  return parts_.firmware->clock_rate(&hz) ? hz : 0;
}

ResourceStatus Vc4V3dPower::reset_assert(const driver::PlatformDevice&, StringView name) {
  if (!name.empty() || !parts_.pm) [[unlikely]] return ResourceStatus::NotFound;
  if (!parts_.firmware) [[unlikely]] return ResourceStatus::Unsupported;
  kernel::ScopedMutex guard(mutex_);
  return from_pm(parts_.pm->v3d_off(clock_));
}

ResourceStatus Vc4V3dPower::reset_release(const driver::PlatformDevice&, StringView name) {
  if (!name.empty() || !parts_.pm) [[unlikely]] return ResourceStatus::NotFound;
  if (!parts_.firmware) [[unlikely]] return ResourceStatus::Unsupported;
  kernel::ScopedMutex guard(mutex_);
  return from_pm(parts_.pm->v3d_on(clock_));
}

// V3D has no supply, no interconnect path and no operating-point table in its binding.
ResourceStatus Vc4V3dPower::supply_enable(const driver::PlatformDevice&, StringView) { return ResourceStatus::NotFound; }
ResourceStatus Vc4V3dPower::supply_disable(const driver::PlatformDevice&, StringView) { return ResourceStatus::NotFound; }
ResourceStatus Vc4V3dPower::supply_set_voltage(const driver::PlatformDevice&, StringView, uint32_t, uint32_t) { return ResourceStatus::NotFound; }
ResourceStatus Vc4V3dPower::set_bandwidth(const driver::PlatformDevice&, StringView, uint32_t, uint32_t) { return ResourceStatus::NotFound; }
// The firmware scales the clock with its own turbo logic; there is no voltage the OS can choose (section 15).
ResourceStatus Vc4V3dPower::set_operating_point(const driver::PlatformDevice&, uint64_t, uint32_t) { return ResourceStatus::Unsupported; }

}  // namespace hardware::vc4_v3d
