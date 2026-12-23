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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dPower.hpp"

namespace hardware::vc6_v3d {

using driver::ResourceStatus;

const char* Vc6V3dPmPower::step_name(Step step) {
  switch (step) {
    case Step::None: return "none";
    case Step::NoRegisters: return "no PM registers";
    case Step::BridgeId: return "the ASB block does not identify itself";
    case Step::GrafxPowok: return "GRAFX power-good never came";
    case Step::GrafxMemoryRepair: return "GRAFX memory repair did not finish";
    case Step::MasterBridge: return "the V3D ASB master bridge did not answer";
    case Step::SlaveBridge: return "the V3D ASB slave bridge did not answer";
    case Step::Clock: return "the V3D clock could not be switched";
    case Step::NotOn: return "the power domain is off";
  }
  return "?";
}

void Vc6V3dPmPower::pm_update(uint32_t offset, uint32_t clear, uint32_t set) {
  const uint32_t value = (regs_.pm->read32(offset) & ~clear) | set;
  regs_.pm->write32(offset, pm::kPassword | (value & 0x00FFFFFFu));
}

void Vc6V3dPmPower::asb_update(uint32_t offset, uint32_t clear, uint32_t set) {
  driver::IRegisterSpace* asb = v3d_asb();
  const uint32_t value = (asb->read32(offset) & ~clear) | set;
  asb->write32(offset, pm::kPassword | (value & 0x00FFFFFFu));
}

ResourceStatus Vc6V3dPmPower::clock_on() {
  if (!clock_) return ResourceStatus::Ok;   // the firmware's clock, left as it is
  if (clock_count_++ != 0) return ResourceStatus::Ok;
  const ResourceStatus status = clock_->set_enabled(true);
  if (status != ResourceStatus::Ok) [[unlikely]] --clock_count_;
  return status;
}

void Vc6V3dPmPower::clock_off() {
  if (!clock_ || clock_count_ == 0) return;
  if (--clock_count_ == 0) (void)clock_->set_enabled(false);   // (nothing to undo if the firmware refuses: it stays on)
}

bool Vc6V3dPmPower::in_reset() { return regs_.pm && (regs_.pm->read32(grafx()) & pm::kV3dRstn) == 0; }

// --- GRAFX parent switch (VideoCoreIV.md section 15), run on BCM2712 only.

ResourceStatus Vc6V3dPmPower::grafx_on() {
  if (regs_.pm->read32(pm::kGrafxSwitch) & pm::kPowup) return ResourceStatus::Ok;   // already on (the firmware left it on)
  bool good = false;
  for (uint32_t inrush = 0; inrush < 4; ++inrush) {   // every step, as Linux does; judged by the last poll
    pm_update(pm::kGrafxSwitch, pm::kInrushMask, (inrush << pm::kInrushShift) | pm::kPowup);
    good = regs_.pm->poll32(pm::kGrafxSwitch, pm::kPowok, pm::kPowok, time_, pm::kPowokTimeoutUs, 1);
  }
  if (!good) [[unlikely]] {
    pm_update(pm::kGrafxSwitch, pm::kPowup | pm::kInrushMask, 0);
    return fail(Step::GrafxPowok, ResourceStatus::Timeout);
  }
  pm_update(pm::kGrafxSwitch, 0, pm::kIspow);
  pm_update(pm::kGrafxSwitch, 0, pm::kMemrep);
  if (!regs_.pm->poll32(pm::kGrafxSwitch, pm::kMrdone, pm::kMrdone, time_, pm::kMrdoneTimeoutUs, 1)) [[unlikely]] {
    pm_update(pm::kGrafxSwitch, pm::kIspow, 0);
    pm_update(pm::kGrafxSwitch, pm::kPowup | pm::kInrushMask, 0);
    return fail(Step::GrafxMemoryRepair, ResourceStatus::Timeout);
  }
  pm_update(pm::kGrafxSwitch, 0, pm::kIsfunc);
  switched_parent_ = true;
  return ResourceStatus::Ok;
}

void Vc6V3dPmPower::grafx_off() {
  pm_update(pm::kGrafxSwitch, pm::kIsfunc, 0);
  pm_update(pm::kGrafxSwitch, pm::kIspow, 0);
  pm_update(pm::kGrafxSwitch, pm::kPowup, 0);
  switched_parent_ = false;
}

// --- the V3D sub-domain (section 15.1)

ResourceStatus Vc6V3dPmPower::subdomain_on() {
  const bool domain_clock = !regs_.bcm2712;   // BCM2712: the PM node gives the domain no clock
  if (domain_clock) {
    const ResourceStatus pulse = clock_on();
    if (pulse != ResourceStatus::Ok) [[unlikely]] return fail(Step::Clock, pulse);
    time_.delay_us(pm::kResetPropagateUs);
    clock_off();
  }
  pm_update(grafx(), 0, pm::kV3dRstn);
  if (domain_clock) {
    const ResourceStatus on = clock_on();
    if (on != ResourceStatus::Ok) [[unlikely]] {
      pm_update(grafx(), pm::kV3dRstn, 0);
      return fail(Step::Clock, on);
    }
  }
  if (driver::IRegisterSpace* asb = v3d_asb()) {
    auto undo = [&] {
      asb_update(pm::kAsbV3dMaster, 0, pm::kAsbReqStop);
      if (domain_clock) clock_off();
      pm_update(grafx(), pm::kV3dRstn, 0);
    };
    if (regs_.asb && regs_.asb->read32(pm::kAsbBridgeId) != pm::kBridgeIdValue) [[unlikely]] {
      if (domain_clock) clock_off();
      pm_update(grafx(), pm::kV3dRstn, 0);
      return fail(Step::BridgeId, ResourceStatus::Failed);
    }
    asb_update(pm::kAsbV3dMaster, pm::kAsbReqStop, 0);
    if (!asb->poll32(pm::kAsbV3dMaster, pm::kAsbAck, 0, time_, pm::kAsbTimeoutUs, 1)) [[unlikely]] {
      undo();
      return fail(Step::MasterBridge, ResourceStatus::Timeout);
    }
    asb_update(pm::kAsbV3dSlave, pm::kAsbReqStop, 0);
    if (!asb->poll32(pm::kAsbV3dSlave, pm::kAsbAck, 0, time_, pm::kAsbTimeoutUs, 1)) [[unlikely]] {
      undo();
      return fail(Step::SlaveBridge, ResourceStatus::Timeout);
    }
  }
  return ResourceStatus::Ok;
}

ResourceStatus Vc6V3dPmPower::subdomain_off() {
  const bool domain_clock = !regs_.bcm2712;
  if (driver::IRegisterSpace* asb = v3d_asb()) {
    asb_update(pm::kAsbV3dSlave, 0, pm::kAsbReqStop);
    if (!asb->poll32(pm::kAsbV3dSlave, pm::kAsbAck, pm::kAsbAck, time_, pm::kAsbTimeoutUs, 1)) [[unlikely]] {
      asb_update(pm::kAsbV3dSlave, pm::kAsbReqStop, 0);   // left as it was
      return fail(Step::SlaveBridge, ResourceStatus::Timeout);
    }
    asb_update(pm::kAsbV3dMaster, 0, pm::kAsbReqStop);
    if (!asb->poll32(pm::kAsbV3dMaster, pm::kAsbAck, pm::kAsbAck, time_, pm::kAsbTimeoutUs, 1)) [[unlikely]] {
      asb_update(pm::kAsbV3dMaster, pm::kAsbReqStop, 0);
      asb_update(pm::kAsbV3dSlave, pm::kAsbReqStop, 0);   // the slave enabled again (section 15.1)
      return fail(Step::MasterBridge, ResourceStatus::Timeout);
    }
  }
  if (domain_clock) clock_off();
  pm_update(grafx(), pm::kV3dRstn, 0);
  return ResourceStatus::Ok;
}

// --- IResourceControl

ResourceStatus Vc6V3dPmPower::power_on(const driver::PlatformDevice&, StringView name) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  if (!regs_.pm) [[unlikely]] return fail(Step::NoRegisters, ResourceStatus::NotFound);
  if (domain_count_ != 0) {
    ++domain_count_;
    return ResourceStatus::Ok;
  }
  // Linux runs the parent switch only where there is no rpivid_asb window, that is on BCM2712 (section 15.1).
  if (regs_.bcm2712 || !regs_.rpivid_asb) {
    const ResourceStatus parent = grafx_on();
    if (parent != ResourceStatus::Ok) [[unlikely]] return parent;
  }
  const ResourceStatus status = subdomain_on();
  if (status != ResourceStatus::Ok) [[unlikely]] {
    if (switched_parent_) grafx_off();
    return status;
  }
  domain_count_ = 1;
  held_in_reset_ = false;
  failed_ = Step::None;
  return ResourceStatus::Ok;
}

