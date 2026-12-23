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

// Host test of the A4xx operating points and frequency scaling (AdrenoA4xxFrequency, AdrenoA4xxGpu; docs/Hardware/Qualcomm/AdrenoA4xx.md 4, 15):
// the section 4 points of every part, the `operating-points` parser with truncation and bit flips, where the table comes from, the governor's choice
// with its hysteresis and the cooling ceiling, and on the GPU model the level changes (bandwidth before a faster clock, after a slower one), the
// peak-power writes on entering and leaving the turbo level, refusals that put everything back, the level kept across runtime suspend, operating points
// with voltages, GET_PARAM MAX_FREQ, the cooling device and scaling switched off.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA4xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA4xxGpu;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kIrq = 33 + 32;
const std::string kNode = "gpu@fdb00000";

std::vector<uint8_t> firmware_file(uint32_t dwords, uint32_t seed) {
  std::vector<uint8_t> out(dwords * 4);
  for (uint32_t i = 1; i < dwords; ++i)
    for (uint32_t k = 0; k < 4; ++k) out[i * 4 + k] = static_cast<uint8_t>((seed + i * 0x01010101u) >> (8 * k));
  return out;
}
const std::vector<uint8_t>& pm4_file() {
  static const std::vector<uint8_t> file = firmware_file(64, 0x1000);
  return file;
}
const std::vector<uint8_t>& pfp_file() {
  static const std::vector<uint8_t> file = firmware_file(48, 0x2000);
  return file;
}

void put_cell(std::vector<uint8_t>& out, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(value >> shift));
}
std::vector<uint8_t> v1_table(std::initializer_list<std::pair<uint32_t, uint32_t>> pairs) {
  std::vector<uint8_t> out;
  for (const auto& p : pairs) {
    put_cell(out, p.first);
    put_cell(out, p.second);
  }
  return out;
}

OppTable table_of(std::initializer_list<uint64_t> hz) {
  OppTable t;
  for (const uint64_t h : hz) t.points[t.count++] = OperatingPoint{h, 0};
  return t;
}

// The A4xx node with both bus paths, the platform services and the GPU model.
struct Rig {
  explicit Rig(uint32_t chip_id) : res(log), regs("a4xx", 0x40000), gpu(regs, &arena, nullptr, kIrq) {
    device = FakePlatformBus::make(kNode.c_str(), "qcom,adreno-430.1");
    FakePlatformBus::add_range(device, "kgsl_3d0_reg_memory", 0xfdb00000, 0x40000);
    FakePlatformBus::add_interrupt(device, "kgsl_3d0_irq", kIrq);
    for (const char* c : {"core_clk", "iface_clk", "rbbmtimer_clk"}) FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Clock, c, 1);
    FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Interconnect, "gfx-mem", 4);
    FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Interconnect, "ocmem", 4);
    images[0] = {StringView("qcom/a420_pm4.fw"), ConstByteView(pm4_file().data(), pm4_file().size())};
    images[1] = {StringView("qcom/a420_pfp.fw"), ConstByteView(pfp_file().data(), pfp_file().size())};
    config.allocator = &arena;
    config.time = &time;
    config.registers = &regs;
    config.resources = &res;
    config.firmware = &firmware;
    config.interrupts = &lines;
    config.device = &device;
    config.chip = find_chip(chip_id);
    config.has_interrupt = false;
    config.interrupt = kIrq;
    config.threads = false;
    lines.refuse_attach = true;
  }
  // `permille` of the next 50 ms busy at the current rate: the busy counter moves on, the time advances, the GPU is kept from suspending (a
  // TIMESTAMP query counts as use) and the governor runs.
  void interval(uint32_t permille) {
    const uint64_t rate = res.rate(device, "core_clk");
    busy += rate / 1000 * 50 * permille / 1000;   // rate x 50 ms x share
    regs.poke(reg::byte(reg::kRbbmPerfctrRbbm1Lo), busy & 0xFFFFFFFFu);
    regs.poke(reg::byte(reg::kRbbmPerfctrRbbm1Hi), busy >> 32);
    time.advance(kFrequencySampleUs);
    uint64_t stamp = 0;
    (void)dev.get_param(GpuParam::Timestamp, &stamp);
    dev.poll();
  }
  std::string event(const std::string& call, const std::string& resource, uint64_t a) { return call + " " + kNode + " " + resource + " " + std::to_string(a); }
  std::string vote(const std::string& path, uint64_t hz) {
    const std::string k = std::to_string(hz / 1000 * 64);
    return "set_bandwidth " + kNode + " " + path + " " + k + " " + k;
  }

  DmaArena arena;
  FakeDriverTime time;
  EventLog log;
  FakeResourceControl res;
  FakeInterruptLines lines;
  RegisterModel regs;
  FakeAdrenoA4xxGpu gpu;
  driver::PlatformDevice device;
  driver::MemoryFirmwareSource::Image images[2];
  driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 2)};
  AdrenoA4xxGpu::Config config;
  AdrenoA4xxGpu dev;
  uint64_t busy = 0;
};

