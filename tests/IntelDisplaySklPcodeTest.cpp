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

// The pcode mailbox (IntelDisplaySklPcode, document 6.2) against a register model of GEN6_PCODE_MAILBOX/DATA/DATA1 with a fake pcode
// that answers commands: the write order, replies, every error code, a busy mailbox, a timeout, a device that reads all-ones, the
// "request until acknowledged" loop and the DG1 initialisation wait.
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPcode.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using Pc = IntelDisplaySklPcode;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

// A pcode that completes each command at once (or never, or after some reads), with a reply and an error code chosen by the test.
struct FakePcode {
  RegisterModel r{"pcode", 0x200000};
  uint32_t error = 0;                 // MAILBOX [7:0] after completion
  bool never_completes = false;
  std::function<uint32_t(uint32_t mbox, uint32_t data0)> reply;   // DATA0 after the command
  uint32_t commands = 0;
  uint32_t last_mbox = 0;
  FakePcode() {
    r.define(Pc::kMailbox).on_write([this](uint64_t v) {
      const uint32_t mbox = uint32_t(v);
      if (!(mbox & Pc::kReady)) return;
      ++commands;
      last_mbox = mbox & ~Pc::kReady;
      if (never_completes) return;
      const uint32_t data0 = uint32_t(r.peek(Pc::kData0));
      if (reply) r.poke(Pc::kData0, reply(last_mbox, data0));
      r.poke(Pc::kMailbox, (mbox & ~(Pc::kReady | 0xFFu)) | (error & 0xFFu));
    });
  }
};

void test_read_and_write_order() {
  FakePcode pcode;
  FakeDriverTime time;
  Pc mailbox(pcode.r, time);
  pcode.reply = [](uint32_t mbox, uint32_t data0) { return mbox == pcode::kReadMemLatency ? 0x0A0B0C0Du : data0 + 1; };
  pcode.r.poke(Pc::kData1, 0x55);
  uint32_t d0 = 0, d1 = 7;
  CHECK(mailbox.read(pcode::kReadMemLatency, &d0, &d1) == PcodeStatus::Ok);
  CHECK(d0 == 0x0A0B0C0D);
  CHECK(pcode.r.wrote_exactly({{Pc::kData0, 0}, {Pc::kData1, 7}, {Pc::kMailbox, Pc::kReady | pcode::kReadMemLatency}}));
  CHECK(d1 == 7);   // DATA1 was written 7 and read back as stored
  pcode.r.clear_log();
  CHECK(mailbox.write(pcode::kCdclkControl, 0x3) == PcodeStatus::Ok);
  CHECK(pcode.r.wrote_exactly({{Pc::kData0, 3}, {Pc::kData1, 0}, {Pc::kMailbox, Pc::kReady | pcode::kCdclkControl}}));
  CHECK(pcode.r.read_count(Pc::kData0) == 0);   // a write does not read the reply
  // PARAM1/PARAM2 placement.
  CHECK(pcode::mem_ss_read_qgv_point(3) == ((1u << 8) | (3u << 16)));
  CHECK(pcode::display_to_pcode(653, true, 3, true, 2) == ((653u << 16) | (1u << 27) | (3u << 28) | (1u << 31) | 2u));
}

void test_error_codes() {
  struct Case {
    uint32_t code;
    PcodeStatus status;
  };
  const Case cases[] = {{1, PcodeStatus::IllegalCommand}, {2, PcodeStatus::FirmwareTimeout}, {3, PcodeStatus::IllegalData},
                        {4, PcodeStatus::IllegalSubcommand}, {6, PcodeStatus::Locked}, {0x10, PcodeStatus::OutOfRange},
                        {0x11, PcodeStatus::Rejected}, {0x7F, PcodeStatus::UnknownError}};
  for (const Case& c : cases) {
    FakePcode pcode;
    FakeDriverTime time;
    Pc mailbox(pcode.r, time);
    pcode.error = c.code;
    uint32_t d0 = 0;
    CHECK(mailbox.read(pcode::kMemSubsystemInfo, &d0, nullptr) == c.status);
    CHECK(pcode_status_name(c.status)[0] != '?');
  }
}

