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

// Register-level power steps of the Adreno GMU unit (AdrenoGmu/AdrenoGmuPower, docs/Hardware/Qualcomm/AdrenoGmu.md sections 15.4, 15.5, 15.7
// and 15.10): exact write sequences against register models, every poll timing out, and the per-generation choices.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::RegisterModel;
using Write = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
const ChipInfo& chip(uint32_t id) { return *find_chip(id, {}); }

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  RegisterModel cx{"cx_mem", 0x2000};
  drivertest::FakeDriverTime time;
  AdrenoGmuRegisterMap map;
  const ChipInfo& info;
  PowerControl power;
  World(uint32_t id, PowerControl p, bool with_cx = true) : info(chip(id)), power(p) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, with_cx ? &cx : nullptr};
    if (map.bind(info, power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
  }
  explicit World(uint32_t id) : World(id, chip(id).power) {}
  uint64_t g(uint32_t r) const { return map.gmu_byte(r); }
  static uint64_t p(uint32_t r) { return uint64_t{r} * 4; }
};

void test_idle_level_and_power_config() {
  using namespace reg::gmu;
  CHECK(default_idle_level(chip(0x43051401)) == IdleLevel::Ifpc && default_idle_level(chip(0x43050a01)) == IdleLevel::Active);
  {
    World w(0x43050a01);   // A7xx: only the bus and cache configuration
    power_config(w.map, w.info, IdleLevel::Ifpc);
    CHECK(w.gmu.wrote_exactly({{w.g(kGmuSysBusConfig), 1}, {w.g(kGmuIcacheConfig), 1}, {w.g(kGmuDcacheConfig), 1}}));
  }
  {
    World w(0x06050002);   // A6xx at ACTIVE
    power_config(w.map, w.info, IdleLevel::Active);
    CHECK(w.gmu.wrote_exactly({{w.g(kGmuSysBusConfig), 1}, {w.g(kGmuIcacheConfig), 1}, {w.g(kGmuDcacheConfig), 1},
                               {w.g(kGmuPwrColInterFrameCtrl), 0x9c40400}, {w.g(kGmuRpmhCtrl), 0xf11}}));
  }
  {
    World w(0x06050002);   // SPTP: the SPTP hysteresis and bits 0 and 2
    power_config(w.map, w.info, IdleLevel::Sptp);
    CHECK(w.gmu.wrote_exactly({{w.g(kGmuSysBusConfig), 1}, {w.g(kGmuIcacheConfig), 1}, {w.g(kGmuDcacheConfig), 1},
                               {w.g(kGmuPwrColInterFrameCtrl), 0x9c40400}, {w.g(kGmuPwrColSptpracHyst), 0xa1680},
                               {w.g(kGmuPwrColInterFrameCtrl), 0x9c40405}, {w.g(kGmuRpmhCtrl), 0xf11}}));
  }
  {
    World w(0x06050002);   // IFPC: both hystereses, bits 0, 1 and 2
    w.gmu.poke(w.g(kGmuRpmhCtrl), 0x1000);   // other bits are kept
    power_config(w.map, w.info, IdleLevel::Ifpc);
    CHECK(w.gmu.wrote_exactly({{w.g(kGmuSysBusConfig), 1}, {w.g(kGmuIcacheConfig), 1}, {w.g(kGmuDcacheConfig), 1},
                               {w.g(kGmuPwrColInterFrameCtrl), 0x9c40400}, {w.g(kGmuPwrColInterFrameHyst), 0xa1680},
                               {w.g(kGmuPwrColInterFrameCtrl), 0x9c40403}, {w.g(kGmuPwrColSptpracHyst), 0xa1680},
                               {w.g(kGmuPwrColInterFrameCtrl), 0x9c40407}, {w.g(kGmuRpmhCtrl), 0x1f11}}));
  }
}

