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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Aldebaran.hpp"

namespace hardware::amd_gfx9 {

using namespace reg::gc;
namespace g942 = reg::gc942;

namespace {
constexpr uint32_t kMaxSimd = 3, kMaxWave = 15;   // SQ_IND_INDEX SIMD_ID [5:4], WAVE_ID [3:0]
}  // namespace

Optional<uint32_t> sq_timeout_config_value(bool fatal_disable, uint32_t period) {
  if (fatal_disable) {
    period = (period < 1 || period > kSqWatchdogMaxPeriod) ? kSqWatchdogMaxPeriod : period;
  } else if (period > g942::kSqTimeoutConfig_PeriodSel.take(0xFFFFFFFFu)) [[unlikely]] {
    return {};
  }
  return g942::kSqTimeoutConfig_TimeoutFatalDisable.place(fatal_disable ? 1 : 0) | g942::kSqTimeoutConfig_PeriodSel.place(period);
}

uint32_t timeout_wave_slots(uint32_t status, uint32_t waves_per_simd, ArrayView<WaveSlot> out) {
  if (waves_per_simd == 0) [[unlikely]] return 0;
  uint32_t count = 0;
  for (uint32_t i = 0; i < kSqTimeoutSlots; ++i) {
    if (((i << 1) & status) == 0) continue;
    WaveSlot* slot = out.try_at(count);
    if (slot != nullptr) *slot = WaveSlot{i / waves_per_simd, i % waves_per_simd};
    ++count;
  }
  return count;
}

GcStatus AmdGfx9Aldebaran::enable_power_brake() {
  if (gc_.chip() != Chip::kAldebaran) [[unlikely]] return GcStatus::kBadArgument;
  if (gc_.virtual_function()) return GcStatus::kOk;   // bare metal only
  AmdGfx9Gc::IndexSelection broadcast(gc_, kBroadcast, kBroadcast, kBroadcast);
  gc_.write(g942::kGcThrottleCtrl, g942::kGcThrottleCtrl_PatternMode.place(1));   // other fields 0
  // Decision D33: GC_THROTTLE_CTRL1 and the indirect register keep their other fields.
  gc_.update(g942::kGcThrottleCtrl1, g942::kGcThrottleCtrl1_PwrbrkStallEn.mask(), g942::kGcThrottleCtrl1_PwrbrkStallEn.mask());
  gc_.write(g942::kGcCacIndIndex, g942::kIxPwrbrkStallPatternCtrl);
  const uint32_t data = gc_.read(g942::kGcCacIndData);
  gc_.write(g942::kGcCacIndData, (data & ~g942::kPwrbrkStallPatternCtrl_PwrbrkEndStep.mask()) | g942::kPwrbrkStallPatternCtrl_PwrbrkEndStep.place(kPwrbrkEndStep));
  return GcStatus::kOk;
}

GcStatus AmdGfx9Aldebaran::enable_sq_watchdog(const GcConfig& config, bool fatal_disable, uint32_t period) {
  const Optional<uint32_t> value = sq_timeout_config_value(fatal_disable, period);
  if (gc_.chip() != Chip::kAldebaran || config.shader_engines == 0 || !value) [[unlikely]] return GcStatus::kBadArgument;
  AmdGfx9Gc::IndexSelection selection(gc_, 0, kBroadcast, kBroadcast);
  for (uint32_t se = 0; se < config.shader_engines; ++se) {
    selection.select(se, kBroadcast, kBroadcast);
    gc_.write(g942::kSqTimeoutConfig, value.value());
  }
  return GcStatus::kOk;
}

uint32_t AmdGfx9Aldebaran::collect_sq_timeouts(const GcConfig& config, ArrayView<SqTimeoutReport> out) {
  if (gc_.chip() != Chip::kAldebaran) [[unlikely]] return 0;
  uint32_t count = 0;
  AmdGfx9Gc::IndexSelection selection(gc_, 0, 0, 0);
  for (uint32_t se = 0; se < config.shader_engines; ++se) {
    for (uint32_t sh = 0; sh < config.sh_per_se; ++sh) {
      for (uint32_t cu = 0; cu < config.cu_per_sh; ++cu) {
        selection.select(se, sh, cu);
        const uint32_t status = gc_.read(g942::kSqTimeoutStatus);
        gc_.write(g942::kSqTimeoutStatus, 0);   // cleared on every CU visited
        if (status == 0) continue;
        SqTimeoutReport* report = out.try_at(count);
        if (report != nullptr) *report = SqTimeoutReport{se, sh, cu, status};
        ++count;
      }
    }
  }
  return count;
}

GcStatus AmdGfx9Aldebaran::read_wave_register(uint32_t simd, uint32_t wave, WaveRegister r, uint32_t* value) {
  const GcStatus status = gc_.write_rlc(kSqIndIndex, sq_ind_index_value(simd, wave, r));
  if (status != GcStatus::kOk) [[unlikely]] return status;
  *value = gc_.read(kSqIndData);
  return GcStatus::kOk;
}

GcStatus AmdGfx9Aldebaran::dump_wave(uint32_t se, uint32_t sh, uint32_t cu, uint32_t simd, uint32_t wave, WaveDump* out) {
  if (simd > kMaxSimd || wave > kMaxWave) [[unlikely]] return GcStatus::kBadArgument;
  AmdGfx9Gc::IndexSelection selection(gc_, se, sh, cu);
  struct Read {
    WaveRegister r;
    uint32_t value;
  };
  Read reads[] = {{WaveRegister::kStatus, 0}, {WaveRegister::kIbSts, 0},   {WaveRegister::kPcLo, 0},   {WaveRegister::kPcHi, 0},
                  {WaveRegister::kInstDw0, 0}, {WaveRegister::kInstDw1, 0}, {WaveRegister::kExecLo, 0}, {WaveRegister::kExecHi, 0}};
  for (Read& read : reads) {
    const GcStatus status = read_wave_register(simd, wave, read.r, &read.value);
    if (status != GcStatus::kOk) [[unlikely]] return status;
  }
  WaveDump dump;
  dump.status = reads[0].value;
  dump.ib_sts = reads[1].value;
  dump.pc = (uint64_t{reads[3].value} << 32) | reads[2].value;
  dump.inst_dw0 = reads[4].value;
  dump.inst_dw1 = reads[5].value;
  dump.exec = (uint64_t{reads[7].value} << 32) | reads[6].value;
  *out = dump;
  return GcStatus::kOk;
}

GcStatus AmdGfx9Aldebaran::init_debug_traps() {
  if (gc_.chip() == Chip::kAldebaran) [[unlikely]] return GcStatus::kBadArgument;
  const uint32_t vmids = 0xFFFFu & ~((1u << first_kfd_vmid(gc_.chip())) - 1u);
  gc_.write(kSpiGdbgTrapConfig, kSpiGdbgTrapConfig_VmidSel.place(vmids) | kSpiGdbgTrapConfig_TrapEn.place(1));
  gc_.write(kSpiGdbgTrapMask, 0);
  gc_.write(kSpiGdbgTrapData0, 0);
  gc_.write(kSpiGdbgTrapData1, 0);
  return GcStatus::kOk;
}

}  // namespace hardware::amd_gfx9
