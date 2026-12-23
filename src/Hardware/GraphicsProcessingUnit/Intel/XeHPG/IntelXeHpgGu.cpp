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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRegisters.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint32_t kDriverFlr = 1u << 31;       // GU_CNTL bit 31
constexpr uint32_t kFlrStatus = 1u << 31;       // GU_DEBUG bit 31
constexpr uint32_t kFlrDisabled = 1u << 31;     // GU_CNTL_PROTECTED bit 31
constexpr uint32_t kLmemInit = 1u << 7;         // GU_CNTL bit 7
constexpr uint32_t kSgsiSideclkDis = 1u << 17;  // XEHP_CLOCK_GATE_DIS

}  // namespace

XeHpgStatus IntelXeHpgGu::from_pcode(intel_mem::PcodeStatus status) {
  using intel_mem::PcodeStatus;
  switch (status) {
    case PcodeStatus::Ok: return XeHpgStatus::Ok;
    case PcodeStatus::Busy: return XeHpgStatus::Busy;
    case PcodeStatus::Timeout: return XeHpgStatus::Timeout;
    case PcodeStatus::Dead: return XeHpgStatus::Dead;
    case PcodeStatus::Unsupported: return XeHpgStatus::Unsupported;
    default: return XeHpgStatus::PcodeError;
  }
}

XeHpgStatus IntelXeHpgGu::driver_flr(driver::IRegisterSpace& bar0, driver::ITimeSource& time, FlrResult* out) {
  FlrResult result;
  auto finish = [&](XeHpgStatus status) {
    if (out) *out = result;
    return status;
  };
  // Step 1.
  const uint32_t protection = bar0.read32(reg::kGuCntlProtected);
  if (protection == 0xFFFFFFFFu) [[unlikely]] return finish(XeHpgStatus::Dead);
  if (protection & kFlrDisabled) {
    result.skipped = true;
    return finish(XeHpgStatus::Ok);
  }
  // Step 2: a previous FLR may still be running.
  if (!bar0.poll32(reg::kGuCntl, kDriverFlr, 0, time, kFlrPhaseTimeoutUs, kFlrPollUs)) [[unlikely]] {
    result.failed_step = 2;
    return finish(bar0.read32(reg::kGuCntl) == 0xFFFFFFFFu ? XeHpgStatus::Dead : XeHpgStatus::Busy);
  }
  // Steps 3 and 4.
  bar0.write32(reg::kGuDebug, kFlrStatus);
  bar0.set_bits32(reg::kGuCntl, kDriverFlr);
  // Step 5.
  if (!bar0.poll32(reg::kGuCntl, kDriverFlr, 0, time, kFlrPhaseTimeoutUs, kFlrPollUs)) [[unlikely]] {
    result.failed_step = 5;
    return finish(XeHpgStatus::Timeout);
  }
  // Step 6.
  if (!bar0.poll32(reg::kGuDebug, kFlrStatus, kFlrStatus, time, kFlrPhaseTimeoutUs, kFlrPollUs)) [[unlikely]] {
    result.failed_step = 6;
    return finish(XeHpgStatus::Timeout);
  }
  // Step 7.
  bar0.write32(reg::kGuDebug, kFlrStatus);
  return finish(XeHpgStatus::Ok);
}

XeHpgStatus IntelXeHpgGu::wait_for_boot_firmware(const XeHpgIdentity& identity, intel_mem::IntelMemPcode& pcode, driver::IRegisterSpace& bar0,
                                                 driver::ITimeSource& time, BootFirmwareStatus* out) {
  BootFirmwareStatus status;
  auto finish = [&](XeHpgStatus result) {
    if (out) *out = status;
    return result;
  };
  if (!identity.valid() || !facts(identity.family()).discrete) [[unlikely]] return finish(XeHpgStatus::Unsupported);
  const uint64_t start = time.now_us();
  const uint32_t command = intel_mem::IntelMemPcode::command(kPcodeDgfxStatus, kPcodeDgfxInitStatus);
  for (;;) {
    uint32_t data = 0;
    ++status.attempts;
    const intel_mem::PcodeStatus answer = pcode.read(command, &data);
    status.waited_us = time.now_us() - start;
    if (answer == intel_mem::PcodeStatus::Ok) {
      if (data & kDgfxInitComplete) {
        status.complete = true;
        status.link_downgraded = (data & kDgfxLinkDowngraded) != 0;
        break;
      }
    } else if (answer != intel_mem::PcodeStatus::Busy && answer != intel_mem::PcodeStatus::Timeout) [[unlikely]] {
      return finish(from_pcode(answer));
    }
    if (status.waited_us >= kBootFirmwareTimeoutUs) [[unlikely]] return finish(XeHpgStatus::Timeout);
    time.delay_us(kBootFirmwarePollUs);
  }
  const uint32_t control = bar0.read32(reg::kGuCntl);
  if (control == 0xFFFFFFFFu) [[unlikely]] return finish(XeHpgStatus::Dead);
  status.local_memory_ready = (control & kLmemInit) != 0;
  if (!status.local_memory_ready) [[unlikely]] return finish(XeHpgStatus::LocalMemoryNotReady);
  return finish(XeHpgStatus::Ok);
}

XeHpgStatus IntelXeHpgGu::tile_count(driver::IRegisterSpace& bar0, uint32_t* tiles) {
  *tiles = 0;
  const uint32_t value = bar0.read32(reg::kXehpMtcfgAddr);
  if (value == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  *tiles = reg::kXehpMtcfgAddr_TileCount.take(value) + 1;
  if (*tiles != 1) [[unlikely]] return XeHpgStatus::Unsupported;
  return XeHpgStatus::Ok;
}

XeHpgStatus IntelXeHpgGu::apply_device_workarounds(const XeHpgIdentity& identity, driver::IRegisterSpace& bar0) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!identity.dg2_class()) return XeHpgStatus::Ok;
  const uint32_t value = bar0.read32(reg::kXehpClockGateDis);
  if (value == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  if ((value & kSgsiSideclkDis) == 0) bar0.write32(reg::kXehpClockGateDis, value | kSgsiSideclkDis);
  if ((bar0.read32(reg::kXehpClockGateDis) & kSgsiSideclkDis) == 0) [[unlikely]] return XeHpgStatus::Invalid;
  return XeHpgStatus::Ok;
}

XeHpgStatus IntelXeHpgGu::read_i1_limit(intel_mem::IntelMemPcode& pcode, uint32_t* data) {
  *data = 0;
  uint32_t value = 0;
  const intel_mem::PcodeStatus answer = pcode.read(intel_mem::IntelMemPcode::command(kPcodePowerSetup, kPowerSetupReadI1), &value);
  if (answer != intel_mem::PcodeStatus::Ok) [[unlikely]] return from_pcode(answer);
  *data = value;
  return XeHpgStatus::Ok;
}

XeHpgStatus IntelXeHpgGu::write_i1_limit(intel_mem::IntelMemPcode& pcode, uint32_t data) {
  const intel_mem::PcodeStatus answer = pcode.write(intel_mem::IntelMemPcode::command(kPcodePowerSetup, kPowerSetupWriteI1), data);
  if (answer != intel_mem::PcodeStatus::Ok) [[unlikely]] return from_pcode(answer);
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
