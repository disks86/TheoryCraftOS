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

// GuC-to-host interrupts (docs/Hardware/Intel/GuCHuC.md 14, 5.1, 5.4, 8.10): enabling and disabling the GUC2HOST source on Gen11 and later,
// decoding the GuC's 16-bit interrupt vector (which the GT's interrupt code reads from INTR_IDENTITY_REG for class "other", instance 0 or
// 16, and hands to this unit), and the SOFT_SCRATCH(15) event bits the GuC sets before the CT channel exists.
//
// The GT's interrupt dispatch (GT_INTR_DW, the identity registers) belongs to the family unit; this unit only owns the GuC's own enable and
// mask bits. Gen9 routes GuC interrupts through registers the document does not describe: there enable() answers false and the owner
// polls the G2H ring (kCtSafeModePollUs), as xe does when the device has no MSI.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"

namespace hardware::intel_uc {

// The GuC interrupt vector (14).
inline constexpr uint16_t kGucIntrGuc2Host = 1u << 15;
inline constexpr uint16_t kGucIntrExecError = 1u << 14;
inline constexpr uint16_t kGucIntrDisplayEvent = 1u << 13;
inline constexpr uint16_t kGucIntrSemaphoreSignal = 1u << 12;
inline constexpr uint16_t kGucIntrIommuToGuc = 1u << 11;
inline constexpr uint16_t kGucIntrDoorbellRang = 1u << 10;
inline constexpr uint16_t kGucIntrDmaDone = 1u << 9;
inline constexpr uint16_t kGucIntrFatalError = 1u << 8;
inline constexpr uint16_t kGucIntrNotificationError = 1u << 7;
inline constexpr uint16_t kGucIntrSoftwareMask = 0x7F;           // software interrupts 6..0
inline constexpr uint16_t kGucIntrVfMigrated = 1u << 0;          // software interrupt 0

// SOFT_SCRATCH(15) bits (5.1, 8.10).
inline constexpr uint32_t kScratch15CrashDumpPosted = 1u << 1;
inline constexpr uint32_t kScratch15Exception = 1u << 30;

struct UcGucInterrupt {
  bool guc2host = false;           // drain the G2H ring
  bool exec_error = false, display_event = false, semaphore_signal = false, iommu = false, doorbell = false, dma_done = false;
  bool fatal_error = false, notification_error = false;
  uint8_t software = 0;            // software interrupts 6..0
  bool vf_migrated = false;        // software interrupt 0
};
constexpr UcGucInterrupt uc_decode_guc_interrupt(uint16_t vector) {
  UcGucInterrupt i;
  i.guc2host = (vector & kGucIntrGuc2Host) != 0;
  i.exec_error = (vector & kGucIntrExecError) != 0;
  i.display_event = (vector & kGucIntrDisplayEvent) != 0;
  i.semaphore_signal = (vector & kGucIntrSemaphoreSignal) != 0;
  i.iommu = (vector & kGucIntrIommuToGuc) != 0;
  i.doorbell = (vector & kGucIntrDoorbellRang) != 0;
  i.dma_done = (vector & kGucIntrDmaDone) != 0;
  i.fatal_error = (vector & kGucIntrFatalError) != 0;
  i.notification_error = (vector & kGucIntrNotificationError) != 0;
  i.software = static_cast<uint8_t>(vector & kGucIntrSoftwareMask);
  i.vf_migrated = (vector & kGucIntrVfMigrated) != 0;
  return i;
}

struct UcScratchEvents {
  bool crash_dump_posted = false, exception = false;
  uint32_t raw = 0;
};

class UcGucInterrupts {
 public:
  UcGucInterrupts(driver::IRegisterSpace& gt, const UcPlatform& platform);

  // Whether the GuC can interrupt the host on this platform (Gen11 and later); otherwise the owner polls.
  bool supported() const { return !gen9_; }
  // GUC_SG_INTR_ENABLE = GUC2HOST in the upper half, then the GUC2HOST bit of this GT's half of GUC_SG_INTR_MASK cleared (upper half on the
  // primary GT, lower half on the media GT). False on Gen9 (nothing is written).
  [[nodiscard]] bool enable();
  // 0 to the enable register, all ones to the mask register (on reset, suspend and unload). Nothing on Gen9. On a platform with a
  // standalone media GT, whose two GuCs share both registers, only this GT's mask bit is set and the shared enable is left alone.
  void disable();
  bool enabled() const { return enabled_; }
  // The bit of GUC_SG_INTR_MASK this GT's GuC uses.
  uint32_t mask_bit() const { return media_ ? uint32_t{kGucIntrGuc2Host} : uint32_t{kGucIntrGuc2Host} << 16; }

  // Reads SOFT_SCRATCH(15) and clears the event bits it found (other bits are left as they are). For use before CT exists and after it broke.
  UcScratchEvents take_scratch_events();

 private:
  driver::IRegisterSpace& gt_;
  bool gen9_, media_, shared_;
  bool enabled_ = false;
};

}  // namespace hardware::intel_uc
