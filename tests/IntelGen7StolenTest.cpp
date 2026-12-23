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

// The stolen-memory allocator (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 4, 9, 15 step 1, 18 item 5): nothing in the reserved
// range or in unusable stolen memory, firmware ranges kept, the Bay Trail power context taken from VLV_PCBR or placed at the top, and
// allocation from several threads at once.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Stolen.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_gen7;
namespace im = hardware::intel_mem;
using im::MemStatus;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = 1ull << 20, KiB = 1ull << 10;

im::StolenLayout layout(uint64_t base = 0x7c000000, uint64_t bytes = 64 * MiB, uint64_t reserved = 1 * MiB) {
  im::StolenLayout l;
  l.stolen_base = base;
  l.stolen_bytes = bytes;
  l.reserved_bytes = reserved;
  l.reserved_base = reserved ? base + bytes - reserved : 0;
  l.stolen_usable = true;
  return l;
}

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

void test_allocator() {
  IntelGen7Stolen s;
  uint64_t a = 0;
  CHECK(s.allocate(4096, 4096, &a) == MemStatus::NotReady && s.reserve(0, 1) == MemStatus::NotReady && s.release(0) == MemStatus::NotReady);
  CHECK(s.initialize(layout()) == MemStatus::Ok);
  CHECK(s.base() == 0x7c000000ull && s.end() == 0x7c000000ull + 63 * MiB && s.free_bytes() == 63 * MiB);
  // Pages, alignment.
  CHECK(s.allocate(4097, 4096, &a) == MemStatus::Ok && a == 0x7c000000ull && s.free_bytes() == 63 * MiB - 8 * KiB);
  uint64_t b = 0;
  CHECK(s.allocate(4096, 64 * KiB, &b) == MemStatus::Ok && b == 0x7c010000ull);
  CHECK(s.allocate(0, 4096, &b) == MemStatus::BadArgument && s.allocate(4096, 2048, &b) == MemStatus::BadArgument);
  CHECK(s.allocate(4096, 3 * 4096, &b) == MemStatus::BadArgument);
  // Nothing ever reaches the reserved megabyte: fill the rest and see NoSpace.
  uint64_t big = 0;
  CHECK(s.allocate(s.free_bytes() - 60 * KiB, 4096, &big) == MemStatus::Ok);
  std::vector<uint64_t> got;
  for (;;) {
    uint64_t x = 0;
    const MemStatus st = s.allocate(4096, 4096, &x);
    if (st != MemStatus::Ok) {
      CHECK(st == MemStatus::NoSpace);
      break;
    }
    CHECK(x + 4096 <= s.end());
    got.push_back(x);
  }
  CHECK(s.free_bytes() == 0);
  for (const uint64_t x : got) CHECK(s.release(x) == MemStatus::Ok);
  CHECK(s.release(0x7c000000ull + 4096) == MemStatus::BadArgument);   // not an allocation's start
  CHECK(s.release(a) == MemStatus::Ok && s.release(a) == MemStatus::BadArgument);
}

void test_reservations() {
  IntelGen7Stolen s;
  CHECK(s.initialize(layout()) == MemStatus::Ok);
  // The firmware framebuffer at the start: kept.
  CHECK(s.reserve(0x7c000000ull + 100, 8 * MiB - 100) == MemStatus::Ok);
  uint64_t a = 0;
  CHECK(s.allocate(4096, 4096, &a) == MemStatus::Ok && a == 0x7c000000ull + 8 * MiB);
  CHECK(s.reserve(0x7c000000ull, 4096) == MemStatus::NoSpace);   // taken already
  // Outside the allocatable range (the reserved top, or below stolen memory): nothing to keep, nothing changes.
  const uint64_t before = s.free_bytes();
  CHECK(s.reserve(0x7c000000ull + 63 * MiB, 1 * MiB) == MemStatus::Ok && s.reserve(0x1000, 0x1000) == MemStatus::Ok);
  CHECK(s.free_bytes() == before);
  // Straddling the reserved range's start: the part below it is kept.
  CHECK(s.reserve(0x7c000000ull + 63 * MiB - 8 * KiB, 16 * KiB) == MemStatus::Ok && s.free_bytes() == before - 8 * KiB);
  CHECK(s.reserve(0x10, 0) == MemStatus::BadArgument && s.reserve(~uint64_t{0} - 10, 5) == MemStatus::BadArgument);
}

void test_unusable_and_bad_layouts() {
  IntelGen7Stolen s;
  im::StolenLayout l = layout();
  l.stolen_usable = false;
  CHECK(s.initialize(l) == MemStatus::Ok && s.free_bytes() == 0);
  uint64_t a = 0;
  CHECK(s.allocate(4096, 4096, &a) == MemStatus::NoSpace);
  CHECK(s.initialize(layout(0x7c000000, 0, 0)) == MemStatus::Ok && s.allocate(4096, 4096, &a) == MemStatus::NoSpace);
  // A reserved range outside stolen memory.
  l = layout();
  l.reserved_base = 0x10000000;
  CHECK(s.initialize(l) == MemStatus::BadArgument);
  l = layout();
  l.reserved_bytes = 2 * MiB;   // runs past the end
  CHECK(s.initialize(l) == MemStatus::BadArgument);
  // Nothing reserved: all of it.
  CHECK(s.initialize(layout(0x7c000000, 32 * MiB, 0)) == MemStatus::Ok && s.free_bytes() == 32 * MiB);
}

