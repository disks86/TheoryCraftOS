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

// The AGX mailbox's interrupt path where no thread can be started (tests/KernelStubs.cpp, as before the scheduler runs): the thread half
// runs from the owner's poll(), with the interrupt attached and with it refused.
#include <stdio.h>
#include <deque>
#include <mutex>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxMailbox.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRegisters.hpp"

using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kA2iControl = reg::kMailboxBase + reg::kA2iControl, kI2aControl = reg::kMailboxBase + reg::kI2aControl;
constexpr uint64_t kRecv0 = reg::kMailboxBase + reg::kI2aRecv0, kRecv1 = reg::kMailboxBase + reg::kI2aRecv1;

struct Asc {
  RegisterModel model{"asc", 0x40000, nullptr, true};
  std::deque<std::pair<uint64_t, uint64_t>> inbound;
  Asc() {
    model.define(kA2iControl).read_only().reset_value(reg::kControlEmpty);
    model.define(kI2aControl).read_only().on_read([this](uint64_t) -> uint64_t { return inbound.empty() ? reg::kControlEmpty : 0; });
    model.define(kRecv0).width(8).read_only().on_read([this](uint64_t) -> uint64_t { return inbound.empty() ? 0 : inbound.front().first; });
    model.define(kRecv1).width(8).read_only().on_read([this](uint64_t) -> uint64_t {
      if (inbound.empty()) return 0;
      const uint64_t word = inbound.front().second;
      inbound.pop_front();
      return word;
    });
  }
};

struct Dispatcher {
  AgxMailbox* mailbox = nullptr;
  std::vector<uint64_t> got;
  int runs = 0;
  static void run(void* context) {
    Dispatcher* self = static_cast<Dispatcher*>(context);
    ++self->runs;
    MailboxMessage message;
    while (self->mailbox->receive(&message)) self->got.push_back(message.payload);
  }
};

void test_attached_pumped() {
  Asc asc;
  FakeDriverTime time;
  FakeInterruptLines lines;
  AgxMailbox mailbox(asc.model, time);
  Dispatcher dispatcher;
  dispatcher.mailbox = &mailbox;
  hardware::driver::PlatformInterrupt line;
  line.number = 1146;
  AgxMailboxInterrupts interrupts(mailbox, time);
  interrupts.start(&lines, &line, &Dispatcher::run, &dispatcher);
  CHECK(interrupts.attached() && !interrupts.threaded());
  asc.inbound.emplace_back(1, 0x20);
  asc.inbound.emplace_back(2, 0x20);
  CHECK(lines.raise(1146));
  CHECK(asc.inbound.empty() && dispatcher.runs == 0);   // the routine only drained and signalled
  interrupts.poll();
  CHECK(dispatcher.runs == 1 && (dispatcher.got == std::vector<uint64_t>{1, 2}));
  interrupts.poll();
  CHECK(dispatcher.runs == 1);   // not signalled again: nothing runs
  interrupts.stop();
  CHECK(lines.attached(1146) == 0);
}

void test_refused_pumped() {
  Asc asc;
  FakeDriverTime time;
  FakeInterruptLines lines;
  lines.refuse_attach = true;
  AgxMailbox mailbox(asc.model, time);
  Dispatcher dispatcher;
  dispatcher.mailbox = &mailbox;
  hardware::driver::PlatformInterrupt line;
  line.number = 1146;
  AgxMailboxInterrupts interrupts(mailbox, time);
  interrupts.start(&lines, &line, &Dispatcher::run, &dispatcher);
  CHECK(!interrupts.attached() && !interrupts.threaded());
  interrupts.poll();
  CHECK(dispatcher.runs == 0);   // empty FIFO: nothing to do
  asc.inbound.emplace_back(7, 0x20);
  interrupts.poll();
  CHECK(dispatcher.runs == 1 && (dispatcher.got == std::vector<uint64_t>{7}));
}

// A line that is attached but never fires: the wait loop notices after the grace time and polls from then on.
void test_watchdog() {
  Asc asc;
  FakeDriverTime time;
  FakeInterruptLines lines;
  AgxMailbox mailbox(asc.model, time);
  Dispatcher dispatcher;
  dispatcher.mailbox = &mailbox;
  hardware::driver::PlatformInterrupt line;
  line.number = 575;
  AgxMailboxInterrupts interrupts(mailbox, time);
  interrupts.start(&lines, &line, &Dispatcher::run, &dispatcher);
  CHECK(interrupts.attached());
  asc.inbound.emplace_back(9, 0x20);
  interrupts.poll();                 // first sight of a message the routine did not take
  CHECK(dispatcher.got.empty() && interrupts.attached());
  time.advance(AgxMailboxInterrupts::kInterruptGraceUs - 1);
  interrupts.poll();
  CHECK(dispatcher.got.empty() && interrupts.attached());
  time.advance(1);
  interrupts.poll();                 // given up: detached, polled, dispatched
  CHECK(!interrupts.attached() && interrupts.fell_back() && lines.attached(575) == 0 && !mailbox.interrupt_driven());
  CHECK((dispatcher.got == std::vector<uint64_t>{9}));
  asc.inbound.emplace_back(10, 0x20);
  interrupts.poll();
  CHECK((dispatcher.got == std::vector<uint64_t>{9, 10}));
  // A line that does fire resets the watchdog.
  AgxMailboxInterrupts working(mailbox, time);
  interrupts.stop();
  working.start(&lines, &line, &Dispatcher::run, &dispatcher);
  asc.inbound.emplace_back(11, 0x20);
  working.poll();
  CHECK(lines.raise(575));
  time.advance(AgxMailboxInterrupts::kInterruptGraceUs * 2);
  working.poll();
  CHECK(working.attached() && !working.fell_back());
  CHECK((dispatcher.got == std::vector<uint64_t>{9, 10, 11}));
}

}  // namespace

int main() {
  test_attached_pumped();
  test_refused_pumped();
  test_watchdog();
  if (g_failed) {
    printf("AgxMailboxPumpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxMailboxPumpTest: all passed\n");
  return 0;
}
