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

// Host test of the delayed IB tests (AmdgpuCore.md 7.1 step 13, 10.10, 15.4 step 9): nothing runs before 2000 ms, then a GFX ring, an
// SDMA ring (both against the model command processor) and an engine ring are tested once; time-outs per ring type and mode; a hung
// engine, a wrong value and a ring that was already not ready are marked not ready; cancel, re-arm and run_now; refused configurations;
// several threads polling at once run the tests exactly once.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdCoreCp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIbTests.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_core;
using amdcoretest::FakeAmdCoreCp;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWbGpu = 0x100000, kGfxRingGpu = 0x200000, kSdmaRingGpu = 0x300000, kIbGpu = 0x400000;
constexpr uint32_t kRingWords = 1024;

struct EngineTest final : IRingIbTest {
  RingTestResult answer = RingTestResult::kPassed;
  std::atomic<int> runs{0};
  std::atomic<uint32_t> last_timeout{0};
  RingTestResult ib_test(uint32_t timeout_ms) override {
    ++runs;
    last_timeout = timeout_ms;
    return answer;
  }
};

struct Bench {
  drivertest::RegisterModel bar{"mmio", 0x40000 * 4};
  drivertest::RegisterModel doorbells{"doorbell", 0x1000};
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio{bar, time};
  std::vector<uint32_t> wb_memory = std::vector<uint32_t>(AmdCoreWriteback::kWords, 0);
  std::vector<uint32_t> gfx_memory = std::vector<uint32_t>(kRingWords, 0);
  std::vector<uint32_t> sdma_memory = std::vector<uint32_t>(kRingWords, 0);
  std::vector<uint32_t> ib_memory = std::vector<uint32_t>(64, 0);
  std::vector<uint32_t> video_memory = std::vector<uint32_t>(256, 0);
  AmdCoreWriteback wb{ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu};
  FakeAmdCoreCp gfx_cp{bar};
  FakeAmdCoreCp sdma_cp{bar};
  AmdCoreRing gfx;
  AmdCoreRing sdma;
  AmdCoreRing video;
  AmdCoreFences gfx_fences;
  AmdCoreFences sdma_fences;
  EngineTest engine;
  IbTestRing rings[3];

  static uint32_t init_slot(AmdCoreRing& ring) {
    CHECK(ring.init() == RingError::kNone);
    return ring.fence_slot();
  }
  static RingConfig config(RingType type, uint32_t slot) {
    RingConfig c;
    c.type = type;
    c.wptr_64 = true;
    c.use_doorbell = true;
    c.doorbell_slot = slot;
    c.doorbell_64 = true;
    return c;
  }

  Bench()
      : gfx(config(RingType::kGfx, 0x10), ArrayView<uint32_t>(gfx_memory.data(), kRingWords), kGfxRingGpu, wb, mmio, &doorbells),
        sdma(config(RingType::kSdma, 0x20), ArrayView<uint32_t>(sdma_memory.data(), kRingWords), kSdmaRingGpu, wb, mmio, &doorbells),
        video(config(RingType::kVideo, 0x30), ArrayView<uint32_t>(video_memory.data(), 256), 0x500000, wb, mmio, &doorbells),
        gfx_fences(wb, init_slot(gfx), 2, time),
        sdma_fences(wb, init_slot(sdma), 2, time) {
    CHECK(video.init() == RingError::kNone);
    for (FakeAmdCoreCp* cp : {&gfx_cp, &sdma_cp}) {
      cp->map(kWbGpu, wb_memory.data(), wb_memory.size());
      cp->map(kIbGpu, ib_memory.data(), ib_memory.size());
    }
    gfx_cp.map(kGfxRingGpu, gfx_memory.data(), kRingWords);
    sdma_cp.map(kSdmaRingGpu, sdma_memory.data(), kRingWords);
    gfx_cp.attach_ring(FakeAmdCoreCp::Engine::kPm4, kGfxRingGpu, kRingWords, gfx.slot_address(gfx.rptr_slot()));
    sdma_cp.attach_ring(FakeAmdCoreCp::Engine::kSdma, kSdmaRingGpu, kRingWords, sdma.slot_address(sdma.rptr_slot()));
    doorbells.define(0x10 * 4).width(8).on_write([this](uint64_t v) { gfx_cp.doorbell(v); });
    doorbells.define(0x20 * 4).width(8).on_write([this](uint64_t v) { sdma_cp.doorbell(v); });
    rings[0].ring = &gfx;
    rings[0].fences = &gfx_fences;
    rings[0].kind = IbTestRing::Kind::kPm4;
    rings[0].cp = CpGeneration::kGfx11;
    rings[1].ring = &sdma;
    rings[1].fences = &sdma_fences;
    rings[1].kind = IbTestRing::Kind::kSdma;
    rings[1].sdma = SdmaVersion::k6;
    rings[2].ring = &video;
    rings[2].kind = IbTestRing::Kind::kEngine;
    rings[2].engine = &engine;
  }
  ArrayView<const IbTestRing> list() const { return ArrayView<const IbTestRing>(rings, 3); }
  ArrayView<uint32_t> ib() { return ArrayView<uint32_t>(ib_memory.data(), ib_memory.size()); }
};

