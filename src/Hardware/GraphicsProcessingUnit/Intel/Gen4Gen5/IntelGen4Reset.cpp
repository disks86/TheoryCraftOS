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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"

namespace hardware::intel_gen4 {

IntelGen4Reset::IntelGen4Reset(IntelGen4Mmio& mmio, Group group, intel_mem::IntelMemReset& reset, IntelGen4Interrupts& interrupts)
    : mmio_(mmio), group_(group), reset_(reset), interrupts_(interrupts) {}

MemStatus IntelGen4Reset::clear_errors(uint32_t* stuck) {
  *stuck = 0;
  mmio_.write32(reg::kPgtblEr, 0);
  mmio_.write32(reg::kIpeirI965, 0);
  // EIR is write-one-to-clear (5.3): writing back what it holds clears every bit that is not held by a level error.
  const uint32_t eir = mmio_.read32(reg::kEir);
  if (eir == IntelGen4Interrupts::kAllOnes) [[unlikely]] return MemStatus::Dead;
  mmio_.write32(reg::kEir, eir);
  const uint32_t left = mmio_.read32(reg::kEir);
  if (left == IntelGen4Interrupts::kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (left != 0) {
    interrupts_.mask_stuck_errors(left);
    *stuck = left;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen4Reset::reset(ArrayView<IntelGen4Engine* const> engines, IIntelGen4DisplayReset* display, ResetResult* result) {
  *result = ResetResult{};
  for (IntelGen4Engine* engine : engines) {
    if (engine == nullptr || !engine->present()) continue;
    bool idle_timeout = false;
    const MemStatus stopped = engine->stop(false, &idle_timeout);
    if (stopped == MemStatus::Dead) [[unlikely]] return MemStatus::Dead;
    // A hung ring may neither go idle nor clear: the reset is what repairs it, so it goes on.
    result->stop_timeouts += (idle_timeout || stopped != MemStatus::Ok) ? 1u : 0u;
  }
  const MemStatus masked = interrupts_.reset();
  if (masked != MemStatus::Ok) [[unlikely]] return masked;

  const bool display_too = is_gen4(group_) && display != nullptr;
  if (display_too) {
    if (!display->save()) [[unlikely]] return MemStatus::Invalid;   // nothing reset yet
    result->display_saved = true;
  }

  MemStatus status = MemStatus::Timeout;
  for (uint32_t attempt = 0; attempt < kAttempts; ++attempt) {
    ++result->attempts;
    status = reset_.reset_full();
    result->reset_status = status;
    if (status == MemStatus::Ok || status == MemStatus::Dead || status == MemStatus::BadArgument) break;
  }

  if (is_g4x(group_)) {
    const uint32_t gate = mmio_.read32(reg::kVdecclkGateD);
    if (gate != IntelGen4Interrupts::kAllOnes && (gate & reg::kVcpUnitClockGateDisable) != 0)
      mmio_.write32(reg::kVdecclkGateD, gate & ~reg::kVcpUnitClockGateDisable);
    mmio_.posting_read(reg::kVdecclkGateD);
  }
  if (status != MemStatus::Ok) [[unlikely]] {
    if (display_too) result->display_restored = display->restore();   // give the screen back even though the GPU is lost
    return status;
  }

  uint32_t stuck = 0;
  const MemStatus cleared = clear_errors(&stuck);
  result->stuck_errors = stuck;
  if (display_too) {
    result->display_restored = display->restore();
    if (!result->display_restored) [[unlikely]] return cleared == MemStatus::Ok ? MemStatus::Invalid : cleared;
  }
  return cleared;
}

}  // namespace hardware::intel_gen4