void test_catalog_points() {
  for (const ChipInfo& chip : chip_catalog()) {
    const ArrayView<const uint64_t> points = catalog_operating_points(chip.part);
    CHECK(points.size() >= 2 && points[0] == chip.fast_rate_hz);
    for (uint64_t i = 1; i < points.size(); ++i) CHECK(points[i] < points[i - 1]);
    OppTable t;
    catalog_opp_table(chip, &t);
    CHECK(t.count == points.size() && t.source == OppSource::Catalog && t.points[0].hz == chip.fast_rate_hz && t.points[0].microvolts == 0);
  }
  const ArrayView<const uint64_t> a405 = catalog_operating_points(Part::A405);
  CHECK(a405.size() == 5 && a405[0] == 550'000'000 && a405[1] == 465'000'000 && a405[4] == 19'200'000);
  const ArrayView<const uint64_t> a420 = catalog_operating_points(Part::A420);
  CHECK(a420.size() == 7 && a420[2] == 389'000'000 && a420[5] == 166'000'000 && a420[6] == 27'000'000);
  const ArrayView<const uint64_t> a430 = catalog_operating_points(Part::A430);
  CHECK(a430.size() == 5 && a430[1] == 400'000'000 && a430[3] == 150'000'000);
  const ArrayView<const uint64_t> a418 = catalog_operating_points(Part::A418);
  CHECK(a418.size() == 7 && a418[1] == 490'000'000 && a418[3] == 367'000'000 && a418[5] == 180'000'000);
}

void test_parse_operating_points() {
  // Ascending as device trees usually list them, with a repeated rate: fastest first, the first voltage of a rate kept.
  std::vector<uint8_t> good = v1_table({{220000, 900000}, {550000, 1150000}, {400000, 1000000}, {220000, 950000}, {19200, 800000}});
  OppTable t;
  CHECK(parse_operating_points(ConstByteView(good.data(), good.size()), &t));
  CHECK(t.count == 4 && t.source == OppSource::DeviceTree);
  CHECK(t.points[0].hz == 550'000'000 && t.points[0].microvolts == 1150000);
  CHECK(t.points[1].hz == 400'000'000 && t.points[2].hz == 220'000'000 && t.points[2].microvolts == 900000);
  CHECK(t.points[3].hz == 19'200'000 && t.slowest_level() == 3);
  // Refused, with the table untouched.
  OppTable keep = table_of({1, 2, 3});
  CHECK(!parse_operating_points(ConstByteView(), &keep) && keep.count == 3);
  std::vector<uint8_t> zero = v1_table({{0, 900000}});
  CHECK(!parse_operating_points(ConstByteView(zero.data(), zero.size()), &keep) && keep.count == 3);
  // Every truncation that is not whole pairs.
  for (uint64_t cut = 1; cut < good.size(); ++cut) {
    OppTable u = table_of({7});
    const bool ok = parse_operating_points(ConstByteView(good.data(), cut), &u);
    CHECK(ok == (cut % 8 == 0));
    CHECK(ok || (u.count == 1 && u.points[0].hz == 7));
  }
  // At most kMaxOperatingPoints distinct rates; repeats do not count.
  std::vector<uint8_t> sixteen, seventeen;
  for (uint32_t i = 0; i < 16; ++i) {
    put_cell(sixteen, 100000 + i * 1000);
    put_cell(sixteen, 0);
    put_cell(sixteen, 100000);   // (a repeat of the first)
    put_cell(sixteen, 0);
  }
  CHECK(parse_operating_points(ConstByteView(sixteen.data(), sixteen.size()), &t) && t.count == 16 && t.points[0].hz == 115'000'000);
  seventeen = sixteen;
  put_cell(seventeen, 50000);
  put_cell(seventeen, 0);
  CHECK(!parse_operating_points(ConstByteView(seventeen.data(), seventeen.size()), &t) && t.count == 16);
  // Bit flips: accepted or refused, never out of order, never a zero rate.
  for (uint64_t bit = 0; bit < good.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = good;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    OppTable u;
    if (!parse_operating_points(ConstByteView(flipped.data(), flipped.size()), &u)) continue;
    CHECK(u.count >= 1 && u.count <= kMaxOperatingPoints);
    for (uint32_t i = 0; i < u.count; ++i) CHECK(u.points[i].hz != 0 && (i == 0 || u.points[i].hz < u.points[i - 1].hz));
  }
}

