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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSlumber.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

using namespace reg::gmu;

// AHB_FENCE_STATUS_CLR: both drop bits and the error bit (section 15.6 step 5).
constexpr uint32_t kFenceStatusClearAll = 0x7;

// The interrupt lines off and both masks to all-ones (sections 15.5 step 6, 15.6 step 2): lines first, so no routine runs against a half-masked
// block.
void quiesce_interrupts(const GmuControl& c) {
  c.lines->set_enabled(GmuLine::Gmu, false);
  c.lines->set_enabled(GmuLine::Hfi, false);
  c.interrupts->mask_all();
}

void gemnoc_workaround(const GmuControl& c) {
  if (needs_gemnoc_workaround(*c.chip)) c.map->gmu_write(c.map->set().cx_falnext_intf, 1);
}

// SPTPRAC is host-controlled only on legacy chips (section 15.5); elsewhere there is nothing to switch off.
bool disable_sptprac_if_host_owned(const GmuControl& c) {
  if (c.power != PowerControl::LegacyGmu) return true;
  return sptprac_disable(*c.map, *c.time);
}

}  // namespace

const char* slumber_step_name(SlumberStep step) {
  static constexpr const char* kNames[] = {"none", "input", "gmu hung", "dummy oob", "idle wait", "bus halt", "slumber notification", "cx busy"};
  const auto index = static_cast<uint8_t>(step);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

bool wait_for_idle(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, IdleLevel idle, driver::ITimeSource& time) {
  const uint64_t start = time.now_us();
  for (;;) {
    if (idle_level_reached(map, chip, power, idle)) return true;
    if (time.now_us() - start >= kIdleWaitUs) [[unlikely]] return idle_level_reached(map, chip, power, idle);
    time.delay_us(kIdlePollUs);
  }
}

ForcedOffReport forced_off(const GmuControl& c) {
  ForcedOffReport report;
  AdrenoGmuRegisterMap& map = *c.map;
  // 1. Drop a keepalive the hang interrupt may have taken.
  set_keepalive(map, false);
  // 2. Queues and interrupts.
  c.queues->reset_indices();
  quiesce_interrupts(c);
  // 3. SPTPRAC and the GEMNoC workaround.
  report.sptprac_disabled = disable_sptprac_if_host_owned(c);
  gemnoc_workaround(c);
  // 4. RPMh off: every TCS idle.
  report.tcs = AdrenoGmuRpmh::wait_tcs_idle(map, *c.chip, *c.time, &report.first_busy_tcs);
  // 5. Fence status cleared, fence to allow mode, and the writes pushed out before the core is halted.
  map.gmu_write(kGmuAhbFenceStatusClr, kFenceStatusClearAll);
  map.gmu_write(kGmuAoAhbFenceCtrl, 0);
  device_write_barrier();
  // 6. Halt the core.
  map.gmu_write(kGmuCm3Sysreset, 1);
  // 7. Bus halt including GX, then hold the GPU in reset.
  report.halt = halt_bus(map, *c.chip, c.power, *c.time, true);
  report.reset_asserted = software_reset(map, *c.chip, *c.time, true);
  // 8. Stop the RSC.
  report.rsc = c.rpmh->stop(map, *c.chip, *c.time);
  c.oob->forget_perf_counter();
  return report;
}

SlumberReport slumber(const GmuControl& c, const SlumberInput& input) {
  SlumberReport report;
  if (!c.complete() || (c.power != PowerControl::Gmu && c.power != PowerControl::LegacyGmu) ||
      (c.power == PowerControl::Gmu && !c.hfi)) [[unlikely]] {
    report.failed = SlumberStep::Input;
    return report;
  }
  AdrenoGmuRegisterMap& map = *c.map;
  const auto force = [&](SlumberStep step) {
    report.failed = step;
    report.forced = true;
    report.forced_off = forced_off(c);
    return report;
  };
  if (input.gmu_hung) return force(SlumberStep::GmuHung);

  // 1. A GPU that was never initialized: one GPU OOB set and clear, so the firmware finishes its own init before PREPARE_SLUMBER.
  if (!input.gpu_initialized) {
    report.oob = c.oob->set(OobRequest::Gpu);
    if (report.oob == OobStatus::Ok) report.oob = c.oob->clear(OobRequest::Gpu);
    if (report.oob != OobStatus::Ok) [[unlikely]] return force(SlumberStep::DummyOob);
  }
  // 2. The perf-counter request, whatever the number of holders: the stop ends it for the firmware.
  if (c.oob->perf_counter_holders() != 0) {
    (void)c.oob->clear(OobRequest::PerfCounter);   // a lost acknowledgement does not matter: the core is reset below
    c.oob->forget_perf_counter();
    report.perf_counter_released = true;
  }
  // 3. Idle, then the bus halt (GX too when the GPU hung).
  if (!wait_for_idle(map, *c.chip, c.power, c.idle, *c.time)) [[unlikely]] return force(SlumberStep::IdleWait);
  report.halt = halt_bus(map, *c.chip, c.power, *c.time, input.gpu_hung);
  if (report.halt.result != HaltResult::Ok) [[unlikely]] return force(SlumberStep::BusHalt);

  // 4. The slumber notification.
  map.gmu_write(map.set().power_counter_enable, 0);
  if (c.idle == IdleLevel::Active && c.power == PowerControl::LegacyGmu) report.sptprac_disabled = sptprac_disable(map, *c.time);
  if (c.power == PowerControl::Gmu) {
    HfiPayload payload;
    if (!build_prepare_slumber(&payload)) [[unlikely]] {
      report.hfi = HfiResult::BadMessage;
      return force(SlumberStep::Notify);
    }
    report.hfi = c.hfi->send(kHfiPrepareSlumber, payload);
    if (report.hfi != HfiResult::Ok) [[unlikely]] return force(SlumberStep::Notify);
  } else {
    map.gmu_write(kGmuBootSlumberOption, 1);
    report.oob = c.oob->set(OobRequest::BootSlumber);
    if (report.oob == OobStatus::Ok) report.oob = c.oob->clear(OobRequest::BootSlumber);
    if (report.oob != OobStatus::Ok) [[unlikely]] return force(SlumberStep::Notify);
    report.power_state = map.gmu_read(map.set().rpmh_power_state);
    if (report.power_state != kLegacySlumberPowerState) [[unlikely]] return force(SlumberStep::Notify);
  }
  map.gmu_write(kGmuAoAhbFenceCtrl, 0);
  gemnoc_workaround(c);

  // 5. The GPU side of CX must go quiet; KGSL treats a timeout as a failed power-down.
  if (!map.gmu_poll(kGpuGmuAoGpuCxBusyStatus, kCxBusyGpuBusy, 0, *c.time, kCxBusyTimeoutUs, kCxBusyPollUs)) [[unlikely]] {
    report.cx_busy_status2 = map.gmu_read(kGpuGmuAoGpuCxBusyStatus2);
    return force(SlumberStep::CxBusy);
  }

  // 6. Queues, interrupts, core, RSC.
  c.queues->reset_indices();
  quiesce_interrupts(c);
  map.gmu_write(kGmuCm3Sysreset, 1);
  report.rsc = c.rpmh->stop(map, *c.chip, *c.time);
  return report;
}

}  // namespace hardware::adreno_gmu
