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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcInit.hpp"

namespace hardware::amd_navi3x {

namespace {

constexpr const char* kStepNames[kGcStepCount] = {
    "backdoor-autoload", "imu-direct", "bootload-wait", "cp-caches", "addr-config", "rs64-start", "gfxhub",
    "golden", "smu-firmware", "constants", "cp-architecture", "cp-doorbell-routing", "rlc-resume", "gui-idle-off", "cp-direct-load",
    "cp-doorbell-ranges", "cp-unhalt", "kiq", "map-queues", "ring-tests", "imu-version", "interrupts",
};

}  // namespace

const char* gc_step_name(GcStep step) {
  const uint32_t index = static_cast<uint32_t>(step);
  return index < kGcStepCount ? kStepNames[index] : "none";
}

bool GcStepPlan::contains(GcStep step) const {
  for (uint32_t i = 0; i < count; ++i) {
    if (steps[i] == step) return true;
  }
  return false;
}

bool plan_gc_init(const GcInitOptions& options, GcStepPlan* out) {
  if (!out) [[unlikely]] return false;
  *out = GcStepPlan{};
  using amd_core::FirmwareLoadMethod;
  const bool psp = options.load == FirmwareLoadMethod::kPsp;
  const bool backdoor = options.load == FirmwareLoadMethod::kRlcBackdoorAuto;
  const bool direct = options.load == FirmwareLoadMethod::kDirect;
  if (!psp && !backdoor && !direct) [[unlikely]] return false;
  const bool rs64 = options.cp == CpArchitecture::kRs64;

  auto add = [out](GcStep step, bool when) {
    if (when) out->steps[out->count++] = step;
  };
  // Step 1 (with the RAM table of 8.5 on the discrete chips that have one, and step 3's wait).
  add(GcStep::kBackdoorAutoload, backdoor);
  add(GcStep::kImuDirect, direct && options.power_management);
  add(GcStep::kBootloadWait, psp);
  add(GcStep::kCpCaches, backdoor);
  add(GcStep::kAddrConfig, true);
  add(GcStep::kRs64Start, psp && rs64);
  add(GcStep::kGfxHub, true);
  add(GcStep::kGolden, true);
  add(GcStep::kSmuFirmware, direct || (backdoor && options.power_management));
  add(GcStep::kConstants, true);
  // Step 10 only matters for RS64 files: F32 is the reset state of both selects.
  add(GcStep::kCpArchitecture, !psp && rs64);
  add(GcStep::kCpDoorbellRouting, options.nbio == NbioModel::kNbio43);
  add(GcStep::kRlcResume, true);
  add(GcStep::kGuiIdleOff, !options.apu);
  add(GcStep::kCpDirectLoad, direct);
  add(GcStep::kCpDoorbellRanges, true);
  add(GcStep::kCpUnhalt, true);
  add(GcStep::kKiq, true);
  add(GcStep::kMapQueues, true);
  add(GcStep::kRingTests, true);
  add(GcStep::kImuVersion, !options.imu_version_known);
  add(GcStep::kInterrupts, true);
  return true;
}

GcInitResult AmdNavi3xGcInit::init() {
  if (done_ != 0 || plan_.count == 0) [[unlikely]] return GcInitResult{false, GcStep::kCount};
  for (uint32_t i = 0; i < plan_.count; ++i) {
    const GcStep step = plan_.steps[i];
    if (!steps_.run(step)) [[unlikely]] {
      undo_from(done_);
      return GcInitResult{false, step};
    }
    done_ = i + 1;
  }
  suspended_ = false;
  return GcInitResult{};
}

void AmdNavi3xGcInit::undo_from(uint32_t done) {
  for (uint32_t i = done; i > 0; --i) steps_.undo(plan_.steps[i - 1]);
  done_ = 0;
}

void AmdNavi3xGcInit::fini() {
  undo_from(done_);
  suspended_ = false;
}

bool AmdNavi3xGcInit::suspend() {
  if (done_ == 0 || suspended_) [[unlikely]] return false;
  undo_from(done_);
  suspended_ = true;
  return true;
}

GcInitResult AmdNavi3xGcInit::restart_from(GcStep first) {
  if (!initialised() || suspended_) [[unlikely]] return GcInitResult{false, GcStep::kCount};
  uint32_t from = plan_.count;
  for (uint32_t i = 0; i < plan_.count; ++i) {
    // (the plan keeps the order of the GcStep values)
    if (static_cast<uint8_t>(plan_.steps[i]) >= static_cast<uint8_t>(first)) {
      from = i;
      break;
    }
  }
  done_ = from;
  for (uint32_t i = from; i < plan_.count; ++i) {
    const GcStep step = plan_.steps[i];
    if (!steps_.run(step)) [[unlikely]] {
      for (uint32_t j = i; j > from; --j) steps_.undo(plan_.steps[j - 1]);
      done_ = from;
      return GcInitResult{false, step};
    }
    done_ = i + 1;
  }
  return GcInitResult{};
}

GcInitResult AmdNavi3xGcInit::resume() {
  if (!suspended_) [[unlikely]] return GcInitResult{false, GcStep::kCount};
  GcInitResult result = init();
  // A failed resume leaves nothing running: init() undid what it got to. The block stays "suspended" so that a later fini() does
  // nothing more and the recovery can try the resume again.
  if (result.ok) suspended_ = false;
  return result;
}

}  // namespace hardware::amd_navi3x
