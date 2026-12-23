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

// The software counters of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15: engine busy / wait / sema from RING_CTL and
// RING_MI_MODE, the frequency and awake counters, the interrupt count, RC6 through IntelGen7Rc6, the counter identifiers, failures, and
// a sampler thread running while other threads read and count interrupts.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Pmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Serialized.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"

using namespace hardware::intel_gen7;
namespace im = hardware::intel_mem;
using im::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

struct Rig {
  explicit Rig(uint16_t device)
      : v(variant(device)), bar(gt.regs), fw(bar, time, {mem_device(v)}), uncore(bar, time, fw, mem_device(v)), mmio(uncore),
        rc6(uncore, v, 0), rps(mmio, time, v, nullptr, nullptr), pmu(mmio, v, &rps, &rc6) {
    gt.follow_forcewake();
    gt.plain(0x145998, 22u | (12u << 8) | (6u << 16));
    if (fw.reset() != im::ForcewakeStatus::Ok) printf("forcewake reset failed\n");
    if (rps.read_limits() != MemStatus::Ok || rps.enable() != MemStatus::Ok) printf("rps failed\n");
  }
  Gen7Variant v;
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  IntelGen7SerializedBar bar;
  im::IntelMemForcewake fw;
  im::IntelMemUncore uncore;
  IntelGen7UncoreMmio mmio;
  IntelGen7Rc6 rc6;
  IntelGen7Rps rps;
  IntelGen7Pmu pmu;
};

uint64_t value(IntelGen7Pmu& pmu, uint64_t config) {
  uint64_t v = ~uint64_t{0};
  if (pmu.read(config, &v) != MemStatus::Ok) return ~uint64_t{0};
  return v;
}

void test_identifiers() {
  CHECK(kPmuOtherBase == 0x100000);
  CHECK(pmu_engine_config(0, 0, Gen7PmuSample::Busy) == 0 && pmu_engine_config(2, 0, Gen7PmuSample::Sema) == 0x2002 &&
        pmu_engine_config(3, 1, Gen7PmuSample::Wait) == 0x3011);
  CHECK(pmu_other_config(Gen7PmuOther::ActualFrequency) == 0x100000 && pmu_other_config(Gen7PmuOther::Awake) == 0x100004);
  Rig ivb(0x0162), hsw(0x0416);
  CHECK(!ivb.pmu.has_engine(3, 0) && hsw.pmu.has_engine(3, 0) && ivb.pmu.has_engine(0, 0) && !ivb.pmu.has_engine(0, 1) &&
        !ivb.pmu.has_engine(4, 0));
  uint64_t v = 0;
  CHECK(ivb.pmu.read(pmu_engine_config(3, 0, Gen7PmuSample::Busy), &v) == MemStatus::BadArgument);
  CHECK(hsw.pmu.read(pmu_engine_config(3, 0, Gen7PmuSample::Busy), &v) == MemStatus::Ok && v == 0);
  CHECK(ivb.pmu.read(pmu_engine_config(0, 0, Gen7PmuSample::Busy) | 3, &v) == MemStatus::BadArgument);   // sample 3
  CHECK(ivb.pmu.read(pmu_engine_config(0, 1, Gen7PmuSample::Busy), &v) == MemStatus::BadArgument);
  CHECK(ivb.pmu.read(pmu_other_config(Gen7PmuOther::Awake) + 1, &v) == MemStatus::BadArgument);
  CHECK(ivb.pmu.read(uint64_t{1} << 60, &v) == MemStatus::BadArgument);   // GT 1
  // Without RPS and RC6.
  drivertest::FakeIntelGen7Gt gt;
  IntelGen7RawMmio mmio(gt.regs);
  IntelGen7Pmu bare(mmio, variant(0x0162), nullptr, nullptr);
  CHECK(bare.read(pmu_other_config(Gen7PmuOther::ActualFrequency), &v) == MemStatus::Unsupported &&
        bare.read(pmu_other_config(Gen7PmuOther::Rc6Residency), &v) == MemStatus::Unsupported);
  CHECK(bare.sample(IntelGen7Pmu::kPeriodNs, true) == MemStatus::Ok);
  CHECK(bare.read(pmu_other_config(Gen7PmuOther::Awake), &v) == MemStatus::Ok && v == IntelGen7Pmu::kPeriodNs);
}

