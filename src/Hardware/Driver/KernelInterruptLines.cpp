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

#include "Hardware/Driver/KernelInterruptLines.hpp"
#include "Kernel/Interrupts.hpp"
#if defined(__x86_64__)
#include "Kernel/Apic.hpp"
#elif defined(__aarch64__)
#include "Arch/AArch64/Gic.hpp"
#endif

namespace hardware::driver {

namespace {
#if defined(__x86_64__) || defined(__aarch64__)
// Entered from the kernel's interrupt dispatch with the line's routines as the context.
kernel::Frame* on_line(kernel::Frame* frame, void* context) {
#if defined(__x86_64__)
  kernel::apic::eoi();   // (edge-triggered messages: acknowledged before the routines look at the device, so one that arrives meanwhile is not lost)
#endif
  (void)static_cast<SharedInterruptLine*>(context)->dispatch();
  return frame;
}
#endif
}  // namespace

KernelInterruptLines::Line* KernelInterruptLines::find(uint32_t number) {
  for (Line& line : lines_)
    if (line.used && line.number == number) return &line;
  return nullptr;
}

bool KernelInterruptLines::attach(uint32_t number, bool level, bool active_high, InterruptRoutine routine, void* context, const char* name) {
  (void)level;
  (void)active_high;   // (the firmware configured the trigger of the lines it describes; the GIC driver has no call to change it)
#if defined(__x86_64__) || defined(__aarch64__)
  if (!routine) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  Line* line = find(number);
  const bool fresh = line == nullptr;
  if (fresh) {
    for (Line& candidate : lines_) {
      if (!candidate.used) {
        line = &candidate;
        break;
      }
    }
    if (!line) [[unlikely]] return false;
  }
  if (!line->sharers.add(routine, context)) [[unlikely]] return false;
  if (!fresh) return true;
  line->number = number;
  line->used = true;
#if defined(__x86_64__)
  if (number >= kernel::kVectorDriverUnitCount) [[unlikely]] {
    (void)line->sharers.remove(routine, context, [] {});
    line->used = false;
    return false;
  }
  const kernel::Vector vector = static_cast<kernel::Vector>(kernel::kVectorDriverUnitFirst + number);
  line->io_device = kernel::register_io_device(name, static_cast<int32_t>(kernel::current_core()));
  if (!kernel::set_device_interrupt_handler(vector, line->io_device, &on_line, &line->sharers)) kernel::set_interrupt_handler(vector, &on_line, &line->sharers);
#else
  (void)name;
  if (number >= kernel::kVectorMax) [[unlikely]] {
    (void)line->sharers.remove(routine, context, [] {});
    line->used = false;
    return false;
  }
  kernel::set_interrupt_handler(static_cast<kernel::Vector>(number), &on_line, &line->sharers);
  kernel::gic::enable_interrupt(number);
#endif
  return true;
#else
  (void)number;
  (void)routine;
  (void)context;
  (void)name;
  return false;   // no external interrupt controller is driven on this architecture yet
#endif
}

void KernelInterruptLines::detach(uint32_t number, InterruptRoutine routine, void* context) {
  kernel::ScopedMutex guard(mutex_);
  Line* line = find(number);
  if (!line) return;
  (void)line->sharers.remove(routine, context, [] { kernel::cpu_relax(); });
  if (!line->sharers.empty()) return;
#if defined(__x86_64__)
  (void)kernel::set_device_interrupt_handler(static_cast<kernel::Vector>(kernel::kVectorDriverUnitFirst + number), line->io_device, nullptr, nullptr);
  kernel::unregister_io_device(line->io_device);
  line->io_device = -1;
#elif defined(__aarch64__)
  kernel::gic::disable_interrupt(number);
  kernel::set_interrupt_handler(static_cast<kernel::Vector>(number), nullptr, nullptr);
#endif
  line->used = false;
}

Optional<IInterruptLines::MessageLine> KernelInterruptLines::allocate_message_line() {
#if defined(__x86_64__)
  kernel::ScopedMutex guard(mutex_);
  if (message_lines_ >= kernel::kVectorDriverUnitCount) return Optional<MessageLine>();
  const uint32_t number = message_lines_++;
  return Optional<MessageLine>(MessageLine{number, static_cast<uint32_t>(kernel::kVectorDriverUnitFirst) + number});
#else
  (void)message_lines_;
  return Optional<MessageLine>();   // message interrupts need the GIC's ITS (or the platform's equivalent), which is not driven yet
#endif
}

}  // namespace hardware::driver