ResourceStatus Vc6V3dPmPower::power_off(const driver::PlatformDevice&, StringView name) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  if (domain_count_ == 0) [[unlikely]] return fail(Step::NotOn, ResourceStatus::Failed);
  if (domain_count_ > 1) {
    --domain_count_;
    return ResourceStatus::Ok;
  }
  if (!held_in_reset_) {
    const ResourceStatus status = subdomain_off();
    if (status != ResourceStatus::Ok) [[unlikely]] return status;
  }
  held_in_reset_ = false;
  if (switched_parent_) grafx_off();
  domain_count_ = 0;
  return ResourceStatus::Ok;
}

ResourceStatus Vc6V3dPmPower::reset_assert(const driver::PlatformDevice&, StringView name) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  if (domain_count_ == 0) [[unlikely]] return fail(Step::NotOn, ResourceStatus::Failed);   // the reset works only while the parent is on
  if (held_in_reset_) return ResourceStatus::Ok;
  const ResourceStatus status = subdomain_off();
  if (status == ResourceStatus::Ok) held_in_reset_ = true;
  return status;
}

ResourceStatus Vc6V3dPmPower::reset_release(const driver::PlatformDevice&, StringView name) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  if (domain_count_ == 0) [[unlikely]] return fail(Step::NotOn, ResourceStatus::Failed);
  if (!held_in_reset_) return ResourceStatus::Ok;   // running already
  const ResourceStatus status = subdomain_on();
  if (status == ResourceStatus::Ok) held_in_reset_ = false;
  return status;
}