void test_engines() {
  Rig r(0x0416);
  const uint64_t p = IntelGen7Pmu::kPeriodNs;
  // Render waiting (RING_WAIT), video on a semaphore, blitter running (MODE_IDLE clear), VEBOX idle (MODE_IDLE set).
  r.gt.regs.poke(0x203c, 0x1001u | IntelGen7Pmu::kRingWait);
  r.gt.regs.poke(0x1203c, 0x1001u | IntelGen7Pmu::kRingWaitSemaphore);
  r.gt.regs.poke(0x2203c, 0x1001u);
  r.gt.regs.poke(0x2209c, 0);
  r.gt.regs.poke(0x1a03c, 0x1001u);
  r.gt.regs.poke(0x1a09c, IntelGen7Pmu::kModeIdle);
  CHECK(r.pmu.sample(p, true) == MemStatus::Ok);
  CHECK(value(r.pmu, pmu_engine_config(0, 0, Gen7PmuSample::Busy)) == p && value(r.pmu, pmu_engine_config(0, 0, Gen7PmuSample::Wait)) == p &&
        value(r.pmu, pmu_engine_config(0, 0, Gen7PmuSample::Sema)) == 0);
  CHECK(value(r.pmu, pmu_engine_config(2, 0, Gen7PmuSample::Busy)) == p && value(r.pmu, pmu_engine_config(2, 0, Gen7PmuSample::Wait)) == 0 &&
        value(r.pmu, pmu_engine_config(2, 0, Gen7PmuSample::Sema)) == p);
  CHECK(value(r.pmu, pmu_engine_config(1, 0, Gen7PmuSample::Busy)) == p && value(r.pmu, pmu_engine_config(1, 0, Gen7PmuSample::Wait)) == 0);
  CHECK(value(r.pmu, pmu_engine_config(3, 0, Gen7PmuSample::Busy)) == 0);
  // A waiting engine is busy without reading MI_MODE.
  CHECK(r.gt.regs.read_count(0x209c) == 0 && r.gt.regs.read_count(0x1209c) == 0 && r.gt.regs.read_count(0x2209c) == 1);
  // No ring (RING_CTL 0): idle, MI_MODE not read.
  r.gt.regs.poke(0x203c, 0);
  r.gt.regs.clear_log();
  CHECK(r.pmu.sample(p, true) == MemStatus::Ok);
  CHECK(value(r.pmu, pmu_engine_config(0, 0, Gen7PmuSample::Busy)) == p && r.gt.regs.read_count(0x209c) == 0);
  // Asleep: no engine read, nothing added, the awake time stands.
  r.gt.regs.clear_log();
  CHECK(r.pmu.sample(p, false) == MemStatus::Ok);
  CHECK(r.gt.regs.read_count(0x1203c) == 0 && value(r.pmu, pmu_engine_config(2, 0, Gen7PmuSample::Busy)) == 2 * p);
  CHECK(value(r.pmu, pmu_other_config(Gen7PmuOther::Awake)) == 2 * p);
  // A dead GT: the tick adds nothing.
  r.gt.regs.set_dead(true);
  CHECK(r.pmu.sample(p, true) != MemStatus::Ok);
  r.gt.regs.set_dead(false);
  CHECK(value(r.pmu, pmu_engine_config(2, 0, Gen7PmuSample::Busy)) == 2 * p && value(r.pmu, pmu_other_config(Gen7PmuOther::Awake)) == 2 * p);
}

void test_frequencies_and_rest() {
  Rig r(0x0162);   // RPS at RPe 12 (600 MHz)
  // Awake: the actual frequency from RPSTAT1 (bits 14:8 = 16: 800 MHz) for one second of samples.
  r.gt.regs.poke(0xa01c, 16u << 8);
  for (int i = 0; i < 200; ++i) CHECK(r.pmu.sample(IntelGen7Pmu::kPeriodNs, true) == MemStatus::Ok);
  CHECK(value(r.pmu, pmu_other_config(Gen7PmuOther::ActualFrequency)) == 800);
  CHECK(value(r.pmu, pmu_other_config(Gen7PmuOther::RequestedFrequency)) == 600);
  // Asleep for one second: the requested frequency counts as the actual one; RPSTAT1 is not read.
  r.gt.regs.clear_log();
  for (int i = 0; i < 200; ++i) CHECK(r.pmu.sample(IntelGen7Pmu::kPeriodNs, false) == MemStatus::Ok);
  CHECK(r.gt.regs.read_count(0xa01c) == 0);
  CHECK(value(r.pmu, pmu_other_config(Gen7PmuOther::ActualFrequency)) == 1400 && value(r.pmu, pmu_other_config(Gen7PmuOther::RequestedFrequency)) == 1200);
  CHECK(value(r.pmu, pmu_other_config(Gen7PmuOther::Awake)) == 1'000'000'000ull);
  // Interrupts.
  for (int i = 0; i < 5; ++i) r.pmu.count_interrupt();
  CHECK(value(r.pmu, pmu_other_config(Gen7PmuOther::Interrupts)) == 5);
  // RC6 through IntelGen7Rc6.
  r.gt.regs.poke(0x138108, 100);
  CHECK(value(r.pmu, pmu_other_config(Gen7PmuOther::Rc6Residency)) == 0);
  r.gt.regs.poke(0x138108, 200);
  r.gt.regs.poke(0x13810c, 50);
  CHECK(value(r.pmu, pmu_other_config(Gen7PmuOther::Rc6Residency)) == 150 * 1280ull);
}

void test_threads() {
  Rig r(0x0416);
  r.gt.regs.poke(0x203c, 0x1001u | IntelGen7Pmu::kRingWait);
  std::atomic<bool> stop{false};
  std::atomic<int> errors{0};
  std::thread sampler([&] {
    for (int i = 0; i < 2000; ++i)
      if (r.pmu.sample(1000, (i & 1) == 0) != MemStatus::Ok) errors.fetch_add(1);
    stop = true;
  });
  std::vector<std::thread> readers;
  for (int t = 0; t < 3; ++t) {
    readers.emplace_back([&] {
      uint64_t last = 0;
      while (!stop.load()) {
        r.pmu.count_interrupt();
        uint64_t v = 0;
        if (r.pmu.read(pmu_engine_config(0, 0, Gen7PmuSample::Busy), &v) != MemStatus::Ok || v < last) errors.fetch_add(1);
        last = v;
        if (r.pmu.read(pmu_other_config(Gen7PmuOther::Rc6Residency), &v) != MemStatus::Ok) errors.fetch_add(1);
      }
    });
  }
  sampler.join();
  for (auto& th : readers) th.join();
  CHECK(errors.load() == 0);
  CHECK(value(r.pmu, pmu_engine_config(0, 0, Gen7PmuSample::Busy)) == 1000 * 1000ull);
  CHECK(value(r.pmu, pmu_other_config(Gen7PmuOther::Interrupts)) > 0);
}

}  // namespace

int main() {
  test_identifiers();
  test_engines();
  test_frequencies_and_rest();
  test_threads();
  if (g_failed) {
    printf("IntelGen7PmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7PmuTest: all passed\n");
  return 0;
}
