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

// The display PLL manager (12.4) from several threads: four Type-C ports of an Ice Lake take turns between their own MG PLL and the
// one shared TBT PLL, routing and gating their clocks in the shared ICL_DPCLKA_CFGCR0. The manager's mutex must keep the TBT PLL's use
// count exact (enabled while any port holds it, disabled by the last one) and the read-modify-writes of the shared routing register
// whole (a lost update would leave another port's clock gated or ungated).
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

class HostTime final : public hardware::driver::ITimeSource {
 public:
  uint64_t now_us() const override {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

constexpr uint32_t kEnable = 1u << 31, kLock = 1u << 30, kPowerEnable = 1u << 27, kPowerState = 1u << 26;

void test_threads() {
  RegisterModel r("display", 0x200000);
  std::atomic<uint32_t> tbt_disabled_while_used{0};
  std::atomic<int> tbt_holders{0};
  for (const uint32_t e : {0x46010u, 0x46014u, 0x46020u, 0x46030u, 0x46034u, 0x46038u, 0x4603Cu}) {
    r.define(e).on_write([&r, e](uint64_t v) {
      uint64_t s = v & ~uint64_t(kLock | kPowerState);
      if (v & kPowerEnable) s |= kPowerState;
      if (v & kEnable) s |= kLock;
      r.poke(e, s);
    });
  }
  HostTime time;
  DisplayInfo icl;
  const bool ok = base_capabilities(identify_pci(0x8A52), 11, 0, Stepping{}, &icl);
  CHECK(ok);
  icl.reference_khz = 24000;
  IntelDisplaySklPll pll(r, time, icl, nullptr);
  CHECK(pll.init());
  const int tbt = pll.find(PllKind::Tbt, 2);
  CHECK(tbt >= 0);
  r.poke(0x164280, 0xFFFFFFFFu);   // every clock gated

  constexpr uint32_t kThreads = 4, kEach = 300;
  std::atomic<uint32_t> failures{0}, routing_wrong{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      const uint8_t port = uint8_t(kPortC + t);   // TC1..TC4
      const uint32_t off_bit = t < 3 ? 12u + t : 21u;
      for (uint32_t i = 0; i < kEach; ++i) {
        const bool use_tbt = (i + t) % 2 == 0;
        PllRequest q;
        q.port = port, q.output = PllOutput::Dp, q.port_clock = use_tbt ? 540000 : 270000, q.tbt = use_tbt;
        PllHwState state;
        uint32_t index = 0;
        if (pll.compute(q, &state) != PllStatus::Ok || pll.acquire(q, state, &index) != PllStatus::Ok) {
          failures.fetch_add(1);
          continue;
        }
        if (use_tbt) {
          tbt_holders.fetch_add(1);
          if (!(r.peek(0x46020) & kEnable)) tbt_disabled_while_used.fetch_add(1);
        }
        if (pll.route(port) != PllStatus::Ok) failures.fetch_add(1);
        // This port's clock is on and selects the right source; the bits of the other ports are theirs.
        if (r.peek(0x164280) & (1u << off_bit)) routing_wrong.fetch_add(1);
        if ((r.peek(reg::DdiClkSel(port)) >> 28) != (use_tbt ? 0xEu : 8u)) routing_wrong.fetch_add(1);
        if (pll.unroute(port) != PllStatus::Ok) failures.fetch_add(1);
        if (!(r.peek(0x164280) & (1u << off_bit))) routing_wrong.fetch_add(1);
        if (use_tbt) {
          if (!(r.peek(0x46020) & kEnable)) tbt_disabled_while_used.fetch_add(1);
          tbt_holders.fetch_sub(1);
        }
        if (pll.release(port) != PllStatus::Ok) failures.fetch_add(1);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(failures.load() == 0);
  CHECK(routing_wrong.load() == 0);
  CHECK(tbt_disabled_while_used.load() == 0);
  CHECK(pll.users(uint32_t(tbt)) == 0 && !(r.peek(0x46020) & kEnable));
  for (uint32_t i = 0; i < pll.count(); ++i) CHECK(pll.users(i) == 0);
  for (uint32_t t = 0; t < kThreads; ++t) CHECK(!(r.peek(reg::MgPllEnable(t)) & kEnable));
  CHECK((r.peek(0x164280) & (7u << 12 | 1u << 21)) == (7u << 12 | 1u << 21));
}

}  // namespace

int main() {
  test_threads();
  if (g_failed) {
    printf("IntelDisplaySklPllThreadsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPllThreadsTest: all passed\n");
  return 0;
}
