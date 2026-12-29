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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPower.hpp"

namespace hardware::adreno_a6xx {

using driver::ResourceStatus;

bool wrapper_frequency_table(driver::IResourceControl& resources, const driver::PlatformDevice& gpu, adreno_gmu::FrequencyTable* out) {
  const uint64_t hz = resources.clock_rate(gpu, kCoreClock);
  if (hz == 0) [[unlikely]] return false;
  *out = adreno_gmu::FrequencyTable{};
  out->entry[0] = adreno_gmu::OperatingPoint{};
  out->entry[1] = adreno_gmu::OperatingPoint{};
  out->entry[1].hz = hz;
  out->count = 2;
  return true;
}

const char* wrapper_failure_name(WrapperFailure failure) {
  switch (failure) {
    case WrapperFailure::None: return "none";
    case WrapperFailure::Config: return "incomplete configuration";
    case WrapperFailure::Resource: return "resource";
    case WrapperFailure::Sptprac: return "SPTPRAC did not power on";
  }
  return "unknown";
}

AdrenoA6xxWrapperPower::AdrenoA6xxWrapperPower(const WrapperPowerConfig& config) : config_(config) {
  if (config_.complete()) wrapper_.bind(*config_.map, *config_.chip.gmu, *config_.time, config_.platform);
}

bool AdrenoA6xxWrapperPower::power_up() {
  if (!config_.complete()) [[unlikely]] {
    failure_ = WrapperFailure::Config;
    return false;
  }
  if (wrapper_.powered()) return true;
  failure_ = WrapperFailure::None;
  resource_ = ResourceStatus::Ok;
  // 15.2 resume steps 1-4; step 5's system cache: none on wrapper parts (9.6 step 1).
  const adreno_gmu::AdrenoGmuWrapperPower::Report report = wrapper_.power_up(config_.table, config_.target_hz, nullptr);
  if (!report.ok()) [[unlikely]] {
    failure_ = WrapperFailure::Resource;
    resource_ = report.resource;
    return false;
  }
  if (report.sptprac_failed) [[unlikely]] {
    // The holi SPTPRAC did not come up: take everything down again (the GPU's SP/TP would not answer).
    const adreno_gmu::AdrenoGmuWrapperPower::Report down = wrapper_.power_down(nullptr);
    halt_ = down.halt;
    failure_ = WrapperFailure::Sptprac;
    return false;
  }
  ++ups_;
  return true;
}

void AdrenoA6xxWrapperPower::power_down() {
  if (!wrapper_.powered()) return;
  const adreno_gmu::AdrenoGmuWrapperPower::Report report = wrapper_.power_down(nullptr);
  halt_ = report.halt;
  sptprac_off_failed_ = report.sptprac_failed;
  if (report.resource != ResourceStatus::Ok) [[unlikely]] {
    failure_ = WrapperFailure::Resource;
    resource_ = report.resource;
  }
}

void AdrenoA6xxWrapperPower::force_off() {
  power_down();
  if (!config_.complete()) [[unlikely]] {
    collapse_ = ResourceStatus::Failed;
    return;
  }
  // 15.6 step 3: the CX domain must collapse (it may have other users: the provider forces it), waited for up to 1 s.
  collapse_ = config_.platform.domains
                  ? config_.platform.domains->force_off_and_wait(*config_.platform.gmu, kCxDomain, adreno_gmu::kCxForceOffTimeoutUs)
                  : ResourceStatus::Unsupported;
}

// ------------------------------------------------------------------------------------------------------------------- the A612 RGMU

const char* rgmu_failure_name(RgmuFailure failure) {
  switch (failure) {
    case RgmuFailure::None: return "none";
    case RgmuFailure::Config: return "incomplete configuration";
    case RgmuFailure::Resource: return "resource";
    case RgmuFailure::Start: return "RGMU did not start";
  }
  return "unknown";
}

AdrenoA6xxRgmuPower::AdrenoA6xxRgmuPower(const RgmuPowerConfig& config) : config_(config) {
  if (!config_.complete()) return;
  irq_.bind(*config_.map);
  rgmu_.bind(*config_.map, *config_.chip.gmu, *config_.time, config_.platform, irq_, *this);
}

AdrenoA6xxRgmuPower::~AdrenoA6xxRgmuPower() {
  // The owner powers down before it frees this object; a line still attached here (a power-down that was skipped) must not outlive it.
  set_enabled(adreno_gmu::GmuLine::Hfi, false);
  set_enabled(adreno_gmu::GmuLine::Gmu, false);
}

const driver::PlatformInterrupt* AdrenoA6xxRgmuPower::line_named(StringView name) const {
  const driver::PlatformDevice& node = *config_.platform.gmu;
  for (uint32_t i = 0; i < node.interrupt_count; ++i) {
    if (node.interrupts[i].name.view().equals(name)) return &node.interrupts[i];
  }
  return nullptr;
}

void AdrenoA6xxRgmuPower::set_enabled(adreno_gmu::GmuLine line, bool enabled) {
  const bool oob = line == adreno_gmu::GmuLine::Hfi;   // `kgsl_oob` takes the place of the HFI line (AdrenoGmuRgmuPower)
  bool& attached = oob ? oob_attached_ : rgmu_attached_;
  if (!config_.interrupts || !config_.platform.gmu || attached == enabled) return;
  const driver::PlatformInterrupt* irq = line_named(oob ? kRgmuOobLine : kRgmuLine);
  if (!irq) return;   // the node names no such line: polled
  const driver::InterruptRoutine routine = oob ? &AdrenoA6xxRgmuPower::oob_routine : &AdrenoA6xxRgmuPower::rgmu_routine;
  if (enabled) {
    attached = config_.interrupts->attach(irq->number, irq->level, irq->active_high, routine, this, oob ? "adreno-a6xx-rgmu-oob" : "adreno-a6xx-rgmu");
  } else {
    config_.interrupts->detach(irq->number, routine, this);
    attached = false;
  }
}

bool AdrenoA6xxRgmuPower::oob_routine(void* context) {
  AdrenoA6xxRgmuPower& power = *static_cast<AdrenoA6xxRgmuPower*>(context);
  if (!power.irq_.on_oob_line()) return false;
  if (power.notify_) power.notify_(power.notify_context_);
  return true;
}

bool AdrenoA6xxRgmuPower::rgmu_routine(void* context) { return static_cast<AdrenoA6xxRgmuPower*>(context)->irq_.on_rgmu_line(); }

bool AdrenoA6xxRgmuPower::power_up() {
  if (!config_.complete()) [[unlikely]] {
    failure_ = RgmuFailure::Config;
    return false;
  }
  if (rgmu_.powered()) return true;
  failure_ = RgmuFailure::None;
  resource_ = ResourceStatus::Ok;
  fault_halted_ = false;
  // IFPC stays off: the A6xx power-up list it needs is not in the documents (K2).
  const adreno_gmu::AdrenoGmuRgmuPower::Report report = rgmu_.power_up(config_.firmware, false);
  start_ = report.start;
  if (!report.ok()) [[unlikely]] {
    failure_ = report.failed == adreno_gmu::AdrenoGmuRgmuPower::Step::Start ? RgmuFailure::Start
               : report.failed == adreno_gmu::AdrenoGmuRgmuPower::Step::Input ? RgmuFailure::Config
                                                                               : RgmuFailure::Resource;
    resource_ = report.resource;
    return false;
  }
  // Faults left from before this boot belong to the core that was stopped.
  (void)irq_.take_faults();
  ++ups_;
  return true;
}

void AdrenoA6xxRgmuPower::power_down() {
  if (!rgmu_.powered()) return;
  const adreno_gmu::AdrenoGmuRgmuPower::Report report = rgmu_.power_down();
  stop_ = report.stop;
  if (report.resource != ResourceStatus::Ok) [[unlikely]] {
    failure_ = RgmuFailure::Resource;
    resource_ = report.resource;
  }
}

void AdrenoA6xxRgmuPower::force_off() {
  power_down();
  fault_halted_ = false;
  if (!config_.complete()) [[unlikely]] {
    collapse_ = ResourceStatus::Failed;
    return;
  }
  // 15.6 step 3: the CX domain must collapse, waited for up to 1 s; the RGMU then boots again from its image (reset = slumber then boot).
  collapse_ = config_.platform.domains
                  ? config_.platform.domains->force_off_and_wait(*config_.platform.gmu, kCxDomain, adreno_gmu::kCxForceOffTimeoutUs)
                  : ResourceStatus::Unsupported;
}

bool AdrenoA6xxRgmuPower::poll_fault() {
  if (!rgmu_.powered() || fault_halted_) return false;
  // Lines that are not attached are read here (the routines would have done it).
  if (!oob_attached_) (void)irq_.on_oob_line();
  if (!rgmu_attached_) (void)irq_.on_rgmu_line();
  if ((irq_.take_faults() & adreno_gmu::kRgmuFaultFirmware) == 0) return false;
  // 15.2 "halt on fault": interrupts masked, the core held, the fence in allow mode, before the recovery reads GX state.
  irq_.mask_all();
  adreno_gmu::rgmu_fault_halt(*config_.map);
  fault_halted_ = true;
  ++faults_;
  return true;
}

}  // namespace hardware::adreno_a6xx
