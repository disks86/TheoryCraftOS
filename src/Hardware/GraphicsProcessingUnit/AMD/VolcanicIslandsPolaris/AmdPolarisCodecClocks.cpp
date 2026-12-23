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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisCodecClocks.hpp"

namespace hardware::amd_polaris {
namespace {

bool engine_present(const ChipInfo& info, CodecClock clock) {
  return clock == CodecClock::Eclk ? info.vce.present() : info.uvd.present();
}

bool wait_done(AmdPolarisAccess& access, const CodecClockRegisters& regs) {
  return driver::IRegisterSpace::poll(access.time(), uint64_t{kCodecClockPolls} * kCodecClockPollIntervalUs, kCodecClockPollIntervalUs,
                                      [&] { return (access.smc_read(regs.status) & regs.done_mask) != 0; });
}

}  // namespace

const char* codec_clock_status_name(CodecClockStatus status) {
  switch (status) {
    case CodecClockStatus::Done: return "done";
    case CodecClockStatus::NoEngine: return "no codec engine";
    case CodecClockStatus::BadDivider: return "divider out of range";
    case CodecClockStatus::Timeout: return "clock status timeout";
  }
  return "unknown";
}

CodecClockRegisters codec_clock_registers(CodecClock clock, bool apu) {
  CodecClockRegisters regs;
  if (apu) {
    // GNB_CLK2 VCLK, GNB_CLK1 DCLK, GNB_CLK3 ECLK; only the divider field is cleared, done is 0x10000.
    regs.control = clock == CodecClock::Vclk ? reg::kGnbClk2DfsCntl : clock == CodecClock::Dclk ? reg::kGnbClk1DfsCntl : reg::kGnbClk3DfsCntl;
    regs.status = clock == CodecClock::Vclk ? reg::kGnbClk2Status : clock == CodecClock::Dclk ? reg::kGnbClk1Status : reg::kGnbClk3Status;
    regs.clear_mask = kCodecClockMaxDivider;
    regs.done_mask = kApuCodecClockDone;
    return regs;
  }
  switch (clock) {
    case CodecClock::Vclk:
      regs.control = reg::kCgVclkCntl;
      regs.status = reg::kCgVclkStatus;
      regs.clear_mask = reg::kCgVclkCntl_VclkDirCntlEn.mask() | reg::kCgVclkCntl_VclkDivider.mask();
      regs.done_mask = reg::kCgVclkStatus_VclkStatus.mask();
      break;
    case CodecClock::Dclk:
      regs.control = reg::kCgDclkCntl;
      regs.status = reg::kCgDclkStatus;
      regs.clear_mask = reg::kCgDclkCntl_DclkDirCntlEn.mask() | reg::kCgDclkCntl_DclkDivider.mask();
      regs.done_mask = reg::kCgDclkStatus_DclkStatus.mask();
      break;
    case CodecClock::Eclk:
      regs.control = reg::kCgEclkCntl;
      regs.status = reg::kCgEclkStatus;
      regs.clear_mask = reg::kCgEclkCntl_EclkDirCntlEn.mask() | reg::kCgEclkCntl_EclkDivider.mask();
      regs.done_mask = reg::kCgEclkStatus_EclkStatus.mask();
      break;
  }
  return regs;
}

CodecClockStatus set_uvd_clock(AmdPolarisAccess& access, CodecClock clock, uint32_t post_divider) {
  if (clock == CodecClock::Eclk || !engine_present(access.info(), clock)) [[unlikely]] return CodecClockStatus::NoEngine;
  if (post_divider > kCodecClockMaxDivider) [[unlikely]] return CodecClockStatus::BadDivider;
  const CodecClockRegisters regs = codec_clock_registers(clock, access.info().apu);
  const uint32_t value = (access.smc_read(regs.control) & ~regs.clear_mask) | post_divider;
  access.smc_write(regs.control, value);
  if (!wait_done(access, regs)) [[unlikely]] return CodecClockStatus::Timeout;
  return CodecClockStatus::Done;
}

CodecClockStatus set_uvd_clocks(AmdPolarisAccess& access, uint32_t vclk_divider, uint32_t dclk_divider) {
  if (vclk_divider > kCodecClockMaxDivider || dclk_divider > kCodecClockMaxDivider) [[unlikely]] {
    return access.info().uvd.present() ? CodecClockStatus::BadDivider : CodecClockStatus::NoEngine;
  }
  const CodecClockStatus vclk = set_uvd_clock(access, CodecClock::Vclk, vclk_divider);
  if (vclk != CodecClockStatus::Done) [[unlikely]] return vclk;
  return set_uvd_clock(access, CodecClock::Dclk, dclk_divider);
}

CodecClockStatus set_vce_clock(AmdPolarisAccess& access, uint32_t eclk_divider) {
  if (!engine_present(access.info(), CodecClock::Eclk)) [[unlikely]] return CodecClockStatus::NoEngine;
  if (eclk_divider > kCodecClockMaxDivider) [[unlikely]] return CodecClockStatus::BadDivider;
  const CodecClockRegisters regs = codec_clock_registers(CodecClock::Eclk, access.info().apu);
  if (!wait_done(access, regs)) [[unlikely]] return CodecClockStatus::Timeout;
  const uint32_t value = (access.smc_read(regs.control) & ~regs.clear_mask) | eclk_divider;
  access.smc_write(regs.control, value);
  if (!wait_done(access, regs)) [[unlikely]] return CodecClockStatus::Timeout;
  return CodecClockStatus::Done;
}

}  // namespace hardware::amd_polaris
