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

// The pcode mailbox (Xe2Xe3.md 6.5) and the survivability decision from the scratch words (15.6), against the pcode model of
// tests/FakeIntelXe2Device.hpp.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Pcode.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;
using Answer = FakeIntelXe2Device::PcodeAnswer;
using Request = FakeIntelXe2Device::PcodeRequest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kMailbox = 0x138124, kData0 = 0x138128, kData1 = 0x13812C;

void test_command_sequence() {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Pcode pcode(mmio, time);
  Request seen{};
  dev.set_pcode_handler([&](const Request& r) {
    seen = r;
    return Answer{0, 0x1111, 0x2222, 2};
  });
  PcodeCommand c;
  c.command = pcode::kPowerSetup;
  c.param1 = 0x08;
  c.param2 = 0x01;
  c.data0 = 0xAAAA;
  c.data1 = 0xBBBB;
  PcodeReply reply;
  CHECK(pcode.run(c, &reply) == PcodeStatus::Ok);
  CHECK(reply.data0 == 0x1111 && reply.data1 == 0x2222);
  CHECK(seen.command == 0x7C && seen.param1 == 0x08 && seen.param2 == 0x01 && seen.data0 == 0xAAAA && seen.data1 == 0xBBBB);
  // Exact order: idle check, DATA0, DATA1, the command with the busy bit; then the polls and the data reads.
  CHECK(dev.regs.wrote_exactly({{kData0, 0xAAAA}, {kData1, 0xBBBB}, {kMailbox, 0x8001087Cu}}));
  const auto log = dev.regs.accesses();
  CHECK(!log.empty() && !log[0].write && log[0].offset == kMailbox);
  CHECK(pcode.commands_sent() == 1 && dev.pcode_commands() == 1);
  // Two busy reads: 10 + 20 us of back-off.
  CHECK(time.total_delay_us() == 30);
  // No reply pointer: fine.
  CHECK(pcode.run(c) == PcodeStatus::Ok);
}

void test_error_codes() {
  struct Row { uint32_t code; PcodeStatus status; } rows[] = {
      {0x00, PcodeStatus::Ok}, {0x01, PcodeStatus::IllegalCommand}, {0x02, PcodeStatus::PcodeTimedOut},
      {0x03, PcodeStatus::IllegalData}, {0x04, PcodeStatus::IllegalSubcommand}, {0x06, PcodeStatus::Locked},
      {0x10, PcodeStatus::FrequencyOutOfRange}, {0x11, PcodeStatus::Rejected}, {0x05, PcodeStatus::UnknownError},
      {0x7F, PcodeStatus::UnknownError},
  };
  for (const Row& row : rows) {
    CHECK(pcode_error(row.code) == row.status);
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Pcode pcode(mmio, time);
    dev.set_pcode_handler([&](const Request&) { return Answer{row.code, 0x77, 0, 0}; });
    PcodeReply reply;
    CHECK(pcode.run(PcodeCommand{pcode::kThermalInfo, 0, 0, 0, 0}, &reply) == row.status);
    CHECK(reply.data0 == 0x77);   // the data words are read whatever the error
    CHECK(pcode_status_name(row.status)[0] != '?');
  }
}

