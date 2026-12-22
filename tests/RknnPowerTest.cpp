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

// The RK3588's NPU clocks, resets and power domains (Rknn/Rk3588Power) against register models of the CRU, the PMU and the QoS blocks: the exact writes
// of a power-on and a power-off, the counts, every poll that can run out, and threads.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeFirmwareCall.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "FakeRk3588Pmu.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/Rk3588Power.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::rknn;
using namespace drivertest;
using driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Domain = Rk3588NpuPower::Domain;
using Gate = Rk3588NpuPower::Gate;
using W = RegisterModel::Write;

using Pmu = FakeRk3588Pmu;   // tests/FakeRk3588Pmu.hpp

struct Rig {
  EventLog log;
  FakeDriverTime time{&log};
  RegisterModel cru{"cru", 0x1000, &log};
  Pmu pmu{&log};
  RegisterModel qos[5] = {{"qos-npu1", 0x20, &log}, {"qos-npu2", 0x20, &log}, {"qos-npu0-write", 0x20, &log}, {"qos-npu0-read", 0x20, &log}, {"qos-npu-mcu", 0x20, &log}};
  FakeFirmwareCall firmware{&log};
  FakeResourceControl upstream{log};
  driver::PlatformDevice core[3];
  driver::PlatformDevice stranger;
  Rk3588NpuPower::Registers registers{cru, pmu.model, {&qos[0], &qos[1], &qos[2], &qos[3], &qos[4]}};

  Rig() {
    static const char* const kNames[3] = {"npu@fdab0000", "npu@fdac0000", "npu@fdad0000"};
    for (uint32_t i = 0; i < 3; ++i) {
      core[i] = FakePlatformBus::make(kNames[i], "rockchip,rk3588-rknn-core");
      core[i].compatible_index = i;
      FakePlatformBus::add_reference(core[i], driver::PlatformReferenceKind::Supply, "domain", 7);
    }
    stranger = FakePlatformBus::make("npu@0", "rockchip,rk3588-rknn-core");
    stranger.compatible_index = 3;
  }
  // Every CRU and PMU write must change only bits its mask names, and name at least one.
  void check_masks() {
    for (const W& w : cru.writes()) CHECK((w.value >> 16) != 0 && ((w.value & 0xFFFF) & ~(w.value >> 16)) == 0);
    for (const W& w : pmu.model.writes()) CHECK((w.value >> 16) != 0 && ((w.value & 0xFFFF) & ~(w.value >> 16)) == 0);
    CHECK(cru.violations().empty() && pmu.model.violations().empty());
    for (RegisterModel& q : qos) CHECK(q.violations().empty());
  }
  bool nothing_held(Rk3588NpuPower& power) {
    bool none = true;
    for (uint32_t d = 0; d < 4; ++d) none &= power.domain_holders(static_cast<Domain>(d)) == 0;
    for (uint32_t g = 0; g < static_cast<uint32_t>(Gate::Count); ++g) none &= power.gate_holders(static_cast<Gate>(g)) == 0;
    return none;
  }
  void clear_logs() {
    log.clear();
    cru.clear_log();
    pmu.model.clear_log();
    for (RegisterModel& q : qos) q.clear_log();
  }
};

void test_ranges() {
  const ArrayView<const Rk3588NpuPower::Range> ranges = Rk3588NpuPower::ranges();
  CHECK(ranges.size() == 7);
  CHECK(std::string(ranges[0].name) == "cru" && ranges[0].base == 0xFD7C0000 && ranges[0].bytes >= 0xA7C);
  CHECK(std::string(ranges[1].name) == "pmu" && ranges[1].base == 0xFD8D8000 && ranges[1].bytes == 0x400);
  const uint64_t qos[5] = {0xFDF70000, 0xFDF71000, 0xFDF72000, 0xFDF72200, 0xFDF72400};
  for (uint32_t i = 0; i < 5; ++i) CHECK(ranges[2 + i].base == qos[i] && ranges[2 + i].bytes == 0x20);
  CHECK(rk3588::cru_clksel(73) == 0x424 && rk3588::cru_clksel(74) == 0x428);
}

