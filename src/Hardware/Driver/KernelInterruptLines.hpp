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

// The kernel's IInterruptLines. AArch64: a line number is a GIC INTID; the routine table is entered from the kernel's exception dispatch, which acknowledges
// and ends the interrupt. x86-64: a line number indexes the vectors kernel::kVectorDriverUnitFirst.. set aside for driver units' message-signalled
// interrupts (allocate_message_line() hands them out; the unit programs the vector into its device with PciMsi/PciMsix). RISC-V and LoongArch images drive no
// external interrupt controller yet: attach() answers false there and units poll.
#pragma once
#include "Hardware/Driver/InterruptLines.hpp"

namespace hardware::driver {

class KernelInterruptLines final : public IInterruptLines {
 public:
  static constexpr uint32_t kMaxLines = 32;

  bool attach(uint32_t number, bool level, bool active_high, InterruptRoutine routine, void* context, const char* name) override;
  void detach(uint32_t number, InterruptRoutine routine, void* context) override;
  Optional<MessageLine> allocate_message_line() override;

 private:
  struct Line {
    SharedInterruptLine sharers;
    uint32_t number = 0;
    int32_t io_device = -1;
    bool used = false;
  };
  Line* find(uint32_t number);
  Line lines_[kMaxLines];
  kernel::Mutex mutex_;        // attach, detach and the message line counter
  uint32_t message_lines_ = 0;
};

}  // namespace hardware::driver
