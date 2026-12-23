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

// The IOSF, SBI and pcode mailboxes (DisplayLegacy.md section 6.2 to 6.4) against register models: the exact writes of each access,
// a mailbox that stays busy, one that never completes, the failure answers, a device that reads all-ones, the C-state guard of
// Punit accesses, and several threads sharing one mailbox.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplayLegacyMailboxes.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySideband.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::FakeMailboxes;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

namespace {

struct Guard final : ICStateGuard {
  int enters = 0, leaves = 0, depth = 0, max_depth = 0;
  void enter() override {
    ++enters;
    ++depth;
    max_depth = depth > max_depth ? depth : max_depth;
  }
  void leave() override {
    ++leaves;
    --depth;
  }
};

}  // namespace

static void test_iosf() {
  RegisterModel mmio("mmio", 0x200000);
  FakeMailboxes boxes(mmio);
  FakeDriverTime time;
  Guard guard;
  Sideband sideband(mmio, time, &guard);

  boxes.set_iosf(0x14, 0x6B, 0x00001F07);
  uint32_t value = 0;
  CHECK(sideband.iosf_read(iosf::kCck, 0x6B, &value) == SidebandStatus::Ok);
  CHECK(value == 0x00001F07);
  CHECK(mmio.wrote_exactly({{0x182108, 0x6B}, {0x182104, 0}, {0x182100, 0x06u << 16 | 0x14u << 8 | 0xF0u | 1u}}));
  CHECK(guard.enters == 0);   // not a Punit access

  mmio.clear_log();
  CHECK(sideband.iosf_write(iosf::kDpio, 0x8014, 0x12345678) == SidebandStatus::Ok);
  CHECK(mmio.wrote_exactly({{0x182108, 0x8014}, {0x182104, 0x12345678}, {0x182100, 0x01u << 16 | 0x12u << 8 | 0xF0u | 1u}}));
  CHECK(boxes.iosf(0x12, 0x8014) == 0x12345678);

  // Punit: the C-state guard spans the transaction.
  boxes.set_iosf(0x04, 0x36, 0xC000C000);
  CHECK(sideband.iosf_update(iosf::kPunit, 0x36, 0x0000C000, 0x00004000) == SidebandStatus::Ok);
  CHECK(boxes.iosf(0x04, 0x36) == 0xC0004000);
  CHECK(guard.enters == 2 && guard.leaves == 2 && guard.depth == 0);
  const auto requests = boxes.iosf_requests();
  CHECK(requests.size() == 4);
  CHECK(requests[2].opcode == 0x06 && requests[3].opcode == 0x07 && requests[3].byte_enables == 0xF);

  // The other units' ports and opcodes (section 6.2 table).
  CHECK(iosf::kBunit.port == 0x03 && iosf::kNc.port == 0x11 && iosf::kGpioNc.port == 0x13 && iosf::kDpio2.port == 0x1A);
  CHECK(iosf::kFlisDsi.port == 0x1B && iosf::kGpioSc.port == 0x48 && iosf::kGpioSus.port == 0xA8 && iosf::kCcu.port == 0xA9);
  CHECK(iosf::kDpio2.read_opcode == 0x00 && iosf::kDpio2.write_opcode == 0x01 && iosf::kFlisDsi.read_opcode == 0x06);
  CHECK(iosf::gpio_port(0xB2).port == 0xB2 && iosf::gpio_port(0xB2).write_opcode == 0x07);
}

