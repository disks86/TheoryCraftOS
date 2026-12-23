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

// Host test of A5xx frequency scaling (docs/Hardware/Qualcomm/AdrenoA5xx.md 15 "Frequency scaling"): the busy period from RBBM_PERFCTR_RBBM_0
// against the always-on counter (64-bit reads, wrapping counters), the governor's choice over an OPP table filtered by the speed bin, and the
// device moving between points from poll() (rate and voltage through the operating point, the bandwidth vote), going back when the platform
// refuses, and starting again at the fast rate after a runtime suspend.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "FakeAdrenoA5xxRingCp.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxParams.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA5xxGpuMap;
using drivertest::FakeAdrenoA5xxRingCp;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using Kind = driver::PlatformReferenceKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = %llu, expected %llu\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MHz = 1'000'000;

// MSM8996's table as section 1 describes it: the two fastest points for some bins only, the rest for every bin.
OperatingPoint opp(uint64_t mhz, uint32_t supported, uint32_t microvolt, uint32_t kbps) {
  OperatingPoint o;
  o.hz = mhz * MHz;
  o.microvolt = microvolt;
  o.peak_kbps = kbps;
  o.supported_hw = supported;
  o.has_supported_hw = true;
  return o;
}
const OperatingPoint kTable[] = {opp(624, 0x09, 0, 7'000'000), opp(560, 0x0d, 0, 6'000'000), opp(510, 0xff, 0, 5'000'000), opp(401, 0xff, 0, 4'000'000),
                                 opp(315, 0xff, 0, 3'000'000), opp(214, 0xff, 0, 2'000'000), opp(133, 0xff, 0, 1'000'000)};
const ArrayView<const OperatingPoint> kOpps(kTable, sizeof(kTable) / sizeof(kTable[0]));

BusyPeriod period(uint64_t busy, uint64_t total) {
  BusyPeriod p;
  p.busy_us = busy;
  p.total_us = total;
  return p;
}

uint64_t pick(uint32_t mask, uint64_t current_mhz, uint64_t busy, uint64_t total) {
  const Optional<OperatingPoint> o = choose_level(kOpps, mask, current_mhz * MHz, period(busy, total));
  return o ? o->hz / MHz : 0;
}

void test_choose_level() {
  // Without the fuse (mask 0x80) the fastest point is 510 MHz.
  CHECK_EQ(pick(0x80, 510, 95, 100), 510);
  CHECK_EQ(pick(0x80, 133, 91, 100), 510);   // above 90 %: straight to the top
  CHECK_EQ(pick(0x80, 133, 90, 100), 133);   // 90 % exactly is not above: stay (85 to 90 %)
  CHECK_EQ(pick(0x80, 401, 87, 100), 401);   // between 85 % and 90 %: stay
  CHECK_EQ(pick(0x80, 401, 86, 100), 401);
  // Below: rate x share / 88 %, the slowest point at or above it.
  CHECK_EQ(pick(0x80, 510, 50, 100), 315);   // 50 x 510 / 88 = 289.8 MHz
  CHECK_EQ(pick(0x80, 510, 85, 100), 510);   // 85 x 510 / 88 = 492.6 MHz
  CHECK_EQ(pick(0x80, 510, 70, 100), 510);   // 405.7 MHz: above 401
  CHECK_EQ(pick(0x80, 510, 69, 100), 401);   // 399.9 MHz
  CHECK_EQ(pick(0x80, 510, 0, 100), 133);
  CHECK_EQ(pick(0x80, 214, 1, 3), 133);      // the share in whole percent (33)
  // Bin 0 (mask 0x01) enables 624 MHz, bin 2 (0x04) 560 MHz.
  CHECK_EQ(pick(0x01, 401, 95, 100), 624);
  CHECK_EQ(pick(0x04, 401, 95, 100), 560);
  CHECK_EQ(pick(0x04, 560, 60, 100), 401);   // 381.8 MHz
  // No time passed: the current point; a rate not in the table counts as the fastest.
  CHECK_EQ(pick(0x80, 315, 0, 0), 315);
  CHECK_EQ(pick(0x80, 600, 50, 100), 315);
  CHECK_EQ(pick(0x80, 600, 0, 0), 510);
  // Nothing enabled.
  CHECK(!choose_level(kOpps, 0x100, 510 * MHz, period(50, 100)));
  CHECK(!choose_level(ArrayView<const OperatingPoint>(), 0x80, 510 * MHz, period(50, 100)));
}

