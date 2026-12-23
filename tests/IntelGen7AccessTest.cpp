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

// Unclaimed-register detection and the Bay Trail sideband adapter (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 6).
//
// The doorbell model (assumptions, from section 6): a doorbell write with bit 0 set runs the transaction at once and clears bit 0; a
// control-register write (opcode 0x07) stores VLV_IOSF_DATA at (port, VLV_IOSF_ADDR); a read (0x06) puts the stored value in
// VLV_IOSF_DATA. `stuck` keeps bit 0 set (a unit that never answers).
#include <stdio.h>
#include <atomic>
#include <initializer_list>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Access.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::IIntelMemSideband;
using hardware::intel_mem::MemStatus;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device\n");
  return v;
}

void test_unclaimed_haswell() {
  drivertest::FakeIntelGen7Gt gt;
  gt.regs.define(0x42300).write_one_to_clear(1u << 31).reset_value(0x80000000);
  IntelGen7RawMmio mmio(gt.regs);
  IntelGen7Unclaimed u(variant(0x0416));
  CHECK(u.supported());
  CHECK(u.clear(mmio) == MemStatus::Ok && gt.regs.peek(0x42300) == 0 && u.total() == 0);   // stale, not counted
  CHECK(gt.regs.writes_to(0x42300) == std::vector<uint64_t>{0x80000000});
  uint32_t n = 9;
  CHECK(u.check(mmio, &n) == MemStatus::Ok && n == 0 && u.total() == 0);
  CHECK(gt.regs.writes_to(0x42300).size() == 1);   // nothing to clear: no write
  gt.regs.poke(0x42300, 0x80000000);
  CHECK(u.check(mmio, &n) == MemStatus::Ok && n == 1 && u.total() == 1 && gt.regs.peek(0x42300) == 0);
  gt.regs.set_dead(true);
  CHECK(u.check(mmio, &n) == MemStatus::Dead);
}

void test_unclaimed_bay_trail_and_ivy_bridge() {
  drivertest::FakeIntelGen7Gt gt;
  // CLAIM_ER: bits 15:0 count; a write of bit 31 clears the count.
  gt.regs.define(0x182028).on_write([&gt](uint64_t v) {
    if (v & (1u << 31)) gt.regs.poke(0x182028, 0);
  });
  IntelGen7RawMmio mmio(gt.regs);
  IntelGen7Unclaimed u(variant(0x0f32));
  CHECK(u.supported());
  gt.regs.poke(0x182028, 3);
  CHECK(u.clear(mmio) == MemStatus::Ok && u.total() == 0 && gt.regs.peek(0x182028) == 0);
  gt.regs.poke(0x182028, 0x00050007);   // bits above 15 are not the count
  uint32_t n = 0;
  CHECK(u.check(mmio, &n) == MemStatus::Ok && n == 7 && u.total() == 7);
  CHECK(gt.regs.writes_to(0x182028).back() == 0x80000000);
  drivertest::FailingGen7Mmio failing(gt.regs, 0);
  CHECK(u.check(failing, &n) == MemStatus::NoWake);

  IntelGen7Unclaimed ivb(variant(0x0166));
  CHECK(!ivb.supported());
  CHECK(ivb.clear(mmio) == MemStatus::Unsupported && ivb.check(mmio, &n) == MemStatus::Unsupported && n == 0);
}

class Doorbell {
 public:
  explicit Doorbell(drivertest::RegisterModel& regs) : regs_(regs) {
    regs.define(0x182100).on_write([this](uint64_t v) { ring(static_cast<uint32_t>(v)); });
  }
  void ring(uint32_t v) {
    if ((v & 1) == 0) return;
    if (stuck) return;
    const uint32_t opcode = (v >> 16) & 0xff, port = (v >> 8) & 0xff;
    const uint32_t address = static_cast<uint32_t>(regs_.peek(0x182108));
    {
      std::lock_guard<std::mutex> g(m_);
      doorbells.push_back(v);
      if (opcode == 0x07) store_[{port, address}] = static_cast<uint32_t>(regs_.peek(0x182104));
      else if (opcode == 0x06) regs_.poke(0x182104, store_[{port, address}]);
    }
    regs_.poke(0x182100, v & ~1u);
  }
  uint32_t stored(uint32_t port, uint32_t address) {
    std::lock_guard<std::mutex> g(m_);
    return store_[{port, address}];
  }
  bool stuck = false;
  std::vector<uint32_t> doorbells;

 private:
  drivertest::RegisterModel& regs_;
  std::mutex m_;
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> store_;
};

void test_sideband() {
  drivertest::FakeIntelGen7Gt gt;
  Doorbell bell(gt.regs);
  drivertest::FakeDriverTime time;
  hardware::intel_display_legacy::Sideband transport(gt.regs, time);
  IntelGen7Sideband sb(transport);
  IIntelMemSideband& iface = sb;
  CHECK(iface.write(IIntelMemSideband::Unit::Punit, 0xd4, 0x1234));
  CHECK(bell.stored(0x04, 0xd4) == 0x1234);
  CHECK(bell.doorbells.back() == ((0x07u << 16) | (0x04u << 8) | 0xf0u | 1u));
  uint32_t value = 0;
  CHECK(iface.read(IIntelMemSideband::Unit::Punit, 0xd4, &value) && value == 0x1234);
  CHECK(bell.doorbells.back() == ((0x06u << 16) | (0x04u << 8) | 0xf0u | 1u));
  CHECK(iface.write(IIntelMemSideband::Unit::Nc, 0x1c, 0x55) && bell.stored(0x11, 0x1c) == 0x55);
  CHECK(iface.write(IIntelMemSideband::Unit::Cck, 0x6c, 0x66) && bell.stored(0x14, 0x6c) == 0x66);
  CHECK(iface.read(IIntelMemSideband::Unit::Cck, 0x6c, &value) && value == 0x66);
  CHECK(sb.failures() == 0);

  // A unit that never answers: the transaction fails, and is counted.
  bell.stuck = true;
  CHECK(!iface.write(IIntelMemSideband::Unit::Punit, 0xd4, 1));
  CHECK(sb.failures() == 1 && sb.last_failure() != hardware::intel_display_legacy::SidebandStatus::Ok);
  // The doorbell stays busy: the next one finds it busy.
  CHECK(!iface.read(IIntelMemSideband::Unit::Punit, 0xd4, &value) && sb.failures() == 2);
}

void test_sideband_threads() {
  // RPS work and resume can talk to the Punit at once: every transaction must be whole (address, data and doorbell of one request).
  drivertest::FakeIntelGen7Gt gt;
  Doorbell bell(gt.regs);
  drivertest::FakeDriverTime time;
  hardware::intel_display_legacy::Sideband transport(gt.regs, time);
  IntelGen7Sideband sb(transport);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 200; ++i) {
        const uint32_t reg = 0x100 + t;
        const uint32_t v = (t << 16) | i;
        CHECK(sb.write(IIntelMemSideband::Unit::Punit, reg, v));
        uint32_t back = 0;
        CHECK(sb.read(IIntelMemSideband::Unit::Punit, reg, &back) && back == v);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(sb.failures() == 0);
  for (uint32_t t = 0; t < 4; ++t) CHECK(bell.stored(0x04, 0x100 + t) == ((t << 16) | 199));
}

}  // namespace

int main() {
  test_unclaimed_haswell();
  test_unclaimed_bay_trail_and_ivy_bridge();
  test_sideband();
  test_sideband_threads();
  if (g_failed) {
    printf("IntelGen7AccessTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("IntelGen7AccessTest: all passed\n");
  return 0;
}
