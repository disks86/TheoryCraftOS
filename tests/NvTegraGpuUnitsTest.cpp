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

// Host test of the Tegra integrated GPU's mc, privring and ltc units (docs/Hardware/Nvidia/Tegra.md 7.8 with NVE0Kepler.md and MaxwellPascal.md)
// against the register model (tests/FakeNvTegraGpuUnits.hpp): the mc init and the two interrupt schemes, the GK20A/GM20B and GP10B ring start-ups in
// order, the ring interrupt with station errors, restart and acknowledge timeout, the LTC counts of each chip and their init writes (GP10B's stream ID),
// bad counts, the slice interrupts and spurious LTC bits, the L2 flush and invalidate with their timeout, the ZBC entries, and the error log.
//
// Run: tests/run_host_tests.sh NvTegraGpuUnitsTest
#include <stdint.h>
#include <stdio.h>
#include <string>
#include "FakeDriverTime.hpp"
#include "FakeNvTegraGpuUnits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuUnits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;
using Chip = NvTegraGpuChip;

std::string hex(uint32_t v) {
  char text[16];
  snprintf(text, sizeof(text), "0x%x", v);
  return text;
}
std::string u(uint32_t offset, uint32_t value) { return "u " + hex(offset) + " " + hex(value); }
std::string r(uint32_t offset) { return "r " + hex(offset); }
// Whether any write to `offset` was logged (whatever its value).
bool wrote(const EventLog& log, uint32_t offset) {
  const std::string prefix = "u " + hex(offset) + " ";
  for (const std::string& e : log.events)
    if (e.compare(0, prefix.size(), prefix) == 0) return true;
  return false;
}

struct Board {
  explicit Board(Chip c, uint32_t stream_id = kGpuStreamIdNone, uint64_t length = 0x1000000)
      : model(&log, c == Chip::Gk20a, c == Chip::Gp10b, length), time(&log) {
    config.bar0 = &model;
    config.time = &time;
    config.chip = c;
    config.stream_id = stream_id;
    // One LTC with two slices on every chip.
    model.set(0x022438, 1);
    model.set(0x022554, 0);
    model.set(0x17e8dc, 0x20000000);
    model.set(0x12006c, 1);
    model.set(0x17e280, 0x20000000);
  }
  bool no_violations() {
    for (const std::string& v : model.violations) printf("  violation: %s\n", v.c_str());
    return model.violations.empty();
  }
  EventLog log;
  FakeNvTegraGpuUnits model;
  FakeDriverTime time;
  NvTegraGpuUnits::Config config;
  NvTegraGpuUnits units;
};

void test_initialize() {
  {
    Board b(Chip::Gk20a);
    NvTegraGpuUnits::Config c = b.config;
    c.bar0 = nullptr;
    CHECK(!b.units.initialize(c));
    c = b.config;
    c.time = nullptr;
    CHECK(!b.units.initialize(c));
    c = b.config;
    c.chip = Chip::Gv11b;
    CHECK(!b.units.initialize(c));
    c.chip = Chip::Ga10b;
    CHECK(!b.units.initialize(c));
    // Before initialize nothing touches the registers.
    CHECK(b.units.init() == E::kEperm && b.units.privring_init() == E::kEperm && b.units.ltc_init() == E::kEperm);
    CHECK(b.units.mc_allow(0, 1) == E::kEperm && b.units.privring_interrupt() == E::kEperm && b.units.l2_flush() == E::kEperm);
    CHECK(b.units.service(0xffffffff) == 0 && b.units.mc_pending(0) == 0);
    b.units.mc_init();
    b.units.mc_arm();
    CHECK(b.log.events.empty());
    CHECK(b.units.initialize(b.config));
  }
  {
    Board b(Chip::Gm20b, kGpuStreamIdNone, 0x17e000);   // shorter than the broadcast LTC registers
    CHECK(!b.units.initialize(b.config));
  }
}

