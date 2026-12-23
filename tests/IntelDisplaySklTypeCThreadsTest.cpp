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

// Type-C ports (12.7) from several threads: four Ice Lake ports share FIA1's DFLEXDPCSSS and DFLEXDPMLE1, so every connect, lane
// setting and disconnect is a read-modify-write of a register the other ports' threads change too. Each thread connects and
// disconnects its own port in a loop and checks its own bits; a fifth thread reads the legacy flags and live status meanwhile, as the
// power-well hook and the hot-plug path do. No bit may be lost or left behind, and the power references must balance.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeIntelDisplaySklTypeC.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeTcPower;
using drivertest::FakeTcss;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

int main() {
  DisplayInfo info;
  CHECK(base_capabilities(identify_pci(0x8A52), 11, 0, Stepping{}, &info));
  FakeTcss m(info);
  FakeTcPower power;
  IntelDisplaySklTypeC tc(m.r, m.time, info, PchType::Icp, power);
  CHECK(tc.tc_count() == 4);
  // Ports 0 and 1 DP-alt, 2 and 3 legacy (an AUX well each).
  for (uint8_t t = 0; t < 4; ++t) {
    const bool legacy = t >= 2;
    tc.set_vbt_legacy(t, legacy);
    m.set_live(t, legacy ? kTcLiveLegacy : kTcLiveDpAlt);
    m.set_ready(t, true);
    m.set_lane_assignment(t, 0xF);
  }
  constexpr int kRounds = 300;
  std::vector<std::thread> threads;
  for (uint8_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      const uint32_t own = 1u << t, mle_shift = 4u * t;
      for (int round = 0; round < kRounds; ++round) {
        CHECK(tc.connect(t, 4) == TcStatus::Ok);
        CHECK((m.r.peek(0x163894) & own) != 0);
        const uint8_t lanes = (round % 3) == 0 ? 1 : (round % 3) == 1 ? 2 : 4;
        CHECK(tc.set_main_link_lanes(t, lanes, true) == TcStatus::Ok);
        const uint32_t want = tc_main_link_enables(lanes, t >= 2);
        CHECK(((m.r.peek(0x1638C0) >> mle_shift) & 0xFu) == want);
        CHECK(tc.link_get(t));
        CHECK(tc.disconnect(t) == TcStatus::PortInUse);
        tc.link_put(t);
        CHECK(tc.disconnect(t) == TcStatus::Ok);
        CHECK((m.r.peek(0x163894) & own) == 0);
      }
    });
  }
  threads.emplace_back([&] {
    for (int round = 0; round < kRounds * 4; ++round) {
      CHECK(!tc.legacy(0) && !tc.legacy(1) && tc.legacy(2) && tc.legacy(3));
      CHECK(tc.live_status(0) == kTcLiveDpAlt && tc.live_status(3) == kTcLiveLegacy);
    }
  });
  for (auto& thread : threads) thread.join();
  CHECK(m.r.peek(0x163894) == 0);
  CHECK(power.total() == 0);
  for (uint8_t t = 0; t < 4; ++t) CHECK(tc.mode(t) == TcMode::Disconnected && tc.links(t) == 0);
  if (g_failed) {
    printf("IntelDisplaySklTypeCThreadsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklTypeCThreadsTest: all passed\n");
  return 0;
}