void test_power_sequences() {
  Rig rig;
  Rk3588NpuPower power(rig.registers, rig.time, &rig.firmware, &rig.upstream);
  CHECK(!power.domain_is_on(Domain::Npu) && !power.domain_is_on(Domain::NpuTop) && !power.domain_is_on(Domain::Npu1) && !power.domain_is_on(Domain::Npu2));
  CHECK(power.power_on(rig.stranger, "") == ResourceStatus::NotFound && power.power_on(rig.core[0], "other") == ResourceStatus::NotFound);
  CHECK(power.power_off(rig.core[0], "") == ResourceStatus::Failed);   // never switched on
  CHECK(rig.pmu.model.write_count() == 0 && rig.cru.write_count() == 0);

  // --- Cold power-on of core 0: the NPU domain (rail, power, firmware), then NPUTOP (clocks, power, firmware, bus out of idle, clocks off again).
  CHECK(power.power_on(rig.core[0], "") == ResourceStatus::Ok);
  CHECK(rig.pmu.model.wrote_exactly({{0x14C, 0x00020000}, {0x14C, 0x00080000}, {0x10C, 0x00020000}}));
  CHECK(rig.cru.wrote_exactly({{0x874, 0x00010000}, {0x874, 0x00100000}, {0x874, 0x00020000}, {0x878, 0x00020000},      // HCLK_NPU_ROOT, PCLK_NPU_ROOT, CLK_NPU_DSU0, HCLK_NPU_CM0_ROOT on
                               {0x874, 0x00010001}, {0x874, 0x00100010}, {0x874, 0x00020002}, {0x878, 0x00020002}}));    // and gated again
  CHECK(rig.log.in_order({"supply_enable npu@fdab0000 domain", "pmu w 0x14c 0x20000", "smc 0x82000003 0xff 0x14c 0x2 0x1", "cru w 0x874 0x10000", "cru w 0x878 0x20000",
                          "pmu w 0x14c 0x80000", "smc 0x82000003 0xff 0x14c 0x8 0x1", "pmu w 0x10c 0x20000", "cru w 0x874 0x10001", "cru w 0x878 0x20002"}));
  CHECK(rig.firmware.call_count() == 2 && rig.upstream.supply_count(rig.core[0], "domain") == 1 && !power.rail_assumed());
  CHECK(power.domain_holders(Domain::Npu) == 1 && power.domain_holders(Domain::NpuTop) == 1 && power.domain_holders(Domain::Npu1) == 0);
  CHECK(power.domain_is_on(Domain::Npu) && power.domain_is_on(Domain::NpuTop) && !power.domain_is_on(Domain::Npu1));
  CHECK(power.gate_holders(Gate::HclkNpuRoot) == 0 && power.gate_holders(Gate::HclkNpuCm0Root) == 0);
  for (RegisterModel& q : rig.qos) CHECK(q.write_count() == 0);   // nothing was saved yet: the reset values stand
  CHECK(rig.time.total_delay_us() == 0 && power.timeouts() == 0);

  // --- Core 1: its parents are held; only NPU1 is switched (three clocks, not the MCU's).
  rig.clear_logs();
  CHECK(power.power_on(rig.core[1], "") == ResourceStatus::Ok);
  CHECK(rig.pmu.model.wrote_exactly({{0x14C, 0x00100000}, {0x10C, 0x00040000}}));
  CHECK(rig.cru.wrote_exactly({{0x874, 0x00010000}, {0x874, 0x00100000}, {0x874, 0x00020000}, {0x874, 0x00010001}, {0x874, 0x00100010}, {0x874, 0x00020002}}));
  CHECK(rig.log.in_order({"pmu w 0x14c 0x100000", "smc 0x82000003 0xff 0x14c 0x10 0x1", "pmu w 0x10c 0x40000"}) && rig.firmware.call_count() == 3);
  CHECK(!rig.log.contains("supply_enable npu@fdac0000 domain"));
  CHECK(power.domain_holders(Domain::Npu) == 2 && power.domain_holders(Domain::NpuTop) == 2 && power.domain_holders(Domain::Npu1) == 1);
  // A second hold of core 1 switches nothing.
  rig.clear_logs();
  CHECK(power.power_on(rig.core[1], "") == ResourceStatus::Ok && rig.pmu.model.write_count() == 0 && rig.cru.write_count() == 0);
  CHECK(power.domain_holders(Domain::Npu1) == 2 && power.power_off(rig.core[1], "") == ResourceStatus::Ok && rig.pmu.model.write_count() == 0);

  // --- Power-off of core 1: NPU1 only. Clocks, QoS saved, bus idled, power off, firmware told, clocks off.
  rig.qos[0].poke(0x08, 0x101);
  rig.qos[0].poke(0x0C, 0x202);
  rig.qos[0].poke(0x10, 0x303);
  rig.qos[0].poke(0x14, 0x404);
  rig.qos[0].poke(0x18, 0x505);
  rig.clear_logs();
  CHECK(power.power_off(rig.core[1], "") == ResourceStatus::Ok);
  CHECK(rig.pmu.model.wrote_exactly({{0x10C, 0x00040004}, {0x14C, 0x00100010}}));
  CHECK(rig.log.in_order({"cru w 0x874 0x10000", "qos-npu1 r 0x8 0x101", "qos-npu1 r 0x18 0x505", "pmu w 0x10c 0x40004", "pmu w 0x14c 0x100010",
                          "smc 0x82000003 0xff 0x14c 0x10 0x0", "cru w 0x874 0x20002"}));
  CHECK(rig.qos[0].write_count() == 0 && rig.qos[1].read_count(0x08) == 0 && rig.qos[2].read_count(0x08) == 0);
  CHECK(!power.domain_is_on(Domain::Npu1) && power.domain_is_on(Domain::NpuTop) && power.domain_holders(Domain::NpuTop) == 1 && power.domain_holders(Domain::Npu1) == 0);
  CHECK(power.power_off(rig.core[1], "") == ResourceStatus::Failed);   // not held any more
  // On again: the QoS registers (lost with the power) are written back after the bus leaves idle, before the clocks go.
  for (uint32_t r = 0x08; r <= 0x18; r += 4) rig.qos[0].poke(r, 0);
  rig.clear_logs();
  CHECK(power.power_on(rig.core[1], "") == ResourceStatus::Ok);
  CHECK(rig.qos[0].wrote_exactly({{0x08, 0x101}, {0x0C, 0x202}, {0x10, 0x303}, {0x14, 0x404}, {0x18, 0x505}}));
  CHECK(rig.log.in_order({"pmu w 0x10c 0x40000", "qos-npu1 w 0x8 0x101", "qos-npu1 w 0x18 0x505", "cru w 0x874 0x10001"}));
  CHECK(power.power_off(rig.core[1], "") == ResourceStatus::Ok);

  // --- Power-off of core 0: NPUTOP (its three QoS blocks saved), then NPU, then the rail.
  rig.qos[2].poke(0x08, 0xA1);
  rig.qos[3].poke(0x10, 0xB2);
  rig.qos[4].poke(0x18, 0xC3);
  rig.clear_logs();
  CHECK(power.power_off(rig.core[0], "") == ResourceStatus::Ok);
  CHECK(rig.pmu.model.wrote_exactly({{0x10C, 0x00020002}, {0x14C, 0x00080008}, {0x14C, 0x00020002}}));
  CHECK(rig.log.in_order({"cru w 0x878 0x20000", "qos-npu0-write r 0x8 0xa1", "qos-npu0-read r 0x10 0xb2", "qos-npu-mcu r 0x18 0xc3", "pmu w 0x10c 0x20002", "pmu w 0x14c 0x80008",
                          "smc 0x82000003 0xff 0x14c 0x8 0x0", "cru w 0x878 0x20002", "pmu w 0x14c 0x20002", "smc 0x82000003 0xff 0x14c 0x2 0x0",
                          "supply_disable npu@fdab0000 domain"}));
  CHECK(rig.pmu.all_off() && rig.nothing_held(power) && rig.upstream.all_off() && rig.upstream.unbalanced == 0);
  // And on again: three blocks restored.
  rig.clear_logs();
  CHECK(power.power_on(rig.core[0], "") == ResourceStatus::Ok);
  CHECK(rig.qos[2].writes_to(0x08) == std::vector<uint64_t>{0xA1} && rig.qos[3].writes_to(0x10) == std::vector<uint64_t>{0xB2} && rig.qos[4].writes_to(0x18) == std::vector<uint64_t>{0xC3});
  CHECK(rig.qos[2].write_count() == 5 && rig.qos[0].write_count() == 0);

  // --- A child that reads on although nobody holds it (here: switched on behind the driver's back) keeps its parents on.
  rig.pmu.model.write32(0x14C, 0x00200000);   // NPU2 on
  rig.clear_logs();
  CHECK(power.power_off(rig.core[0], "") == ResourceStatus::Ok && rig.pmu.model.write_count() == 0);
  CHECK(power.domain_is_on(Domain::NpuTop) && power.domain_is_on(Domain::Npu) && rig.nothing_held(power));
  CHECK(rig.upstream.supply_count(rig.core[0], "domain") == 1);   // the rail stays with the domain
  // Core 2 takes it as it is (reads on: no sequence), and its power-off then takes everything down, rail included, once.
  CHECK(power.power_on(rig.core[2], "") == ResourceStatus::Ok && rig.pmu.model.write_count() == 0 && rig.upstream.supply_count(rig.core[0], "domain") == 1);
  CHECK(!rig.log.contains("supply_enable npu@fdad0000 domain"));
  CHECK(power.power_off(rig.core[2], "") == ResourceStatus::Ok);
  CHECK(rig.pmu.model.wrote_exactly({{0x10C, 0x00080008}, {0x14C, 0x00200020}, {0x10C, 0x00020002}, {0x14C, 0x00080008}, {0x14C, 0x00020002}}));
  CHECK(rig.pmu.all_off());
  CHECK(rig.nothing_held(power));
  CHECK(rig.upstream.all_off());
  CHECK(rig.upstream.unbalanced == 0);
  rig.check_masks();
}