void test_delayed_run() {
  Bench b;
  AmdCoreIbTests tests(b.list(), b.ib(), kIbGpu, IbTestContext{}, b.time);
  CHECK(tests.valid() && tests.state() == IbTestsState::kIdle && !tests.poll());
  tests.arm();
  CHECK(tests.state() == IbTestsState::kArmed && tests.due_in_us() == 2'000'000);
  b.time.advance(1'999'999);
  CHECK(!tests.poll() && tests.due_in_us() == 1 && b.engine.runs == 0 && b.gfx_cp.seen.empty());
  b.time.advance(1);
  CHECK(tests.poll() && tests.state() == IbTestsState::kDone && tests.failures() == 0);
  CHECK(tests.result(0) == RingTestResult::kPassed && tests.result(1) == RingTestResult::kPassed && tests.result(2) == RingTestResult::kPassed);
  CHECK(b.gfx_cp.seen.back() == "RELEASE_MEM" && b.sdma_cp.error.empty() && b.gfx_cp.error.empty() && b.engine.runs == 1);
  CHECK(b.engine.last_timeout == 1000 && b.gfx.ready() && b.sdma.ready() && b.video.ready());
  CHECK(!tests.poll() && b.engine.runs == 1);   // once

  // Re-armed (after a resume): a cancel before it is due drops it.
  tests.arm();
  b.time.advance(1000);
  tests.cancel();
  b.time.advance(3'000'000);
  CHECK(!tests.poll() && tests.state() == IbTestsState::kIdle && b.engine.runs == 1);
}

void test_failures() {
  Bench b;
  IbTestContext vf;
  vf.virtual_function = true;
  vf.sriov_runtime = true;
  AmdCoreIbTests tests(b.list(), b.ib(), kIbGpu, vf, b.time);
  b.gfx_cp.ignore_fences = true;                 // the GFX fence never comes: 8000 ms in SR-IOV runtime mode
  b.engine.answer = RingTestResult::kWrongValue;
  const uint64_t t0 = b.time.now_us();
  CHECK(tests.run_now() && tests.failures() == 2);
  CHECK(tests.result(0) == RingTestResult::kFenceTimeout && tests.result(1) == RingTestResult::kPassed && tests.result(2) == RingTestResult::kWrongValue);
  CHECK(b.time.now_us() - t0 >= 8'000'000 && b.engine.last_timeout == 8000);
  CHECK(!b.gfx.ready() && b.sdma.ready() && !b.video.ready());
  // A ring that is not ready is not tested again and stays failed.
  b.gfx_cp.ignore_fences = false;
  b.engine.answer = RingTestResult::kPassed;
  const size_t seen = b.gfx_cp.seen.size();
  CHECK(tests.run_now() && tests.result(0) == RingTestResult::kNotReady && tests.result(2) == RingTestResult::kNotReady);
  CHECK(b.gfx_cp.seen.size() == seen && tests.failures() == 2);
  // A hung SDMA engine on an XGMI hive member: 2000 ms.
  IbTestContext hive;
  hive.xgmi_hive = true;
  Bench h;
  h.sdma_cp.hung = true;
  AmdCoreIbTests hive_tests(h.list(), h.ib(), kIbGpu, hive, h.time);
  const uint64_t t1 = h.time.now_us();
  CHECK(hive_tests.run_now() && hive_tests.failures() == 1 && hive_tests.result(1) == RingTestResult::kFenceTimeout);
  CHECK(h.time.now_us() - t1 >= 2'000'000 && h.time.now_us() - t1 < 2'100'000 && !h.sdma.ready() && h.gfx.ready());
  CHECK(h.engine.last_timeout == 1000);   // video rings: 1000 ms unless on a VF
}

