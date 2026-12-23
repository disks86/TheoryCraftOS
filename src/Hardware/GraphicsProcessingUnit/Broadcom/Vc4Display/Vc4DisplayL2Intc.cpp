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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayL2Intc.hpp"

namespace hardware::vc4_display {

void L2Intc::quiesce() {
  regs_.write32(kL2CpuMaskSet, 0xffffffffu);
  regs_.write32(kL2CpuClear, 0xffffffffu);
}

uint32_t L2Intc::take_pending() {
  const uint32_t pending_inputs = pending();
  if (pending_inputs != 0) regs_.write32(kL2CpuClear, pending_inputs);
  return pending_inputs;
}

Optional<HdmiIntcInputs> hdmi_intc_inputs(Chip chip, uint8_t port) {
  if (port > 1) [[unlikely]] return {};
  if (chip == Chip::Bcm2711) {
    if (port == 0) return HdmiIntcInputs{0, 1, 2, Optional<uint8_t>(uint8_t{3}), 4, 5};
    return HdmiIntcInputs{8, 7, 6, Optional<uint8_t>(uint8_t{9}), 10, 11};
  }
  if (is_gen6(chip)) {
    if (port == 0) return HdmiIntcInputs{1, 2, 3, Optional<uint8_t>(), 7, 8};
    return HdmiIntcInputs{11, 12, 13, Optional<uint8_t>(), 14, 15};
  }
  return {};
}

HdmiIntcEvents hdmi_intc_events(const HdmiIntcInputs& inputs, uint32_t pending) {
  HdmiIntcEvents events;
  events.cec_tx = (pending >> inputs.cec_tx) & 1;
  events.cec_rx = (pending >> inputs.cec_rx) & 1;
  events.cec_low = (pending >> inputs.cec_low) & 1;
  events.wakeup = inputs.wakeup && ((pending >> *inputs.wakeup) & 1);
  events.hotplug = (pending & inputs.hotplug_mask()) != 0;
  return events;
}

DispIntcEvents disp_intc_events(uint32_t pending) {
  DispIntcEvents events;
  for (uint32_t fifo = 0; fifo < kFifoCount; ++fifo) events.end_of_frame |= ((pending >> kDispIntrEof[fifo]) & 1u) << fifo;
  events.mop = (pending >> kDispIntrMop) & 1;
  events.moplet = (pending >> kDispIntrMoplet) & 1;
  return events;
}

uint32_t disp_intr_eof_inputs(uint32_t fifo_mask) {
  uint32_t inputs = 0;
  for (uint32_t fifo = 0; fifo < kFifoCount; ++fifo) inputs |= ((fifo_mask >> fifo) & 1u) << kDispIntrEof[fifo];
  return inputs;
}

}  // namespace hardware::vc4_display