ResourceStatus Vc6V3dPmPower::clock_enable(const driver::PlatformDevice&, StringView name) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  if (!clock_) return ResourceStatus::Unsupported;   // the firmware's clock: left as it set it
  const ResourceStatus status = clock_on();
  if (status != ResourceStatus::Ok) [[unlikely]] return fail(Step::Clock, status);
  ++device_clock_count_;
  return ResourceStatus::Ok;
}

ResourceStatus Vc6V3dPmPower::clock_disable(const driver::PlatformDevice&, StringView name) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  if (!clock_) return ResourceStatus::Unsupported;
  if (device_clock_count_ == 0) [[unlikely]] return ResourceStatus::Failed;
  --device_clock_count_;
  clock_off();
  return ResourceStatus::Ok;
}

ResourceStatus Vc6V3dPmPower::clock_set_rate(const driver::PlatformDevice&, StringView name, uint64_t hertz) {
  if (!name.empty()) [[unlikely]] return ResourceStatus::NotFound;
  if (!clock_) return ResourceStatus::Unsupported;
  return clock_->set_rate(hertz);
}

uint64_t Vc6V3dPmPower::clock_rate(const driver::PlatformDevice&, StringView name) {
  if (!name.empty() || !clock_) return 0;
  return clock_->rate();
}

}  // namespace hardware::vc6_v3d