void test_refused() {
  Bench b;
  CHECK(!AmdCoreIbTests(b.list(), ArrayView<uint32_t>(b.ib_memory.data(), 8), kIbGpu, {}, b.time).valid());   // IB too short
  CHECK(!AmdCoreIbTests(b.list(), b.ib(), kIbGpu + 4, {}, b.time).valid());                                    // not 32-byte aligned
  IbTestRing bad[1];
  bad[0] = b.rings[0];
  bad[0].fences = nullptr;
  CHECK(!AmdCoreIbTests(ArrayView<const IbTestRing>(bad, 1), b.ib(), kIbGpu, {}, b.time).valid());
  bad[0] = b.rings[0];
  bad[0].kind = IbTestRing::Kind::kSdma;   // a GFX ring with the SDMA test
  CHECK(!AmdCoreIbTests(ArrayView<const IbTestRing>(bad, 1), b.ib(), kIbGpu, {}, b.time).valid());
  bad[0] = b.rings[2];
  bad[0].engine = nullptr;
  CHECK(!AmdCoreIbTests(ArrayView<const IbTestRing>(bad, 1), b.ib(), kIbGpu, {}, b.time).valid());
  bad[0] = IbTestRing{};
  CHECK(!AmdCoreIbTests(ArrayView<const IbTestRing>(bad, 1), b.ib(), kIbGpu, {}, b.time).valid());
  // The KIQ and the MES have no IB test.
  std::vector<uint32_t> memory(1024);
  AmdCoreRing kiq(Bench::config(RingType::kKiq, 0x40), ArrayView<uint32_t>(memory.data(), 1024), 0x600000, b.wb, b.mmio, &b.doorbells);
  CHECK(kiq.init() == RingError::kNone);
  bad[0] = b.rings[0];
  bad[0].ring = &kiq;
  CHECK(!AmdCoreIbTests(ArrayView<const IbTestRing>(bad, 1), b.ib(), kIbGpu, {}, b.time).valid());
  AmdCoreIbTests invalid(ArrayView<const IbTestRing>(bad, 1), b.ib(), kIbGpu, {}, b.time);
  invalid.arm();
  CHECK(!invalid.run_now() && invalid.state() == IbTestsState::kIdle && !invalid.poll());
  // No rings at all is valid and does nothing.
  AmdCoreIbTests none(ArrayView<const IbTestRing>(), b.ib(), kIbGpu, {}, b.time);
  CHECK(none.valid() && none.run_now() && none.failures() == 0);
}

void test_threads() {
  Bench b;
  IbTestRing only[1] = {b.rings[2]};   // the engine ring alone: its test counts runs
  AmdCoreIbTests tests(ArrayView<const IbTestRing>(only, 1), b.ib(), kIbGpu, {}, b.time);
  for (int round = 0; round < 50; ++round) {
    tests.arm();
    b.time.advance(AmdCoreIbTests::kDelayUs);
    std::atomic<int> ran{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) threads.emplace_back([&]() { ran += tests.poll() ? 1 : 0; });
    for (std::thread& th : threads) th.join();
    CHECK(ran == 1);
  }
  CHECK(b.engine.runs == 50);
}

}  // namespace

int main() {
  test_delayed_run();
  test_failures();
  test_refused();
  test_threads();
  if (g_failed != 0) {
    printf("AmdCoreIbTestsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreIbTestsTest: all passed\n");
  return 0;
}