void test_mc_maxwell(Chip chip) {
  Board b(chip);
  CHECK(b.units.initialize(b.config));
  b.units.mc_init();
  CHECK(b.log.in_order({u(0x200, 0xffffffff), r(0x200), u(0x640, 0), u(0x644, 0), u(0x140, 0), u(0x144, 0), r(0x140)}));
  CHECK(!b.log.contains(u(0x20c, 0xffffffff)) && !b.log.contains(u(0x180, 0xffffffff)));
  b.log.clear();
  CHECK(b.units.mc_allow(0, kGpuMcIntrPrivring | kGpuMcIntrLtc) == 0);
  CHECK(b.units.mc_allow(1, 0x100) == 0);
  CHECK(b.model.get(0x640) == (kGpuMcIntrPrivring | kGpuMcIntrLtc) && b.model.get(0x644) == 0x100);
  CHECK(b.units.mc_allow(0, 0x100) == 0 && b.model.get(0x640) == (kGpuMcIntrPrivring | kGpuMcIntrLtc | 0x100));
  CHECK(b.units.mc_disallow(0, kGpuMcIntrLtc) == 0 && b.model.get(0x640) == (kGpuMcIntrPrivring | 0x100));
  CHECK(b.units.mc_allowed(0) == (kGpuMcIntrPrivring | 0x100) && b.units.mc_allowed(1) == 0x100 && b.units.mc_allowed(2) == 0);
  CHECK(b.units.mc_allow(2, 1) == E::kEinval && b.units.mc_disallow(5, 1) == E::kEinval);
  b.log.clear();
  b.units.mc_arm();
  CHECK(b.log.in_order({u(0x140, 1), u(0x144, 1), r(0x140)}));
  b.log.clear();
  b.units.mc_hold_off();
  CHECK(b.log.in_order({u(0x140, 0), u(0x144, 0), r(0x140)}));
  b.model.intr_extra = 0x100;
  CHECK(b.units.mc_pending(0) == 0x100 && b.units.mc_pending(2) == 0);
  CHECK(b.no_violations());
}

void test_mc_pascal() {
  Board b(Chip::Gp10b);
  CHECK(b.units.initialize(b.config));
  b.units.mc_init();
  CHECK(b.log.in_order({u(0x200, 0xffffffff), u(0x20c, 0xffffffff), r(0x200), u(0x180, 0xffffffff), u(0x184, 0xffffffff)}));
  CHECK(!b.log.contains(u(0x640, 0)) && !b.log.contains(u(0x140, 0)));
  b.log.clear();
  // Held off: an allow only records the bits; arming sets the whole allowed set.
  CHECK(b.units.mc_allow(0, kGpuMcIntrPrivring) == 0 && b.log.events.empty() && b.model.enable(0) == 0);
  b.units.mc_arm();
  CHECK(b.log.in_order({u(0x160, kGpuMcIntrPrivring), u(0x164, 0)}) && b.model.enable(0) == kGpuMcIntrPrivring);
  // Armed: an allow sets its bits at once, a disallow clears them.
  CHECK(b.units.mc_allow(0, kGpuMcIntrLtc) == 0 && b.model.enable(0) == (kGpuMcIntrPrivring | kGpuMcIntrLtc));
  CHECK(b.units.mc_disallow(0, kGpuMcIntrPrivring) == 0 && b.model.enable(0) == kGpuMcIntrLtc);
  b.units.mc_hold_off();
  CHECK(b.model.enable(0) == 0 && b.model.enable(1) == 0);
  b.units.mc_arm();
  CHECK(b.model.enable(0) == kGpuMcIntrLtc);
  CHECK(b.no_violations());
}

void test_privring_init_gk20a(Chip chip) {
  Board b(chip);
  CHECK(b.units.initialize(b.config));
  b.model.set(0x137250, 0x8000013f);
  b.model.set(0x200, 0xffffffff);
  CHECK(b.units.privring_init() == 0);
  CHECK(b.model.get(0x137250) == 0x80000100);
  CHECK(b.log.in_order({u(0x137250, 0x80000100), u(0x200, 0xffffffdf), r(0x200), "delay 20", u(0x200, 0xffffffff), r(0x200), "delay 20",
                        u(0x12004c, 4), u(0x122204, 2), r(0x122204), u(0x122354, 0x800), u(0x128328, 0x800), u(0x124320, 0x800), r(0x12004c)}));
  CHECK(!b.log.contains(u(0x1200a8, 0)) && !b.log.contains(u(0x9080, 0x800186a0)));
  CHECK(b.model.starts == 1 && b.model.get(0x12004c) == 0);
  CHECK(b.no_violations());
  // PMC_ENABLE all clear before: the driver sets bit 5 itself before the ring command (the model objects to a command while it is clear).
  Board c(chip);
  CHECK(c.units.initialize(c.config));
  c.model.set(0x200, 0);
  CHECK(c.units.privring_init() == 0);
  CHECK(c.no_violations() && (c.model.get(0x200) & 0x20) != 0);
  // A command that never completes.
  Board d(chip);
  CHECK(d.units.initialize(d.config));
  d.model.set(0x200, 0xffffffff);
  d.model.ack_stuck = true;
  CHECK(d.units.privring_init() == E::kEtimedout && d.time.now_us() >= 2'000'000);
}

