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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"

namespace hardware::pvr_rogue {
namespace {

// A status read with bits outside the register's valid mask comes from a device that answers all-ones.
bool pending_bit(uint32_t value, uint64_t valid_mask, uint64_t bit) { return (value & ~static_cast<uint32_t>(valid_mask)) == 0 && (value & bit) != 0; }

}  // namespace

bool firmware_irq_pending(driver::IRegisterSpace& registers, FirmwareProcessor processor) {
  switch (processor) {
    case FirmwareProcessor::Meta:
      return pending_bit(registers.read32(reg::kMetaSpMslvirqstatus), reg::kMetaSpMslvirqstatus_MaskAll, reg::kMetaSpMslvirqstatus_Trigvect2.bit());
    case FirmwareProcessor::RiscV:
      return pending_bit(registers.read32(reg::kIrqOs0EventStatus), reg::kIrqOs0EventStatus_MaskAll, reg::kIrqOs0EventStatus_Source.bit());
    case FirmwareProcessor::Mips:
      return pending_bit(registers.read32(reg::kMipsWrapperIrqStatus), reg::kMipsWrapperIrqStatus_MaskAll, reg::kMipsWrapperIrqStatus_Event.bit());
    case FirmwareProcessor::None: break;
  }
  return false;
}

void firmware_irq_clear(driver::IRegisterSpace& registers, FirmwareProcessor processor) {
  switch (processor) {
    case FirmwareProcessor::Meta: registers.write32(reg::kMetaSpMslvirqstatus, kMetaIrqClearValue); return;
    case FirmwareProcessor::RiscV:
      registers.write32(reg::kIrqOs0EventClear, static_cast<uint32_t>(reg::kIrqOs0EventClear_Source.bit()));
      (void)registers.read32(reg::kIrqOs0EventClear);
      return;
    case FirmwareProcessor::Mips: registers.write32(reg::kMipsWrapperIrqClear, static_cast<uint32_t>(reg::kMipsWrapperIrqClear_Event.bit())); return;
    case FirmwareProcessor::None: return;
  }
}

bool safety_events_supported(const PvrRogueDeviceInfo& info) {
  return info.has(Feature::Roguexe) && (info.value(Feature::EccRams) > 0 || info.has(Feature::WatchdogTimer));
}

bool safety_irq_pending(driver::IRegisterSpace& registers) {
  return pending_bit(registers.read32(reg::kEventStatus), reg::kEventStatus_MaskRoguexe, reg::kEventStatus_Safety.bit());
}

SafetyEvents handle_safety_events(driver::IRegisterSpace& registers) {
  SafetyEvents seen;
  while (seen.rounds < kSafetyMaxRounds && safety_irq_pending(registers)) {
    ++seen.rounds;
    registers.write32(reg::kEventClear, static_cast<uint32_t>(reg::kEventClear_Safety.bit()));
    const uint32_t events = registers.read32(reg::kSafetyEventStatusRoguexe) & kSafetyEventsHandled;
    registers.write32(reg::kSafetyEventClearRoguexe, events);
    seen.events |= events;
    if (events & reg::kSafetyEventStatus_FaultFw_Roguexe.bit()) {
      const uint32_t status = registers.read32(reg::kFaultFwStatus);
      registers.write32(reg::kFaultFwClear, status);
      seen.fault_fw_status |= status;
    }
  }
  return seen;
}

}  // namespace hardware::pvr_rogue