static void test_iosf_failures() {
  {  // Busy before the request for longer than 5 ms: nothing is written.
    RegisterModel mmio("mmio", 0x200000);
    FakeMailboxes boxes(mmio);
    FakeDriverTime time;
    Sideband sideband(mmio, time);
    boxes.hold_iosf_busy(true);
    uint32_t value = 0xDEAD;
    const uint64_t start = time.now_us();
    CHECK(sideband.iosf_read(iosf::kCck, 0x08, &value) == SidebandStatus::Busy);
    CHECK(value == 0);
    CHECK(mmio.write_count() == 0);
    CHECK(time.now_us() - start >= 5000 && time.now_us() - start < 5100);
  }
  {  // Busy for 3 ms, then free: the access goes through.
    RegisterModel mmio("mmio", 0x200000);
    FakeMailboxes boxes(mmio);
    FakeDriverTime time;
    Sideband sideband(mmio, time);
    boxes.set_iosf(0x14, 0x08, 2);
    boxes.hold_iosf_busy(true);
    time.at(3000, [&] { boxes.hold_iosf_busy(false); });
    uint32_t value = 0;
    CHECK(sideband.iosf_read(iosf::kCck, 0x08, &value) == SidebandStatus::Ok);
    CHECK(value == 2);
  }
  {  // Sent but never completed: Timeout after 10 ms, and the next access waits for the stuck one (Busy).
    RegisterModel mmio("mmio", 0x200000);
    FakeMailboxes boxes(mmio);
    FakeDriverTime time;
    Sideband sideband(mmio, time);
    boxes.iosf_never_completes(true);
    const uint64_t start = time.now_us();
    CHECK(sideband.iosf_write(iosf::kBunit, 0x11, 18) == SidebandStatus::Timeout);
    CHECK(time.now_us() - start >= 10000 && time.now_us() - start < 10100);
    CHECK(boxes.iosf(0x03, 0x11) == 0);
    mmio.clear_log();
    uint32_t value = 0;
    CHECK(sideband.iosf_read(iosf::kBunit, 0x11, &value) == SidebandStatus::Busy);
    CHECK(mmio.write_count() == 0);
    CHECK(sideband.iosf_update(iosf::kBunit, 0x11, 0x7F, 12) == SidebandStatus::Busy);
  }
  {  // All-ones: gone at the first read, nothing written, no wait.
    RegisterModel mmio("mmio", 0x200000);
    FakeMailboxes boxes(mmio);
    FakeDriverTime time;
    Guard guard;
    Sideband sideband(mmio, time, &guard);
    mmio.set_dead(true);
    uint32_t value = 7;
    const uint64_t start = time.now_us();
    CHECK(sideband.iosf_read(iosf::kPunit, 0x36, &value) == SidebandStatus::DeviceGone);
    CHECK(value == 0);
    CHECK(mmio.write_count() == 0);
    CHECK(time.now_us() == start);
    CHECK(guard.enters == 1 && guard.leaves == 1);
  }
  {  // The device drops off between request and completion.
    RegisterModel mmio("mmio", 0x200000);
    FakeMailboxes boxes(mmio);
    FakeDriverTime time;
    Sideband sideband(mmio, time);
    boxes.iosf_never_completes(true);
    time.at(50, [&] { mmio.set_dead(true); });
    CHECK(sideband.iosf_write(iosf::kCck, 0x6B, 1) == SidebandStatus::DeviceGone);
  }
}

static void test_sbi() {
  RegisterModel mmio("mmio", 0x200000);
  FakeMailboxes boxes(mmio);
  FakeDriverTime time;
  Sideband sideband(mmio, time);

  boxes.set_sbi(false, 0x060C, 0x00000101);
  uint32_t value = 0;
  CHECK(sideband.sbi_read(sbi::Destination::Iclk, 0x060C, &value) == SidebandStatus::Ok);
  CHECK(value == 0x101);
  CHECK(mmio.wrote_exactly({{0xC6000, 0x060C0000}, {0xC6004, 0}, {0xC6008, 0x00000601}}));   // the example of section 6.3

  mmio.clear_log();
  CHECK(sideband.sbi_write(sbi::Destination::Mphy, 0x2008, 0xABCD) == SidebandStatus::Ok);
  CHECK(mmio.wrote_exactly({{0xC6000, 0x20080000}, {0xC6004, 0xABCD}, {0xC6008, 0x00010301}}));   // mPHY write of section 6.3
  CHECK(boxes.sbi(true, 0x2008) == 0xABCD);
  CHECK(sbi::control(sbi::Destination::Iclk, true) == 0x701 && sbi::control(sbi::Destination::Mphy, false) == 0x10201);

  CHECK(sideband.sbi_update(sbi::Destination::Iclk, 0x060C, 0x1, 0x0) == SidebandStatus::Ok);
  CHECK(boxes.sbi(false, 0x060C) == 0x100);

  // The failure response.
  boxes.sbi_fails(true);
  CHECK(sideband.sbi_read(sbi::Destination::Iclk, 0x0600, &value) == SidebandStatus::Failed);
  CHECK(value == 0);
  CHECK(sideband.sbi_update(sbi::Destination::Iclk, 0x0600, 1, 1) == SidebandStatus::Failed);
  boxes.sbi_fails(false);

  // Never completes: 100 ms.
  boxes.sbi_never_completes(true);
  const uint64_t start = time.now_us();
  CHECK(sideband.sbi_write(sbi::Destination::Iclk, 0x0600, 1) == SidebandStatus::Timeout);
  CHECK(time.now_us() - start >= 100000 && time.now_us() - start < 100200);
  // Busy before the request: Busy, nothing written.
  mmio.clear_log();
  CHECK(sideband.sbi_read(sbi::Destination::Iclk, 0x0600, &value) == SidebandStatus::Busy);
  CHECK(mmio.write_count() == 0);
  // All-ones.
  mmio.set_dead(true);
  CHECK(sideband.sbi_read(sbi::Destination::Iclk, 0x0600, &value) == SidebandStatus::DeviceGone);
}