void test_legacy_gx_rail() {
  using namespace reg::gmu;
  World w(0x06030001);
  drivertest::FakeAdrenoGmuFirmware firmware(w.gmu, kGmuOffset, drivertest::FakeAdrenoGmuFirmware::Scheme::Legacy);
  AdrenoGmuOob oob;
  oob.bind(w.map, w.time, PowerControl::LegacyGmu);
  CHECK(legacy_gx_rail_on(w.map, oob, 0x00c00102) == OobStatus::Ok);
  CHECK(w.gmu.wrote_in_order({{w.g(kGmuBootSlumberOption), 0}, {w.g(kGmuGxVoteIdx), 0x02}, {w.g(kGmuMxVoteIdx), 0x01},
                              {w.g(kGmuHost2gmuIntrSet), 1u << 22}}));
  CHECK(firmware.held_requests.count(22) == 1);
  firmware.oob_answers = false;
  firmware.held_requests.clear();
  CHECK(legacy_gx_rail_on(w.map, oob, 0) == OobStatus::Timeout);
}

void test_sptprac() {
  using namespace reg::gmu;
  World w(0x06030001);
  const uint64_t status = w.g(kGmuSptpracPwrClkStatusA6xx);
  w.gmu.poke(status, 0x28 | 0x80);
  CHECK(sptprac_enable(w.map, w.time) && w.gmu.wrote_exactly({{w.g(kGmuGxSptpracPowerControl), 0x778000}}));
  CHECK(sptprac_is_on(w.map));
  w.gmu.poke(status, 0x20);   // power on missing
  uint64_t before = w.time.total_delay_us();
  CHECK(!sptprac_enable(w.map, w.time) && w.time.total_delay_us() - before >= 100 && w.time.total_delay_us() - before < 110);
  // Disable: GDSC follows SPTPRAC (bit 11, other bits kept), power off, bit 2.
  w.gmu.poke(w.g(kGpuCcGxGdscr), 0x1);
  w.gmu.poke(status, 0x4);
  const size_t from = w.gmu.writes().size();
  CHECK(sptprac_disable(w.map, w.time));
  CHECK(w.gmu.wrote_exactly({{w.g(kGpuCcGxGdscr), 0x801}, {w.g(kGmuGxSptpracPowerControl), 0x778001}}, from));
  CHECK(!sptprac_is_on(w.map));
  w.gmu.poke(status, 0x10);
  CHECK(!sptprac_is_on(w.map));
  w.gmu.poke(status, 0);
  before = w.time.total_delay_us();
  CHECK(!sptprac_disable(w.map, w.time) && w.time.total_delay_us() - before >= 10'000);
}

void test_gx_on_and_idle() {
  using namespace reg::gmu;
  {
    World w(0x06050002);   // A6xx: bits 6 and 7 of SPTPRAC_PWR_CLK_STATUS
    CHECK(gx_is_on(w.map, w.info, w.power));
    w.gmu.poke(w.g(kGmuSptpracPwrClkStatusA6xx), 0x40);
    CHECK(!gx_is_on(w.map, w.info, w.power));
    w.gmu.poke(w.g(kGmuSptpracPwrClkStatusA6xx), 0x3f);
    CHECK(gx_is_on(w.map, w.info, w.power));
    // RGMU reads the same register, a wrapper chip is always on.
    CHECK(gx_is_on(w.map, w.info, PowerControl::Wrapper));
  }
  {
    World w(0x43050a01);   // A7xx: bits 0 and 1
    w.gmu.poke(w.g(kGmuSptpracPwrClkStatusA7xx), 0x2);
    CHECK(!gx_is_on(w.map, w.info, w.power));
    w.gmu.poke(w.g(kGmuSptpracPwrClkStatusA7xx), 0xc0);
    CHECK(gx_is_on(w.map, w.info, w.power));
  }
  {
    World w(0x44050001);   // A8xx: GMU_PWR_CLK_STATUS
    w.gmu.poke(w.g(kGmuPwrClkStatus), 0x1);
    CHECK(!gx_is_on(w.map, w.info, w.power));
  }
  {
    World w(0x44051401);   // A850 family: CX_MISC bits 3 and 4
    w.gmu.poke(w.g(kGmuPwrClkStatus), 0x3);
    CHECK(gx_is_on(w.map, w.info, w.power));
    w.cx.poke(reg::cx_misc::kCxMiscGfxPwrClkStatus * 4, 0x10);
    CHECK(!gx_is_on(w.map, w.info, w.power));
    World none(0x44051401, PowerControl::Gmu, false);
    CHECK(gx_is_on(none.map, none.info, none.power));
  }
  {
    World w(0x43051401);   // idle checks on an IFPC chip
    w.gmu.poke(w.g(kGpuGmuAoGpuCxBusyStatus), 1u << 30);
    CHECK(gpu_idle(w.map));
    w.gmu.poke(w.g(kGpuGmuAoGpuCxBusyStatus), 1u << 23);
    CHECK(!gpu_idle(w.map));
    const uint64_t state = w.g(kGpuGmuCxGmuRpmhPowerStateA6xx);
    w.gmu.poke(state, 3);
    CHECK(!idle_level_reached(w.map, w.info, w.power, IdleLevel::Ifpc));      // GX off is required too: status 0 means on
    w.gmu.poke(w.g(kGmuSptpracPwrClkStatusA7xx), 0);
    CHECK(!idle_level_reached(w.map, w.info, w.power, IdleLevel::Ifpc));
    w.gmu.poke(w.g(kGmuSptpracPwrClkStatusA7xx), 0x3);
    CHECK(idle_level_reached(w.map, w.info, w.power, IdleLevel::Ifpc));
    CHECK(idle_level_reached(w.map, w.info, w.power, IdleLevel::Sptp));     // SPTP counts as IFPC
    CHECK(!idle_level_reached(w.map, w.info, w.power, IdleLevel::Active));
    w.gmu.poke(state, 0);
    CHECK(idle_level_reached(w.map, w.info, w.power, IdleLevel::Active));
  }
  {
    World w(0x44050001);   // the A8xx RPMH_POWER_STATE offset
    w.gmu.poke(w.g(kGpuGmuCxGmuRpmhPowerStateA8xx), 3);
    w.gmu.poke(w.g(kGmuPwrClkStatus), 3);
    CHECK(idle_level_reached(w.map, w.info, w.power, IdleLevel::Ifpc));
  }
}

void test_clock_gating_list() {
  using namespace reg::gmu;
  World w(0x06030001);
  const ChipInfo& c = w.info;
  CHECK(c.clock_gating != nullptr);
  w.gmu.poke(w.g(kGpuGmuGxSptpracClockControl), 0x3);
  CHECK(set_clock_gating(w.map, c, w.time, true) == ClockGatingResult::Done);
  CHECK(w.gmu.wrote_exactly({{w.g(kGpuGmuAoGmuCgcModeCntl), c.cgc.mode}, {w.g(kGpuGmuAoGmuCgcDelayCntl), c.cgc.delay},
                             {w.g(kGpuGmuAoGmuCgcHystCntl), c.cgc.hyst}, {w.g(kGpuGmuGxSptpracClockControl), 0x2},
                             {w.g(kGpuGmuGxSptpracClockControl), 0x3}}));
  std::vector<Write> list;
  for (const tables::RegisterValue& e : c.clock_gating->entries) list.push_back({World::p(e.offset), e.value});
  list.push_back({World::p(reg::gpu::kRbbmClockCntl), 0x8aa8aa02});
  CHECK(w.gpu.wrote_exactly(list));
  // Already enabled: only the AO registers are written.
  const size_t gpu_writes = w.gpu.writes().size();
  CHECK(set_clock_gating(w.map, c, w.time, true) == ClockGatingResult::Unchanged && w.gpu.writes().size() == gpu_writes);
  // Disabling writes 0 everywhere.
  CHECK(set_clock_gating(w.map, c, w.time, false) == ClockGatingResult::Done);
  for (const tables::RegisterValue& e : c.clock_gating->entries) CHECK(w.gpu.peek(World::p(e.offset)) == 0);
  CHECK(w.gpu.peek(World::p(reg::gpu::kRbbmClockCntl)) == 0 && w.gmu.peek(w.g(kGpuGmuAoGmuCgcModeCntl)) == 0);
  // The generic A618 entry has no list: nothing at all.
  World a618(0x06010800);
  CHECK(set_clock_gating(a618.map, a618.info, a618.time, true) == ClockGatingResult::Skipped);
  CHECK(a618.gmu.writes().empty() && a618.gpu.writes().empty());
  // A7xx with a list: no SP clock toggling. A610 family (wrapper): neither.
  World a740(0x43050a01);
  CHECK(set_clock_gating(a740.map, a740.info, a740.time, true) == ClockGatingResult::Done);
  CHECK(a740.gmu.writes_to(a740.g(kGpuGmuGxSptpracClockControl)).empty());
  World a610(0x06010000, PowerControl::Wrapper);
  CHECK(set_clock_gating(a610.map, a610.info, a610.time, true) == ClockGatingResult::Done);
  CHECK(a610.gpu.peek(World::p(reg::gpu::kRbbmClockCntl)) == 0xaaa8aa82);
  CHECK(a610.map.bad_accesses() == 0);
}

void test_clock_gating_global() {
  using namespace reg::gmu;
  {
    World w(0x43051401);   // A750: KGSL's triple plus WFI_CONFIG, then the global load with the P2S handshake
    const AdrenoGmuRegisterSet& s = w.map.set();
    w.gpu.poke(World::p(s.rbbm_cgc_p2s_status), 1);
    CHECK(set_clock_gating(w.map, w.info, w.time, true) == ClockGatingResult::Done);
    CHECK(w.gmu.wrote_exactly({{w.g(kGpuGmuAoGmuCgcModeCntl), 0x20222}, {w.g(kGpuGmuAoGmuCgcDelayCntl), 0x10111},
                               {w.g(kGpuGmuAoGmuCgcHystCntl), 0x5555}, {w.g(kGmuCxGmuWfiConfig), 3}}));
    CHECK(w.gpu.wrote_exactly({{World::p(s.rbbm_clock_cntl_global), 1}, {World::p(s.rbbm_cgc_global_load_cmd), 1},
                               {World::p(s.rbbm_cgc_p2s_trig_cmd), 1}, {World::p(s.rbbm_clock_cntl_global), 0}}));
    // TXDONE never comes: 10 us, the load is completed anyway.
    w.gpu.poke(World::p(s.rbbm_cgc_p2s_status), 0);
    const uint64_t before = w.time.total_delay_us();
    CHECK(set_clock_gating(w.map, w.info, w.time, true) == ClockGatingResult::Timeout);
    CHECK(w.time.total_delay_us() - before >= 10 && w.gpu.peek(World::p(s.rbbm_clock_cntl_global)) == 0);
    // Disable: global stays 1, load 0, no handshake.
    const size_t from = w.gpu.writes().size();
    CHECK(set_clock_gating(w.map, w.info, w.time, false) == ClockGatingResult::Done);
    CHECK(w.gpu.wrote_exactly({{World::p(s.rbbm_clock_cntl_global), 1}, {World::p(s.rbbm_cgc_global_load_cmd), 0}}, from));
    CHECK(w.gmu.peek(w.g(kGmuCxGmuWfiConfig)) == 0);
  }
  {
    World w(0x44050001);   // A830: RBBM_CGC_0_PC first; disabling clears the GBIF clock-gating mode
    const AdrenoGmuRegisterSet& s = w.map.set();
    w.gpu.poke(World::p(s.rbbm_cgc_p2s_status), 1);
    CHECK(set_clock_gating(w.map, w.info, w.time, true) == ClockGatingResult::Done);
    CHECK(w.gpu.wrote_in_order({{World::p(s.rbbm_cgc_0_pc), 0x702}, {World::p(s.rbbm_clock_cntl_global), 1}}));
    w.gpu.poke(World::p(reg::gpu::kGbifCxConfig), 0x20023000);
    CHECK(set_clock_gating(w.map, w.info, w.time, false) == ClockGatingResult::Done);
    CHECK(w.gpu.peek(World::p(reg::gpu::kGbifCxConfig)) == 0x20003000 && w.gpu.peek(World::p(s.rbbm_cgc_0_pc)) == 0);
    World a840(0x44050a01);   // no RBBM_CGC_0_PC write on the A840
    a840.gpu.poke(World::p(a840.map.set().rbbm_cgc_p2s_status), 1);
    CHECK(set_clock_gating(a840.map, a840.info, a840.time, true) == ClockGatingResult::Done);
    CHECK(a840.gpu.writes_to(World::p(a840.map.set().rbbm_cgc_0_pc)).empty());
  }
}

void test_halt_bus() {
  using namespace reg::gpu;
  {
    World w(0x06030001);   // A630: VBIF
    w.gpu.poke(World::p(kVbifXinHaltCtrl1), 0xf);
    const HaltReport r = halt_bus(w.map, w.info, w.power, w.time, true);
    CHECK(r.result == HaltResult::Ok && w.gpu.wrote_exactly({{World::p(kVbifXinHaltCtrl0), 0xf}, {World::p(kVbifXinHaltCtrl0), 0}}));
    w.gpu.poke(World::p(kVbifXinHaltCtrl1), 0x7);
    const HaltReport t = halt_bus(w.map, w.info, w.power, w.time, true);
    CHECK(t.result == HaltResult::Timeout && t.register_offset == kVbifXinHaltCtrl1 && t.last_value == 0x7);
  }
  {
    World w(0x43050a01);   // GBIF with GX
    const AdrenoGmuRegisterSet& s = w.map.set();
    w.gpu.poke(World::p(s.rbbm_gbif_halt_ack), 1);
    w.gpu.poke(World::p(kGbifHaltAck), 3);
    CHECK(halt_bus(w.map, w.info, w.power, w.time, true).result == HaltResult::Ok);
    CHECK(w.gpu.wrote_exactly({{World::p(s.rbbm_gbif_halt), 1}, {World::p(kGbifHalt), 1}, {World::p(kGbifHalt), 2}, {World::p(kGbifHalt), 0}}));
    const size_t from = w.gpu.writes().size();
    CHECK(halt_bus(w.map, w.info, w.power, w.time, false).result == HaltResult::Ok);
    CHECK(w.gpu.wrote_exactly({{World::p(kGbifHalt), 1}, {World::p(kGbifHalt), 2}, {World::p(kGbifHalt), 0}}, from));
    // Each acknowledgement timing out: 100 ms, the sequence stops there.
    for (int step = 0; step < 3; ++step) {
      World t(0x43050a01);
      if (step > 0) t.gpu.poke(World::p(s.rbbm_gbif_halt_ack), 1);
      if (step > 1) t.gpu.poke(World::p(kGbifHaltAck), 1);
      const HaltReport r = halt_bus(t.map, t.info, t.power, t.time, true);
      CHECK(r.result == HaltResult::Timeout && t.time.total_delay_us() >= kHaltTimeoutUs && t.time.total_delay_us() < kHaltTimeoutUs + 200);
      CHECK(r.register_offset == (step == 0 ? s.rbbm_gbif_halt_ack : kGbifHaltAck));
      CHECK(t.gpu.writes_to(World::p(kGbifHalt)).size() == static_cast<size_t>(step));
    }
  }
  {
    World w(0x44050001);   // A8xx RBBM_GBIF_HALT at 0x0a/0x0b
    w.gpu.poke(World::p(kRbbmGbifHaltAckA8xx), 1);
    w.gpu.poke(World::p(kGbifHaltAck), 3);
    CHECK(halt_bus(w.map, w.info, w.power, w.time, true).result == HaltResult::Ok);
    CHECK(w.gpu.wrote_in_order({{World::p(kRbbmGbifHaltA8xx), 1}}));
  }
  {
    World w(0x06010900, PowerControl::Wrapper);   // A619 holi: the GX VBIF reset first
    w.gpu.poke(World::p(kRbbmVbifGxResetStatus), 0xf0);
    w.gpu.poke(World::p(kGbifHaltAck), 3);
    CHECK(halt_bus(w.map, w.info, w.power, w.time, false).result == HaltResult::Ok);
    CHECK(w.gpu.wrote_exactly({{World::p(kRbbmGpr0Cntl), 0x1e0}, {World::p(kGbifHalt), 1}, {World::p(kGbifHalt), 2}, {World::p(kGbifHalt), 0}}));
    World t(0x06010900, PowerControl::Wrapper);
    t.gpu.poke(World::p(kRbbmVbifGxResetStatus), 0x70);
    CHECK(halt_bus(t.map, t.info, t.power, t.time, false).register_offset == kRbbmVbifGxResetStatus);
  }
}

void test_software_reset() {
  World w(0x43050a01);
  const uint64_t reg = World::p(w.map.set().rbbm_sw_reset_cmd);
  CHECK(software_reset(w.map, w.info, w.time, true) && w.time.total_delay_us() == 101 && w.gpu.peek(reg) == 1 && w.gpu.read_count(reg) == 1);
  CHECK(software_reset(w.map, w.info, w.time, false) && w.time.total_delay_us() == 102 && w.gpu.peek(reg) == 0);
  World a610(0x06010000, PowerControl::Wrapper), a830(0x44050001);
  CHECK(!software_reset(a610.map, a610.info, a610.time, true) && a610.gpu.writes().empty());
  CHECK(!software_reset(a830.map, a830.info, a830.time, true) && a830.gpu.writes().empty());
}

void test_counters() {
  using namespace reg::gmu;
  {
    World w(0x43050a01);
    // The high word changes between the first two reads: the read is repeated.
    w.gmu.define(w.g(kGmuAlwaysOnCounterHA6xxA7xx)).script({1, 2, 2});
    w.gmu.poke(w.g(kGmuAlwaysOnCounterLA6xxA7xx), 0x10);
    CHECK(read_timestamp(w.map, w.power) == ((uint64_t{2} << 32) | 0x10));
    w.gmu.poke(w.g(kGmuCxGmuPowerCounterXoclk0H), 7);
    w.gmu.poke(w.g(kGmuCxGmuPowerCounterXoclk0L), 9);
    CHECK(read_busy_counter(w.map) == ((uint64_t{7} << 32) | 9));
  }
  {
    World w(0x43051401);   // A750 family: CX_AO_COUNTER
    w.gmu.poke(w.g(kGmuCxAoCounterH), 3);
    w.gmu.poke(w.g(kGmuCxAoCounterL), 4);
    CHECK(read_timestamp(w.map, w.power) == ((uint64_t{3} << 32) | 4));
  }
  {
    World w(0x44050001);   // A8xx offsets
    w.gmu.poke(w.g(kGmuAlwaysOnCounterHA8xx), 5);
    w.gmu.poke(w.g(kGmuAlwaysOnCounterLA8xx), 6);
    CHECK(read_timestamp(w.map, w.power) == ((uint64_t{5} << 32) | 6));
    w.gmu.poke(w.g(kGmuCxGmuPowerCounterXoclk0HA8xx), 1);
    CHECK(read_busy_counter(w.map) == (uint64_t{1} << 32));
  }
  {
    World w(0x06010000, PowerControl::Wrapper);   // CP_ALWAYS_ON_COUNTER
    w.gpu.poke(World::p(kCpAlwaysOnCounter), 0x55);
    w.gpu.poke(World::p(kCpAlwaysOnCounter + 1), 0x66);
    CHECK(read_timestamp(w.map, w.power) == ((uint64_t{0x66} << 32) | 0x55));
    // A counter that never settles still returns.
    World s(0x43050a01);
    s.gmu.define(s.g(kGmuAlwaysOnCounterHA6xxA7xx)).on_read([n = uint64_t{0}](uint64_t) mutable { return ++n; });
    CHECK((read_timestamp(s.map, s.power) >> 32) != 0);
  }
}

}  // namespace

int main() {
  test_idle_level_and_power_config();
  test_legacy_gx_rail();
  test_sptprac();
  test_gx_on_and_idle();
  test_clock_gating_list();
  test_clock_gating_global();
  test_halt_bus();
  test_software_reset();
  test_counters();
  if (g_failed) {
    printf("AdrenoGmuPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuPowerTest: all passed\n");
  return 0;
}
