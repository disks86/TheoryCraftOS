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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRgmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

using driver::PlatformDevice;
using driver::PlatformReference;
using driver::PlatformReferenceKind;
using driver::ResourceStatus;
using namespace reg::gmu;
using namespace rgmu_reg;

constexpr StringView kCx("cx"), kGmuClock("gmu");

const PlatformReference* clock_at(const PlatformDevice& device, uint32_t n) {
  uint32_t seen = 0;
  for (const PlatformReference& reference : device.reference_view()) {
    if (reference.kind != PlatformReferenceKind::Clock) continue;
    if (seen++ == n) return &reference;
  }
  return nullptr;
}

}  // namespace

const char* rgmu_status_name(RgmuStatus status) {
  switch (status) {
    case RgmuStatus::Ok: return "ok";
    case RgmuStatus::NotRgmu: return "not an RGMU chip";
    case RgmuStatus::Window: return "gmu window too small";
    case RgmuStatus::BadImage: return "bad firmware image";
    case RgmuStatus::LoadFailed: return "firmware load failed";
    case RgmuStatus::InitTimeout: return "firmware init timeout";
  }
  return "unknown";
}

// ------------------------------------------------------------------------------------------------------------------- interrupts

void AdrenoGmuRgmuInterrupts::unmask() {
  map_->gmu_write(kGmuGmu2hostIntrClr, 0xffffffffu);
  map_->gmu_write(kGmuAoHostInterruptClr, 0xffffffffu);
  map_->gmu_write(kGmuGmu2hostIntrMask, ~kRgmuOobErrors);
  map_->gmu_write(kGmuAoHostInterruptMask, ~kRgmuAoFenceError);
}

void AdrenoGmuRgmuInterrupts::mask_all() {
  map_->gmu_write(kGmuGmu2hostIntrMask, 0xffffffffu);
  map_->gmu_write(kGmuAoHostInterruptMask, 0xffffffffu);
  map_->gmu_write(kGmuGmu2hostIntrClr, 0xffffffffu);
  map_->gmu_write(kGmuAoHostInterruptClr, 0xffffffffu);
}

bool AdrenoGmuRgmuInterrupts::on_oob_line() {
  if (!map_) [[unlikely]] return false;
  const uint32_t errors = map_->gmu_read(kGmuGmu2hostIntrInfo) & kRgmuOobErrors;
  if (errors == 0) return false;
  map_->gmu_write(kGmuGmu2hostIntrClr, errors);
  __atomic_add_fetch(&errors_, 1, __ATOMIC_RELAXED);
  __atomic_store_n(&last_error_bits_, errors, __ATOMIC_RELAXED);
  if (errors & kRgmuFirmwareError) __atomic_or_fetch(&faults_, kRgmuFaultFirmware, __ATOMIC_RELEASE);
  if (errors & ~kRgmuFirmwareError) __atomic_add_fetch(&unhandled_, 1, __ATOMIC_RELAXED);
  return true;
}

