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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

namespace hardware::intel_uc {

UcGucInterrupts::UcGucInterrupts(driver::IRegisterSpace& gt, const UcPlatform& platform)
    : gt_(gt), gen9_(uc_is_gen9(platform)), media_(platform.media_gt), shared_(uc_has_standalone_media(platform)) {}

bool UcGucInterrupts::enable() {
  if (gen9_) return false;   // (no documented GuC interrupt routing on Gen9: the owner polls)
  gt_.write32(reg::kGucSgIntrEnable, uint32_t{kGucIntrGuc2Host} << 16);
  // Only this GT's bit: the other GuC's half of the shared mask register stays as it is.
  (void)gt_.update32(reg::kGucSgIntrMask, mask_bit(), 0);
  enabled_ = true;
  return true;
}

void UcGucInterrupts::disable() {
  if (gen9_) return;
  enabled_ = false;
  if (shared_) {
    // The primary and the media GuC share the enable bit and one mask register (one half each): mask only this GT's bit, so that
    // resetting or suspending one GT leaves the other GuC's interrupt working.
    (void)gt_.update32(reg::kGucSgIntrMask, mask_bit(), mask_bit());
    return;
  }
  gt_.write32(reg::kGucSgIntrEnable, 0);
  gt_.write32(reg::kGucSgIntrMask, 0xFFFFFFFF);
}

UcScratchEvents UcGucInterrupts::take_scratch_events() {
  UcScratchEvents events;
  const uint32_t value = gt_.read32(reg::kSoftScratch(15));
  events.raw = value;
  events.crash_dump_posted = (value & kScratch15CrashDumpPosted) != 0;
  events.exception = (value & kScratch15Exception) != 0;
  const uint32_t handled = value & (kScratch15CrashDumpPosted | kScratch15Exception);
  if (handled != 0) gt_.write32(reg::kSoftScratch(15), value & ~handled);
  return events;
}

}  // namespace hardware::intel_uc
