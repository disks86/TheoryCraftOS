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

// KGSL's GMU NMI and the A6xx cooperative reset (AdrenoGmuNmi; docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md sections 3 and 7): both skip conditions,
// the exact NMI writes with the other CM3_CFG bits kept and the 200 us wait, a firmware that answers the cooperative reset, one that answers
// only the NMI, one that answers neither, and the chips that have no cooperative reset.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuNmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  const ChipInfo& info;
  AdrenoGmuRegisterMap map;
  // The firmware's answers: bit 11 after `ready_us` to the cooperative-reset request, and/or to the NMI.
  bool answers_reset = false, answers_nmi = false;
  uint64_t ready_us = 300;

  explicit World(uint32_t id) : info(*find_chip(id, {})) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, nullptr};
    if (map.bind(info, info.power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    gmu.define(g(reg::gmu::kGmuHost2gmuIntrSet)).on_write([this](uint64_t v) {
      if ((v & kHost2GmuCooperativeReset) && answers_reset) time.at(ready_us, [this] { gmu.poke_bits(g(reg::gmu::kGmuCm3FwInitResult), 0x800); });
    });
    gmu.define(g(reg::gmu::kGmuCm3Cfg)).on_write([this](uint64_t v) {
      if ((v & kCm3CfgNmi) && answers_nmi) time.at(50, [this] { gmu.poke_bits(g(reg::gmu::kGmuCm3FwInitResult), 0x800 | 0x200); });
    });
  }
  uint64_t g(uint32_t r) const { return map.gmu_byte(r); }
};

void test_nmi() {
  using namespace reg::gmu;
  World w(0x43050a01);
  w.gmu.poke(w.g(kGmuCm3Cfg), 0x4052);
  CHECK(send_gmu_nmi(w.map, w.time, true, false) == NmiResult::SkippedFault);
  w.gmu.poke(w.g(kGmuCm3FwInitResult), 0x400);
  CHECK(send_gmu_nmi(w.map, w.time, false, false) == NmiResult::SkippedActive);
  CHECK(w.gmu.write_count() == 0 && w.time.total_delay_us() == 0);
  w.gmu.poke(w.g(kGmuCm3FwInitResult), 0x1ff);   // bits below 9 do not count
  CHECK(send_gmu_nmi(w.map, w.time, false, false) == NmiResult::Sent);
  CHECK(w.gmu.wrote_exactly({{w.g(kGmuGmu2hostIntrMask), 0xffffffff}, {w.g(kGmuCm3Cfg), 0x4252}}));
  CHECK(w.time.total_delay_us() == 200);
  CHECK(w.gmu.writes_to(w.g(kGmuNmiControlStatus)).empty());
  // Forced: neither skip applies.
  w.gmu.clear_log();
  w.gmu.poke(w.g(kGmuCm3FwInitResult), 0xe00);
  CHECK(send_gmu_nmi(w.map, w.time, true, true) == NmiResult::Sent);
  CHECK(w.gmu.writes_to(w.g(kGmuCm3Cfg)).size() == 1);
}

void test_cooperative_reset() {
  using namespace reg::gmu;
  {
    World w(0x06050002);   // A650: the firmware answers within 2 ms
    w.answers_reset = true;
    const CooperativeResetReport report = cooperative_reset(w.map, w.info, w.info.power, w.time);
    CHECK(report.supported && report.snapshot_ready && !report.nmi_sent && (report.init_result & 0x800));
    CHECK(w.gmu.wrote_exactly({{w.g(kGmuCxGmuWdogCtrl), 0}, {w.g(kGmuHost2gmuIntrSet), 1u << 17}}));
  }
  {
    World w(0x06030001);   // A630 (legacy GMU): only the NMI gets an answer
    w.answers_nmi = true;
    const uint64_t before = w.time.now_us();
    const CooperativeResetReport report = cooperative_reset(w.map, w.info, w.info.power, w.time);
    CHECK(report.supported && report.nmi_sent && report.snapshot_ready);
    CHECK(w.time.now_us() - before >= 2000 + 200 && w.time.now_us() - before <= 2000 + 200 + 20);
    CHECK(w.gmu.wrote_in_order({{w.g(kGmuHost2gmuIntrSet), 1u << 17}, {w.g(kGmuGmu2hostIntrMask), 0xffffffff}}));
  }
  {
    World w(0x06050002);   // no answer at all: reported, the reset goes on
    w.ready_us = 5000;
    w.answers_reset = true;
    const CooperativeResetReport report = cooperative_reset(w.map, w.info, w.info.power, w.time);
    CHECK(report.nmi_sent && !report.snapshot_ready && report.init_result == 0);
  }
  {
    World a740(0x43050a01);
    CHECK(!cooperative_reset(a740.map, a740.info, a740.info.power, a740.time).supported);
    CHECK(a740.gmu.write_count() == 0);
    World a612(0x06010200);
    CHECK(!cooperative_reset(a612.map, a612.info, a612.info.power, a612.time).supported);
  }
}

}  // namespace

int main() {
  test_nmi();
  test_cooperative_reset();
  if (g_failed) {
    printf("AdrenoGmuNmiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuNmiTest: all passed\n");
  return 0;
}
