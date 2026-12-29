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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcSteps.hpp"

namespace hardware::amd_navi3x {

namespace gcr = reg::gc;
using amd_core::FirmwareLoadMethod;

GcInitOptions AmdNavi3xGcSteps::options(bool power_management, bool mes_kiq, bool imu_version_known) const {
  GcInitOptions o;
  o.load = in_.load;
  o.cp = in_.cp;
  o.apu = in_.chip && in_.chip->apu;
  o.nbio = in_.nbio ? in_.nbio->model() : NbioModel::kUnknown;
  o.power_management = power_management;
  o.mes_kiq = mes_kiq;
  o.imu_version_known = imu_version_known;
  return o;
}

bool AmdNavi3xGcSteps::load_ok(LoadError e) {
  if (e != LoadError::None) [[unlikely]] {
    facts_.load_error = e;
    return false;
  }
  return true;
}

bool AmdNavi3xGcSteps::run_backdoor() {
  if (!in_.autoload || !in_.imu || !in_.chip) [[unlikely]] return load_ok(LoadError::NotApplicable);
  BackdoorStart start;
  start.gc = in_.gc;
  start.apu = in_.chip->apu;
  start.vram = in_.vram;
  start.imu = in_.imu;
  start.apu_power = in_.imu_power;
  return load_ok(start_backdoor_autoload(gc_, time_, *in_.autoload, in_.autoload_gpu, start));
}

bool AmdNavi3xGcSteps::run_imu_direct() {
  if (!in_.imu || !in_.chip || (in_.chip->apu && !in_.imu_power)) [[unlikely]] return load_ok(LoadError::NotApplicable);
  imu_load(gc_, *in_.imu);
  imu_setup(gc_, !in_.chip->apu);   // debug mode on the discrete chips (16.5)
  if (!load_ok(imu_start(gc_, time_, in_.chip->apu ? in_.imu_power : nullptr))) [[unlikely]] return false;
  set_gpa_override(gc_);
  return true;
}

bool AmdNavi3xGcSteps::run_cp_caches() {
  if (!in_.autoload || !in_.images) [[unlikely]] return load_ok(LoadError::NotApplicable);
  CpCacheTargets targets;
  if (!load_ok(autoload_cp_targets(*in_.autoload, in_.autoload_gpu, *in_.images, &targets))) [[unlikely]] return false;
  return load_ok(setup_cp_caches(gc_, time_, in_.cp, targets, in_.gfx_pipes));
}

bool AmdNavi3xGcSteps::run_gfxhub() {
  if (!in_.gfxhub || !in_.hub_config || !in_.hdp) [[unlikely]] {
    facts_.hub_status = HubStatus::kBadConfig;
    return false;
  }
  facts_.hub_status = in_.gfxhub->enable(*in_.hub_config, *in_.hdp, time_, &facts_.vm_context_cntl);
  if (facts_.hub_status != HubStatus::kOk) [[unlikely]] return false;
  // The fault defaults of 9.4: interrupts on every context.
  facts_.hub_status = in_.gfxhub->set_fault_interrupts(true);
  if (facts_.hub_status != HubStatus::kOk) [[unlikely]] {
    (void)in_.gfxhub->disable();
    return false;
  }
  return true;
}

bool AmdNavi3xGcSteps::run_cp_direct_load() {
  if (!in_.direct) [[unlikely]] return load_ok(LoadError::NotApplicable);
  const CpDirectImages& d = *in_.direct;
  if (in_.cp == CpArchitecture::kF32) {
    constexpr CpEngine kEngines[3] = {CpEngine::kPfp, CpEngine::kMe, CpEngine::kMec};
    for (uint32_t i = 0; i < 3; ++i) {
      if (!load_ok(direct_load_f32(gc_, time_, kEngines[i], d.code[i], d.jump_table[i], d.version[i]))) [[unlikely]] return false;
    }
    return true;
  }
  // RS64 (8.8 with 8.6's caches): the caches at the copies, then the program counters and reset pulses of 8.7.
  if (!load_ok(setup_cp_caches(gc_, time_, CpArchitecture::kRs64, d.rs64, in_.gfx_pipes))) [[unlikely]] return false;
  start_rs64(gc_, d.rs64.pfp.start_address, d.rs64.me.start_address, d.rs64.mec.start_address);
  return true;
}

void AmdNavi3xGcSteps::program_doorbell_ranges() {
  gc_.write<gcr::CpRbDoorbellRangeLower>(doorbell::cp_range_value(doorbell::kGfxRing0));
  gc_.write<gcr::CpRbDoorbellRangeUpper>(doorbell::cp_range_value(doorbell::kUserGfxLast));
  gc_.write<gcr::CpMecDoorbellRangeLower>(doorbell::cp_range_value(doorbell::kKiq));
  gc_.write<gcr::CpMecDoorbellRangeUpper>(doorbell::cp_range_value(doorbell::kUserComputeLast));
}

bool AmdNavi3xGcSteps::run(GcStep step) {
  if (!in_.chip) [[unlikely]] return false;
  switch (step) {
    case GcStep::kBackdoorAutoload:
      return run_backdoor();
    case GcStep::kImuDirect:
      return run_imu_direct();
    case GcStep::kBootloadWait:
      return load_ok(wait_bootload(gc_, time_, in_.chip->apu));
    case GcStep::kCpCaches:
      return run_cp_caches();
    case GcStep::kAddrConfig: {
      const uint32_t raw = gc_.read<gcr::GbAddrConfig>();
      if (raw == 0xFFFFFFFFu || gc_.faulted()) [[unlikely]] return false;   // GC not powered, or off the bus
      facts_.addr_config = decode_addr_config(raw);
      facts_.fixed = fixed_config(in_.chip->apu);
      return true;
    }
    case GcStep::kRs64Start:
      start_rs64(gc_, in_.pfp_start, in_.me_start, in_.mec_start);
      return !gc_.faulted();
    case GcStep::kGfxHub:
      return run_gfxhub();
    case GcStep::kGolden:
      return apply_golden(gc_, in_.gc, in_.sriov);
    case GcStep::kSmuFirmware:
      return host_.load_smu_firmware();
    case GcStep::kConstants:
      return program_constants(gc_, in_.limits, in_.gfx_pipes, &facts_.constants);
    case GcStep::kCpArchitecture:
      if (in_.cp == CpArchitecture::kRs64) select_rs64(gc_);
      return !gc_.faulted();
    case GcStep::kCpDoorbellRouting:
      return in_.nbio && in_.nbio->route_cp() == NbioStatus::kOk;
    case GcStep::kRlcResume:
      return load_ok(rlc_resume(gc_, time_, in_.rlc));
    case GcStep::kGuiIdleOff:
      set_gui_idle_interrupt(gc_, false);
      return !gc_.faulted();
    case GcStep::kCpDirectLoad:
      return run_cp_direct_load();
    case GcStep::kCpDoorbellRanges:
      program_doorbell_ranges();
      return !gc_.faulted();
    case GcStep::kCpUnhalt:
      run_gfx(gc_, time_, in_.cp, true);
      run_compute(gc_, in_.cp, true);
      return !gc_.faulted();
    case GcStep::kKiq:
      return host_.start_kiq();
    case GcStep::kMapQueues:
      return host_.map_kernel_queues();
    case GcStep::kRingTests:
      return host_.test_rings();
    case GcStep::kImuVersion:
      facts_.imu_version = gc_.read<gcr::GfxImuScratch0>();
      return !gc_.faulted();
    case GcStep::kInterrupts:
      return set_cp_interrupts(gc_, in_.interrupts, true);
    case GcStep::kCount:
      break;
  }
  return false;
}

void AmdNavi3xGcSteps::undo(GcStep step) {
  switch (step) {
    case GcStep::kCpUnhalt:
      run_compute(gc_, in_.cp, false);
      run_gfx(gc_, time_, in_.cp, false);
      break;
    case GcStep::kGfxHub:
      if (in_.gfxhub) (void)in_.gfxhub->disable();
      break;
    case GcStep::kRlcResume:
      if (in_.rlc.load != FirmwareLoadMethod::kPsp) rlc_stop(gc_);
      break;
    case GcStep::kKiq:
      host_.stop_kiq();
      break;
    case GcStep::kMapQueues:
      host_.unmap_kernel_queues();
      break;
    case GcStep::kInterrupts:
      (void)set_cp_interrupts(gc_, in_.interrupts, false);
      break;
    default:
      break;   // reads, waits and one-shot writes: nothing to reverse (header comment)
  }
}

}  // namespace hardware::amd_navi3x
