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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuResume.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuGpuInit.hpp"

namespace hardware::adreno_gmu {
namespace {

using driver::PlatformDevice;
using driver::PlatformReference;
using driver::PlatformReferenceKind;
using driver::ResourceStatus;

constexpr StringView kCx("cx"), kGx("gx"), kGmuClock("gmu"), kHubClock("hub");

// The n-th Clock reference of a device (n counted among clocks only), or nullptr.
const PlatformReference* clock_at(const PlatformDevice& device, uint32_t n) {
  uint32_t seen = 0;
  for (const PlatformReference& reference : device.reference_view()) {
    if (reference.kind != PlatformReferenceKind::Clock) continue;
    if (seen++ == n) return &reference;
  }
  return nullptr;
}

// Disables the first `count` clocks of `device` in reverse order.
void disable_clocks(driver::IResourceControl& resources, const PlatformDevice& device, uint32_t count) {
  while (count != 0) {
    const PlatformReference* clock = clock_at(device, --count);
    if (clock) (void)resources.clock_disable(device, clock->name.view());
  }
}

// OPP tables give kilobytes per second; the resource interface takes kilobits.
uint32_t to_kilobits(uint32_t kbytes) {
  const uint64_t kbits = uint64_t{kbytes} * 8;
  return kbits > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(kbits);
}

}  // namespace

const char* resume_step_name(ResumeStep step) {
  static constexpr const char* kNames[] = {"none",       "input",     "cx domain", "gx domain",      "clock rate", "clock",
                                           "secure init", "bandwidth", "firmware start", "hfi start"};
  const auto index = static_cast<uint8_t>(step);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

ResourceStatus AdrenoGmuPowerCycle::vote_bandwidth(uint32_t kbytes) {
  return platform_.resources->set_bandwidth(*platform_.gpu, platform_.interconnect, 0, to_kilobits(kbytes));
}

void AdrenoGmuPowerCycle::undo() {
  driver::IResourceControl& resources = *platform_.resources;
  if (state_.firmware_running) {
    control_.lines->set_enabled(GmuLine::Gmu, false);
    (void)control_.rpmh->stop(*control_.map, *control_.chip, *control_.time);
    state_.firmware_running = false;
  }
  if (state_.bandwidth) {
    (void)vote_bandwidth(0);
    state_.bandwidth = false;
  }
  disable_clocks(resources, *platform_.gmu, state_.clocks_enabled);
  state_.clocks_enabled = 0;
  if (state_.gx) (void)resources.power_off(*platform_.gmu, kGx);
  if (state_.cx) (void)resources.power_off(*platform_.gmu, kCx);
  state_.gx = state_.cx = false;
}

ResumeReport AdrenoGmuPowerCycle::resume(const ResumeInput& input) {
  ResumeReport report;
  const auto fail = [&](ResumeStep step, ResourceStatus status = ResourceStatus::Ok) {
    report.failed = step;
    report.resource = status;
    undo();
    return report;
  };
  if (!control_.complete() || !platform_.complete() || !input.dcvs || input.start.chip != control_.chip ||
      (control_.power != PowerControl::Gmu && control_.power != PowerControl::LegacyGmu) || (control_.power == PowerControl::Gmu && !control_.hfi)) [[unlikely]] {
    report.failed = ResumeStep::Input;
    return report;
  }
  const ChipInfo& chip = *control_.chip;
  AdrenoGmuRegisterMap& map = *control_.map;
  driver::IResourceControl& resources = *platform_.resources;
  const PlatformDevice& gmu = *platform_.gmu;
  const bool a8xx = generation(chip) == Generation::A8xx;

  // 1. Runtime-PM references: CX, and GX except on A8xx.
  ResourceStatus status = resources.power_on(gmu, kCx);
  if (status != ResourceStatus::Ok) [[unlikely]] return fail(ResumeStep::CxDomain, status);
  state_.cx = true;
  if (!a8xx) {
    status = resources.power_on(gmu, kGx);
    if (status != ResourceStatus::Ok) [[unlikely]] return fail(ResumeStep::GxDomain, status);
    state_.gx = true;
  }
  // 2. Clock rates, then every GMU clock in binding order.
  status = resources.clock_set_rate(gmu, kGmuClock, kGmuClockHz);
  if (status != ResourceStatus::Ok) [[unlikely]] return fail(ResumeStep::ClockRate, status);
  if (gmu.reference(PlatformReferenceKind::Clock, kHubClock)) {
    status = resources.clock_set_rate(gmu, kHubClock, hub_clock_hz(chip));
    if (status != ResourceStatus::Ok) [[unlikely]] return fail(ResumeStep::ClockRate, status);
  }
  for (const PlatformReference* clock = clock_at(gmu, 0); clock; clock = clock_at(gmu, state_.clocks_enabled)) {
    status = resources.clock_enable(gmu, clock->name.view());
    if (status != ResourceStatus::Ok) [[unlikely]] return fail(ResumeStep::Clock, status);
    ++state_.clocks_enabled;
  }
  // 3. Secure init, once per system boot; a failed call is fatal.
  if (!secure_done_) {
    secure_ = secure_init(map, chip, input.secure);
    if (!secure_.ok()) [[unlikely]] {
      report.secure = secure_;
      return fail(ResumeStep::SecureInit);
    }
    secure_done_ = true;
  }
  report.secure = secure_;
  // 4. A8xx slices.
  report.slice_mask = read_slice_mask(map, chip);
  // 5. DDR up while the GMU boots.
  status = vote_bandwidth(input.bandwidth_kbytes);
  if (status != ResourceStatus::Ok) [[unlikely]] return fail(ResumeStep::Bandwidth, status);
  state_.bandwidth = true;
  // 6. AO interrupts.
  control_.interrupts->unmask_gmu_line();
  control_.lines->set_enabled(GmuLine::Gmu, true);
  // 7. Warm or cold boot (cold unless the caller allows the TCM-retention shortcut).
  GmuStartInput start = input.start;
  HfiStartInput hfi = input.hfi;
  if (input.allow_warm_boot) {
    start.boot = choose_boot_kind(map, chip, control_.power, true);
    hfi.boot_state = start.boot == GmuBootKind::Warm ? BootState::Warm : BootState::Cold;
  }
  report.boot = start.boot;
  // 8. Firmware start.
  state_.firmware_running = true;   // from here a failure stops the RSC and disables the line
  report.start = start_gmu_firmware(map, *control_.rpmh, *control_.oob, *control_.time, start);
  if (!report.start.ok()) [[unlikely]] return fail(ResumeStep::FirmwareStart);
  // 9. HFI start.
  report.hfi = control_.power == PowerControl::LegacyGmu ? start_hfi_legacy(*control_.hfi, chip, hfi) : start_hfi_v2(*control_.hfi, chip, hfi);
  if (report.hfi.result != HfiResult::Ok) [[unlikely]] return fail(ResumeStep::HfiStart);
  // 10. GMU-to-host interrupts.
  control_.interrupts->unmask_hfi_line();
  control_.lines->set_enabled(GmuLine::Hfi, true);
  // 11. The remembered frequency, sent again (Linux does not fail the resume on it; reported).
  report.dcvs = input.dcvs->restore_after_resume();
  // 12. The GMU votes bandwidth itself: drop the host's vote.
  if (input.gmu_scales_bandwidth) {
    (void)vote_bandwidth(0);
    state_.bandwidth = false;
  }
  // 13. LLC slices.
  if (input.llc) report.llc = input.llc->activate(map);
  return report;
}

ResourceStatus AdrenoGmuPowerCycle::power_down() {
  ResourceStatus first = ResourceStatus::Ok;
  const auto note = [&first](ResourceStatus status) {
    if (first == ResourceStatus::Ok && status != ResourceStatus::Ok) first = status;
  };
  if (!platform_.complete() || !control_.complete()) [[unlikely]] return ResourceStatus::Failed;
  driver::IResourceControl& resources = *platform_.resources;
  const PlatformDevice& gmu = *platform_.gmu;
  // The bandwidth vote (the GPU OPP cleared).
  note(vote_bandwidth(0));
  state_.bandwidth = false;
  // GX: drop the reference (A6xx/A7xx); A8xx forces a GX collapse when the GMU left it on.
  if (state_.gx) {
    note(resources.power_off(gmu, kGx));
    state_.gx = false;
  } else if (generation(*control_.chip) == Generation::A8xx && gx_is_on(*control_.map, *control_.chip, control_.power)) {
    const ResourceStatus on = resources.power_on(gmu, kGx);
    note(on);
    if (on == ResourceStatus::Ok) {
      note(platform_.domains ? platform_.domains->synchronized_off(gmu, kGx) : ResourceStatus::Unsupported);
      note(resources.power_off(gmu, kGx));
    }
  }
  disable_clocks(resources, gmu, state_.clocks_enabled);
  state_.clocks_enabled = 0;
  if (state_.cx) {
    note(resources.power_off(gmu, kCx));
    state_.cx = false;
  }
  state_.firmware_running = false;
  return first;
}

SlumberReport AdrenoGmuPowerCycle::suspend(const SlumberInput& input, AdrenoGmuLlc* llc) {
  if (llc) llc->deactivate();
  const SlumberReport report = slumber(control_, input);
  if (report.failed != SlumberStep::Input) {
    (void)power_down();
    ++suspends_;
  }
  return report;
}

AdrenoGmuPowerCycle::RecoveryReport AdrenoGmuPowerCycle::recover(bool gmu_hung, AdrenoGmuLlc* llc) {
  RecoveryReport report;
  if (!control_.complete() || !platform_.complete()) [[unlikely]] {
    report.stop.failed = SlumberStep::Input;
    report.cx_off = ResourceStatus::Failed;
    return report;
  }
  // 1. Halt the SQE while GX still answers.
  if (gx_is_on(*control_.map, *control_.chip, control_.power)) {
    AdrenoGmuSqe::halt(*control_.map);
    report.sqe_halted = true;
  }
  // 3. Stop the GMU (forced off when hung) and power down.
  SlumberInput input;
  input.gmu_hung = gmu_hung;
  input.gpu_hung = true;
  report.stop = suspend(input, llc);
  // 4. Make GX and CX really lose state.
  report.cx_off = platform_.domains ? platform_.domains->force_off_and_wait(*platform_.gmu, kCx, kCxForceOffTimeoutUs) : ResourceStatus::Unsupported;
  return report;
}

// ------------------------------------------------------------------------------------------------------------------------------ wrapper

ResourceStatus AdrenoGmuWrapperPower::clocks(const PlatformDevice& device, bool enable, uint32_t* done) {
  driver::IResourceControl& resources = *platform_.resources;
  if (!enable) {
    disable_clocks(resources, device, *done);
    *done = 0;
    return ResourceStatus::Ok;
  }
  *done = 0;
  for (const PlatformReference* clock = clock_at(device, 0); clock; clock = clock_at(device, *done)) {
    const ResourceStatus status = resources.clock_enable(device, clock->name.view());
    if (status != ResourceStatus::Ok) [[unlikely]] return status;
    ++*done;
  }
  return ResourceStatus::Ok;
}

AdrenoGmuWrapperPower::Report AdrenoGmuWrapperPower::power_up(const FrequencyTable& gpu_table, uint64_t fast_hz, AdrenoGmuLlc* llc) {
  Report report;
  if (!map_ || !chip_ || !time_ || !platform_.complete() || gpu_table.count < 2) [[unlikely]] {
    report.resource = ResourceStatus::Failed;
    return report;
  }
  driver::IResourceControl& resources = *platform_.resources;
  const PlatformDevice& gmu = *platform_.gmu;
  const PlatformDevice& gpu = *platform_.gpu;
  // The lowest OPP at or above the fast rate (the highest when none is); entry 0 is the "off" level.
  uint64_t hz = gpu_table.entry[gpu_table.count - 1].hz;
  for (uint32_t i = 1; i < gpu_table.count; ++i) {
    if (gpu_table.entry[i].hz >= fast_hz) {
      hz = gpu_table.entry[i].hz;
      break;
    }
  }
  uint32_t gpu_clocks = 0, gmu_clocks = 0;
  bool cx = false, gx = false;
  const auto undo = [&](ResourceStatus status) {
    (void)clocks(gmu, false, &gmu_clocks);
    (void)clocks(gpu, false, &gpu_clocks);
    if (gx) (void)resources.power_off(gmu, kGx);
    if (cx) (void)resources.power_off(gmu, kCx);
    (void)resources.set_operating_point(gpu, 0, 0);
    report.resource = status;
    return report;
  };
  // The voltage comes from the platform's OPP table (0: "the table's for that frequency").
  ResourceStatus status = resources.set_operating_point(gpu, hz, 0);
  if (status != ResourceStatus::Ok) [[unlikely]] {
    report.resource = status;
    return report;
  }
  status = resources.power_on(gmu, kCx);
  if (status != ResourceStatus::Ok) [[unlikely]] return undo(status);
  cx = true;
  status = resources.power_on(gmu, kGx);
  if (status != ResourceStatus::Ok) [[unlikely]] return undo(status);
  gx = true;
  status = clocks(gpu, true, &gpu_clocks);
  if (status != ResourceStatus::Ok) [[unlikely]] return undo(status);
  status = clocks(gmu, true, &gmu_clocks);
  if (status != ResourceStatus::Ok) [[unlikely]] return undo(status);
  if (chip_->chip == Chip::A619) report.sptprac_failed = !sptprac_enable(*map_, *time_);
  if (llc) (void)llc->activate(*map_);
  powered_ = true;
  return report;
}

AdrenoGmuWrapperPower::Report AdrenoGmuWrapperPower::power_down(AdrenoGmuLlc* llc) {
  Report report;
  if (!powered_ || !platform_.complete()) [[unlikely]] {
    report.resource = ResourceStatus::Failed;
    return report;
  }
  driver::IResourceControl& resources = *platform_.resources;
  const PlatformDevice& gmu = *platform_.gmu;
  const PlatformDevice& gpu = *platform_.gpu;
  if (llc) llc->deactivate();
  report.halt = halt_bus(*map_, *chip_, PowerControl::Wrapper, *time_, true);
  if (chip_->chip == Chip::A619) report.sptprac_failed = !sptprac_disable(*map_, *time_);
  uint32_t count = gpu.reference_count_of(PlatformReferenceKind::Clock);
  (void)clocks(gpu, false, &count);
  count = gmu.reference_count_of(PlatformReferenceKind::Clock);
  (void)clocks(gmu, false, &count);
  ResourceStatus status = resources.power_off(gmu, kGx);
  report.resource = status;
  status = resources.set_operating_point(gpu, 0, 0);
  if (report.resource == ResourceStatus::Ok) report.resource = status;
  status = resources.power_off(gmu, kCx);
  if (report.resource == ResourceStatus::Ok) report.resource = status;
  powered_ = false;
  return report;
}

HaltReport AdrenoGmuWrapperPower::reset() {
  const HaltReport halt = halt_bus(*map_, *chip_, PowerControl::Wrapper, *time_, true);
  (void)software_reset(*map_, *chip_, *time_, true);
  (void)software_reset(*map_, *chip_, *time_, false);
  return halt;
}

}  // namespace hardware::adreno_gmu