void test_privring_init_gp10b() {
  Board b(Chip::Gp10b);
  CHECK(b.units.initialize(b.config));
  CHECK(b.units.privring_init() == 0);
  CHECK(b.log.in_order({u(0x1200a8, 0), u(0x12004c, 4), u(0x122204, 2), r(0x122204), u(0x9080, 0x800186a0)}));
  CHECK(!wrote(b.log, 0x137250) && !wrote(b.log, 0x122354) && !wrote(b.log, 0x200));   // no bypass divider, PRIV_RING pulse or clock timeouts
  CHECK(b.model.starts == 1);
}

void test_privring_interrupt(Chip chip) {
  Board b(chip);
  CHECK(b.units.initialize(b.config));
  b.units.mc_init();
  CHECK(b.units.privring_init() == 0);
  b.model.set(0x120070, 1);   // one HUB station
  b.model.set(0x120074, 1);   // one FBP station
  b.model.set(0x120078, 2);   // two GPC stations
  b.model.set(0x122120, 0x00409c00);
  b.model.set(0x122124, 0xdead0001);
  b.model.set(0x122128, 0x5);
  b.model.set(0x128120 + 0x800, 0x00500100);
  b.model.set(0x128124 + 0x800, 0x2);
  b.model.set(0x128128 + 0x800, 0x7);
  // HUB 0, FBP 0 and FBP 1 (not enumerated), GPC 1, and the ring down.
  b.model.set(0x120058, 0x00030100 | 0x1);
  b.model.set(0x12005c, 0x2);
  b.log.clear();
  CHECK(b.units.mc_pending(0) == kGpuMcIntrPrivring);
  CHECK(b.units.service(kGpuMcIntrPrivring | 0x100) == kGpuMcIntrPrivring);
  CHECK(b.units.privring_interrupts() == 1);
  CHECK(b.units.privring_error_count() == 3);
  const NvTegraPrivringError& hub = b.units.privring_error(0);
  CHECK(hub.station == NvTegraPrivringStation::Hub && hub.index == 0 && hub.address == 0x00409c00 && hub.data == 0xdead0001 && hub.status == 0x5);
  CHECK(b.units.privring_error(1).station == NvTegraPrivringStation::Fbp && b.units.privring_error(1).index == 0);
  const NvTegraPrivringError& gpc = b.units.privring_error(2);
  CHECK(gpc.station == NvTegraPrivringStation::Gpc && gpc.index == 1 && gpc.address == 0x00500100 && gpc.data == 0x2 && gpc.status == 0x7);
  CHECK(!b.log.contains(r(0x124120 + 0x800)));   // FBP 1 was not enumerated
  const bool pascal = chip == Chip::Gp10b;
  if (!pascal) {
    // The ring was down: started again, the start awaited, then the acknowledge.
    CHECK(b.units.ring_restarts() == 1 && b.model.starts == 2);
    CHECK(b.log.in_order({r(0x120058), u(0x12004c, 4), r(0x12004c), u(0x12004c, 2)}));
  } else {
    CHECK(b.units.ring_restarts() == 0 && b.model.starts == 1);
    CHECK(b.log.contains(u(0x12004c, 2)));
  }
  CHECK(b.model.acks == 1 && b.model.get(0x120058) == 0 && b.model.get(0x12005c) == 0);
  CHECK(b.units.mc_pending(0) == 0);
  CHECK(b.no_violations());
  // An acknowledge that never completes.
  b.model.set(0x120058, 0x100);
  b.model.ack_stuck = true;
  const uint64_t before = b.time.now_us();
  CHECK(b.units.privring_interrupt() == E::kEtimedout && b.time.now_us() - before >= 2'000'000);
}

void test_privring_error_log() {
  Board b(Chip::Gm20b);
  CHECK(b.units.initialize(b.config));
  b.model.set(0x200, 0xffffffff);
  b.model.set(0x120078, 1);
  for (uint32_t i = 0; i < 10; ++i) {
    b.model.set(0x128120, i);
    b.model.set(0x12005c, 1);
    CHECK(b.units.privring_interrupt() == 0);
  }
  CHECK(b.units.privring_error_count() == kGpuPrivringErrorLog);
  for (uint32_t i = 0; i < kGpuPrivringErrorLog; ++i) CHECK(b.units.privring_error(i).address == i + 2);   // oldest first: 2 .. 9
}

