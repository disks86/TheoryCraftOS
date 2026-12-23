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

// The V3D clock on the Raspberry Pi 4 and 5: firmware clock 5 of the `raspberrypi,firmware-clocks` provider, switched through the VideoCore
// mailbox property interface (docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 6 and 8; the tags are those of VideoCoreIV.md section 8):
// SET_CLOCK_STATE with bit 0 on, the answer checked for the clock id, the "does not exist" bit 1 and the state asked for; GET_CLOCK_RATE and
// SET_CLOCK_RATE for the rate. The unit's Vc6V3dPmPower uses it for its reset-propagation pulse and for the device's clock.
//
// The calls are serialized by a mutex of this object (a VcMailbox has one message buffer). Another unit with a mailbox of its own (Vc4Display) is not
// serialized against this one: see integration request R1 in the status file.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dPower.hpp"
#include "Hardware/Platform/RaspberryPi/VideoCoreFirmware.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::vc6_v3d {

class Vc6V3dFirmwareClock final : public IVc6V3dClock {
 public:
  explicit Vc6V3dFirmwareClock(VcMailbox& mailbox, uint32_t clock_id = vc_clock::kV3d) : firmware_(mailbox), clock_id_(clock_id) {}

  // Failed when the mailbox did not answer, the firmware refused, says the clock does not exist, or answered for another clock or state.
  [[nodiscard]] driver::ResourceStatus set_enabled(bool on) override;
  // Unsupported for 0 or above 2^32 - 1 Hz (the tag's word); Failed as above.
  [[nodiscard]] driver::ResourceStatus set_rate(uint64_t hertz) override;
  // 0 when the firmware did not answer.
  uint64_t rate() override;

  uint32_t clock_id() const { return clock_id_; }
  uint32_t failures() const { return __atomic_load_n(&failures_, __ATOMIC_RELAXED); }   // calls the firmware did not take

 private:
  VideoCoreFirmware firmware_;
  uint32_t clock_id_;
  kernel::Mutex mutex_;
  uint32_t failures_ = 0;
};

}  // namespace hardware::vc6_v3d