void test_busy_period() {
  BusySample a, b;
  a.always_on = 1000;
  b.always_on = 1000 + 960'000;               // 50 ms of 19.2 MHz
  a.busy_cycles = 5;
  b.busy_cycles = 5 + 12'750'000;             // half of 50 ms at 510 MHz
  BusyPeriod p = busy_period(a, b, 510 * MHz);
  CHECK_EQ(p.total_us, 50'000);
  CHECK_EQ(p.busy_us, 25'000);
  // Wrapping counters.
  a.always_on = ~uint64_t{0} - 99;
  b.always_on = 960'000 - 100;
  a.busy_cycles = ~uint64_t{0};
  b.busy_cycles = 12'750'000 - 1;
  p = busy_period(a, b, 510 * MHz);
  CHECK(p.total_us == 50'000 && p.busy_us == 25'000);
  // More busy cycles than the period holds (a rate change in between): capped.
  b.busy_cycles = 100'000'000;
  p = busy_period(a, b, 510 * MHz);
  CHECK_EQ(p.busy_us, p.total_us);
  // A huge always-on step does not overflow.
  a = BusySample{};
  b.always_on = ~uint64_t{0};
  b.busy_cycles = 0;
  p = busy_period(a, b, 510 * MHz);
  CHECK_EQ(p.total_us, (~uint64_t{0} / 192) * 10 + ((~uint64_t{0} % 192) * 10) / 192);
}

void test_read_sample() {
  RegisterModel gpu("gpu", 0x40000);
  // The low half of the busy counter wraps between the two reads of the high half.
  int reads = 0;
  gpu.poke(reg::byte(reg::kRbbmPerfctrRbbm0Lo), 0xFFFFFFFF);
  gpu.define(reg::byte(reg::kRbbmPerfctrRbbm0Hi)).on_read([&](uint64_t) {
    if (++reads == 2) gpu.poke(reg::byte(reg::kRbbmPerfctrRbbm0Lo), 0x3);
    return uint64_t(reads == 1 ? 4 : 5);
  });
  gpu.poke(reg::byte(reg::kRbbmAlwaysonCounterLo), 0x89ABCDEF);
  gpu.poke(reg::byte(reg::kRbbmAlwaysonCounterHi), 0x01234567);
  const BusySample s = read_busy_sample(gpu);
  CHECK_EQ(s.busy_cycles, 0x0000000500000003ull);
  CHECK_EQ(s.always_on, 0x0123456789ABCDEFull);
}

std::vector<uint8_t> cp_file(uint32_t tag, uint32_t dwords, bool where_am_i) {
  std::vector<uint32_t> w{0x00000001};
  for (uint32_t i = 0; i < dwords; ++i) w.push_back(tag | i);
  w[1] = where_am_i ? 0x0000000a : 0x00000005;
  w[3] = where_am_i ? 0x00000001 : 0x00000000;
  std::vector<uint8_t> out;
  for (uint32_t v : w)
    for (uint32_t b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>(v >> (b * 8)));
  return out;
}

// An A512 whose busy counter runs at `busy_percent` of the core rate the platform last set, and whose always-on counter follows the clock.
struct Rig {
  EventLog log;
  DmaArena arena;
  FakeAdrenoA5xxGpuMap map;
  RegisterModel gpu{"gpu", 0x40000};
  FakeDriverTime time;
  FakeAdrenoA5xxRingCp model{gpu, map};
  FakeResourceControl resources{log};
  FakeInterruptLines lines;
  driver::PlatformDevice node;
  std::vector<std::string> names{"qcom/a530_pm4.fw", "qcom/a530_pfp.fw"};
  std::vector<std::vector<uint8_t>> data{cp_file(0x4D000000, 300, false), cp_file(0x50000000, 200, true)};
  std::vector<driver::MemoryFirmwareSource::Image> images;
  driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>()};
  A5xxDeviceConfig config;
  UniquePointer<AdrenoA5xxDevice> device;
  uint64_t busy_percent = 0, busy_cycles = 0, last_us = 0, rate = 0;

  explicit Rig(uint32_t bin_mask = 0x80) {
    node = FakePlatformBus::make("gpu@5000000", "qcom,adreno-512.0");
    FakePlatformBus::add_range(node, "kgsl_3d0_reg_memory", 0x5000000, 0x40000);
    for (const char* c : {"iface", "rbbmtimer", "mem", "mem_iface", "core"}) FakePlatformBus::add_reference(node, Kind::Clock, c, 10, {1});
    FakePlatformBus::add_reference(node, Kind::Interconnect, "gfx-mem", 12, {0, 1});
    FakePlatformBus::add_reference(node, Kind::PowerDomain, "", 11, {0});
    resources.observer = [this](const char* call, const driver::PlatformDevice&, const std::string&) {
      if (std::string(call) == "power_off") model.power_cycle();
    };
    gpu.define(reg::byte(reg::kVbifXinHaltCtrl1)).reset_value(0xF);
    // The counters, advanced to the virtual clock whenever one is read.
    auto advance = [this]() {
      const uint64_t now = time.now_us();
      busy_cycles += (now - last_us) * (rate / MHz) * busy_percent / 100;
      last_us = now;
    };
    gpu.define(reg::byte(reg::kRbbmPerfctrRbbm0Lo)).on_read([this, advance](uint64_t) { advance(); return busy_cycles & 0xFFFFFFFF; });
    gpu.define(reg::byte(reg::kRbbmPerfctrRbbm0Hi)).on_read([this, advance](uint64_t) { advance(); return busy_cycles >> 32; });
    gpu.define(reg::byte(reg::kRbbmAlwaysonCounterLo)).on_read([this](uint64_t) { return (time.now_us() * 192 / 10) & 0xFFFFFFFF; });
    gpu.define(reg::byte(reg::kRbbmAlwaysonCounterHi)).on_read([this](uint64_t) { return (time.now_us() * 192 / 10) >> 32; });
    for (size_t i = 0; i < names.size(); ++i) images.push_back({StringView(names[i].data(), names[i].size()), ConstByteView(data[i].data(), data[i].size())});
    firmware = driver::MemoryFirmwareSource(ArrayView<const driver::MemoryFirmwareSource::Image>(images.data(), images.size()));
    config.chip = find_chip(0x05010200);
    config.highest_bank_bit = 14;
    config.opps = kOpps;
    config.bin_mask = bin_mask;
    config.fast = *fast_rate(kOpps, bin_mask);
    config.gpu = &gpu;
    config.resources = &resources;
    config.device = &node;
    config.firmware = &firmware;
    config.time = &time;
    config.allocator = &arena;
    config.map = &map;
    config.interrupts = &lines;
    config.interrupt = 332;
    device = AdrenoA5xxDevice::create(config);
    CHECK(device.get() != nullptr);
  }
  ~Rig() {
    device.reset();
    CHECK(resources.all_off());
    CHECK_EQ(map.live(), 0);
  }
  A5xxSubmission one() {
    command.address = 0x2000'0000;
    command.dwords = 16;
    command.type = adreno_cs::CmdType::Buffer;
    A5xxSubmission s;
    s.ring = 0;
    s.context = 1;
    s.commands = ArrayView<const A5xxCommand>(&command, 1);
    return s;
  }
  A5xxCommand command;
  // `periods` sampling periods of 50 ms at `percent` busy; the rate follows what the device set (the log's last operating point).
  void run(uint64_t percent, uint32_t periods) {
    for (uint32_t i = 0; i < periods; ++i) {
      busy_percent = percent;
      rate = device->current_hz();
      time.advance(kFrequencyPeriodUs);
      // Work keeps coming (so runtime suspend stays away): a submit retired through the fence interrupt.
      uint64_t fence = 0;
      CHECK(device->submit(one(), &fence) == SubmitStatus::Ok);
      if (gpu.peek(reg::byte(reg::kRbbmInt0Status)) != 0) (void)lines.raise(332);
      CHECK(device->wait(0, fence, 0) == driver::FenceStatus::Done);
      device->poll();
    }
  }
};

void test_device_scaling() {
  Rig rig;
  CHECK(rig.device->start() == DeviceStatus::Ok);
  CHECK_EQ(rig.device->current_hz(), 510 * MHz);   // the fast rate without the fuse
  CHECK(rig.log.contains("set_operating_point gpu@5000000 510000000 0"));
  // 50 ms after the baseline at 10 % busy: 10 x 510 / 88 = 58 MHz, the slowest point.
  rig.run(10, 1);
  CHECK_EQ(rig.device->current_hz(), 510 * MHz);   // the first poll only takes the baseline
  rig.run(10, 1);
  CHECK_EQ(rig.device->current_hz(), 133 * MHz);
  CHECK(rig.log.contains("set_operating_point gpu@5000000 133000000 0"));
  CHECK(rig.log.contains("set_bandwidth gpu@5000000 gfx-mem 0 8000000"));
  CHECK_EQ(rig.device->frequency_changes(), 1);
  CHECK(rig.device->powered());
  // Under full load it goes back to the top in one step.
  rig.run(100, 1);
  CHECK_EQ(rig.device->current_hz(), 510 * MHz);
  CHECK_EQ(rig.device->frequency_changes(), 2);
  // 70 % at 510: 405.7 MHz, so it stays at 510; 60 % gives 347.7 MHz: 401.
  rig.run(70, 1);
  CHECK_EQ(rig.device->current_hz(), 510 * MHz);
  rig.run(60, 1);
  CHECK_EQ(rig.device->current_hz(), 401 * MHz);
  // A refused operating point: the level stays and the old one is set again.
  rig.resources.fail("set_operating_point", "", driver::ResourceStatus::Failed);
  const uint64_t mark = rig.log.size();
  rig.run(100, 1);
  CHECK_EQ(rig.device->current_hz(), 401 * MHz);
  CHECK_EQ(rig.device->frequency_failures(), 1);
  const int64_t refused = rig.log.find("set_operating_point gpu@5000000 510000000 0", mark);
  CHECK(refused >= 0 && rig.log.find("set_operating_point gpu@5000000 401000000 0", static_cast<uint64_t>(refused)) > refused);
  rig.run(100, 1);   // and the next period succeeds
  CHECK_EQ(rig.device->current_hz(), 510 * MHz);
  rig.device->stop();
}

void test_resume_at_fast_rate() {
  Rig rig(0x01);   // bin 0: 624 MHz is the fast rate
  CHECK(rig.device->start() == DeviceStatus::Ok);
  CHECK_EQ(rig.device->current_hz(), 624 * MHz);
  rig.run(0, 2);
  CHECK_EQ(rig.device->current_hz(), 133 * MHz);
  // Idle past the autosuspend delay: off; the next submit powers up at the fast rate again.
  rig.time.advance(300'000);
  rig.device->poll();
  CHECK(!rig.device->powered());
  A5xxCommand c;
  c.address = 0x2000'0000;
  c.dwords = 16;
  c.type = adreno_cs::CmdType::Buffer;
  A5xxSubmission s;
  s.ring = 0;
  s.context = 1;
  s.commands = ArrayView<const A5xxCommand>(&c, 1);
  uint64_t fence = 0;
  const SubmitStatus st = rig.device->submit(s, &fence);
  CHECK(st == SubmitStatus::Ok);
  CHECK(rig.device->powered());
  CHECK_EQ(rig.device->current_hz(), 624 * MHz);
  rig.device->stop();
}

void test_single_point() {
  // One enabled point (the registration's case): nothing is sampled or changed.
  Rig rig;
  rig.device.reset();
  rig.config.opps = ArrayView<const OperatingPoint>(kTable + 2, 1);
  rig.device = AdrenoA5xxDevice::create(rig.config);
  CHECK(rig.device->start() == DeviceStatus::Ok);
  const size_t reads = rig.gpu.read_count(reg::byte(reg::kRbbmPerfctrRbbm0Lo));
  rig.run(0, 4);
  CHECK_EQ(rig.device->frequency_changes(), 0);
  CHECK_EQ(rig.gpu.read_count(reg::byte(reg::kRbbmPerfctrRbbm0Lo)), reads);
  rig.device->stop();
}

// The parameters of a device that does not run (17): TIMESTAMP and a SYSPROF hold fail, and the file is left as it was.
void test_params_not_running() {
  namespace uapi = hardware::adreno_cs::uapi;
  Rig rig;
  AdrenoA5xxParams params(*rig.device, a5xx_device_info(*rig.config.chip, 0x05010200, 14, 14, rig.config.fast.hz, 4));
  uapi::FileState file;
  file.perfmon_capable = true;
  uapi::ParamArgs args;
  args.pipe = uapi::kPipe3d0;
  args.param = static_cast<uint32_t>(uapi::Param::Timestamp);
  uint64_t value = 0;
  CHECK(params.get(args, file, &value) == uapi::Err::Inval);
  args.param = static_cast<uint32_t>(uapi::Param::Sysprof);
  args.value = 2;
  uapi::SetAction action = uapi::SetAction::Sysprof;
  CHECK(params.set(args, file, &action) == uapi::Err::Busy);
  CHECK(action == uapi::SetAction::None && file.sysprof == 0 && params.sysprof_holders() == 0);
  args.value = 1;   // no hold needed: accepted
  CHECK(params.set(args, file, &action) == uapi::Err::Ok && file.sysprof == 1);
  args.pipe = 0x11;   // another pipe
  CHECK(params.set(args, file, &action) == uapi::Err::Inval);
  CHECK_EQ(params.info().gpu_id, 512);
  CHECK_EQ(params.info().ubwc_swizzle, 7);
  CHECK_EQ(a5xx_device_info(*find_chip(0x05010000), 0x05010000, 14, 0, 1, 1).ubwc_swizzle, 0);   // MSM8976: no UBWC
  params.close(file);
  CHECK(file.sysprof == 0);
}

}  // namespace

int main() {
  test_params_not_running();
  test_choose_level();
  test_busy_period();
  test_read_sample();
  test_device_scaling();
  test_resume_at_fast_rate();
  test_single_point();
  if (g_failed) {
    printf("AdrenoA5xxFrequencyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxFrequencyTest: all passed\n");
  return 0;
}