void test_build_opp_table() {
  const ChipInfo& a405 = *find_chip(0x04000500);
  FakePlatformBus bus;
  driver::PlatformDevice node = FakePlatformBus::make("gpu@1c00000", "qcom,adreno-405.0");
  const uint32_t plain = bus.add(node);
  const uint32_t v1 = bus.add(node);
  const uint32_t v2 = bus.add(node);
  const uint32_t bad = bus.add(node);
  const std::vector<uint8_t> table = v1_table({{400000, 1000000}, {550000, 1100000}});
  bus.set_property(v1, "operating-points", table);
  bus.set_property(v2, "operating-points-v2", {0, 0, 0, 9});
  bus.set_property(bad, "operating-points", {0, 1, 2});
  OppTable t;
  build_opp_table(node, nullptr, a405, &t);
  CHECK(t.source == OppSource::Catalog && t.count == 5 && t.points[0].hz == 550'000'000);
  build_opp_table(bus.at(plain), &bus, a405, &t);
  CHECK(t.source == OppSource::Catalog && t.count == 5);
  build_opp_table(bus.at(v1), &bus, a405, &t);
  CHECK(t.source == OppSource::DeviceTree && t.count == 2 && t.points[0].hz == 550'000'000 && t.points[0].microvolts == 1100000);
  build_opp_table(bus.at(v2), &bus, a405, &t);
  CHECK(t.source == OppSource::CatalogV2 && t.count == 5 && t.points[4].hz == 19'200'000);
  build_opp_table(bus.at(bad), &bus, a405, &t);
  CHECK(t.source == OppSource::CatalogMalformed && t.count == 5);
  CHECK(StringView(opp_source_name(OppSource::CatalogV2)).equals("catalog (operating-points-v2 not readable)"));
}

void test_choose_level() {
  OppTable a430;
  catalog_opp_table(*find_chip(0x04030000), &a430);   // 600, 400, 300, 150, 27 MHz
  CHECK(choose_level(a430, 3, 901, 0) == 0);           // over the up threshold: the fastest
  CHECK(choose_level(a430, 3, 1000, 0) == 0);
  CHECK(choose_level(a430, 2, 900, 0) == 2);           // 85-90 %: stays
  CHECK(choose_level(a430, 2, 851, 0) == 2);
  CHECK(choose_level(a430, 0, 850, 0) == 0);           // 600 x 850 / 875 = 582.9 MHz: still 600
  CHECK(choose_level(a430, 0, 500, 0) == 1);           // 342.9 MHz: 400
  CHECK(choose_level(a430, 0, 437, 0) == 2);           // 299.7 MHz: 300
  CHECK(choose_level(a430, 0, 200, 0) == 3);           // 137.1 MHz: 150
  CHECK(choose_level(a430, 0, 0, 0) == 4);             // idle: the slowest
  CHECK(choose_level(a430, 4, 800, 0) == 4);           // 27 x 800 / 875 = 24.7 MHz: still 27
  CHECK(choose_level(a430, 1, 1000, 2) == 2);          // the cooling ceiling
  CHECK(choose_level(a430, 4, 0, 2) == 4);
  CHECK(choose_level(a430, 9, 860, 0) == 4);           // past the table: clamped
  CHECK(choose_level(a430, 0, 1000, 9) == 4);
  CHECK(choose_level(OppTable(), 3, 1000, 0) == 0);
  OppTable one = table_of({500'000'000});
  CHECK(choose_level(one, 0, 0, 0) == 0 && choose_level(one, 0, 1000, 0) == 0);
}