// The memory of a domain was left on while the domain was off: the power-on cycles it.
void test_memory_cycle() {
  Rig rig;
  Rk3588NpuPower power(rig.registers, rig.time, &rig.firmware, nullptr);
  rig.pmu.retain_memory = true;
  CHECK(power.power_on(rig.core[0], "") == ResourceStatus::Ok && power.power_off(rig.core[0], "") == ResourceStatus::Ok);
  CHECK(power.rail_assumed());   // no upstream: the rail is the firmware's
  rig.clear_logs();
  CHECK(power.power_on(rig.core[0], "") == ResourceStatus::Ok);
  CHECK(rig.pmu.model.wrote_exactly({{0x14C, 0x00020000}, {0x14C, 0x00080000}, {0x1A0, 0x00080008}, {0x1A0, 0x00080000}, {0x10C, 0x00020000}}));
  CHECK(rig.log.in_order({"pmu w 0x14c 0x80000", "delay 20", "pmu w 0x1a0 0x80008", "pmu w 0x1a0 0x80000", "smc 0x82000003 0xff 0x14c 0x8 0x1"}));
  CHECK(rig.time.total_delay_us() == 20);
  CHECK(power.power_off(rig.core[0], "") == ResourceStatus::Ok);
  rig.check_masks();
}