void test_ltc_gk20a() {
  {
    Board b(Chip::Gk20a);
    CHECK(b.units.initialize(b.config));
    // Two partitions, the second disabled: one LTC; 128 KiB big pages (0x100c80 bit 0 clear).
    b.model.set(0x022438, 2);
    b.model.set(0x022554, 0x2);
    b.model.set(0x17e8c0, 0x10);
    CHECK(b.units.ltc_init() == 0);
    CHECK(b.units.ltc_count() == 1 && b.units.slices_per_ltc() == 2 && b.units.tag_base() == 0);
    CHECK(b.log.in_order({r(0x100c80), u(0x17e8d8, 1), u(0x17e000, 1), u(0x17e8d4, 0), u(0x17e8c0, 0x12)}));
    CHECK(!b.log.contains(r(0x12006c)) && !b.log.contains(u(0x17e278, 0)));
  }
  {
    Board b(Chip::Gk20a);
    CHECK(b.units.initialize(b.config));
    b.model.set(0x100c80, 1);   // 64 KiB big pages
    b.model.set(0x17e8c0, 0x3);
    CHECK(b.units.ltc_init() == 0 && b.model.get(0x17e8c0) == 0x1);
  }
  {
    Board b(Chip::Gk20a);
    CHECK(b.units.initialize(b.config));
    b.model.set(0x022554, 0x1);   // every partition disabled
    CHECK(b.units.ltc_init() == E::kEnodev);
    b.model.set(0x022438, 0xbadf1100);   // a PRI error value
    CHECK(b.units.ltc_init() == E::kEio);
    b.model.set(0x022438, 32);
    b.model.set(0x022554, 0);
    CHECK(b.units.ltc_init() == E::kEio);   // 32 LTCs: past the bound
    b.model.set(0x022438, 1);
    b.model.set(0x17e8dc, 0);
    CHECK(b.units.ltc_init() == E::kEnodev);
    CHECK(b.units.l2_flush() == E::kEperm && b.units.ltc_interrupt() == 0);
  }
}

void test_ltc_gm20b() {
  Board b(Chip::Gm20b);
  CHECK(b.units.initialize(b.config));
  CHECK(b.units.ltc_init() == 0);
  CHECK(b.units.ltc_count() == 1 && b.units.slices_per_ltc() == 2);
  CHECK(b.log.in_order({r(0x12006c), r(0x17e280), u(0x17e278, 0)}));
  CHECK(!b.log.contains(u(0x17e000, 1)) && !b.log.contains(u(0x17e8d8, 1)) && !b.log.contains(r(0x022438)));
  b.model.set(0x12006c, 0xbadf5040);
  CHECK(b.units.ltc_init() == E::kEio);
  b.model.set(0x12006c, 0);
  CHECK(b.units.ltc_init() == E::kEnodev);
  b.model.set(0x12006c, 1);
  b.model.set(0x17e280, 0xf0000000);   // 15 slices: past the bound
  CHECK(b.units.ltc_init() == E::kEio);
}

void test_ltc_gp10b() {
  {
    Board b(Chip::Gp10b, 0x1ab);
    CHECK(b.units.initialize(b.config));
    CHECK(b.units.ltc_init() == 0);
    // The stream ID is masked to the 8-bit USER_SID field at bits 9:2.
    CHECK(b.log.in_order({u(0x17e27c, 1), u(0x17e000, 1), u(0x100800, 1), u(0x160000, 0xab << 2)}));
    CHECK(!b.log.contains(u(0x17e278, 0)));
  }
  {
    Board b(Chip::Gp10b);
    CHECK(b.units.initialize(b.config));
    CHECK(b.units.ltc_init() == 0);
    CHECK(!wrote(b.log, 0x160000) && wrote(b.log, 0x100800));
  }
}

void test_ltc_interrupt(Chip chip) {
  Board b(chip);
  CHECK(b.units.initialize(b.config));
  CHECK(b.units.ltc_init() == 0);
  b.model.set_lts(0, 1, ltc_cause::kEvictedCb | ltc_cause::kIdleErrorIq | 0x10000);
  b.model.ltc_extra = 0x8;   // LTC 3 does not exist
  CHECK(b.units.mc_pending(0) == kGpuMcIntrLtc);
  CHECK(b.units.ltc_interrupt() == (ltc_cause::kEvictedCb | ltc_cause::kIdleErrorIq));
  CHECK(b.model.lts(0, 1) == 0 && b.model.lts(0, 0) == 0);
  CHECK(b.units.ltc_interrupts() == 1 && b.units.ltc_spurious() == 1);
  const uint32_t mask_reg = chip == Chip::Gp10b ? 0x1c0 : 0x17c;
  CHECK(b.log.contains(r(mask_reg)) && !b.log.contains(r(mask_reg == 0x1c0 ? 0x17c : 0x1c0)));
  CHECK(b.log.contains(u(b.model.lts_offset(0, 0), 0)) && b.log.contains(u(b.model.lts_offset(0, 1), 0x10011)));
  b.model.ltc_extra = 0;
  // Through service, with an ECC error.
  b.model.set_lts(0, 0, ltc_cause::kEccDedError);
  CHECK(b.units.service(b.units.mc_pending(0)) == kGpuMcIntrLtc);
  CHECK(b.units.ltc_causes() == (ltc_cause::kEvictedCb | ltc_cause::kIdleErrorIq | ltc_cause::kEccDedError));
  CHECK(b.units.mc_pending(0) == 0);
  CHECK(b.no_violations());
}

