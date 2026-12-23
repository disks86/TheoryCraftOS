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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"

namespace hardware::amd_navi1x {

uint32_t AmdNavi1xGc::update(uint32_t mmio, uint32_t mask, uint32_t value) {
  kernel::ScopedMutex guard(rmw_lock_);
  return mmio_.update(mmio / 4, mask, value & mask);
}

uint32_t AmdNavi1xGc::update_if_changed(uint32_t mmio, uint32_t mask, uint32_t value) {
  kernel::ScopedMutex guard(rmw_lock_);
  const uint32_t old = read(mmio);
  const uint32_t next = (old & ~mask) | (value & mask);
  if (next != old) write(mmio, next);
  return next;
}

bool AmdNavi1xGc::write_guarded(uint32_t mmio, uint32_t value) {
  if (rlcg_ == nullptr) {
    write(mmio, value);
    return true;
  }
  return rlcg_->write(mmio / 4, value, amd_core::RlcCommand::kGcWrite) == amd_core::RlcgStatus::kOk;
}

SafeModeStatus AmdNavi1xGc::enter_safe_mode_locked() {
  // Step 1: nothing to do while the RLC is stopped or nothing gates.
  const bool rlc_running = (read(reg::gc::kRlcCntl) & reg::gc::kRlcCntl_RlcEnableF32.mask()) != 0;
  if (!rlc_running || !gating_enabled_) return SafeModeStatus::kNotNeeded;
  // Steps 2 and 3: "enter", then CMD reads 0 once the RLC has acknowledged (every microsecond, 100 ms).
  write(reg::gc::kRlcSafeMode, kSafeModeEnter);
  if (!space().poll32(reg::gc::kRlcSafeMode, reg::gc::kRlcSafeMode_Cmd.mask(), 0, time(), kSafeModeTimeoutUs, 1)) [[unlikely]] {
    return SafeModeStatus::kTimeout;
  }
  return SafeModeStatus::kEntered;
}

void AmdNavi1xGc::exit_safe_mode_locked() {
  // Step 5: "exit" (message 0) needs no wait.
  write(reg::gc::kRlcSafeMode, kSafeModeExit);
}

CamStatus AmdNavi1xGc::program_grbm_cam() {
  if (virtual_function()) return CamStatus::kSkipped;
  // The check: a write to the alias that lands in the real register means the remap is active.
  const uint32_t saved = read(reg::gc::kVgtEsgsRingSize);
  write(reg::gc::kVgtEsgsRingSize, 0);
  write(reg::gc::kVgtEsgsRingSizeUmd, kCamProbe);
  if (read(reg::gc::kVgtEsgsRingSize) == kCamProbe) {
    write(reg::gc::kVgtEsgsRingSizeUmd, saved);
    return CamStatus::kAlreadyActive;
  }
  write(reg::gc::kVgtEsgsRingSize, saved);
  // Steps 1 and 2: index 0, then for each pair the upper half and the data word (the index advances by itself).
  write(reg::gc::kGrbmCamIndex, 0);
  for (const CamPair& pair : kCamPairs) {
    const uint32_t alias = (pair.alias / 4) & 0xFFFFu, real = (pair.real / 4) & 0xFFFFu;
    write(reg::gc::kGrbmCamDataUpper, 0);
    write(reg::gc::kGrbmCamData, reg::gc::kGrbmCamData_CamAddr.place(alias) | reg::gc::kGrbmCamData_CamRemapaddr.place(real));
  }
  return CamStatus::kProgrammed;
}

uint64_t AmdNavi1xGc::gpu_clock_counter(bool cyan_skillfish) {
  const uint32_t upper_reg = cyan_skillfish ? kCyanSkillfishTscUpper : reg::smuio::kGoldenTscCountUpper;
  const uint32_t lower_reg = cyan_skillfish ? kCyanSkillfishTscLower : reg::smuio::kGoldenTscCountLower;
  constexpr uint32_t kUpperMask = 0x00FFFFFFu;
  const uint32_t upper = read(upper_reg) & kUpperMask;
  uint32_t lower = read(lower_reg);
  const uint32_t upper_again = read(upper_reg) & kUpperMask;
  if (upper_again != upper) lower = read(lower_reg);   // the low half wrapped between the reads
  return uint64_t{upper_again} << 32 | lower;
}

}  // namespace hardware::amd_navi1x