// Each poll of the sequence runs out in turn.
void test_timeouts() {
  struct Case {
    const char* what;
    void (*arrange)(Pmu&);
    uint32_t core;
    bool on_path;   // the failure is in power_on (else in power_off)
  };
  const Case cases[] = {
      {"NPU never reads on", [](Pmu& p) { p.never_on = 0x02; }, 0, true},
      {"NPUTOP never reads on", [](Pmu& p) { p.never_on = 0x08; }, 0, true},
      {"NPU1 never reads on", [](Pmu& p) { p.never_on = 0x10; }, 1, true},
      {"NPU2 chain never reports", [](Pmu& p) { p.chain_stuck = 0x20; p.memory_off &= ~0x20u; p.shown_memory_off &= ~0x20u; p.show(); }, 2, true},
      {"NPUTOP memory never goes off", [](Pmu& p) { p.memory_never_off = 0x08; p.memory_off &= ~0x08u; p.shown_memory_off &= ~0x08u; p.show(); }, 0, true},
      {"NPU1 memory never comes back", [](Pmu& p) { p.memory_never_on = 0x10; p.memory_off &= ~0x10u; p.shown_memory_off &= ~0x10u; p.show(); }, 1, true},
      {"NPUTOP idle acknowledge stays", [](Pmu& p) { p.acknowledge_stuck = 0x02; }, 0, true},
      {"NPU2 idle status stays", [](Pmu& p) { p.idle_stuck = 0x08; }, 2, true},
      {"NPU1 does not idle", [](Pmu& p) { p.acknowledge_stuck = 0x04; }, 1, false},
      {"NPUTOP idle status does not come", [](Pmu& p) { p.idle_stuck = 0x02; }, 0, false},
      {"NPU2 never reads off", [](Pmu& p) { p.never_off = 0x20; }, 2, false},
      {"NPU never reads off", [](Pmu& p) { p.never_off = 0x02; }, 0, false},
  };
  for (const Case& c : cases) {
    Rig rig;
    Rk3588NpuPower power(rig.registers, rig.time, &rig.firmware, &rig.upstream);
    const driver::PlatformDevice& device = rig.core[c.core];
    bool failed_as_wanted = false;
    if (c.on_path) {
      c.arrange(rig.pmu);
      const uint64_t before = rig.time.now_us();
      failed_as_wanted = power.power_on(device, "") == ResourceStatus::Timeout;
      CHECK(rig.time.now_us() - before >= 10'000 && rig.time.now_us() - before < 60'000);   // the 10 ms of the poll (and of the rollback's polls)
      // Everything this call switched on is off again and nothing is held.
      rig.pmu.clear_switches();
      CHECK(rig.pmu.all_off());
      CHECK(rig.upstream.all_off() && rig.upstream.unbalanced == 0);
      CHECK(power.power_off(device, "") == ResourceStatus::Failed);
    } else {
      CHECK(power.power_on(device, "") == ResourceStatus::Ok);
      c.arrange(rig.pmu);
      failed_as_wanted = power.power_off(device, "") == ResourceStatus::Timeout;
      // The domain that would not go stays on and usable (bus not idled), with nothing above it switched off; the hold is given up all the same.
      const uint32_t stuck_bit = c.core == 0 ? (std::string(c.what).find("NPUTOP") != std::string::npos ? 0x08u : 0x02u) : (c.core == 1 ? 0x10u : 0x20u);
      CHECK((rig.pmu.off & stuck_bit) == 0 && (rig.pmu.off & 0x02) == 0);
      if (stuck_bit != 0x02) CHECK((rig.pmu.off & 0x08) == 0 && (rig.pmu.idle & (stuck_bit >> 2)) == 0);
      CHECK(power.power_off(device, "") == ResourceStatus::Failed);
      // The next user finds it on, and its power-off, with the PMU behaving, takes it all down.
      rig.pmu.clear_switches();
      CHECK(power.power_on(device, "") == ResourceStatus::Ok && power.power_off(device, "") == ResourceStatus::Ok);
      CHECK(rig.pmu.all_off() && rig.upstream.all_off() && rig.upstream.unbalanced == 0);
    }
    if (!failed_as_wanted) printf("FAILED case: %s\n", c.what), ++g_failed;
    CHECK(power.timeouts() >= 1);
    CHECK(rig.nothing_held(power));
    // And it works afterwards.
    CHECK(power.power_on(device, "") == ResourceStatus::Ok && power.power_off(device, "") == ResourceStatus::Ok && rig.pmu.all_off());
    CHECK(rig.nothing_held(power) && rig.upstream.all_off() && rig.upstream.unbalanced == 0);
    rig.check_masks();
  }

  // Step 8 in detail: the bus of NPUTOP does not leave idle. The domain is idled and switched off again, the firmware told, the clocks dropped, the
  // NPU domain (switched on by this call) switched off too, the rail given back.
  Rig rig;
  Rk3588NpuPower power(rig.registers, rig.time, &rig.firmware, &rig.upstream);
  rig.pmu.acknowledge_stuck = 0x02;
  CHECK(power.power_on(rig.core[0], "") == ResourceStatus::Timeout);
  CHECK(rig.pmu.model.wrote_exactly({{0x14C, 0x00020000}, {0x14C, 0x00080000}, {0x10C, 0x00020000}, {0x10C, 0x00020002}, {0x14C, 0x00080008}, {0x14C, 0x00020002}}));
  CHECK(rig.log.in_order({"smc 0x82000003 0xff 0x14c 0x8 0x1", "pmu w 0x10c 0x20000", "pmu w 0x10c 0x20002", "pmu w 0x14c 0x80008", "smc 0x82000003 0xff 0x14c 0x8 0x0",
                          "cru w 0x878 0x20002", "pmu w 0x14c 0x20002", "smc 0x82000003 0xff 0x14c 0x2 0x0", "supply_disable npu@fdab0000 domain"}));
  CHECK(rig.nothing_held(power) && rig.upstream.all_off());
}

