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

// Host test of the driver units' register access: driver::IRegisterSpace and what is built on it (MmioRegisterSpace, RegisterWindow, IndexedRegisters,
// RegisterField, the poll loops), the adapters to and from the older register interfaces (Driver/RegisterAdapters.hpp), and the test doubles the units'
// own tests stand on (tests/RegisterModel.hpp, tests/FakeDriverTime.hpp, tests/DriverEventLog.hpp), with several threads sharing them.
//
//   g++ -std=c++20 -O1 -g -fsanitize=address,undefined -I src tests/DriverRegisterTest.cpp tests/HostThreads.cpp -pthread
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/RegisterAdapters.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::driver;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

// True if `action` stops the program (a bounds violation aborts in the host tests). Run in a child, before the test starts threads.
template <class Action>
bool dies(Action&& action) {
  fflush(stdout);
  const pid_t child = fork();
  if (child == 0) {
    if (!freopen("/dev/null", "w", stderr)) _exit(0);
    action();
    _exit(0);
  }
  int status = 0;
  waitpid(child, &status, 0);
  return !(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

void test_widths_and_helpers() {
  RegisterModel m("m", 0x100);
  m.define(0x00).width(1);
  m.define(0x02).width(2);
  m.define(0x08).width(8);
  m.define(0x20).width(2);
  m.define(0x30).width(1);
  m.define(0x40).width(8);
  IRegisterSpace& s = m;
  s.write8(0x00, 0xA5);
  s.write16(0x02, 0xBEEF);
  s.write32(0x04, 0x12345678);
  s.write64(0x08, 0x1122334455667788ull);
  CHECK(s.read8(0x00) == 0xA5 && s.read16(0x02) == 0xBEEF && s.read32(0x04) == 0x12345678 && s.read64(0x08) == 0x1122334455667788ull);
  CHECK(s.length() == 0x100);

  // update*: only the masked bits change, the old value comes back.
  CHECK(s.update32(0x04, 0x00FF0000, 0xFFAAFFFF) == 0x12345678 && s.read32(0x04) == 0x12AA5678);
  s.write16(0x20, 0x1234);
  CHECK(s.update16(0x20, 0x0F0F, 0xFFFF) == 0x1234 && s.read16(0x20) == 0x1F3F);
  s.write8(0x30, 0x81);
  CHECK(s.update8(0x30, 0x7E, 0x00) == 0x81 && s.read8(0x30) == 0x81);
  CHECK(s.update8(0x30, 0x0F, 0x06) == 0x81 && s.read8(0x30) == 0x86);
  s.write64(0x40, 0xFFFFFFFF00000000ull);
  CHECK(s.update64(0x40, 0xFF000000000000FFull, 0x12000000000000ABull) == 0xFFFFFFFF00000000ull && s.read64(0x40) == 0x12FFFFFF000000ABull);
  s.write32(0x50, 0x0F);
  s.set_bits32(0x50, 0xF0);
  CHECK(s.read32(0x50) == 0xFF);
  s.clear_bits32(0x50, 0x3C);
  CHECK(s.read32(0x50) == 0xC3);

  // write_masked16: one write, the mask in the upper half, value bits outside the mask dropped, no read.
  m.clear_log();
  s.write_masked16(0x60, 0x00F0, 0xFFA5);
  CHECK(m.wrote_exactly({{0x60, 0x00F000A0}}) && m.read_count(0x60) == 0);

  // 64 bits as two 32-bit accesses, low half first.
  m.clear_log();
  s.write64_split(0x70, 0xAABBCCDD11223344ull);
  CHECK(m.wrote_exactly({{0x70, 0x11223344}, {0x74, 0xAABBCCDD}}));
  m.clear_log();
  CHECK(s.read64_split(0x70) == 0xAABBCCDD11223344ull);
  const std::vector<RegisterModel::Access> reads = m.accesses();
  CHECK(reads.size() == 2 && reads[0].offset == 0x70 && reads[1].offset == 0x74 && !reads[0].write && reads[0].bytes == 4);
  CHECK(m.violations().empty());
}

void test_poll() {
  // Ready at once: no delay, one read.
  {
    FakeDriverTime time;
    RegisterModel m("m", 0x100);
    m.poke(0x10, 0x80);
    uint32_t last = 0;
    CHECK(m.poll32(0x10, 0x80, 0x80, time, 1000, 100, &last) && last == 0x80 && time.delay_count() == 0 && m.read_count(0x10) == 1);
  }
  // Becomes ready while waiting: the device answers after 250 us, the loop sees it at the next step.
  {
    FakeDriverTime time;
    RegisterModel m("m", 0x100);
    time.at(250, [&] { m.poke(0x10, 0x3); });
    const uint64_t start = time.now_us();
    uint32_t last = 0xFFFF;
    CHECK(m.poll32(0x10, 0x3, 0x3, time, 1000, 100, &last) && last == 3);
    CHECK(time.now_us() - start == 300 && time.delay_count() == 3 && time.total_delay_us() == 300 && m.read_count(0x10) == 4);
  }
  // Timeout: exactly the timeout passes, `last` holds the last value, and there is one more read after the deadline.
  {
    FakeDriverTime time;
    RegisterModel m("m", 0x100);
    m.poke(0x10, 0x40);
    const uint64_t start = time.now_us();
    uint32_t last = 0;
    CHECK(!m.poll32(0x10, 0x80, 0x80, time, 1000, 100, &last) && last == 0x40);
    CHECK(time.now_us() - start == 1000 && time.delay_count() == 10 && m.read_count(0x10) == 12);
  }
  // Ready exactly at the deadline: the timer fires during the last delay, the read in the loop sees it.
  {
    FakeDriverTime time;
    RegisterModel m("m", 0x100);
    time.at(1000, [&] { m.poke(0x10, 1); });
    const uint64_t start = time.now_us();
    CHECK(m.poll32(0x10, 1, 1, time, 1000, 100) && time.now_us() - start == 1000);
  }
  // Ready only after the deadline has passed (the thread was held up): the extra read still sees it. The last delay overshoots the deadline by 300 us.
  {
    FakeDriverTime time;
    RegisterModel m("m", 0x100);
    time.at(1200, [&] { m.poke(0x10, 1); });
    CHECK(m.poll32(0x10, 1, 1, time, 1000, 700));
    FakeDriverTime late;
    RegisterModel n("n", 0x100);
    late.at(1401, [&] { n.poke(0x10, 1); });
    CHECK(!n.poll32(0x10, 1, 1, late, 1000, 700));
  }
  // A zero timeout looks (twice at most) and never waits; a zero interval still makes progress.
  {
    FakeDriverTime time;
    RegisterModel m("m", 0x100);
    CHECK(!m.poll32(0x10, 1, 1, time, 0, 100) && time.delay_count() == 0 && m.read_count(0x10) == 2);
    CHECK(!m.poll32(0x10, 1, 1, time, 5, 0) && time.delay_count() == 5 && time.total_delay_us() == 5);
  }
  // 64 bits, and the mask/expected compare with other bits set.
  {
    FakeDriverTime time;
    RegisterModel m("m", 0x100);
    m.define(0x18).width(8);
    m.poke(0x18, 0xF000000000000001ull);
    time.at(50, [&] { m.poke(0x18, 0x7000000000000002ull); });
    uint64_t last = 0;
    CHECK(m.poll64(0x18, 0x8000000000000003ull, 0x2, time, 400, 20, &last) && last == 0x7000000000000002ull && time.total_delay_us() == 60);
    CHECK(!m.poll64(0x18, 0x8000000000000000ull, 0x8000000000000000ull, time, 40, 20, &last) && last == 0x7000000000000002ull);
    CHECK(m.violations().empty());
  }
  // The general loop: a condition over two registers.
  {
    FakeDriverTime time;
    RegisterModel m("m", 0x100);
    time.at(30, [&] { m.poke(0x00, 1); });
    time.at(70, [&] { m.poke(0x04, 1); });
    uint32_t calls = 0;
    CHECK(IRegisterSpace::poll(time, 500, 10, [&] {
      ++calls;
      return m.read32(0x00) == 1 && m.read32(0x04) == 1;
    }));
    CHECK(calls == 8 && time.total_delay_us() == 70);
    calls = 0;
    CHECK(!IRegisterSpace::poll(time, 30, 10, [&] { return ++calls == 100; }) && calls == 5);
  }
  // The log line of a delay, and the order of events across doubles.
  {
    EventLog log;
    FakeDriverTime time(&log);
    RegisterModel m("pc", 0x100, &log);
    m.write32(0x8, 1);
    time.delay_us(40);
    (void)m.read32(0x8);
    CHECK(log.in_order({"pc w 0x8 0x1", "delay 40", "pc r 0x8 0x1"}) && !log.in_order({"delay 40", "pc w 0x8 0x1"}) && log.size() == 3);
    CHECK(log.find("delay 40") == 1 && log.find("delay 40", 2) == -1 && log.contains("pc r 0x8 0x1") && !log.contains("pc r 0x8 0x2"));
    log.clear();
    CHECK(log.size() == 0);
  }
  // advance() without a wait; timers in order; a timer that schedules another; the clock value a timer sees.
  {
    FakeDriverTime time;
    std::string order;
    const uint64_t start = time.now_us();
    CHECK(start != 0);
    time.at(20, [&] { order += "b"; CHECK(time.now_us() == start + 20); time.at(5, [&] { order += "c"; }); });
    time.at(10, [&] { order += "a"; });
    time.at(100, [&] { order += "z"; });
    time.advance(50);
    CHECK(order == "abc" && time.now_us() == start + 50 && time.delay_count() == 0 && time.total_delay_us() == 0);
    time.delay_us(50);
    CHECK(order == "abcz" && time.now_us() == start + 100 && time.delay_count() == 1);
  }
}

void test_mmio_space() {
  alignas(8) static uint8_t memory[64];
  memset(memory, 0, sizeof memory);
  MmioRegisterSpace space(MmioRegion(reinterpret_cast<uint64_t>(memory), sizeof memory));
  CHECK(space.valid() && space.length() == 64 && space.region().address() == reinterpret_cast<uint64_t>(memory));
  CHECK(!MmioRegisterSpace().valid() && MmioRegisterSpace().length() == 0);
  space.write8(1, 0x11);
  space.write16(2, 0x3322);
  space.write32(4, 0x77665544);
  space.write64(8, 0xFFEEDDCCBBAA9988ull);
  const uint8_t wanted[16] = {0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
  CHECK(memcmp(memory, wanted, 16) == 0);
  CHECK(space.read8(1) == 0x11 && space.read16(2) == 0x3322 && space.read32(4) == 0x77665544 && space.read64(8) == 0xFFEEDDCCBBAA9988ull);
  CHECK(space.read64_split(8) == 0xFFEEDDCCBBAA9988ull && space.read8(63) == 0);
  space.write32(60, 0xCAFEF00D);
  CHECK(space.read32(60) == 0xCAFEF00D);
  CHECK(space.update32(4, 0xFF, 0x00) == 0x77665544 && memory[4] == 0);
  FakeDriverTime time;
  CHECK(space.poll32(60, 0xFFFF, 0xF00D, time, 100, 10) && !space.poll32(60, 0xFFFF, 0, time, 100, 10));

  // Outside the window, misaligned, or a width there is none of: the OS stops (the test's bounds_violation aborts).
  CHECK(dies([&] { (void)space.read32(64); }));
  CHECK(dies([&] { (void)space.read32(62); }));
  CHECK(dies([&] { space.write64(60, 0); }));
  CHECK(dies([&] { (void)space.read8(64); }));
  CHECK(dies([&] { (void)space.read32(~uint64_t{0} - 1); }));
  CHECK(dies([&] { (void)space.read16(1); }));
  CHECK(dies([&] { space.write32(2, 0); }));
  CHECK(dies([&] { (void)space.read(0, 3); }));
  CHECK(dies([&] { space.write(0, 0, 0); }));
  CHECK(dies([&] { MmioRegisterSpace none; (void)none.read32(0); }));
  CHECK(!dies([&] { (void)space.read32(60); space.write8(63, 1); }));
}

void test_window() {
  RegisterModel m("m", 0x1000);
  RegisterWindow w(m, 0x400, 0x100);
  CHECK(w.length() == 0x100);
  w.write32(0x10, 0xABCD);
  CHECK(m.peek(0x410) == 0xABCD && w.read32(0x10) == 0xABCD && m.wrote_exactly({{0x410, 0xABCD}}));
  w.write8(0xFF, 7);
  w.write32(0xFC, 9);
  // A window of a window, the whole space, and an empty window at the very end.
  RegisterWindow inner(w, 0x80, 0x20);
  inner.write32(0x1C, 5);
  CHECK(m.peek(0x49C) == 5);
  RegisterWindow all(m, 0, 0x1000);
  CHECK(all.read32(0x49C) == 5 && all.length() == 0x1000);
  CHECK(!dies([&] { RegisterWindow end(m, 0x1000, 0); (void)end.length(); }));
  // The helpers of IRegisterSpace go through the window too.
  CHECK(w.update32(0x10, 0xF, 0x1) == 0xABCD && m.peek(0x410) == 0xABC1);
  CHECK(m.violations().empty());

  CHECK(dies([&] { (void)w.read32(0x100); }));
  CHECK(dies([&] { (void)w.read32(0xFE); }));
  CHECK(dies([&] { w.write64(0xFC, 0); }));
  CHECK(dies([&] { (void)w.read8(0x100); }));
  CHECK(dies([&] { (void)w.read32(~uint64_t{0} - 3); }));
  CHECK(dies([&] { (void)inner.read32(0x20); }));
  CHECK(dies([&] { RegisterWindow bad(m, 0xF80, 0x100); (void)bad.length(); }));
  CHECK(dies([&] { RegisterWindow bad(m, 0x1001, 0); (void)bad.length(); }));
  CHECK(dies([&] { RegisterWindow bad(m, 8, ~uint64_t{0}); (void)bad.length(); }));
  CHECK(dies([&] { RegisterWindow bad(m, ~uint64_t{0}, 2); (void)bad.length(); }));
}

void test_indexed() {
  // A device with an index register at 0x38 and a data register at 0x3C: the model keeps 256 inner registers.
  RegisterModel m("m", 0x100);
  uint32_t inner[256] = {};
  m.define(0x3C).on_read([&](uint64_t) { return uint64_t{inner[m.peek(0x38) & 0xFF]}; }).on_write([&](uint64_t v) { inner[m.peek(0x38) & 0xFF] = static_cast<uint32_t>(v); });
  IndexedRegisters indexed(m, 0x38, 0x3C);
  indexed.write(0x10, 0xAAAA5555);
  indexed.write(0x11, 0x12345678);
  CHECK(inner[0x10] == 0xAAAA5555 && inner[0x11] == 0x12345678 && indexed.read(0x10) == 0xAAAA5555 && indexed.read(0x11) == 0x12345678);
  m.clear_log();
  CHECK(indexed.update(0x11, 0x0000FF00, 0xFFFFABFF) == 0x12345678 && inner[0x11] == 0x1234AB78 && inner[0x10] == 0xAAAA5555);
  // The update selects the index once: index write, data read, data write.
  const std::vector<RegisterModel::Access> a = m.accesses();
  CHECK(a.size() == 3 && a[0].write && a[0].offset == 0x38 && a[0].value == 0x11 && !a[1].write && a[1].offset == 0x3C && a[2].write && a[2].offset == 0x3C && a[2].value == 0x1234AB78);
  CHECK(m.violations().empty());

  // Byte-wide pair (VGA style): index at 0x4, data at 0x5.
  RegisterModel vga("vga", 0x10);
  uint8_t bytes[256] = {};
  vga.define(0x4).width(1);
  vga.define(0x5).width(1).on_read([&](uint64_t) { return uint64_t{bytes[vga.peek(0x4)]}; }).on_write([&](uint64_t v) { bytes[vga.peek(0x4)] = static_cast<uint8_t>(v); });
  IndexedRegisters crtc(vga, 0x4, 0x5, 1, 1);
  crtc.write(0x1F, 0x1C3);                 // (only the low byte fits)
  CHECK(bytes[0x1F] == 0xC3 && crtc.read(0x1F) == 0xC3);
  CHECK(crtc.update(0x1F, 0x0F, 0x05) == 0xC3 && bytes[0x1F] == 0xC5);
  CHECK(vga.violations().empty());
  // 16-bit index, 32-bit data.
  RegisterModel wide("wide", 0x10);
  wide.define(0x0).width(2);
  IndexedRegisters pcie(wide, 0x0, 0x4, 2, 4);
  pcie.write(0x1234, 0xDEADBEEF);
  CHECK(wide.wrote_exactly({{0x0, 0x1234}, {0x4, 0xDEADBEEF}}) && wide.violations().empty());
}

void test_field() {
  constexpr RegisterField low{0, 4}, mid{8, 12}, top{28, 4}, all{0, 32}, one{31, 1}, none{5, 0};
  static_assert(low.mask() == 0xF && mid.mask() == 0x000FFF00 && top.mask() == 0xF0000000 && all.mask() == 0xFFFFFFFF && one.mask() == 0x80000000 && none.mask() == 0);
  static_assert(mid.place(0xABC) == 0x000ABC00 && mid.place(0xFFFFF) == 0x000FFF00 && mid.take(0x12345678) == 0x456);
  static_assert(top.place(0x1F) == 0xF0000000 && top.take(0xA0000001) == 0xA && all.place(0x89ABCDEF) == 0x89ABCDEF && all.take(0x89ABCDEF) == 0x89ABCDEF);
  static_assert(one.place(1) == 0x80000000 && one.take(0x80000000) == 1 && none.place(7) == 0 && none.take(0xFFFFFFFF) == 0);
  CHECK(low.place(0x12) == 0x2 && low.take(0xFFFFFFF7) == 7);
}

void test_model_behaviours() {
  EventLog log;
  RegisterModel m("dev", 0x100, &log);
  // Reset values and reset().
  m.define(0x00).reset_value(0x12345678);
  CHECK(m.read32(0x00) == 0x12345678 && m.peek(0x00) == 0x12345678);
  m.write32(0x00, 5);
  CHECK(m.read32(0x00) == 5);
  m.reset();
  CHECK(m.read32(0x00) == 0x12345678 && m.write_count() == 1);   // (the logs are kept)
  // An undefined register is plain storage that reads 0.
  CHECK(m.read32(0xF0) == 0 && m.peek(0xF4) == 0);
  m.write32(0xF0, 77);
  CHECK(m.read32(0xF0) == 77);

  // Read-only bits: the version field stays, the rest is stored.
  m.define(0x04).reset_value(0xAB000000).read_only(0xFF000000);
  m.write32(0x04, 0x11223344);
  CHECK(m.read32(0x04) == 0xAB223344);
  m.define(0x08).reset_value(0x46).read_only();
  m.write32(0x08, 0xFFFFFFFF);
  CHECK(m.read32(0x08) == 0x46);

  // Write-one-to-clear, with plain bits beside.
  m.define(0x0C).write_one_to_clear(0x0000FFFF);
  m.poke(0x0C, 0x0000F0F0);
  m.write32(0x0C, 0x00AA00F0);
  CHECK(m.read32(0x0C) == 0x00AAF000);
  m.write32(0x0C, 0);
  CHECK(m.read32(0x0C) == 0x0000F000);                         // (a 0 leaves W1C bits; the plain bits took the 0)
  m.write32(0x0C, 0xFFFF);
  CHECK(m.read32(0x0C) == 0);

  // A clear register beside a status register; the clear register stores nothing.
  m.define(0x24).write_one_to_clear(0x1FFFF).clears(0x28);
  m.poke(0x28, 0x30303);
  m.write32(0x24, 0x20101);
  CHECK(m.peek(0x28) == 0x30202 && m.read32(0x24) == 0);        // (bit 17 is outside the clear mask)
  m.define(0x34).clears(0x28);                                    // no mask: every written bit clears
  m.write32(0x34, 0xFFFFFFFF);
  CHECK(m.peek(0x28) == 0);

  // Self-clearing bits: gone at the next read, or after `reads` reads have still seen them.
  m.define(0x10).self_clearing(0x1);
  m.write32(0x10, 0x11);
  CHECK(m.peek(0x10) == 0x11 && m.read32(0x10) == 0x10 && m.read32(0x10) == 0x10);
  m.define(0x14).self_clearing(0x80000000, 2);
  m.write32(0x14, 0x80000003);
  CHECK(m.read32(0x14) == 0x80000003 && m.read32(0x14) == 0x80000003 && m.read32(0x14) == 3 && m.read32(0x14) == 3);
  m.write32(0x14, 0x2);                                           // (written without the bit: nothing pending)
  CHECK(m.read32(0x14) == 2);
  FakeDriverTime time;
  m.write32(0x14, 0x80000000);
  CHECK(m.poll32(0x14, 0x80000000, 0, time, 1000, 10) && time.delay_count() == 2);
  m.reset();                                                      // (a pending self-clear does not survive a reset)
  m.poke(0x14, 0x80000000);
  CHECK(m.read32(0x14) == 0x80000000);

  // Clear on read.
  m.define(0x18).clear_on_read(0xFF);
  m.poke(0x18, 0x1234);
  CHECK(m.read32(0x18) == 0x1234 && m.read32(0x18) == 0x1200 && m.peek(0x18) == 0x1200);

  // A script comes before the register's own value and does not disturb it.
  m.define(0x1C).reset_value(9).script({1, 2, 3});
  CHECK(m.read32(0x1C) == 1 && m.peek(0x1C) == 9 && m.read32(0x1C) == 2 && m.read32(0x1C) == 3 && m.read32(0x1C) == 9);
  m.define(0x1C).script({0xFFFFFFFF11ull});                       // (cut to the access width)
  CHECK(m.read32(0x1C) == 0xFFFFFF11);

  // Hooks: on_read replaces (and stores) the value; on_write sees the written value and may change other registers.
  uint32_t counter = 0;
  m.define(0x20).on_read([&](uint64_t v) { return v + ++counter; });
  m.poke(0x20, 100);
  CHECK(m.read32(0x20) == 101 && m.read32(0x20) == 103 && m.peek(0x20) == 103);
  uint64_t seen = 0;
  m.define(0x2C).read_only(0xF).on_write([&](uint64_t v) { seen = v; if (v & 1) m.poke(0x30, 0x100); });
  m.write32(0x2C, 0xFF);
  CHECK(seen == 0xFF && m.peek(0x2C) == 0xF0 && m.peek(0x30) == 0x100);
  // A hook may use the model itself (it runs unlocked).
  m.define(0x38).on_write([&](uint64_t v) { m.write32(0x3C, static_cast<uint32_t>(v) + 1); (void)m.read32(0x3C); });
  m.write32(0x38, 41);
  CHECK(m.peek(0x3C) == 42);

  // poke_bits.
  m.poke(0x40, 0xF0);
  m.poke_bits(0x40, 0x0F, 0x30);
  CHECK(m.peek(0x40) == 0xCF);
  CHECK(m.violations().empty());

  // The log: values, order, counts.
  m.clear_log();
  log.clear();
  m.write32(0x50, 1);
  m.write32(0x54, 2);
  (void)m.read32(0x50);
  m.write32(0x50, 3);
  m.write8(0x58, 0xFF);
  CHECK(m.write_count() == 4 && m.read_count(0x50) == 1 && m.read_count(0x54) == 0 && m.accesses().size() == 5);
  CHECK(m.writes_to(0x50) == std::vector<uint64_t>({1, 3}) && m.writes_to(0x5C).empty());
  CHECK(m.wrote_in_order({{0x50, 1}, {0x50, 3}}) && m.wrote_in_order({{0x54, 2}, {0x58, 0xFF}}) && m.wrote_in_order({}));
  CHECK(!m.wrote_in_order({{0x50, 3}, {0x50, 1}}) && !m.wrote_in_order({{0x50, 1}, {0x50, 1}}) && !m.wrote_in_order({{0x54, 3}}));
  CHECK(m.wrote_exactly({{0x50, 1}, {0x54, 2}, {0x50, 3}, {0x58, 0xFF}}) && !m.wrote_exactly({{0x50, 1}, {0x54, 2}, {0x50, 3}}));
  CHECK(m.wrote_exactly({{0x50, 3}, {0x58, 0xFF}}, 2) && m.wrote_exactly({}, 4) && !m.wrote_exactly({}, 5) && !m.wrote_exactly({{0x50, 1}, {0x54, 2}, {0x50, 3}, {0x58, 0xFE}}));
  CHECK(log.events == std::vector<std::string>({"dev w 0x50 0x1", "dev w 0x54 0x2", "dev r 0x50 0x1", "dev w 0x50 0x3", "dev w 0x58 0xff"}));
  CHECK(m.name() == "dev" && m.violations().empty());        // (0x58 was never defined: plain storage of any width)
  m.clear_log();
  CHECK(m.write_count() == 0 && m.accesses().empty());
}

void test_model_violations() {
  // Width: a defined register has one width.
  RegisterModel m("dev", 0x40);
  m.define(0x00);
  m.define(0x08).width(8);
  m.define(0x10).width(1);
  (void)m.read32(0x00);
  m.write64(0x08, 1);
  m.write8(0x10, 1);
  CHECK(m.violations().empty());
  (void)m.read16(0x00);
  CHECK(m.violations().size() == 1 && m.violations()[0] == "dev read 0x0 width 2: the register has 4 bytes");
  m.write32(0x08, 5);
  CHECK(m.violations().size() == 2 && m.violations()[1] == "dev write 0x8 width 4: the register has 8 bytes" && m.peek(0x08) == 5);   // (recorded, and still done)
  // Outside the space, misaligned, or not a width: recorded, reads all-ones of the width, the write is dropped and not logged.
  const uint64_t before = m.accesses().size();
  CHECK(m.read32(0x40) == 0xFFFFFFFF && m.read32(0x3E) == 0xFFFFFFFF && m.read16(0x21) == 0xFFFF && m.read64(0x3C) == ~uint64_t{0} && m.read8(0x40) == 0xFF);
  CHECK(m.read(0x20, 3) == 0xFFFFFF && m.read32(~uint64_t{0} - 3) == 0xFFFFFFFF);
  m.write32(0x22, 1);
  m.write32(0x1000, 1);
  m.write(0x20, 0, 1);
  CHECK(m.violations().size() == 12 && m.accesses().size() == before && m.peek(0x22) == 0 && m.peek(0x20) == 0);
  CHECK(m.violations()[2] == "dev read 0x40 width 4: outside the space or misaligned");
  // The last bytes of the space are fine.
  m.write32(0x3C, 1);
  m.write8(0x3F, 2);
  CHECK(m.violations().size() == 12);

  // Strict mode: only defined registers exist (the access is recorded as a violation; it still behaves as storage).
  RegisterModel strict("s", 0x40, nullptr, true);
  strict.define(0x04);
  strict.write32(0x04, 1);
  (void)strict.read32(0x04);
  CHECK(strict.violations().empty());
  strict.write32(0x08, 2);
  (void)strict.read32(0x0C);
  CHECK(strict.violations() == std::vector<std::string>({"s write 0x8: no such register", "s read 0xc: no such register"}));

  // A dead device: reads all-ones, writes are recorded and dropped, hooks do not run; alive again, the old values are there.
  EventLog log;
  RegisterModel dead("d", 0x40, &log);
  bool hooked = false;
  dead.define(0x00).reset_value(0x55).on_write([&](uint64_t) { hooked = true; }).on_read([&](uint64_t v) { hooked = true; return v; });
  dead.define(0x08).width(8);
  dead.set_dead(true);
  dead.write32(0x00, 0x66);
  CHECK(dead.read32(0x00) == 0xFFFFFFFF && dead.read64(0x08) == ~uint64_t{0} && dead.read8(0x20) == 0xFF && !hooked && dead.peek(0x00) == 0x55);
  CHECK(dead.wrote_exactly({{0x00, 0x66}}) && log.contains("d r 0x0 0xffffffff") && log.contains("d w 0x0 0x66"));
  FakeDriverTime time;
  CHECK(!dead.poll32(0x00, 0x1, 0x0, time, 100, 10));
  dead.set_dead(false);
  CHECK(dead.read32(0x00) == 0x55 && hooked && dead.violations().empty());
}

// --- The adapters.

struct FakeBank final : intel_gt::IRegisterBank {
  RegisterModel& m;
  explicit FakeBank(RegisterModel& model) : m(model) {}
  uint32_t read32(uint64_t offset) override { return m.read32(offset); }
  void write32(uint64_t offset, uint32_t value) override { m.write32(offset, value); }
};
struct FakeNv final : nv::INvRegisters {
  RegisterModel& m;
  uint32_t delayed = 0;
  explicit FakeNv(RegisterModel& model) : m(model) {}
  uint32_t read32(uint32_t offset) override { return m.read32(offset); }
  void write32(uint32_t offset, uint32_t value) override { m.write32(offset, value); }
  void delay_us(uint32_t us) override { delayed += us; }
};
struct FakeNpu final : INpuRegisters {
  RegisterModel& m;
  explicit FakeNpu(RegisterModel& model) : m(model) {}
  uint32_t read32(uint64_t offset) override { return m.read32(offset); }
  void write32(uint64_t offset, uint32_t value) override { m.write32(offset, value); }
  void write64(uint64_t offset, uint64_t value) override { m.write64(offset, value); }
};

void test_adapters() {
  // A unit's space handed to the existing Intel code.
  {
    RegisterModel m("gt", 0x200000);
    IntelRegisterBankOver bank(m);
    intel_gt::IRegisterBank& old = bank;
    old.write32(0x2030, 0xA0);
    CHECK(old.read32(0x2030) == 0xA0 && m.wrote_exactly({{0x2030, 0xA0}}) && &old.forcewake_state() == &bank.forcewake_state());
    // And back: the bank seen as a space; only 32-bit accesses exist.
    RegisterSpaceOverIntelBank space(old, 0x200000);
    CHECK(space.length() == 0x200000);
    space.write32(0x2034, 7);
    CHECK(space.read32(0x2034) == 7 && m.peek(0x2034) == 7 && space.update32(0x2034, 0xF0, 0x50) == 7 && m.peek(0x2034) == 0x57);
    const uint64_t writes = m.write_count();
    space.write8(0x2038, 1);
    space.write16(0x2038, 1);
    space.write64(0x2038, 1);
    CHECK(m.write_count() == writes && space.read8(0x2034) == 0xFF && space.read16(0x2034) == 0xFFFF && space.read64(0x2030) == ~uint64_t{0});
    FakeDriverTime time;
    CHECK(space.poll32(0x2034, 0xFF, 0x57, time, 100, 10));
    CHECK(m.violations().empty());
  }
  // NVIDIA: 32-bit offsets, a delay, and accesses past the end read all-ones and are dropped.
  {
    RegisterModel m("nv", 0x1000);
    FakeDriverTime time;
    NvRegistersOver over(m, &time);
    nv::INvRegisters& old = over;
    old.write32(0x100, 0x12);
    CHECK(old.read32(0x100) == 0x12 && old.mask(0x100, 0x0F, 0x40) == 0x12 && m.peek(0x100) == 0x50 && old.wait(0x100, 0xF0, 0x50, 3) && !old.wait(0x100, 0xF0, 0x60, 3));
    old.write32(0xFFC, 1);
    CHECK(old.read32(0xFFC) == 1);
    const uint64_t accesses = m.accesses().size();
    old.write32(0x1000, 9);
    old.write32(0xFFD, 9);
    old.write32(0xFFFFFFFC, 9);
    CHECK(old.read32(0x1000) == 0xFFFFFFFF && old.read32(0xFFE) == 0xFFFFFFFF && old.read32(0xFFFFFFFF) == 0xFFFFFFFF && m.accesses().size() == accesses && m.violations().empty());
    old.delay_us(250);
    CHECK(time.total_delay_us() == 250);
    NvRegistersOver untimed(m, nullptr);
    untimed.delay_us(10);                                        // (no time source: nothing happens)
    CHECK(time.total_delay_us() == 250);

    FakeNv fake(m);
    RegisterSpaceOverNv space(fake, 0x1000);
    space.write32(0x200, 0x77);
    CHECK(space.length() == 0x1000 && space.read32(0x200) == 0x77 && m.peek(0x200) == 0x77);
    const uint64_t writes = m.write_count();
    space.write16(0x200, 1);
    space.write64(0x200, 1);
    space.write32(0x100000000ull, 1);                            // (an offset the old interface cannot express)
    CHECK(m.write_count() == writes && space.read16(0x200) == 0xFFFF && space.read32(0x100000200ull) == 0xFFFFFFFF && space.read64(0x200) == ~uint64_t{0});
    CHECK(m.violations().empty());
  }
  // NPU: 32-bit accesses and a 64-bit write.
  {
    RegisterModel m("npu", 0x1000);
    m.define(0x40).width(8);
    NpuRegistersOver over(m);
    INpuRegisters& old = over;
    old.write32(0x10, 3);
    old.write64(0x40, 0x1111222233334444ull);
    CHECK(old.read32(0x10) == 3 && m.peek(0x40) == 0x1111222233334444ull && m.wrote_exactly({{0x10, 3}, {0x40, 0x1111222233334444ull}}));

    FakeNpu fake(m);
    RegisterSpaceOverNpu space(fake, 0x1000);
    space.write32(0x14, 4);
    space.write64(0x40, 0xAAAABBBBCCCCDDDDull);
    CHECK(space.length() == 0x1000 && space.read32(0x14) == 4 && m.peek(0x40) == 0xAAAABBBBCCCCDDDDull);
    const uint64_t accesses = m.accesses().size();
    space.write8(0x14, 1);
    space.write16(0x14, 1);
    CHECK(space.read64(0x40) == ~uint64_t{0} && space.read8(0x14) == 0xFF && space.read16(0x14) == 0xFFFF && m.accesses().size() == accesses);
    CHECK(m.violations().empty());
  }
  // Stacked both ways, the model still sees plain accesses.
  {
    RegisterModel m("both", 0x100);
    IntelRegisterBankOver bank(m);
    RegisterSpaceOverIntelBank space(bank, 0x100);
    RegisterWindow window(space, 0x80, 0x40);
    IndexedRegisters indexed(window, 0x0, 0x4);
    indexed.write(5, 6);
    CHECK(m.wrote_exactly({{0x80, 5}, {0x84, 6}}));
  }
}

// --- Several threads on one model, one clock and one log.

void test_threads() {
  constexpr uint32_t kThreads = 6, kRounds = 4000;
  EventLog log;
  RegisterModel m("shared", 0x1000, &log);
  FakeDriverTime time(&log);
  // A counter register whose hook counts writes, a status the timers set, a W1C register every thread clears.
  std::atomic<uint64_t> hook_writes{0}, timer_runs{0};
  m.define(0x800).on_write([&](uint64_t) { hook_writes.fetch_add(1); m.poke_bits(0x804, 1); });
  m.define(0x808).write_one_to_clear();
  std::vector<std::thread> threads;
  std::atomic<uint32_t> bad{0};
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      const uint64_t mine = 0x100 + t * 8;   // each thread owns two registers: its values must never be disturbed by the others
      for (uint32_t i = 0; i < kRounds; ++i) {
        m.write32(mine, i);
        m.write32(mine + 4, ~i);
        if (m.read32(mine) != i || m.read32(mine + 4) != ~i) bad.fetch_add(1);
        m.write32(0x800, i);
        m.poke_bits(0x808, 1u << t);
        m.write32(0x808, 1u << t);
        if ((i & 63) == 0) {
          const uint64_t before = time.now_us();
          time.at(3, [&] { timer_runs.fetch_add(1); m.poke(0x80C, 1); });
          time.delay_us(5);
          if (time.now_us() < before + 5) bad.fetch_add(1);   // the clock never runs backwards, and a wait is at least as long as asked
        }
        if ((i & 255) == 0) (void)m.writes_to(mine).size(), (void)m.violations().size(), (void)m.read_count(mine);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  time.advance(10);   // (whatever a thread scheduled last)
  const uint64_t delays = uint64_t{kThreads} * ((kRounds + 63) / 64);
  CHECK(bad.load() == 0 && hook_writes.load() == uint64_t{kThreads} * kRounds && m.peek(0x804) == 1 && m.peek(0x80C) == 1);
  CHECK(timer_runs.load() == delays && time.delay_count() == delays && time.total_delay_us() == delays * 5);
  CHECK(time.now_us() >= 1000000 + 5 * ((kRounds + 63) / 64) + 10 && time.now_us() <= 1000000 + delays * 5 + 10);   // (overlapping waits are not added up)
  CHECK(m.write_count() == uint64_t{kThreads} * kRounds * 4 && m.violations().empty());
  for (uint32_t t = 0; t < kThreads; ++t) {
    const std::vector<uint64_t> written = m.writes_to(0x100 + t * 8);
    bool in_order = written.size() == kRounds;
    for (uint32_t i = 0; in_order && i < kRounds; ++i) in_order = written[i] == i;
    CHECK(in_order);
    CHECK(m.read_count(0x100 + t * 8) == kRounds);
  }
  // Every access and every delay is one line of the shared log.
  CHECK(log.size() == m.accesses().size() + delays);
}

}  // namespace

int main() {
  // (the cases that fork come first, while this is the only thread)
  test_mmio_space();
  test_window();
  test_widths_and_helpers();
  test_poll();
  test_indexed();
  test_field();
  test_model_behaviours();
  test_model_violations();
  test_adapters();
  test_threads();
  if (g_failed) {
    printf("DriverRegisterTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("DriverRegisterTest: all passed\n");
  return 0;
}
