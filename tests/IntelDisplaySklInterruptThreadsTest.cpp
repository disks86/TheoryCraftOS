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

// The fast/thread split of IntelDisplaySklInterrupts (document 14.1, contract 3.11) on real threads, on a Tiger Lake model:
//   - an "interrupt" thread raises one AUX-done event at a time and runs handle(); it waits until the event was delivered before
//     raising the next, so every event must arrive exactly once (none lost between the atomic pending word and process())
//   - a worker thread runs process() in a loop
//   - two more threads take and drop vblank references and switch underrun reporting on pipes A and B, writing the IMRs under the
//     object's mutex while the fast routine reads and acks IIRs
// At the end the pipe IMRs equal the value for "no vblank reference, reporting as last set", and nothing is left pending.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeIntelDisplaySklIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklInterrupts.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeIntelDisplaySklIrq;
using Hw = FakeIntelDisplaySklIrq;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

struct Sink final : IDisplayInterruptSink {
  std::atomic<uint32_t> aux_count[6] = {};
  std::atomic<uint32_t> vblanks{0};
  void vblank(uint8_t) override { vblanks.fetch_add(1); }
  void flip_done(uint8_t) override {}
  void dsb_done(uint8_t, uint8_t) override {}
  void crc(uint8_t, bool) override {}
  void fifo_underrun(uint8_t, const UnderrunDebug&) override {}
  void plane_fault(uint8_t, uint32_t) override {}
  void pipe_dmc(uint8_t, uint32_t, uint8_t) override {}
  void aux_done(uint32_t channels) override {
    for (uint32_t ch = 0; ch < 6; ++ch) {
      if ((channels >> ch) & 1u) aux_count[ch].fetch_add(1);
    }
  }
  void gmbus() override {}
  void psr(uint8_t, uint32_t) override {}
  void opregion_request() override {}
  void pm_demand(bool) override {}
  void register_timeout(uint32_t) override {}
  void dbuf_overlap() override {}
  void hotplug(uint32_t, uint32_t, uint32_t) override {}
};

void test_threads() {
  DisplayInfo info;
  CHECK(base_capabilities(identify_pci(0x9A49), 12, 0, Stepping{}, &info));
  Hw hw(info.version, false, false);
  IntelDisplaySklHotplug hotplug(hw.r, info, PchType::Tgp);
  Sink sink;
  IntelDisplaySklInterrupts irq(hw.r, info, PchType::Tgp, hotplug, sink);
  irq.postinstall(info.pipe_mask, InterruptConfig{});

  // DE_PORT AUX bits of channels A, B, C, USBC1, USBC2, USBC3.
  constexpr uint32_t kAuxBit[6] = {0, 1, 2, 8, 9, 10};
  constexpr uint32_t kEvents = 3000;
  std::atomic<bool> done{false};

  std::thread interrupt([&] {
    for (uint32_t i = 0; i < kEvents; ++i) {
      const uint32_t ch = i % 6;
      const uint32_t want = i / 6 + 1;
      hw.raise(Hw::kPortIir, 1u << kAuxBit[ch]);
      if (!irq.handle()) __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);
      // Also a vblank on pipe A, which may or may not be unmasked at the moment: the fast routine acks it either way.
      if ((i & 7) == 0) {
        hw.raise(Hw::pipe_iir(0), 1u);
        (void)irq.handle();
      }
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (sink.aux_count[ch].load() < want && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    }
    done.store(true);
  });
  std::thread worker([&] {
    uint64_t now = 0;
    while (!done.load()) {
      (void)irq.process(++now);
      std::this_thread::yield();
    }
    (void)irq.process(++now);
  });
  std::thread vblank_user([&] {
    for (uint32_t i = 0; i < 4000; ++i) {
      irq.vblank_get(uint8_t(i & 1));
      irq.vblank_put(uint8_t(i & 1));
    }
  });
  std::thread underrun_user([&] {
    for (uint32_t i = 0; i < 4000; ++i) irq.set_underrun_reporting(uint8_t((i >> 1) & 1), (i & 1) != 0);
  });
  interrupt.join();
  worker.join();
  vblank_user.join();
  underrun_user.join();

  for (uint32_t ch = 0; ch < 6; ++ch) CHECK(sink.aux_count[ch].load() == kEvents / 6);
  CHECK(!irq.process(1'000'000'000));
  CHECK(hw.r.peek(Hw::kPortIir) == 0 && hw.r.peek(Hw::pipe_iir(0)) == 0);
  // The last set_underrun_reporting call per pipe was "on" (i = 3999 for pipe B, 3997 for pipe A).
  CHECK(irq.underrun_reporting(0) && irq.underrun_reporting(1));
  for (uint8_t pipe = 0; pipe < 2; ++pipe) {
    CHECK(irq.pipe_imr(pipe) == ~(pipe_irq_unmasked(info, pipe) | pipe_irq::kFifoUnderrun));
    CHECK(hw.r.peek(Hw::pipe_imr(pipe)) == irq.pipe_imr(pipe));
  }
}

}  // namespace

int main() {
  test_threads();
  if (g_failed) {
    printf("IntelDisplaySklInterruptThreadsTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklInterruptThreadsTest: all passed\n");
  return 0;
}