void test_busy_timeout_dead() {
  {
    FakePcode pcode;
    FakeDriverTime time;
    Pc mailbox(pcode.r, time);
    pcode.r.poke(Pc::kMailbox, Pc::kReady);   // someone else's transaction
    CHECK(mailbox.write(pcode::kSagvControl, pcode::kSagvDisable) == PcodeStatus::Busy);
    CHECK(pcode.r.writes().empty());
  }
  {
    FakePcode pcode;
    FakeDriverTime time;
    Pc mailbox(pcode.r, time);
    pcode.never_completes = true;
    pcode.r.define(Pc::kMailbox).on_write([&](uint64_t v) {
      if (v & Pc::kReady) ++pcode.commands;   // stays READY
    });
    const uint64_t before = time.now_us();
    uint32_t d0 = 0;
    CHECK(mailbox.read(pcode::kReadMemLatency, &d0, nullptr) == PcodeStatus::TimedOut);
    const uint64_t spent = time.now_us() - before;
    CHECK(spent >= Pc::kReadTimeoutUs && spent < Pc::kReadTimeoutUs + 2'000);
    // The default write timeout is 1 ms.
    pcode.r.poke(Pc::kMailbox, 0);
    const uint64_t write_start = time.now_us();
    CHECK(mailbox.write(pcode::kCdclkControl, 0) == PcodeStatus::TimedOut);
    CHECK(time.now_us() - write_start >= 1'000 && time.now_us() - write_start < 2'000);
  }
  {
    FakePcode pcode;
    FakeDriverTime time;
    Pc mailbox(pcode.r, time);
    pcode.r.set_dead(true);
    uint32_t d0 = 0;
    CHECK(mailbox.read(pcode::kReadMemLatency, &d0, nullptr) == PcodeStatus::DeviceNotAnswering);
  }
  {
    // The device drops off the bus while the command runs.
    FakePcode pcode;
    FakeDriverTime time;
    Pc mailbox(pcode.r, time);
    pcode.r.define(Pc::kMailbox).on_write([&](uint64_t v) {
      if (v & Pc::kReady) pcode.r.set_dead(true);
    });
    CHECK(mailbox.write(pcode::kCdclkControl, 0) == PcodeStatus::DeviceNotAnswering);
  }
}

void test_request() {
  {
    // Acknowledged on the third try.
    FakePcode pcode;
    FakeDriverTime time;
    Pc mailbox(pcode.r, time);
    uint32_t tries = 0;
    pcode.reply = [&](uint32_t, uint32_t) { return ++tries >= 3 ? pcode::kCdclkReadyForChange : 0u; };
    CHECK(mailbox.request(pcode::kCdclkControl, pcode::kCdclkPrepareForChange, pcode::kCdclkReadyForChange, pcode::kCdclkReadyForChange, 3) ==
          PcodeStatus::Ok);
    CHECK(tries == 3 && pcode.commands == 3);
  }
  {
    // Never acknowledged: base time plus 50 ms.
    FakePcode pcode;
    FakeDriverTime time;
    Pc mailbox(pcode.r, time);
    pcode.reply = [](uint32_t, uint32_t) { return 0u; };
    const uint64_t start = time.now_us();
    CHECK(mailbox.request(pcode::kCdclkControl, pcode::kCdclkPrepareForChange, 1, 1, 3) == PcodeStatus::NotAcknowledged);
    const uint64_t spent = time.now_us() - start;
    CHECK(spent >= 53'000 && spent < 56'000);
  }
  {
    // A mailbox error ends it at once.
    FakePcode pcode;
    FakeDriverTime time;
    Pc mailbox(pcode.r, time);
    pcode.error = 3;
    CHECK(mailbox.request(pcode::kCdclkControl, 0, 1, 1, 3) == PcodeStatus::IllegalData);
    CHECK(pcode.commands == 1);
  }
}

void test_wait_initialised() {
  {
    FakePcode pcode;
    FakeDriverTime time;
    Pc mailbox(pcode.r, time);
    uint32_t polls = 0;
    pcode.reply = [&](uint32_t mbox, uint32_t) { return mbox == pcode::kDg1Status && ++polls >= 4 ? pcode::kDg1UncoreInitStatusComplete : 0u; };
    CHECK(mailbox.wait_initialised(1'000) == PcodeStatus::Ok);
    CHECK(polls == 4);
  }
  {
    FakePcode pcode;
    FakeDriverTime time;
    Pc mailbox(pcode.r, time);
    pcode.reply = [](uint32_t, uint32_t) { return 0u; };
    CHECK(mailbox.wait_initialised(100) == PcodeStatus::TimedOut);
  }
  {
    FakePcode pcode;
    FakeDriverTime time;
    Pc mailbox(pcode.r, time);
    pcode.error = 1;
    CHECK(mailbox.wait_initialised(100) == PcodeStatus::IllegalCommand);
  }
}

}  // namespace

int main() {
  test_read_and_write_order();
  test_error_codes();
  test_busy_timeout_dead();
  test_request();
  test_wait_initialised();
  if (g_failed) {
    printf("IntelDisplaySklPcodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPcodeTest: all passed\n");
  return 0;
}