void test_l2() {
  Board b(Chip::Gm20b);
  CHECK(b.units.initialize(b.config));
  CHECK(b.units.l2_flush() == E::kEperm && b.units.l2_invalidate() == E::kEperm);
  CHECK(b.units.ltc_init() == 0);
  b.log.clear();
  CHECK(b.units.l2_flush() == 0 && b.units.l2_invalidate() == 0);
  CHECK(b.log.in_order({u(0x70010, 1), r(0x70010), u(0x70004, 1), r(0x70004)}));
  CHECK(b.model.l2_ops == 2 && b.no_violations());
  b.model.l2_stuck = true;
  const uint64_t before = b.time.now_us();
  CHECK(b.units.l2_flush() == E::kEtimedout && b.time.now_us() - before >= 2'000'000);
}

void test_zbc(Chip chip) {
  Board b(chip);
  CHECK(b.units.initialize(b.config));
  const uint32_t color[4] = {0x11, 0x22, 0x33, 0x44};
  CHECK(b.units.zbc_color(1, color) == E::kEperm);
  CHECK(b.units.ltc_init() == 0);
  const uint32_t index_reg = chip == Chip::Gk20a ? 0x17ea44 : 0x17e338;
  b.model.set(index_reg, 0xabc0);   // bits above the index stay
  CHECK(b.units.zbc_color(5, color) == 0);
  CHECK(b.model.get(index_reg) == 0xabc5);
  for (uint32_t w = 0; w < 4; ++w) CHECK(b.model.zbc_color(5, w) == color[w]);
  CHECK(b.units.zbc_depth(7, 0x3f800000) == 0 && b.model.zbc_depth(7) == 0x3f800000 && b.model.get(index_reg) == 0xabc7);
  CHECK(b.units.zbc_color(16, color) == E::kEinval && b.units.zbc_depth(16, 0) == E::kEinval);
  CHECK(b.units.zbc_color(1, ArrayView<const uint32_t>(color, 3)) == E::kEinval);
  if (chip == Chip::Gp10b) {
    CHECK(b.units.zbc_stencil(3, 0x80) == 0 && b.model.zbc_stencil(3) == 0x80);
    CHECK(b.units.zbc_stencil(16, 0) == E::kEinval);
  } else {
    CHECK(b.units.zbc_stencil(3, 0x80) == E::kEnodev);
  }
}

void test_init_order() {
  Board b(Chip::Gp10b, 0x12);
  CHECK(b.units.initialize(b.config));
  CHECK(b.units.init() == 0);
  CHECK(b.log.in_order({u(0x200, 0xffffffff), u(0x1200a8, 0), u(0x12004c, 4), r(0x12006c), u(0x160000, 0x12 << 2)}));
  Board c(Chip::Gk20a);
  CHECK(c.units.initialize(c.config));
  c.model.ack_stuck = true;
  CHECK(c.units.init() == E::kEtimedout && c.units.ltc_count() == 0);
}

}  // namespace

int main() {
  test_initialize();
  test_mc_maxwell(Chip::Gk20a);
  test_mc_maxwell(Chip::Gm20b);
  test_mc_pascal();
  test_privring_init_gk20a(Chip::Gk20a);
  test_privring_init_gk20a(Chip::Gm20b);
  test_privring_init_gp10b();
  test_privring_interrupt(Chip::Gk20a);
  test_privring_interrupt(Chip::Gm20b);
  test_privring_interrupt(Chip::Gp10b);
  test_privring_error_log();
  test_ltc_gk20a();
  test_ltc_gm20b();
  test_ltc_gp10b();
  test_ltc_interrupt(Chip::Gk20a);
  test_ltc_interrupt(Chip::Gm20b);
  test_ltc_interrupt(Chip::Gp10b);
  test_l2();
  test_zbc(Chip::Gk20a);
  test_zbc(Chip::Gm20b);
  test_zbc(Chip::Gp10b);
  test_init_order();
  if (g_failed) {
    printf("NvTegraGpuUnitsTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvTegraGpuUnitsTest: all passed\n");
  return 0;
}