bool AdrenoGmuRgmuInterrupts::on_rgmu_line() {
  if (!map_) [[unlikely]] return false;
  const uint32_t status = map_->gmu_read(kGmuAoHostInterruptStatus);
  if (status == 0) return false;
  if (status & kRgmuAoFenceError) {
    __atomic_store_n(&last_fence_status_, map_->gmu_read(kGmuAhbFenceStatus), __ATOMIC_RELAXED);
    __atomic_add_fetch(&fence_errors_, 1, __ATOMIC_RELAXED);
  }
  if (status & ~kRgmuAoFenceError) __atomic_add_fetch(&unhandled_, 1, __ATOMIC_RELAXED);
  map_->gmu_write(kGmuAoHostInterruptClr, status);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- sequences

RgmuStartReport rgmu_start(AdrenoGmuRegisterMap& map, const ChipInfo& chip, ConstByteView firmware, bool ifpc, driver::ITimeSource& time,
                           AdrenoGmuRgmuInterrupts& irq) {
  RgmuStartReport report;
  if (chip.power != PowerControl::Rgmu) [[unlikely]] {
    report.status = RgmuStatus::NotRgmu;
    return report;
  }
  if (!map.gmu_covers(kGmuAoRgmuGlmHwCrcDisable) || !map.gmu_covers(kRgmuCxPccInitResult)) [[unlikely]] {
    report.status = RgmuStatus::Window;
    return report;
  }
  AdrenoGmuImage image;
  if (image.parse_raw(firmware) != GmuImageStatus::Ok) [[unlikely]] {
    report.status = RgmuStatus::BadImage;
    return report;
  }
  // 1. Retention, then the whole image from CM3_ITCM_START.
  map.gmu_write(kGmuGeneral7, 1);
  if (load_gmu_image(map, image, gmu_layout(chip)) != GmuLoadStatus::Ok) [[unlikely]] {
    report.status = RgmuStatus::LoadFailed;
    return report;
  }
  // 2. IFPC.
  if (ifpc) {
    map.gmu_write(kGmuPwrColInterFrameHyst, kRgmuIfpcHysteresis);
    map.gmu_write(kGmuPwrColInterFrameCtrl, 1);
  }
  // 3. Interrupt enables.
  map.gmu_write(kRgmuCxIntrGenEn, kRgmuIntrGenEnValue);
  map.gmu_write(kGmuAoInterruptEn, kRgmuAoInterruptEn);
  map.gmu_write(kGmuHost2gmuIntrEn2, kRgmuHost2GmuEn2);
  map.gmu_write(kGmuHost2gmuIntrEn3, kRgmuHost2GmuEn3);
  // 4. The fence range, allow mode.
  map.gmu_write(kGmuAhbFenceRange0, kRgmuFenceRange);
  map.gmu_write(kGmuAoAhbFenceCtrl, 0);
  // 5. BCL hardware interface on (KGSL does it on every start).
  map.gmu_write(kGmuAoRgmuGlmHwCrcDisable, 0);
  // 6. Release the core and wait for its init.
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  map.gmu_write(kRgmuCxPccCtrl, 0);
  map.gmu_write(kRgmuCxPccCtrl, 1);
  if (!map.gmu_poll(kRgmuCxPccInitResult, 1, 1, time, kRgmuInitTimeoutUs, kRgmuPollUs, &report.init_result)) [[unlikely]] {
    map.gmu_write(kRgmuCxPccCtrl, 0);
    report.status = RgmuStatus::InitTimeout;
    return report;
  }
  report.firmware_version = map.gmu_read(kGmuGeneral0);
  // 7. Error messages and FENCE_ERR unmasked.
  irq.unmask();
  return report;
}

RgmuStopReport rgmu_stop(AdrenoGmuRegisterMap& map, bool ifpc, driver::ITimeSource& time) {
  RgmuStopReport report;
  map.gmu_write(kGmuCxGmuPowerCounterEnable, 0);
  map.gmu_write(kGmuAoRgmuGlmHwCrcDisable, 1);
  report.bcl_timeout = !map.gmu_poll(kGmuAoRgmuGlmSleepStatus, kRgmuGlmCrcDisableAck, kRgmuGlmCrcDisableAck, time, kRgmuGlmTimeoutUs, kRgmuPollUs);
  (void)map.gmu_update(kGmuAoRgmuGlmSleepCtrl, kRgmuGlmSleepValid, 0);
  map.gpu_write(reg::gpu::kGbifHalt, 2);
  report.gbif_timeout = !map.gpu_poll(reg::gpu::kGbifHaltAck, 2, 2, time, kHaltTimeoutUs, kHaltPollUs);
  map.gpu_write(reg::gpu::kGbifHalt, 0);
  if (ifpc) {
    report.gx_timeout = !map.gmu_poll(kGmuSptpracPwrClkStatusA6xx, kRgmuGxOff, kRgmuGxOff, time, kRgmuGxOffTimeoutUs, kRgmuPollUs);
  }
  map.gpu_write(kRbbmBlockGxRetentionCntl, 0);
  return report;
}

void rgmu_fault_halt(AdrenoGmuRegisterMap& map) {
  map.gmu_write(kRgmuCxPccCtrl, 0);
  map.gmu_write(kGmuAoAhbFenceCtrl, 0);
}

bool rgmu_gx_is_on(AdrenoGmuRegisterMap& map) { return (map.gmu_read(kGmuSptpracPwrClkStatusA6xx) & kRgmuGxOff) == 0; }

// ------------------------------------------------------------------------------------------------------------------- power

void AdrenoGmuRgmuPower::undo() {
  driver::IResourceControl& resources = *platform_.resources;
  const PlatformDevice& gmu = *platform_.gmu;
  while (clocks_ != 0) {
    const PlatformReference* clock = clock_at(gmu, --clocks_);
    if (clock) (void)resources.clock_disable(gmu, clock->name.view());
  }
  if (cx_) (void)resources.power_off(gmu, kCx);
  cx_ = false;
}

AdrenoGmuRgmuPower::Report AdrenoGmuRgmuPower::power_up(ConstByteView firmware, bool ifpc) {
  Report report;
  const auto fail = [&](Step step, ResourceStatus status) {
    report.failed = step;
    report.resource = status;
    undo();
    return report;
  };
  if (!map_ || !chip_ || !time_ || !irq_ || !lines_ || !platform_.resources || !platform_.gmu || powered_ || chip_->power != PowerControl::Rgmu)
      [[unlikely]] {
    report.failed = Step::Input;
    return report;
  }
  driver::IResourceControl& resources = *platform_.resources;
  const PlatformDevice& gmu = *platform_.gmu;
  ResourceStatus status = resources.power_on(gmu, kCx);
  if (status != ResourceStatus::Ok) [[unlikely]] return fail(Step::CxDomain, status);
  cx_ = true;
  status = resources.clock_set_rate(gmu, kGmuClock, kRgmuClockHz);
  if (status != ResourceStatus::Ok) [[unlikely]] return fail(Step::ClockRate, status);
  for (const PlatformReference* clock = clock_at(gmu, 0); clock; clock = clock_at(gmu, clocks_)) {
    status = resources.clock_enable(gmu, clock->name.view());
    if (status != ResourceStatus::Ok) [[unlikely]] return fail(Step::Clock, status);
    ++clocks_;
  }
  report.start = rgmu_start(*map_, *chip_, firmware, ifpc, *time_, *irq_);
  if (!report.start.ok()) [[unlikely]] {
    irq_->mask_all();
    return fail(Step::Start, ResourceStatus::Ok);
  }
  lines_->set_enabled(GmuLine::Hfi, true);   // kgsl_oob
  lines_->set_enabled(GmuLine::Gmu, true);   // kgsl_rgmu
  ifpc_ = ifpc;
  powered_ = true;
  return report;
}

AdrenoGmuRgmuPower::Report AdrenoGmuRgmuPower::power_down() {
  Report report;
  if (!powered_) [[unlikely]] {
    report.failed = Step::Input;
    return report;
  }
  lines_->set_enabled(GmuLine::Gmu, false);
  lines_->set_enabled(GmuLine::Hfi, false);
  irq_->mask_all();
  report.stop = rgmu_stop(*map_, ifpc_, *time_);
  driver::IResourceControl& resources = *platform_.resources;
  const PlatformDevice& gmu = *platform_.gmu;
  while (clocks_ != 0) {
    const PlatformReference* clock = clock_at(gmu, --clocks_);
    if (!clock) continue;
    const ResourceStatus status = resources.clock_disable(gmu, clock->name.view());
    if (status != ResourceStatus::Ok && report.resource == ResourceStatus::Ok) [[unlikely]] report.resource = status;
  }
  const ResourceStatus status = resources.power_off(gmu, kCx);
  if (status != ResourceStatus::Ok && report.resource == ResourceStatus::Ok) [[unlikely]] report.resource = status;
  cx_ = false;
  powered_ = false;
  return report;
}

AdrenoGmuRgmuPower::Report AdrenoGmuRgmuPower::recover() {
  if (map_ && powered_) rgmu_fault_halt(*map_);
  return power_down();
}

}  // namespace hardware::adreno_gmu
