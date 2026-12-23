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

// The pcode mailbox of the Intel memory-and-submission unit (MemoryAndSubmission.md 6.5) against tests/FakeIntelMemGt.hpp.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"

using namespace hardware::intel_mem;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelMemGt;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void test_read_and_write() {
  FakeIntelMemGt gt;
  FakeDriverTime time;
  IntelMemPcode pcode(gt.regs, time, make_device(Platform::Skylake));
  gt.pcode_result0 = 0xabcd;
  gt.pcode_result1 = 0x1234;
  uint32_t d0 = 7, d1 = 9;
  CHECK(pcode.read(IntelMemPcode::command(IntelMemPcode::kReadMinFrequencyTable, 3, 4), &d0, &d1) == PcodeStatus::Ok);
  CHECK(d0 == 0xabcd && d1 == 0x1234);
  // 6.5: the arguments go in first, then the command with the busy bit.
  CHECK(gt.regs.wrote_exactly({{0x138128, 7}, {0x13812c, 9}, {0x138124, 0x80040309}}));
  CHECK(gt.pcode_commands == 1);
  gt.regs.clear_log();
  CHECK(pcode.write(IntelMemPcode::command(IntelMemPcode::kWriteMinFrequencyTable), 0x55) == PcodeStatus::Ok);
  CHECK(gt.regs.wrote_exactly({{0x138128, 0x55}, {0x13812c, 0}, {0x138124, 0x80000008}}));
  CHECK(IntelMemPcode::command(0x1a, 0xff, 0x80) == 0x0080ff1a);
}

void test_busy_and_timeouts() {
  FakeIntelMemGt gt;
  FakeDriverTime time;
  IntelMemPcode pcode(gt.regs, time, make_device(Platform::TigerLake));
  // The mailbox is already busy: nothing is written.
  gt.regs.poke(0x138124, 0x80000005);
  uint32_t d0 = 0;
  CHECK(pcode.read(5, &d0) == PcodeStatus::Busy);
  CHECK(gt.regs.write_count() == 0);
  gt.regs.poke(0x138124, 0);
  // The command never completes: a read waits its 500 us of busy polling and 20 ms of slow polling.
  gt.pcode_never_completes = true;
  CHECK(pcode.read(5, &d0) == PcodeStatus::Timeout);
  CHECK(time.total_delay_us() >= 20'500 && time.total_delay_us() < 21'000);
  CHECK(d0 == 0);
  gt.regs.poke(0x138124, 0);
  const uint64_t before = time.total_delay_us();
  CHECK(pcode.write(4, 1) == PcodeStatus::Timeout);
  CHECK(time.total_delay_us() - before >= 1'250 && time.total_delay_us() - before < 1'500);
  gt.regs.poke(0x138124, 0);
  const uint64_t before2 = time.total_delay_us();
  CHECK(pcode.write(4, 1, 0, 10'000) == PcodeStatus::Timeout);
  CHECK(time.total_delay_us() - before2 >= 10'250);
  // A slow but finishing command.
  gt.pcode_never_completes = false;
  gt.regs.poke(0x138124, 0);
  gt.pcode_busy_reads = 600;
  CHECK(pcode.read(5, &d0) == PcodeStatus::Ok);
  // Dead
  FakeIntelMemGt dead;
  FakeDriverTime t2;
  IntelMemPcode p2(dead.regs, t2, make_device(Platform::Skylake));
  dead.regs.set_dead(true);
  CHECK(p2.write(4, 0) == PcodeStatus::Dead);
  CHECK(t2.total_delay_us() == 0);
  // No mailbox before gen 6.
  FakeIntelMemGt ilk;
  FakeDriverTime t3;
  IntelMemPcode p3(ilk.regs, t3, make_device(Platform::Ironlake));
  CHECK(p3.write(4, 0) == PcodeStatus::Unsupported && ilk.regs.write_count() == 0);
}

void test_error_codes() {
  const struct { Platform platform; uint32_t code; PcodeStatus want; } cases[] = {
      {Platform::SandyBridge, 1, PcodeStatus::IllegalCommand},
      {Platform::SandyBridge, 2, PcodeStatus::MinFrequencyRatioOutOfRange},
      {Platform::SandyBridge, 3, PcodeStatus::FirmwareTimeout},
      {Platform::SandyBridge, 0xff, PcodeStatus::Unimplemented},
      {Platform::SandyBridge, 4, PcodeStatus::UnknownError},
      {Platform::IvyBridge, 1, PcodeStatus::IllegalCommand},
      {Platform::IvyBridge, 2, PcodeStatus::FirmwareTimeout},
      {Platform::Haswell, 3, PcodeStatus::IllegalData},
      {Platform::Skylake, 4, PcodeStatus::IllegalSubcommand},
      {Platform::Skylake, 5, PcodeStatus::UnknownError},
      {Platform::TigerLake, 6, PcodeStatus::Locked},
      {Platform::TigerLake, 0x10, PcodeStatus::MinFrequencyRatioOutOfRange},
      {Platform::MeteorLake, 0x11, PcodeStatus::Rejected},
      {Platform::MeteorLake, 0xff, PcodeStatus::UnknownError},
  };
  for (const auto& c : cases) {
    FakeIntelMemGt gt;
    FakeDriverTime time;
    IntelMemPcode pcode(gt.regs, time, make_device(c.platform));
    gt.pcode_error = c.code;
    gt.pcode_result0 = 0x99;
    uint32_t d0 = 1;
    CHECK(pcode.read(9, &d0) == c.want);
    CHECK(d0 == 1);   // a failed read does not change the caller's data
    CHECK(pcode_status_name(c.want)[0] != 0);
  }
}

void test_threads() {
  FakeIntelMemGt gt;
  FakeDriverTime time;
  IntelMemPcode pcode(gt.regs, time, make_device(Platform::Skylake));
  int failures = 0;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (uint32_t i = 0; i < 200; ++i) {
        // One command at a time: a second caller never finds the mailbox busy.
        if (pcode.write(4, i) != PcodeStatus::Ok) __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(failures == 0 && gt.pcode_commands == 800);
}

}  // namespace

int main() {
  test_read_and_write();
  test_busy_and_timeouts();
  test_error_codes();
  test_threads();
  if (g_failed) {
    printf("IntelMemPcodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemPcodeTest: all passed\n");
  return 0;
}