void test_busy_timeout_dead() {
  {
    // Busy before the command: nothing is written.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Pcode pcode(mmio, time);
    dev.regs.poke(kMailbox, 0x80000000u);
    CHECK(pcode.run(PcodeCommand{0x25, 0, 0, 0, 0}) == PcodeStatus::Busy);
    CHECK(dev.regs.write_count() == 0 && pcode.commands_sent() == 0);
  }
  {
    // Never completes: 10 ms by default, a longer timeout when given.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Pcode pcode(mmio, time);
    dev.set_pcode_never_done(true);
    CHECK(pcode.run(PcodeCommand{0x25, 0, 0, 0, 0}) == PcodeStatus::Timeout);
    CHECK(time.total_delay_us() == 10'000);
    FakeIntelXe2Device dev2;
    FakeDriverTime t2;
    IntelXe2Mmio mmio2(dev2.regs, false);
    IntelXe2Pcode pcode2(mmio2, t2);
    dev2.set_pcode_never_done(true);
    CHECK(pcode2.run(PcodeCommand{0x25, 0, 0, 0, 0}, nullptr, 250'000) == PcodeStatus::Timeout);
    CHECK(t2.total_delay_us() == 250'000);
  }
  {
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Pcode pcode(mmio, time);
    dev.regs.set_dead(true);
    CHECK(pcode.run(PcodeCommand{0x25, 0, 0, 0, 0}) == PcodeStatus::Dead);
    CHECK(time.total_delay_us() == 0);
    CHECK(pcode.request_and_wait(PcodeCommand{0x25, 0, 0, 0, 0}, 1, 1) == PcodeStatus::Dead);
    CHECK(pcode.wait_discrete_ready() == PcodeStatus::Dead);
    CHECK(time.total_delay_us() == 0);
  }
}

void test_request_and_wait() {
  {
    // The reply matches at the third try.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Pcode pcode(mmio, time);
    int tries = 0;
    dev.set_pcode_handler([&](const Request&) { return Answer{0, ++tries >= 3 ? 0x5u : 0x4u, 0, 0}; });
    PcodeReply reply;
    CHECK(pcode.request_and_wait(PcodeCommand{0x6E, 0, 0, 0, 0}, 0x1, 0x1, IntelXe2Pcode::kRequestBaseUs, &reply) == PcodeStatus::Ok);
    CHECK(tries == 3 && reply.data0 == 5);
    CHECK(time.total_delay_us() == 30);   // pauses of 10 and 20 us
  }
  {
    // An error code counts as "not yet", then success.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Pcode pcode(mmio, time);
    int tries = 0;
    dev.set_pcode_handler([&](const Request&) { return ++tries == 1 ? Answer{0x11, 1, 0, 0} : Answer{0, 1, 0, 0}; });
    CHECK(pcode.request_and_wait(PcodeCommand{0x6E, 0, 0, 0, 0}, 1, 1) == PcodeStatus::Ok);
    CHECK(tries == 2);
  }
  {
    // Never matching: the 3 ms loop, then the 50 ms loop in 10 us steps.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Pcode pcode(mmio, time);
    dev.set_pcode_handler([&](const Request&) { return Answer{0, 0, 0, 0}; });
    CHECK(pcode.request_and_wait(PcodeCommand{0x6E, 0, 0, 0, 0}, 1, 1) == PcodeStatus::Timeout);
    CHECK(time.total_delay_us() == 3'000 + 50'000);
    // 3 ms: pauses of 10+20+...+1280 = 2550 and then 450 (9 pauses, 10 tries); 50 ms in 10 us steps: 5000 pauses, 5001 tries.
    CHECK(pcode.commands_sent() == 10 + 5001);
  }
  {
    // pcode answers during the second loop.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Pcode pcode(mmio, time);
    dev.set_pcode_handler([&](const Request&) { return Answer{0, time.now_us() > 1'000'000 + 10'000 ? 1u : 0u, 0, 0}; });
    CHECK(pcode.request_and_wait(PcodeCommand{0x6E, 0, 0, 0, 0}, 1, 1) == PcodeStatus::Ok);
    CHECK(time.total_delay_us() > 3'000 && time.total_delay_us() < 20'000);
  }
  {
    // A try whose busy bit never clears takes 1 ms.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Pcode pcode(mmio, time);
    dev.set_pcode_never_done(true);
    CHECK(pcode.request_and_wait(PcodeCommand{0x6E, 0, 0, 0, 0}, 1, 1, 1'000) == PcodeStatus::Timeout);
    // The first try times out after 1 ms; every later try finds the mailbox busy.
    CHECK(pcode.commands_sent() == 1);
  }
}

void test_discrete_ready() {
  {
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Pcode pcode(mmio, time);
    std::vector<Request> seen;
    dev.set_pcode_handler([&](const Request& r) {
      seen.push_back(r);
      return Answer{0, seen.size() >= 4 ? 0x80000001u : 0u, 0, 0};
    });
    bool downgrade = false;
    CHECK(pcode.wait_discrete_ready(IntelXe2Pcode::kDiscreteReadyUs, &downgrade) == PcodeStatus::Ok);
    CHECK(seen.size() == 4 && seen[0].command == 0x7E && seen[0].param1 == 0 && seen[0].data0 == 0);
    CHECK(downgrade);
  }
  {
    // Never ready: 180 s, then a timeout; the pause never grows past 100 ms.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Pcode pcode(mmio, time);
    dev.set_pcode_handler([&](const Request&) { return Answer{0, 0, 0, 0}; });
    bool downgrade = true;
    CHECK(pcode.wait_discrete_ready(IntelXe2Pcode::kDiscreteReadyUs, &downgrade) == PcodeStatus::Timeout);
    CHECK(!downgrade);
    CHECK(time.total_delay_us() == 180'000'000);
    CHECK(pcode.commands_sent() > 1'700 && pcode.commands_sent() < 1'900);
  }
}

void test_scratch_and_survivability() {
  // Word 0: version 2, FDO, critical failure (4 in bits 3:1), history and aux flags.
  const uint32_t word0 = (2u << 29) | (1u << 11) | (1u << 9) | (1u << 4) | (4u << 1);
  PcodeScratch s = decode_scratch(word0);
  CHECK(s.boot == BootStatus::CriticalFailure && s.boot_code == 4 && s.breadcrumb_version == 2 && s.fdo_mode);
  CHECK(s.history && !s.overflow && s.auxinfo);
  CHECK(decode_scratch(7u << 1).boot == BootStatus::NonCriticalFailure);
  CHECK(decode_scratch(3u << 1).boot == BootStatus::NoFailure);
  CHECK(decode_scratch(0).boot == BootStatus::NoFailure && !decode_scratch(0).fdo_mode);

  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  for (uint32_t n = 0; n < 8; ++n) dev.regs.poke(0x138320 + 4 * n, 0x100 + n);
  dev.regs.poke(0x138320, word0);
  dev.regs.poke(0x138324, 0x44332211);
  s = read_scratch(mmio);
  CHECK(s.words[1] == 0x44332211 && s.words[2] == 0 && s.words[3] == 0x103 && s.words[7] == 0x107);
  CHECK(s.postcode(0) == 0x11 && s.postcode(3) == 0x44 && s.postcode(4) == 0);
  CHECK(dev.regs.read_count(0x138328) == 0);   // the overflow word is not flagged
  dev.regs.poke(0x138320, 0);
  s = read_scratch(mmio);
  CHECK(s.words[1] == 0 && s.words[3] == 0);

  using D = SurvivabilityDecision;
  CHECK(decide_survivability(true, decode_scratch(0), false, false) == D::Normal);
  CHECK(decide_survivability(false, decode_scratch(0), false, false) == D::FailProbe);
  CHECK(decide_survivability(true, decode_scratch(0), true, false) == D::Enter);
  CHECK(decide_survivability(false, decode_scratch(0), true, false) == D::Enter);
  CHECK(decide_survivability(true, decode_scratch((2u << 29) | (4u << 1)), false, false) == D::Enter);
  CHECK(decide_survivability(true, decode_scratch((1u << 29) | (4u << 1)), false, false) == D::FailProbe);
  CHECK(decide_survivability(true, decode_scratch((1u << 29) | (7u << 1)), false, false) == D::Enter);
  CHECK(decide_survivability(false, decode_scratch((3u << 29) | (7u << 1)), false, false) == D::Enter);
  CHECK(decide_survivability(true, decode_scratch((2u << 29) | (4u << 1)), true, true) == D::Normal);   // never on a VF
  CHECK(decide_survivability(false, decode_scratch(0), true, true) == D::FailProbe);

  dev.regs.poke(0x138340, 2);
  CHECK(pcie_link_downgrade_capable(mmio));
  dev.regs.poke(0x138340, 0xFFFFFFF1u);
  CHECK(!pcie_link_downgrade_capable(mmio));
}

void test_threads() {
  // Commands from several threads never interleave: the model sees each command's data words with its own command.
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Pcode pcode(mmio, time);
  int mismatches = 0;
  dev.set_pcode_handler([&](const Request& r) {
    if (r.data0 != r.param1 * 3 || r.data1 != r.param1 * 5) __atomic_fetch_add(&mismatches, 1, __ATOMIC_RELAXED);
    return Answer{0, r.param1 * 7u, 0, 1};
  });
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 100; ++i) {
        const uint8_t p = static_cast<uint8_t>(t * 50 + (i % 50));
        PcodeReply reply;
        CHECK(pcode.run(PcodeCommand{0x6E, p, 0, p * 3u, p * 5u}, &reply) == PcodeStatus::Ok);
        CHECK(reply.data0 == p * 7u);
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(mismatches == 0 && pcode.commands_sent() == 400);
}

}  // namespace

int main() {
  test_command_sequence();
  test_error_codes();
  test_busy_timeout_dead();
  test_request_and_wait();
  test_discrete_ready();
  test_scratch_and_survivability();
  test_threads();
  if (g_failed) {
    printf("IntelXe2PcodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2PcodeTest: all passed\n");
  return 0;
}