// A430 patch 1: catalog points, peak-power detection, two bus paths.
void test_scaling_on_the_gpu() {
  Rig rig(0x04030001);
  CHECK(rig.dev.start(rig.config) == GpuStartError::None && rig.dev.powered());
  CHECK(rig.dev.frequency_level() == 0 && rig.res.rate(rig.device, "core_clk") == 600'000'000);
  CHECK(rig.log.contains(rig.vote("gfx-mem", 600'000'000)) && rig.log.contains(rig.vote("ocmem", 600'000'000)));
  // Started at the turbo level: the throttle unmasked after init_hardware enabled detection.
  std::vector<uint64_t> ppd = rig.regs.writes_to(reg::byte(reg::kRbbmPpdCtrl));
  CHECK(ppd.size() == 3 && ppd[0] == kPpdEnable && ppd[1] == kPpdTurboReset && ppd[2] == kPpdTurbo);
  uint64_t max_freq = 0;
  CHECK(rig.dev.get_param(GpuParam::MaxFrequency, &max_freq) == ParamStatus::Ok && max_freq == 600'000'000);
  CHECK(rig.dev.max_cooling_state() == 4 && rig.dev.operating_points().count == 5);

  // The first poll starts the interval; nothing changes before 50 ms.
  rig.dev.poll();
  rig.time.advance(kFrequencySampleUs - 1);
  rig.dev.poll();
  CHECK(rig.dev.frequency_level() == 0 && rig.dev.statistics().frequency_changes == 0);
  // Half busy over the 50 ms: 400 MHz, clock first, then the smaller votes; leaving turbo masks the throttle.
  rig.busy += 600'000'000ull / 1000 * 50 / 2;
  rig.regs.poke(reg::byte(reg::kRbbmPerfctrRbbm1Lo), rig.busy & 0xFFFFFFFFu);
  rig.log.clear();
  rig.regs.clear_log();
  rig.time.advance(1);
  rig.dev.poll();
  CHECK(rig.dev.frequency_level() == 1 && rig.res.rate(rig.device, "core_clk") == 400'000'000);
  CHECK(rig.log.in_order({rig.event("clock_set_rate", "core_clk", 400'000'000), rig.vote("gfx-mem", 400'000'000), rig.vote("ocmem", 400'000'000)}));
  ppd = rig.regs.writes_to(reg::byte(reg::kRbbmPpdCtrl));
  CHECK(ppd.size() == 2 && ppd[0] == kPpdNonTurboReset && ppd[1] == kPpdEnable);
  // 87 % busy: inside the hysteresis band, no change. Idle: the slowest point.
  rig.interval(870);
  CHECK(rig.dev.frequency_level() == 1 && rig.dev.statistics().frequency_changes == 1);
  rig.interval(0);
  CHECK(rig.dev.frequency_level() == 4 && rig.res.rate(rig.device, "core_clk") == 27'000'000);
  // Fully busy: the votes rise before the clock, and the throttle is unmasked again.
  rig.log.clear();
  rig.regs.clear_log();
  rig.interval(1000);
  CHECK(rig.dev.frequency_level() == 0 && rig.res.rate(rig.device, "core_clk") == 600'000'000);
  CHECK(rig.log.in_order({rig.vote("gfx-mem", 600'000'000), rig.vote("ocmem", 600'000'000), rig.event("clock_set_rate", "core_clk", 600'000'000)}));
  ppd = rig.regs.writes_to(reg::byte(reg::kRbbmPpdCtrl));
  CHECK(ppd.size() == 2 && ppd[0] == kPpdTurboReset && ppd[1] == kPpdTurbo);
  CHECK(rig.dev.statistics().frequency_changes == 3 && rig.dev.statistics().frequency_failures == 0);

  // A refused faster clock: the level stays and the votes go back.
  rig.interval(0);
  CHECK(rig.dev.frequency_level() == 4);
  rig.log.clear();
  rig.res.fail("clock_set_rate", "core_clk", driver::ResourceStatus::Failed);
  rig.interval(1000);
  CHECK(rig.dev.frequency_level() == 4 && rig.res.rate(rig.device, "core_clk") == 27'000'000 && rig.dev.statistics().frequency_failures == 1);
  CHECK(rig.log.in_order({rig.vote("gfx-mem", 600'000'000), rig.vote("ocmem", 600'000'000), rig.event("clock_set_rate", "core_clk", 600'000'000),
                          rig.vote("ocmem", 27'000'000), rig.vote("gfx-mem", 27'000'000)}));
  // A refused larger vote: no clock change at all, the paths already raised go back.
  rig.log.clear();
  rig.res.fail("set_bandwidth", "ocmem", driver::ResourceStatus::Failed);
  rig.interval(1000);
  CHECK(rig.dev.frequency_level() == 4 && rig.dev.statistics().frequency_failures == 2);
  CHECK(!rig.log.contains(rig.event("clock_set_rate", "core_clk", 600'000'000)) && rig.log.contains(rig.vote("gfx-mem", 27'000'000)));
  // The next sample tries again and succeeds.
  rig.interval(1000);
  CHECK(rig.dev.frequency_level() == 0);
  // A refused slower clock: the level and the votes stay.
  rig.log.clear();
  rig.res.fail("clock_set_rate", "core_clk", driver::ResourceStatus::Timeout);
  rig.interval(0);
  CHECK(rig.dev.frequency_level() == 0 && rig.res.rate(rig.device, "core_clk") == 600'000'000 && !rig.log.contains(rig.vote("gfx-mem", 27'000'000)));
  CHECK(rig.dev.statistics().frequency_failures == 3);

  // Cooling: state 2 leaves the two fastest levels at once; the governor stays under it.
  rig.interval(500);
  CHECK(rig.dev.frequency_level() == 1);
  CHECK(rig.dev.set_cooling_state(2) && rig.dev.cooling_state() == 2 && rig.dev.frequency_level() == 2 && rig.res.rate(rig.device, "core_clk") == 300'000'000);
  rig.interval(1000);
  CHECK(rig.dev.frequency_level() == 2);
  CHECK(rig.dev.set_cooling_state(99) && rig.dev.cooling_state() == 4 && rig.dev.frequency_level() == 4);
  CHECK(rig.dev.set_cooling_state(0) && rig.dev.frequency_level() == 4);   // (lifting the ceiling changes nothing until the governor says so)
  // A cooling change the platform refuses: reported, the state is kept and the next sample obeys it.
  rig.interval(1000);
  CHECK(rig.dev.frequency_level() == 0);
  rig.res.fail("clock_set_rate", "core_clk", driver::ResourceStatus::Failed);
  CHECK(!rig.dev.set_cooling_state(3) && rig.dev.cooling_state() == 3 && rig.dev.frequency_level() == 0);
  rig.interval(1000);
  CHECK(rig.dev.frequency_level() == 3);
  CHECK(rig.dev.set_cooling_state(0));

  // Scaling off: straight to the fastest allowed level, and it stays whatever the load.
  rig.interval(0);
  CHECK(rig.dev.frequency_level() == 4);
  CHECK(rig.dev.set_frequency_scaling(false) && rig.dev.frequency_level() == 0);
  rig.interval(0);
  rig.interval(0);
  CHECK(rig.dev.frequency_level() == 0);
  CHECK(rig.dev.set_cooling_state(1) && rig.dev.frequency_level() == 1);
  CHECK(rig.dev.set_cooling_state(0) && rig.dev.frequency_level() == 0);   // (without scaling the ceiling is the level)
  CHECK(rig.dev.set_frequency_scaling(true));
  rig.dev.poll();   // (switched on again: a new interval starts)

  // Runtime suspend keeps the level: the power-up sets the clock and the votes at it.
  rig.interval(437);
  CHECK(rig.dev.frequency_level() == 2);
  rig.time.advance(kAutosuspendUs);
  rig.dev.poll();
  CHECK(!rig.dev.powered() && rig.res.all_off() && rig.res.rate(rig.device, "core_clk") == 27'000'000);
  CHECK(rig.dev.set_cooling_state(3) && rig.dev.frequency_level() == 3);   // (powered down: only remembered)
  CHECK(rig.dev.set_cooling_state(0));
  rig.log.clear();
  rig.regs.clear_log();
  uint64_t stamp = 0;
  CHECK(rig.dev.get_param(GpuParam::Timestamp, &stamp) == ParamStatus::Ok && rig.dev.powered());
  CHECK(rig.log.in_order({rig.event("clock_set_rate", "core_clk", 150'000'000), rig.vote("gfx-mem", 150'000'000)}));
  ppd = rig.regs.writes_to(reg::byte(reg::kRbbmPpdCtrl));
  CHECK(ppd.size() == 1 && ppd[0] == kPpdEnable);   // (not the turbo level: detection stays masked)
  CHECK(rig.dev.get_param(GpuParam::MaxFrequency, &max_freq) == ParamStatus::Ok && max_freq == 600'000'000);
  // The power-down stopped the interval: the first poll after power-up starts a new one.
  const uint64_t changes = rig.dev.statistics().frequency_changes;
  rig.dev.poll();
  CHECK(rig.dev.statistics().frequency_changes == changes);
  rig.dev.stop();
  CHECK(rig.res.all_off() && rig.arena.live_device_allocations() == 0);
}