void test_rail_and_firmware() {
  // The regulator refuses: nothing is switched.
  {
    Rig rig;
    Rk3588NpuPower power(rig.registers, rig.time, &rig.firmware, &rig.upstream);
    rig.upstream.fail("supply_enable", "domain", ResourceStatus::Failed);
    CHECK(power.power_on(rig.core[0], "") == ResourceStatus::Failed && rig.pmu.model.write_count() == 0 && rig.cru.write_count() == 0 && rig.nothing_held(power));
    rig.upstream.fail("supply_enable", "domain", ResourceStatus::Timeout);
    CHECK(power.power_on(rig.core[1], "") == ResourceStatus::Timeout && rig.pmu.model.write_count() == 0 && !power.rail_assumed());
    CHECK(power.power_on(rig.core[1], "") == ResourceStatus::Ok);
    rig.upstream.fail("supply_disable", "domain", ResourceStatus::Failed);
    CHECK(power.power_off(rig.core[1], "") == ResourceStatus::Failed && rig.pmu.all_off() && rig.nothing_held(power));   // the domains are off; the regulator's answer is passed on
  }
  // An upstream that does not know the supply (the board's regulator has no driver): the rail is assumed.
  {
    Rig rig;
    rig.core[0].reference_count = 0;
    Rk3588NpuPower power(rig.registers, rig.time, &rig.firmware, &rig.upstream);
    CHECK(!power.rail_assumed() && power.power_on(rig.core[0], "") == ResourceStatus::Ok && power.rail_assumed());
    CHECK(power.power_off(rig.core[0], "") == ResourceStatus::Ok && !rig.log.contains("supply_disable npu@fdab0000 domain") && rig.upstream.unbalanced == 0);
    // Supplies are passed through as they are.
    CHECK(power.supply_enable(rig.core[0], "npu") == ResourceStatus::NotFound && rig.log.contains("supply_enable npu@fdab0000 npu"));
    CHECK(power.supply_set_voltage(rig.core[1], "domain", 550000, 950000) == ResourceStatus::Ok && rig.upstream.microvolts(rig.core[1], "domain") == 550000);
    CHECK(power.supply_enable(rig.core[1], "domain") == ResourceStatus::Ok && power.supply_disable(rig.core[1], "domain") == ResourceStatus::Ok);
  }
  // No firmware conduit, and a conduit that is not available: no calls, the sequence is the same.
  for (int variant = 0; variant < 2; ++variant) {
    Rig rig;
    rig.firmware.is_available = false;
    Rk3588NpuPower power(rig.registers, rig.time, variant ? &rig.firmware : nullptr, nullptr);
    CHECK(power.power_on(rig.core[2], "") == ResourceStatus::Ok);
    CHECK(rig.pmu.model.wrote_exactly({{0x14C, 0x00020000}, {0x14C, 0x00080000}, {0x10C, 0x00020000}, {0x14C, 0x00200000}, {0x10C, 0x00080000}}));
    CHECK(power.power_off(rig.core[2], "") == ResourceStatus::Ok && rig.firmware.call_count() == 0 && rig.pmu.all_off());
    CHECK(power.supply_enable(rig.core[0], "domain") == ResourceStatus::Unsupported && power.supply_disable(rig.core[0], "domain") == ResourceStatus::Unsupported &&
          power.supply_set_voltage(rig.core[0], "domain", 1, 2) == ResourceStatus::Unsupported);
    CHECK(power.set_bandwidth(rig.core[0], "", 1, 2) == ResourceStatus::Unsupported && power.set_operating_point(rig.core[0], 200'000'000, 800'000) == ResourceStatus::Unsupported);
  }
  // The firmware's answer does not change the outcome (the PMU has switched already).
  {
    Rig rig;
    rig.firmware.result = 0xFFFFFFFF;
    Rk3588NpuPower power(rig.registers, rig.time, &rig.firmware, nullptr);
    CHECK(power.power_on(rig.core[0], "") == ResourceStatus::Ok && power.power_off(rig.core[0], "") == ResourceStatus::Ok && rig.firmware.call_count() == 4);
  }
  // Domains the firmware left on are taken as they are: no power write, no firmware call.
  {
    Rig rig;
    rig.pmu.model.write32(0x14C, 0x003A0000);
    rig.pmu.model.write32(0x10C, 0x000E0000);
    rig.clear_logs();
    Rk3588NpuPower power(rig.registers, rig.time, &rig.firmware, nullptr);
    CHECK(power.power_on(rig.core[1], "") == ResourceStatus::Ok && rig.pmu.model.write_count() == 0 && rig.cru.write_count() == 0 && rig.firmware.call_count() == 0);
    // Its power-off switches NPU1 off; NPUTOP stays, because NPU2 (the firmware's) is on.
    CHECK(power.power_off(rig.core[1], "") == ResourceStatus::Ok);
    CHECK(rig.pmu.model.wrote_exactly({{0x10C, 0x00040004}, {0x14C, 0x00100010}}));
    rig.check_masks();
  }
  // A QoS block that could not be mapped is left alone.
  {
    Rig rig;
    Rk3588NpuPower::Registers partial{rig.cru, rig.pmu.model, {nullptr, nullptr, &rig.qos[2], nullptr, nullptr}};
    Rk3588NpuPower power(partial, rig.time, nullptr, nullptr);
    CHECK(power.power_on(rig.core[1], "") == ResourceStatus::Ok && power.power_off(rig.core[1], "") == ResourceStatus::Ok && rig.pmu.all_off());
    CHECK(rig.qos[2].read_count(0x08) == 1 && rig.qos[0].read_count(0x08) == 0 && rig.qos[3].read_count(0x08) == 0);
  }
}

void test_clocks_and_resets() {
  Rig rig;
  Rk3588NpuPower power(rig.registers, rig.time, &rig.firmware, &rig.upstream);
  // aclk holds CLK_NPU_DSU0 and the core's gate; hclk holds HCLK_NPU_ROOT and the core's gate; pclk is PCLK_NPU_ROOT.
  CHECK(power.clock_enable(rig.core[0], "aclk") == ResourceStatus::Ok && rig.cru.wrote_exactly({{0x874, 0x00020000}, {0x878, 0x00400000}}));
  rig.cru.clear_log();
  CHECK(power.clock_enable(rig.core[0], "hclk") == ResourceStatus::Ok && rig.cru.wrote_exactly({{0x874, 0x00010000}, {0x878, 0x01000000}}));
  rig.cru.clear_log();
  CHECK(power.clock_enable(rig.core[0], "pclk") == ResourceStatus::Ok && rig.cru.wrote_exactly({{0x874, 0x00100000}}));
  rig.cru.clear_log();
  CHECK(power.clock_enable(rig.core[0], "npu") == ResourceStatus::Unsupported && power.clock_disable(rig.core[0], "npu") == ResourceStatus::Unsupported && rig.cru.write_count() == 0);
  // Core 1 and core 2: the parents are open already.
  CHECK(power.clock_enable(rig.core[1], "aclk") == ResourceStatus::Ok && power.clock_enable(rig.core[1], "hclk") == ResourceStatus::Ok && power.clock_enable(rig.core[1], "pclk") == ResourceStatus::Ok);
  CHECK(rig.cru.wrote_exactly({{0x86C, 0x00010000}, {0x86C, 0x00040000}}));
  rig.cru.clear_log();
  CHECK(power.clock_enable(rig.core[2], "aclk") == ResourceStatus::Ok && power.clock_enable(rig.core[2], "hclk") == ResourceStatus::Ok);
  CHECK(rig.cru.wrote_exactly({{0x870, 0x00010000}, {0x870, 0x00040000}}));
  CHECK(power.gate_holders(Gate::ClkNpuDsu0) == 3 && power.gate_holders(Gate::HclkNpuRoot) == 3 && power.gate_holders(Gate::PclkNpuRoot) == 2 && power.gate_holders(Gate::AclkNpu1) == 1);
  // A power sequence beside running clocks does not gate what they hold.
  rig.cru.clear_log();
  CHECK(power.power_on(rig.core[0], "") == ResourceStatus::Ok);
  CHECK(rig.cru.wrote_exactly({{0x878, 0x00020000}, {0x878, 0x00020002}}));   // only the MCU root, which nobody else holds
  CHECK(power.power_off(rig.core[0], "") == ResourceStatus::Ok);
  // Disables: the core's gate closes; a parent only with its last user.
  rig.cru.clear_log();
  CHECK(power.clock_disable(rig.core[2], "aclk") == ResourceStatus::Ok && power.clock_disable(rig.core[2], "hclk") == ResourceStatus::Ok);
  CHECK(rig.cru.wrote_exactly({{0x870, 0x00010001}, {0x870, 0x00040004}}));
  rig.cru.clear_log();
  CHECK(power.clock_disable(rig.core[2], "aclk") == ResourceStatus::Failed && power.clock_disable(rig.core[2], "pclk") == ResourceStatus::Ok && rig.cru.write_count() == 0);
  CHECK(power.gate_holders(Gate::ClkNpuDsu0) == 2 && power.gate_holders(Gate::PclkNpuRoot) == 1);   // the refused disable took nothing
  CHECK(power.clock_disable(rig.core[1], "aclk") == ResourceStatus::Ok && power.clock_disable(rig.core[1], "hclk") == ResourceStatus::Ok && power.clock_disable(rig.core[1], "pclk") == ResourceStatus::Ok);
  CHECK(rig.cru.wrote_exactly({{0x86C, 0x00010001}, {0x86C, 0x00040004}, {0x874, 0x00100010}}));
  rig.cru.clear_log();
  CHECK(power.clock_disable(rig.core[0], "pclk") == ResourceStatus::Failed);
  CHECK(power.clock_disable(rig.core[0], "hclk") == ResourceStatus::Ok && power.clock_disable(rig.core[0], "aclk") == ResourceStatus::Ok);
  CHECK(rig.cru.wrote_exactly({{0x878, 0x01000100}, {0x874, 0x00010001}, {0x878, 0x00400040}, {0x874, 0x00020002}}));   // the core's gate, then its parent
  CHECK(rig.nothing_held(power));
  CHECK(power.clock_enable(rig.core[0], "bus") == ResourceStatus::NotFound && power.clock_disable(rig.core[0], "") == ResourceStatus::NotFound && power.clock_enable(rig.stranger, "aclk") == ResourceStatus::NotFound &&
        power.clock_disable(rig.stranger, "aclk") == ResourceStatus::NotFound);
  CHECK(power.clock_set_rate(rig.core[0], "aclk", 1) == ResourceStatus::Unsupported && power.clock_set_rate(rig.core[0], "npu", 200'000'000) == ResourceStatus::Unsupported &&
        power.clock_set_rate(rig.core[0], "x", 1) == ResourceStatus::NotFound && power.clock_set_rate(rig.stranger, "aclk", 1) == ResourceStatus::NotFound);

  // Rates: the root muxes.
  rig.cru.poke(0x424, 0xFFFC | 0);
  rig.cru.poke(0x428, 0xFFF9 | (0 << 1));
  CHECK(power.clock_rate(rig.core[0], "hclk") == 200'000'000 && power.clock_rate(rig.core[1], "pclk") == 100'000'000);
  rig.cru.poke(0x424, 1);
  rig.cru.poke(0x428, 1 << 1);
  CHECK(power.clock_rate(rig.core[0], "hclk") == 100'000'000 && power.clock_rate(rig.core[1], "pclk") == 50'000'000);
  rig.cru.poke(0x424, 2);
  rig.cru.poke(0x428, 2 << 1);
  CHECK(power.clock_rate(rig.core[2], "hclk") == 50'000'000 && power.clock_rate(rig.core[2], "pclk") == 24'000'000);
  rig.cru.poke(0x424, 3);
  rig.cru.poke(0x428, 3 << 1);
  CHECK(power.clock_rate(rig.core[2], "hclk") == 24'000'000 && power.clock_rate(rig.core[2], "pclk") == 0);
  CHECK(power.clock_rate(rig.core[0], "aclk") == 0 && power.clock_rate(rig.core[0], "npu") == 0 && power.clock_rate(rig.core[0], "x") == 0 && power.clock_rate(rig.stranger, "hclk") == 0);

  // Resets.
  rig.cru.clear_log();
  CHECK(power.reset_assert(rig.core[0], "srst_a") == ResourceStatus::Ok && power.reset_assert(rig.core[0], "srst_h") == ResourceStatus::Ok);
  CHECK(power.reset_release(rig.core[0], "srst_a") == ResourceStatus::Ok && power.reset_release(rig.core[0], "srst_h") == ResourceStatus::Ok);
  CHECK(rig.cru.wrote_exactly({{0xA78, 0x00400040}, {0xA78, 0x01000100}, {0xA78, 0x00400000}, {0xA78, 0x01000000}}));
  rig.cru.clear_log();
  CHECK(power.reset_assert(rig.core[1], "srst_a") == ResourceStatus::Ok && power.reset_assert(rig.core[1], "srst_h") == ResourceStatus::Ok && power.reset_release(rig.core[1], "srst_h") == ResourceStatus::Ok);
  CHECK(power.reset_assert(rig.core[2], "srst_h") == ResourceStatus::Ok && power.reset_release(rig.core[2], "srst_a") == ResourceStatus::Ok);
  CHECK(rig.cru.wrote_exactly({{0xA6C, 0x00010001}, {0xA6C, 0x00040004}, {0xA6C, 0x00040000}, {0xA70, 0x00040004}, {0xA70, 0x00010000}}));
  CHECK(power.reset_assert(rig.core[0], "srst_p") == ResourceStatus::NotFound && power.reset_release(rig.core[0], "") == ResourceStatus::NotFound && power.reset_assert(rig.stranger, "srst_a") == ResourceStatus::NotFound &&
        power.reset_release(rig.stranger, "srst_a") == ResourceStatus::NotFound);
  CHECK(power.domain_holders(Domain::Count) == 0 && power.gate_holders(Gate::Count) == 0 && !power.domain_is_on(Domain::Count));
  rig.check_masks();
}

// Three cores brought up and down at the same time.
void test_threads() {
  Rig rig;
  Rk3588NpuPower power(rig.registers, rig.time, &rig.firmware, nullptr);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 6; ++t) {
    threads.emplace_back([&, t] {
      const driver::PlatformDevice& device = rig.core[t % 3];
      for (uint32_t round = 0; round < 200; ++round) {
        CHECK(power.power_on(device, "") == ResourceStatus::Ok);
        CHECK(power.clock_enable(device, "aclk") == ResourceStatus::Ok && power.clock_enable(device, "hclk") == ResourceStatus::Ok && power.clock_enable(device, "pclk") == ResourceStatus::Ok);
        CHECK(power.domain_is_on(t % 3 == 0 ? Domain::NpuTop : t % 3 == 1 ? Domain::Npu1 : Domain::Npu2) && power.domain_is_on(Domain::Npu));
        CHECK(power.reset_assert(device, "srst_a") == ResourceStatus::Ok && power.reset_release(device, "srst_a") == ResourceStatus::Ok);
        CHECK(power.clock_disable(device, "pclk") == ResourceStatus::Ok && power.clock_disable(device, "hclk") == ResourceStatus::Ok && power.clock_disable(device, "aclk") == ResourceStatus::Ok);
        CHECK(power.power_off(device, "") == ResourceStatus::Ok);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(rig.nothing_held(power) && rig.pmu.all_off() && power.timeouts() == 0);
  rig.check_masks();
  // The gates are all closed again: the last write to each gate bit set it.
  uint32_t gated[0x1000 / 4] = {};
  for (const W& w : rig.cru.writes()) {
    if (w.offset < 0x800 || w.offset >= 0xA00) continue;
    gated[w.offset / 4] = (gated[w.offset / 4] & ~static_cast<uint32_t>(w.value >> 16)) | static_cast<uint32_t>(w.value & (w.value >> 16));
  }
  CHECK(gated[0x86C / 4] == 0x5 && gated[0x870 / 4] == 0x5 && gated[0x874 / 4] == 0x13 && gated[0x878 / 4] == 0x142);
}

}  // namespace

int main() {
  test_ranges();
  test_power_sequences();
  test_memory_cycle();
  test_timeouts();
  test_rail_and_firmware();
  test_clocks_and_resets();
  test_threads();
  if (g_failed) {
    printf("RknnPowerTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("RknnPowerTest: all passed\n");
  return 0;
}