struct PcbrRig {
  explicit PcbrRig(uint16_t device) : v(variant(device)), fw(gt.regs, time, {mem_device(v)}), uncore(gt.regs, time, fw, mem_device(v)) {}
  Gen7Variant v;
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  im::IntelMemForcewake fw;
  im::IntelMemUncore uncore;
};

void test_power_context() {
  {
    PcbrRig r(0x0f31);
    IntelGen7Stolen s;
    CHECK(s.initialize(layout()) == MemStatus::Ok);
    uint64_t address = 0;
    bool firmware = true;
    CHECK(s.power_context(r.v, r.uncore, &address, &firmware) == MemStatus::Ok);
    CHECK(!firmware && address == s.end() - 24 * KiB && (address & 0xFFF) == 0);
    CHECK(s.free_bytes() == 63 * MiB - 24 * KiB);
    CHECK(r.gt.regs.writes_to(kVlvPcbrOffset).empty());   // the RC6 code writes it (section 15 step 1, through Rc6Config::power_context)
    // A second call finds the top taken and places another one lower down (the caller asks once; this is the fallback path).
    uint64_t again = 0;
    CHECK(s.power_context(r.v, r.uncore, &again, &firmware) == MemStatus::Ok && again == s.base());
  }
  {
    // The firmware placed it: the range is marked in use, the low bits of the register ignored.
    PcbrRig r(0x0f31);
    r.gt.plain(kVlvPcbrOffset, 0x7d000000u | 0x5u);
    IntelGen7Stolen s;
    CHECK(s.initialize(layout()) == MemStatus::Ok);
    uint64_t address = 0;
    bool firmware = false;
    CHECK(s.power_context(r.v, r.uncore, &address, &firmware) == MemStatus::Ok && firmware && address == 0x7d000000ull);
    CHECK(s.reserve(0x7d000000ull + 20 * KiB, 4096) == MemStatus::NoSpace);
    CHECK(s.free_bytes() == 63 * MiB - 24 * KiB);
  }
  {
    // A firmware address in the reserved top (or outside stolen memory) cannot be honoured.
    PcbrRig r(0x0f31);
    r.gt.plain(kVlvPcbrOffset, 0x7c000000u + 63 * MiB);
    IntelGen7Stolen s;
    CHECK(s.initialize(layout()) == MemStatus::Ok);
    uint64_t address = 0;
    bool firmware = false;
    CHECK(s.power_context(r.v, r.uncore, &address, &firmware) == MemStatus::BadArgument);
    r.gt.plain(kVlvPcbrOffset, 0x1000);
    CHECK(s.power_context(r.v, r.uncore, &address, &firmware) == MemStatus::BadArgument);
    r.gt.regs.set_dead(true);
    CHECK(s.power_context(r.v, r.uncore, &address, &firmware) == MemStatus::Dead);
  }
  {
    // No room for 24 KiB; Ivy Bridge and Haswell have no power context.
    PcbrRig r(0x0f31);
    IntelGen7Stolen s;
    CHECK(s.initialize(layout(0x7c000000, 1 * MiB + 16 * KiB, 1 * MiB)) == MemStatus::Ok);
    uint64_t address = 0;
    bool firmware = false;
    CHECK(s.power_context(r.v, r.uncore, &address, &firmware) == MemStatus::NoSpace);
    PcbrRig ivb(0x0162);
    CHECK(s.power_context(ivb.v, ivb.uncore, &address, &firmware) == MemStatus::Unsupported);
    CHECK(ivb.gt.regs.read_count(kVlvPcbrOffset) == 0);
  }
}

void test_threads() {
  IntelGen7Stolen s;
  CHECK(s.initialize(layout()) == MemStatus::Ok);
  const uint64_t start = s.free_bytes();
  std::vector<std::thread> threads;
  std::atomic<int> errors{0};
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&, t] {
      std::vector<uint64_t> mine;
      for (int i = 0; i < 300; ++i) {
        uint64_t a = 0;
        if (s.allocate(4096u * static_cast<uint64_t>(1 + (i + t) % 4), 4096, &a) != MemStatus::Ok) ++errors;
        else mine.push_back(a);
        if (mine.size() > 6) {   // 8 threads x 7 held stays below the 64 records
          if (s.release(mine.front()) != MemStatus::Ok) ++errors;
          mine.erase(mine.begin());
        }
      }
      for (const uint64_t a : mine)
        if (s.release(a) != MemStatus::Ok) ++errors;
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(errors.load() == 0 && s.free_bytes() == start);
}

}  // namespace

int main() {
  test_allocator();
  test_reservations();
  test_unusable_and_bad_layouts();
  test_power_context();
  test_threads();
  if (g_failed) {
    printf("IntelGen7StolenTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("IntelGen7StolenTest: all passed\n");
  return 0;
}