// Operating points with voltages: every rate goes through set_operating_point, the power-up included.
void test_points_with_voltages() {
  Rig rig(0x04020000);
  const std::vector<uint8_t> table = v1_table({{600000, 1050000}, {300000, 900000}});
  CHECK(parse_operating_points(ConstByteView(table.data(), table.size()), &rig.config.opps));
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  const std::string up = "set_operating_point " + kNode + " 600000000 1050000";
  CHECK(rig.log.contains(up) && !rig.log.contains(rig.event("clock_set_rate", "core_clk", 600'000'000)));
  CHECK(rig.log.in_order({up, "clock_enable " + kNode + " core_clk"}));
  rig.dev.poll();
  rig.log.clear();
  rig.interval(0);
  CHECK(rig.dev.frequency_level() == 1 && rig.log.in_order({"set_operating_point " + kNode + " 300000000 900000", rig.vote("gfx-mem", 300'000'000)}));
  CHECK(rig.dev.max_cooling_state() == 1);
  uint64_t max_freq = 0;
  CHECK(rig.dev.get_param(GpuParam::MaxFrequency, &max_freq) == ParamStatus::Ok && max_freq == 600'000'000);
  // No peak-power detection on A420: no RBBM_PPD_CTRL writes at any level.
  CHECK(rig.regs.writes_to(reg::byte(reg::kRbbmPpdCtrl)).empty());
  rig.dev.stop();
  CHECK(rig.res.all_off());
  // A refused operating point at start: the power-up fails at the core rate and everything is given back.
  Rig failing(0x04020000);
  CHECK(parse_operating_points(ConstByteView(table.data(), table.size()), &failing.config.opps));
  failing.res.fail("set_operating_point", "", driver::ResourceStatus::Failed);
  CHECK(failing.dev.start(failing.config) == GpuStartError::Power && failing.dev.last_power_failure() == PowerStep::CoreRate);
  CHECK(failing.res.all_off() && failing.arena.live_device_allocations() == 0);
  // A table with more points than it can hold is a bad configuration.
  Rig bad(0x04020000);
  bad.config.opps.count = kMaxOperatingPoints + 1;
  CHECK(bad.dev.start(bad.config) == GpuStartError::BadConfig && bad.arena.live_device_allocations() == 0);
}

