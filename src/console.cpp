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

#include "console.hpp"
#include "GraphicsConsole.hpp"
#include "Hardware/DebugConsole.hpp"
#include "Hardware/TextConsole.hpp"
#include "HardwareTest/HardwareTestLog.hpp"
#include "Kernel/Thread.hpp"
#include "Kernel/RawSpinLock.hpp"

namespace {
// constexpr-constructed: no static initializers run in this freestanding image.
hardware::DebugConsole g_debug;
hardware::TextConsole g_text;
GraphicsConsole g_graphics;
bool g_debug_enabled = true;

// Output from several threads must not tear: one lock, taken per call (and
// held across a whole Guard block). Re-entrant for the thread that holds it; the
// holder runs with interrupts masked, so it is never descheduled while holding it.
kernel::RawSpinLock g_lock;
uint64_t g_owner = 0;  // the holder: its thread (or, before threads exist, 1 + the core); 0 = free
uint32_t g_depth = 0;

bool g_screen_enabled = true;
void putc(char c) {
  if (g_debug_enabled) {
    g_debug.put(c);
    hardware_test::capture(c);   // (a test on a real machine, where nothing listens at the debug port)
  }
  if (!g_screen_enabled) return;
  if (g_graphics.attached()) g_graphics.put(c);
  else g_text.put(c);
}
}  // namespace

namespace console {
void lock() {
  const kernel::Thread* thread = kernel::current_thread();
  const uint64_t me = thread ? reinterpret_cast<uint64_t>(thread) : 1 + kernel::current_core();
  const uint64_t flags = kernel::irq_save();
  if (g_depth > 0 && g_owner == me) {  // nested on this core: we already hold it
    ++g_depth;
    kernel::irq_restore(flags);
    return;
  }
  kernel::irq_restore(flags);
  g_lock.lock();
  g_owner = me;
  g_depth = 1;
}

void unlock() {
  // The flush runs while the lock is still held (depth 1): a GPU driver that logs from it (a command timeout) nests instead of
  // spinning on a lock this core already owns.
  if (g_depth == 1) g_graphics.flush();  // a GPU with a separate screen copy needs the finished output pushed over
  if (--g_depth == 0) {
    g_owner = 0;
    g_lock.unlock();
  }
}

void break_lock() {  // for a panic: the holder may be the code that just crashed
  kernel::stop_other_cores();  // first: they could take the lock again, or draw over what comes
  g_depth = 0;
  g_owner = 0;
  g_lock.reset();
  g_screen_enabled = true;  // whoever has the screen, the panic message goes on it
  g_graphics.take_over_for_panic();
}

void init(efi::SystemTable* st) {
  g_debug.initialize();
  g_text.bind(st);
  g_text.initialize();
}

void use_gpu(hardware::IGraphicsProcessingUnit* gpu) { g_graphics.attach(gpu); }

void show_banner(ArrayView<const uint32_t> pixels, uint32_t width, uint32_t height) {
  Guard guard;
  g_graphics.show_banner(pixels, width, height);
}

void set_debug_output(bool enabled) {
  Guard guard;
  g_debug_enabled = enabled;
}

void set_screen_output(bool enabled) {
  Guard guard;
  g_screen_enabled = enabled;
}

void set_color(uint32_t rgb) {
  Guard guard;
  g_graphics.set_foreground(rgb);
}

void debug_puts(StringView text) {
  Guard guard;
  if (!g_debug_enabled) return;
  for (char c : text) {
    g_debug.put(c);
    hardware_test::capture(c);
  }
}

void puts(StringView text) {
  Guard guard;
  for (char c : text) putc(c);
}

void put_hex(uint64_t v) {
  Guard guard;
  puts("0x");
  for (int shift = 60; shift >= 0; shift -= 4)
    putc("0123456789abcdef"[(v >> shift) & 0xF]);
}

void put_dec(int64_t v) {
  Guard guard;
  char digits[21];
  int n = 0;
  uint64_t magnitude = v < 0 ? 0 - static_cast<uint64_t>(v) : static_cast<uint64_t>(v);
  do digits[n++] = static_cast<char>('0' + magnitude % 10); while (magnitude /= 10);
  if (v < 0) putc('-');
  while (n) putc(digits[--n]);
}
}  // namespace console
