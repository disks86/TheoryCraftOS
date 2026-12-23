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

// The `brcm,l2-intc` interrupt controllers in front of the BCM2711/BCM2712 display (docs/Hardware/Broadcom/Vc4Display.md section 4, "Interrupt
// controllers in front of the display", and section 14): `aon_intr` (HDMI CEC and hotplug) and, on BCM2712, `disp_intr` (MOP, MOPLET and the three HVS
// end-of-frame lines). Edge type: pending = STATUS & ~MASK_STATUS, acknowledged with CPU_CLEAR before the inputs are handled.
//
// Lock-free by construction: masking and unmasking go through the write-one MASK_SET / MASK_CLEAR registers and acknowledging through CPU_CLEAR, so no
// read-modify-write is shared between the interrupt routine and a thread. The routine (take_pending) only reads STATUS and MASK_STATUS and writes CLEAR.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

// Register offsets of a brcm,l2-intc (section 4). 0x04 is never touched (the document marks it unverified and not needed).
inline constexpr uint32_t kL2CpuStatus = 0x00;
inline constexpr uint32_t kL2CpuClear = 0x08;
inline constexpr uint32_t kL2CpuMaskStatus = 0x0c;
inline constexpr uint32_t kL2CpuMaskSet = 0x10;
inline constexpr uint32_t kL2CpuMaskClear = 0x14;
inline constexpr uint64_t kL2WindowBytes = 0x30;

class L2Intc {
 public:
  explicit L2Intc(driver::IRegisterSpace& regs) : regs_(regs) {}

  // False when the window is smaller than the controller's registers.
  [[nodiscard]] bool window_ok() const { return regs_.length() >= kL2CpuMaskClear + 4; }
  // Bring-up and shutdown: every input masked and every stale edge acknowledged, so that no input fires before its user unmasks it.
  void quiesce();
  void mask(uint32_t inputs) { regs_.write32(kL2CpuMaskSet, inputs); }
  void unmask(uint32_t inputs) { regs_.write32(kL2CpuMaskClear, inputs); }
  uint32_t masked() { return regs_.read32(kL2CpuMaskStatus); }
  // Inputs that are raised and not masked.
  uint32_t pending() { return regs_.read32(kL2CpuStatus) & ~regs_.read32(kL2CpuMaskStatus); }
  // The interrupt routine: the pending inputs, acknowledged (CPU_CLEAR) before they are returned for handling. 0 when the line was not this controller's.
  uint32_t take_pending();

 private:
  driver::IRegisterSpace& regs_;
};

// --- aon_intr: the HDMI inputs of one port (section 4 table). `wakeup` is absent on BCM2712.
struct HdmiIntcInputs {
  uint8_t cec_tx, cec_rx, cec_low;
  Optional<uint8_t> wakeup;
  uint8_t hpd_connected, hpd_removed;
  uint32_t cec_mask() const { return (uint32_t{1} << cec_tx) | (uint32_t{1} << cec_rx) | (uint32_t{1} << cec_low); }
  uint32_t hotplug_mask() const { return (uint32_t{1} << hpd_connected) | (uint32_t{1} << hpd_removed); }
  uint32_t all_mask() const { return cec_mask() | hotplug_mask() | (wakeup ? uint32_t{1} << *wakeup : 0); }
};
// Empty on chips without an aon_intr (BCM2835 family, Cygnus) and for a port the chip lacks.
[[nodiscard]] Optional<HdmiIntcInputs> hdmi_intc_inputs(Chip chip, uint8_t port);

// What happened on one HDMI port, decoded from aon_intr's pending inputs.
struct HdmiIntcEvents {
  bool cec_tx = false, cec_rx = false, cec_low = false, wakeup = false;
  bool hotplug = false;    // hpd-connected or hpd-removed: re-run detection (12.7 Hotplug)
  bool any() const { return cec_tx || cec_rx || cec_low || wakeup || hotplug; }
};
HdmiIntcEvents hdmi_intc_events(const HdmiIntcInputs& inputs, uint32_t pending);

// --- disp_intr (BCM2712): MOPLET 0, MOP 1, HVS ch0..ch2 end of frame 2, 9, 16.
inline constexpr uint32_t kDispIntrMoplet = 0;
inline constexpr uint32_t kDispIntrMop = 1;
inline constexpr uint8_t kDispIntrEof[kFifoCount] = {2, 9, 16};
inline constexpr uint32_t disp_intr_bit(uint32_t input) { return uint32_t{1} << input; }
inline constexpr uint32_t kDispIntrEofMask = (uint32_t{1} << 2) | (uint32_t{1} << 9) | (uint32_t{1} << 16);

struct DispIntcEvents {
  uint32_t end_of_frame = 0;   // bit x: HVS channel x finished a frame (route to ChannelLists::end_of_frame)
  bool mop = false, moplet = false;
};
DispIntcEvents disp_intc_events(uint32_t pending);
// The disp_intr inputs that carry the end of frame of the channels in `fifo_mask`.
uint32_t disp_intr_eof_inputs(uint32_t fifo_mask);

}  // namespace hardware::vc4_display
