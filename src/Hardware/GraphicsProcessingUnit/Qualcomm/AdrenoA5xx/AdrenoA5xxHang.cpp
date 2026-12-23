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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxHang.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"

namespace hardware::adreno_a5xx {

namespace {
uint64_t read_pair(driver::IRegisterSpace& gpu, uint32_t lo) {
  const uint64_t low = gpu.read32(reg::byte(lo));
  return low | uint64_t{gpu.read32(reg::byte(lo + 1))} << 32;
}
}  // namespace

const char* hang_verdict_name(HangVerdict verdict) {
  switch (verdict) {
    case HangVerdict::NotDue: return "not due";
    case HangVerdict::Idle: return "idle";
    case HangVerdict::Progress: return "progress";
    case HangVerdict::Working: return "working";
    case HangVerdict::Hung: return "hung";
  }
  return "unknown";
}

ProgressSnapshot read_progress(driver::IRegisterSpace& gpu) {
  ProgressSnapshot s;
  s.ib1_base = read_pair(gpu, reg::kCpIb1Base);
  s.ib1_size = gpu.read32(reg::byte(reg::kCpIb1Bufsz));
  s.ib2_base = read_pair(gpu, reg::kCpIb2Base);
  s.ib2_size = gpu.read32(reg::byte(reg::kCpIb2Bufsz));
  s.sp_alu_cycles = read_pair(gpu, reg::kRbbmPerfctrSp0Lo);
  return s;
}

void AdrenoA5xxHangCheck::restart(uint64_t now_us, uint32_t ring, uint32_t fence) {
  last_check_us_ = now_us;
  ring_ = ring;
  fence_ = fence;
  extra_ = 0;
  snapshot_ = ProgressSnapshot{};
}

HangVerdict AdrenoA5xxHangCheck::check(driver::IRegisterSpace& gpu, uint64_t now_us, uint32_t ring, uint32_t fence, uint32_t last_submitted) {
  if (now_us < last_check_us_ || now_us - last_check_us_ < kHangCheckPeriodUs) return HangVerdict::NotDue;
  last_check_us_ = now_us;
  // The fence moved (or another ring became current, which a switch only does when the CP got to a yield point).
  if (ring != ring_ || fence != fence_) {
    ring_ = ring;
    fence_ = fence;
    extra_ = 0;
    snapshot_ = read_progress(gpu);
    return adreno_cs::fence_before(fence, last_submitted) ? HangVerdict::Progress : HangVerdict::Idle;
  }
  if (!adreno_cs::fence_before(fence, last_submitted)) {
    extra_ = 0;
    return HangVerdict::Idle;
  }
  const ProgressSnapshot now = read_progress(gpu);
  if (extra_ < kHangProgressPeriods && !(now == snapshot_)) {
    snapshot_ = now;
    ++extra_;
    return HangVerdict::Working;
  }
  return HangVerdict::Hung;
}

void read_scratch(driver::IRegisterSpace& gpu, uint32_t (&out)[kScratchRegisters]) {
  for (uint32_t i = 0; i < kScratchRegisters; ++i) out[i] = gpu.read32(reg::byte(reg::kCpScratchReg + i));
}

void soft_reset(driver::IRegisterSpace& gpu) {
  gpu.write32(reg::byte(reg::kRbbmSwResetCmd), 1);
  (void)gpu.read32(reg::byte(reg::kRbbmSwResetCmd));   // posts the write before the reset is taken back
  gpu.write32(reg::byte(reg::kRbbmSwResetCmd), 0);
}

}  // namespace hardware::adreno_a5xx