// Scaling configured off, and a part with one point: nothing ever changes the clock after power-up.
void test_scaling_disabled() {
  Rig rig(0x04000500);
  rig.config.frequency_scaling = false;
  CHECK(rig.dev.start(rig.config) == GpuStartError::None && rig.res.rate(rig.device, "core_clk") == 550'000'000);
  rig.dev.poll();
  for (int i = 0; i < 3; ++i) rig.interval(0);
  CHECK(rig.dev.frequency_level() == 0 && rig.dev.statistics().frequency_changes == 0);
  rig.dev.stop();
  Rig single(0x04000500);
  single.config.opps = table_of({465'000'000});
  CHECK(single.dev.start(single.config) == GpuStartError::None && single.res.rate(single.device, "core_clk") == 465'000'000);
  single.dev.poll();
  single.interval(0);
  CHECK(single.dev.frequency_level() == 0 && single.dev.max_cooling_state() == 0 && single.dev.set_cooling_state(5) && single.dev.cooling_state() == 0);
  uint64_t max_freq = 0;
  CHECK(single.dev.get_param(GpuParam::MaxFrequency, &max_freq) == ParamStatus::Ok && max_freq == 465'000'000);
  single.dev.stop();
  CHECK(single.res.all_off());
}

}  // namespace

int main() {
  test_catalog_points();
  test_parse_operating_points();
  test_build_opp_table();
  test_choose_level();
  test_scaling_on_the_gpu();
  test_points_with_voltages();
  test_scaling_disabled();
  if (g_failed) {
    printf("AdrenoA4xxFrequencyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxFrequencyTest: all passed\n");
  return 0;
}