static void test_pcode() {
  RegisterModel mmio("mmio", 0x200000);
  FakeMailboxes boxes(mmio);
  FakeDriverTime time;
  Sideband sideband(mmio, time);

  uint8_t error = 0xFF;
  CHECK(sideband.pcode_write(pcode::kDisplayFrequencyChange, 0, &error) == SidebandStatus::Ok);
  CHECK(error == 0);
  CHECK(mmio.wrote_exactly({{0x138128, 0}, {0x13812C, 0}, {0x138124, 0x80000018}}));
  CHECK(sideband.pcode_write(pcode::kDeWriteFrequency, 3) == SidebandStatus::Ok);
  CHECK(sideband.pcode_write(pcode::kIpsControl, pcode::kIpsEnable | pcode::kIpsPcodeControl) == SidebandStatus::Ok);
  const auto requests = boxes.pcode_requests();
  CHECK(requests.size() == 3);
  CHECK(requests[1].command == 0x17 && requests[1].data0 == 3);
  CHECK(requests[2].command == 0x19 && requests[2].data0 == 0xC0000000u);

  boxes.set_pcode_reply(0x09, 0x00112233);
  uint32_t data = 0x44;
  CHECK(sideband.pcode_read(0x09, &data) == SidebandStatus::Ok);
  CHECK(data == 0x00112233);
  CHECK(boxes.pcode_requests().back().data0 == 0x44);

  // An error code: Failed with the code.
  boxes.set_pcode_error(0x01);
  CHECK(sideband.pcode_write(pcode::kDisplayFrequencyChange, 0, &error) == SidebandStatus::Failed);
  CHECK(error == 0x01);
  data = 5;
  CHECK(sideband.pcode_read(0x09, &data, &error) == SidebandStatus::Failed);
  CHECK(data == 0 && error == 0x01);
  boxes.set_pcode_error(0);

  // Busy before: the write budget (1 ms), nothing written.
  boxes.hold_pcode_busy(true);
  mmio.clear_log();
  uint64_t start = time.now_us();
  CHECK(sideband.pcode_write(pcode::kDeWriteFrequency, 1) == SidebandStatus::Busy);
  CHECK(time.now_us() - start >= 1000 && time.now_us() - start < 1100);
  CHECK(mmio.write_count() == 0);
  boxes.hold_pcode_busy(false);

  // Never completes: Timeout after the read budget (20 ms).
  boxes.pcode_never_completes(true);
  start = time.now_us();
  CHECK(sideband.pcode_read(0x09, &data) == SidebandStatus::Timeout);
  CHECK(time.now_us() - start >= 20000 && time.now_us() - start < 20100);
  boxes.pcode_never_completes(false);

  mmio.set_dead(true);
  CHECK(sideband.pcode_write(pcode::kWriteDComp, 1) == SidebandStatus::DeviceGone);
}

// Several threads on one mailbox: every transaction's three writes stay together, and every value arrives.
static void test_threads() {
  RegisterModel mmio("mmio", 0x200000);
  FakeMailboxes boxes(mmio);
  boxes.set_iosf_busy_reads(1);
  FakeDriverTime time;
  Sideband sideband(mmio, time);
  constexpr int kThreads = 4, kEach = 150;
  std::vector<std::thread> threads;
  int failures = 0;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kEach; ++i) {
        const uint32_t address = static_cast<uint32_t>(t * 0x1000 + i);
        if (sideband.iosf_write(iosf::kDpio, address, address ^ 0x5A5A0000u) != SidebandStatus::Ok) __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED);
        uint32_t value = 0;
        if (sideband.iosf_read(iosf::kDpio, address, &value) != SidebandStatus::Ok || value != (address ^ 0x5A5A0000u))
          __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED);
        if (t == 0) {
          uint32_t sbi_value = 0;
          if (sideband.sbi_write(sbi::Destination::Iclk, static_cast<uint16_t>(i), static_cast<uint32_t>(i)) != SidebandStatus::Ok ||
              sideband.sbi_read(sbi::Destination::Iclk, static_cast<uint16_t>(i), &sbi_value) != SidebandStatus::Ok || sbi_value != uint32_t(i))
            __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED);
        }
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(failures == 0);
  // The IOSF writes, in order: always address, data, doorbell.
  std::vector<RegisterModel::Write> iosf_writes;
  for (const RegisterModel::Write& w : mmio.writes())
    if (w.offset >= 0x182100 && w.offset <= 0x182108) iosf_writes.push_back(w);
  CHECK(iosf_writes.size() == size_t{kThreads} * kEach * 2 * 3);
  bool grouped = true;
  for (size_t i = 0; i + 2 < iosf_writes.size(); i += 3)
    grouped = grouped && iosf_writes[i].offset == 0x182108 && iosf_writes[i + 1].offset == 0x182104 && iosf_writes[i + 2].offset == 0x182100;
  CHECK(grouped);
}

int main() {
  test_iosf();
  test_iosf_failures();
  test_sbi();
  test_pcode();
  test_threads();
  if (g_failed) {
    printf("IntelDisplayLegacySidebandTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacySidebandTest: all passed\n");
  return 0;
}
