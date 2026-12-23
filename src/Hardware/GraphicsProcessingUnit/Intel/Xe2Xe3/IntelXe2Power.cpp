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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

static_assert(kRc6ManualControl == (reg::kRcCtlHwEnable | reg::kRcCtlToMode | reg::kRcCtlRc6Enable));

// --- RC6

Rc6Status rc6_to_guc(IXe2GucRc& guc) { return guc.setup_gucrc(true) ? Rc6Status::Ok : Rc6Status::GucRefused; }

Rc6Status rc6_take_back(IntelXe2Mmio& mmio, Gt gt, IXe2GucRc* guc) {
  Rc6Status status = Rc6Status::Ok;
  if (guc != nullptr && !guc->setup_gucrc(false)) [[unlikely]] status = Rc6Status::GucRefused;
  mmio.write_gt(gt, reg::kRcControl, 0);
  mmio.write_gt(gt, reg::kRcState, 0);
  return status;
}

void rc6_enable_manual(IntelXe2Mmio& mmio, Gt gt) {
  mmio.write_gt(gt, reg::kRcIdleHystersis, kRc6IdleHysteresis);
  mmio.write_gt(gt, reg::kRcControl, kRc6ManualControl);
}

CState read_c_state(IntelXe2Mmio& mmio, Gt gt) {
  const uint32_t state = gt == Gt::Primary ? reg::kRcnMask.take(mmio.read32(reg::kGtCoreStatus))
                                           : reg::kMtlCcMask.take(mmio.read_gt(Gt::Media, reg::kMtlMirrorTargetWp1));
  return state == reg::kGtC0 ? CState::C0 : state == reg::kGtC6 ? CState::C6 : CState::Other;
}

uint64_t read_residency_ns(IntelXe2Mmio& mmio, Gt gt) {
  return residency_ns(mmio.read32(gt == Gt::Primary ? reg::kGtGfxRc6 : reg::kMtlMediaMc6));
}

// --- power gating

uint32_t powergate_enable_value(Gt gt, EngineMask engines, bool wa_14020316580) {
  uint32_t value = gt == Gt::Primary ? reg::kRenderPowergateEnable : 0u;
  const EngineMask video = engines & (engine_bit(EngineId::Vcs0) * 0xFFu | engine_bit(EngineId::Vecs0) * 0xFu);
  if (video != 0) value |= reg::kMediaPowergateEnable;
  for (uint32_t n = 0; n < 8; ++n) {
    if ((engines & engine_bit(static_cast<EngineId>(static_cast<uint32_t>(EngineId::Vcs0) + n))) == 0) continue;
    if (wa_14020316580 && (n == 0 || n == 2)) continue;
    value |= (1u << (3 + 2 * n)) | (1u << (4 + 2 * n));
  }
  return value;
}

void powergate_enable(IntelXe2Mmio& mmio, Gt gt, EngineMask engines, bool wa_14020316580, bool guc_power_control) {
  if (!guc_power_control) {
    mmio.write_gt(gt, reg::kMediaPowergateIdleHysteresis, kPowergateIdleHysteresis);
    mmio.write_gt(gt, reg::kRenderPowergateIdleHysteresis, kPowergateIdleHysteresis);
  }
  mmio.write_gt(gt, reg::kPowergateEnable, powergate_enable_value(gt, engines, wa_14020316580));
}

void powergate_disable(IntelXe2Mmio& mmio, Gt gt) { mmio.write_gt(gt, reg::kPowergateEnable, 0); }

PowergateStatus decode_powergate_status(uint32_t value) {
  PowergateStatus s;
  s.render = (value & reg::kRenderAwakeStatus) != 0;
  s.media_slice[0] = (value & reg::kMediaSlice0AwakeStatus) != 0;
  s.media_slice[1] = (value & reg::kMediaSlice1AwakeStatus) != 0;
  s.media_slice[2] = (value & reg::kMediaSlice2AwakeStatus) != 0;
  s.media_slice[3] = (value & reg::kMediaSlice3AwakeStatus) != 0;
  s.gsc = (value & reg::kGscAwakeStatus) != 0;
  return s;
}

PowergateStatus read_powergate_status(IntelXe2Mmio& mmio, Gt gt) { return decode_powergate_status(mmio.read_gt(gt, reg::kPowergateDomainStatus)); }

// --- 15.4

GtResetStatus gt_full_reset(IntelXe2Mmio& mmio, driver::ITimeSource& time, Gt gt) {
  const uint64_t offset = gt_offset(gt, reg::kGdrst);
  mmio.write32(offset, reg::kGrdomFull);
  uint32_t last = 0;
  if (!mmio.wait_for(offset, reg::kGrdomFull, 0, time, kGtResetTimeoutUs, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? GtResetStatus::Dead : GtResetStatus::Timeout;
  }
  return GtResetStatus::Ok;
}

// --- 15.5

const char* flr_status_name(FlrStatus status) {
  switch (status) {
    case FlrStatus::Ok: return "ok";
    case FlrStatus::Forbidden: return "forbidden by the firmware";
    case FlrStatus::StillRunning: return "a previous reset is still running";
    case FlrStatus::Timeout: return "the reset did not end";
    case FlrStatus::NoCompletion: return "no completion status";
    case FlrStatus::Dead: return "device not answering";
  }
  return "?";
}

FlrStatus function_level_reset(IntelXe2Mmio& mmio, driver::ITimeSource& time) {
  // Step 1.
  const uint32_t protection = mmio.read32(reg::kGuCntlProtected);
  if (protection == 0xFFFFFFFFu) [[unlikely]] return FlrStatus::Dead;
  if ((protection & reg::kDriverintFlrDis) != 0) return FlrStatus::Forbidden;
  // Step 2.
  uint32_t last = 0;
  if (!mmio.wait_for(reg::kGuCntl, reg::kDriverflr, 0, time, kFlrTimeoutUs, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? FlrStatus::Dead : FlrStatus::StillRunning;
  }
  // Steps 3 and 4.
  mmio.write32(reg::kGuDebug, reg::kDriverflrStatus);
  mmio.write32(reg::kGuCntl, mmio.read32(reg::kGuCntl) | reg::kDriverflr);
  // Step 5.
  if (!mmio.wait_for(reg::kGuCntl, reg::kDriverflr, 0, time, kFlrTimeoutUs, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? FlrStatus::Dead : FlrStatus::Timeout;
  }
  // Step 6.
  if (!mmio.wait_for(reg::kGuDebug, reg::kDriverflrStatus, reg::kDriverflrStatus, time, kFlrTimeoutUs, &last)) [[unlikely]] {
    return FlrStatus::NoCompletion;
  }
  // Step 7.
  mmio.write32(reg::kGuDebug, reg::kDriverflrStatus);
  return FlrStatus::Ok;
}

}  // namespace hardware::intel_xe2
