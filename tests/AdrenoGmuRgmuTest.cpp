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

// The A612 RGMU under KGSL (AdrenoGmuRgmu; docs/Hardware/Qualcomm/AdrenoGmu.md section 15.12), against the RGMU model of
// tests/FakeAdrenoGmuRgmu.hpp and the OOB side of tests/FakeAdrenoGmuFirmware.hpp: the exact start sequence and its order, the firmware in the
// ITCM, every refusal and the init timeout, the stop with each of its waits running out, the fault halt, both interrupt lines, and the power
// cycle with a failure at every resource step leaving nothing on.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuRgmu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRgmu.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::RegisterModel;
using driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

struct Lines final : IAdrenoGmuLines {
  std::vector<std::pair<GmuLine, bool>> calls;
  bool enabled[2] = {false, false};
  void set_enabled(GmuLine line, bool on) override {
    calls.push_back({line, on});
    enabled[static_cast<int>(line)] = on;
  }
};

void add(driver::PlatformDevice& device, driver::PlatformReferenceKind kind, const char* name) {
  driver::PlatformReference reference;
  reference.kind = kind;
  (void)reference.name.assign(name);
  device.references[device.reference_count++] = reference;
}

std::vector<uint8_t> image(uint32_t dwords) {
  std::vector<uint8_t> out;
  for (uint32_t i = 0; i < dwords; ++i)
    for (int b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>((0xa5000000u + i) >> (8 * b)));
  return out;
}

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu;
  drivertest::FakeDriverTime time;
  drivertest::EventLog log;
  drivertest::FakeResourceControl resources{log};
  const ChipInfo& info;
  AdrenoGmuRegisterMap map;
  drivertest::FakeAdrenoGmuRgmu rgmu;
  AdrenoGmuRgmuInterrupts irq;
  Lines lines;
  driver::PlatformDevice gmu_device, gpu_device;
  AdrenoGmuRgmuPower power;
  std::vector<uint8_t> firmware = image(1024);

  explicit World(uint64_t gmu_bytes = 0x30000) : gmu("gmu", gmu_bytes), info(*find_chip(0x06010200, {})), rgmu(gmu, gpu, kGmuOffset, time) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset};
    if (map.bind(info, PowerControl::Rgmu, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    irq.bind(map);
    gmu.define(g(reg::gmu::kGmuAoHostInterruptClr)).clears(g(reg::gmu::kGmuAoHostInterruptStatus));
    (void)gmu_device.name.assign("rgmu@506a000");
    (void)gpu_device.name.assign("gpu@5000000");
    using Kind = driver::PlatformReferenceKind;
    add(gmu_device, Kind::Clock, "gmu");
    add(gmu_device, Kind::Clock, "core");
    add(gmu_device, Kind::PowerDomain, "cx");
    power.bind(map, info, time, {&resources, &gmu_device, &gpu_device, {}, nullptr}, irq, lines);
  }
  uint64_t g(uint32_t r) const { return map.gmu_byte(r); }
  ConstByteView fw() const { return ConstByteView(firmware.data(), firmware.size()); }
};

void test_start() {
  using namespace reg::gmu;
  using namespace rgmu_reg;
  World w;
  const uint64_t before = w.time.now_us();
  const RgmuStartReport report = rgmu_start(w.map, w.info, w.fw(), true, w.time, w.irq);
  CHECK(report.ok() && report.firmware_version == 0x01020304 && (report.init_result & 1));
  CHECK(w.rgmu.violations.empty() && w.rgmu.starts == 1 && w.rgmu.running);
  CHECK(w.time.now_us() - before >= 500 && w.time.now_us() - before <= 600);
  // The firmware went into the ITCM word by word, after the retention write.
  CHECK(w.gmu.peek(w.g(kGmuCm3ItcmStart)) == 0xa5000000u && w.gmu.peek(w.g(kGmuCm3ItcmStart + 1023)) == 0xa50003ffu);
  CHECK(w.gmu.wrote_in_order({{w.g(kGmuGeneral7), 1}, {w.g(kGmuCm3ItcmStart), 0xa5000000u}, {w.g(kGmuCm3ItcmStart + 1023), 0xa50003ffu},
                              {w.g(kGmuPwrColInterFrameHyst), 0xa1680}, {w.g(kGmuPwrColInterFrameCtrl), 1},
                              {w.g(kRgmuCxIntrGenEn), 0x20060}, {w.g(kGmuAoInterruptEn), 0x8}, {w.g(kGmuHost2gmuIntrEn2), 0x00ff0000},
                              {w.g(kGmuHost2gmuIntrEn3), 0xff000000}, {w.g(kGmuAhbFenceRange0), 0x80a008a0}, {w.g(kGmuAoAhbFenceCtrl), 0},
                              {w.g(kGmuAoRgmuGlmHwCrcDisable), 0}, {w.g(kRgmuCxPccCtrl), 0}, {w.g(kRgmuCxPccCtrl), 1},
                              {w.g(kGmuGmu2hostIntrClr), 0xffffffff}, {w.g(kGmuAoHostInterruptClr), 0xffffffff},
                              {w.g(kGmuGmu2hostIntrMask), 0x00ffffff}, {w.g(kGmuAoHostInterruptMask), 0xfffffff7}}));
  // Without IFPC the inter-frame registers are left alone.
  World plain;
  CHECK(rgmu_start(plain.map, plain.info, plain.fw(), false, plain.time, plain.irq).ok());
  CHECK(plain.gmu.writes_to(plain.g(kGmuPwrColInterFrameCtrl)).empty() && plain.gmu.writes_to(plain.g(kGmuPwrColInterFrameHyst)).empty());
}

void test_start_failures() {
  using namespace rgmu_reg;
  {
    World w;
    const ChipInfo& a630 = *find_chip(0x06030001, {});
    CHECK(rgmu_start(w.map, a630, w.fw(), false, w.time, w.irq).status == RgmuStatus::NotRgmu);
    CHECK(w.gmu.write_count() == 0);
  }
  {
    World w(0x26d00);   // reaches the AO block (AO_SPARE_CNTL) but not the GLM registers
    CHECK(rgmu_start(w.map, w.info, w.fw(), false, w.time, w.irq).status == RgmuStatus::Window);
    CHECK(w.gmu.write_count() == 0);
  }
  {
    World w;
    for (size_t bytes : {size_t{0}, size_t{6}, size_t{0x8004}}) {
      std::vector<uint8_t> bad(bytes, 0x11);
      CHECK(rgmu_start(w.map, w.info, ConstByteView(bad.data(), bad.size()), false, w.time, w.irq).status == RgmuStatus::BadImage);
    }
    CHECK(w.gmu.write_count() == 0);
  }
  {
    World w;
    w.rgmu.never_init = true;
    const uint64_t before = w.time.now_us();
    const RgmuStartReport report = rgmu_start(w.map, w.info, w.fw(), false, w.time, w.irq);
    CHECK(report.status == RgmuStatus::InitTimeout && report.init_result == 0);
    CHECK(w.time.now_us() - before >= 100'000 && w.time.now_us() - before <= 100'200);
    CHECK(w.gmu.writes_to(w.g(kRgmuCxPccCtrl)) == (std::vector<uint64_t>{0, 1, 0}));   // halted again
    CHECK(w.gmu.writes_to(w.g(reg::gmu::kGmuGmu2hostIntrMask)).empty());               // nothing unmasked
    CHECK(!w.rgmu.running);
  }
}

void test_stop() {
  using namespace reg::gmu;
  using namespace rgmu_reg;
  {
    World w;
    CHECK(rgmu_start(w.map, w.info, w.fw(), true, w.time, w.irq).ok());
    w.gmu.poke_bits(w.g(kGmuAoRgmuGlmSleepCtrl), 0x80);
    w.gmu.clear_log();
    w.gpu.clear_log();
    const RgmuStopReport report = rgmu_stop(w.map, true, w.time);
    CHECK(report.ok() && w.rgmu.gx_off() && !rgmu_gx_is_on(w.map));
    CHECK(w.gmu.wrote_in_order({{w.g(kGmuCxGmuPowerCounterEnable), 0}, {w.g(kGmuAoRgmuGlmHwCrcDisable), 1}, {w.g(kGmuAoRgmuGlmSleepCtrl), 0}}));
    CHECK(w.gpu.wrote_exactly({{W(reg::gpu::kGbifHalt), 2}, {W(reg::gpu::kGbifHalt), 0}, {W(kRbbmBlockGxRetentionCntl), 0}}));
  }
  {
    World w;   // every wait runs out; every step still runs
    CHECK(rgmu_start(w.map, w.info, w.fw(), true, w.time, w.irq).ok());
    w.rgmu.bcl_stuck = w.rgmu.gbif_stuck = w.rgmu.gx_stuck = true;
    const uint64_t before = w.time.now_us();
    const RgmuStopReport report = rgmu_stop(w.map, true, w.time);
    CHECK(report.bcl_timeout && report.gbif_timeout && report.gx_timeout && !report.ok());
    const uint64_t spent = w.time.now_us() - before;
    CHECK(spent >= 10'000 + 100'000 + 100'000 && spent <= 210'000 + 400);
    CHECK(w.gpu.writes_to(W(kRbbmBlockGxRetentionCntl)) == (std::vector<uint64_t>{0}));
    CHECK(w.gpu.writes_to(W(reg::gpu::kGbifHalt)) == (std::vector<uint64_t>{2, 0}));
  }
  {
    World w;   // without IFPC no GX wait
    CHECK(rgmu_start(w.map, w.info, w.fw(), false, w.time, w.irq).ok());
    w.rgmu.gx_stuck = true;
    const uint64_t before = w.time.now_us();
    CHECK(rgmu_stop(w.map, false, w.time).ok());
    CHECK(w.time.now_us() - before < 1'000);
    CHECK(rgmu_gx_is_on(w.map));
  }
}

void test_interrupts() {
  using namespace reg::gmu;
  World w;
  CHECK(rgmu_start(w.map, w.info, w.fw(), false, w.time, w.irq).ok());
  CHECK(!w.irq.on_oob_line() && !w.irq.on_rgmu_line());
  // An OOB acknowledgement alone is not an error (the OOB code polls it).
  w.rgmu.raise_error(1u << 16);
  CHECK(!w.irq.on_oob_line());
  CHECK(w.gmu.peek(w.g(kGmuGmu2hostIntrInfo)) == 1u << 16);
  w.gmu.poke(w.g(kGmuGmu2hostIntrInfo), 0);
  w.rgmu.raise_error(1u << 24);
  CHECK(w.irq.on_oob_line());
  CHECK(w.irq.take_faults() == kRgmuFaultFirmware && w.irq.take_faults() == 0);
  CHECK(w.gmu.peek(w.g(kGmuGmu2hostIntrInfo)) == 0 && w.irq.error_messages() == 1 && w.irq.unhandled() == 0);
  w.rgmu.raise_error(1u << 26 | 1u << 17);
  CHECK(w.irq.on_oob_line());
  CHECK(w.irq.take_faults() == 0 && w.irq.unhandled() == 1 && w.irq.last_error_bits() == 1u << 26);
  CHECK(w.gmu.peek(w.g(kGmuGmu2hostIntrInfo)) == 1u << 17);   // the acknowledgement bit is left for the OOB poll
  // FENCE_ERR on the AO line, with AHB_FENCE_STATUS kept.
  w.gmu.poke(w.g(kGmuAhbFenceStatus), 0x13);
  w.gmu.poke(w.g(kGmuAoHostInterruptStatus), 1u << 3);
  CHECK(w.irq.on_rgmu_line());
  CHECK(w.irq.fence_errors() == 1 && w.irq.last_fence_status() == 0x13 && w.gmu.peek(w.g(kGmuAoHostInterruptStatus)) == 0);
  w.gmu.poke(w.g(kGmuAoHostInterruptStatus), 1u << 0);
  CHECK(w.irq.on_rgmu_line() && w.irq.unhandled() == 2);
  // The fault halt: core held, fence allowed.
  w.gmu.poke(w.g(kGmuAoAhbFenceCtrl), 1);
  rgmu_fault_halt(w.map);
  CHECK(!w.rgmu.running && w.gmu.peek(w.g(kGmuAoAhbFenceCtrl)) == 0);
  w.irq.mask_all();
  CHECK(w.gmu.peek(w.g(kGmuGmu2hostIntrMask)) == 0xffffffff && w.gmu.peek(w.g(kGmuAoHostInterruptMask)) == 0xffffffff);
}

void test_power_cycle() {
  World w;
  AdrenoGmuRgmuPower::Report report = w.power.power_up(w.fw(), true);
  CHECK(report.ok() && w.power.powered() && w.rgmu.running);
  CHECK(w.log.in_order({"power_on rgmu@506a000 cx", "clock_set_rate rgmu@506a000 gmu 200000000", "clock_enable rgmu@506a000 gmu",
                        "clock_enable rgmu@506a000 core"}));
  CHECK(w.lines.enabled[0] && w.lines.enabled[1]);
  CHECK(!w.power.power_up(w.fw(), true).ok());   // already up
  // OOB GPU with the RGMU bits (step 8 of the power-up), against the OOB side of the firmware model.
  drivertest::FakeAdrenoGmuFirmware oob_model(w.gmu, kGmuOffset, drivertest::FakeAdrenoGmuFirmware::Scheme::Rgmu);
  AdrenoGmuOob oob;
  oob.bind(w.map, w.time, PowerControl::Rgmu);
  CHECK(oob.set(OobRequest::Gpu) == OobStatus::Ok && oob_model.held_requests.count(16) == 1);
  CHECK(oob.clear(OobRequest::Gpu) == OobStatus::Ok && oob_model.held_requests.empty());
  w.log.clear();
  report = w.power.power_down();
  CHECK(report.ok() && report.stop.ok() && !w.power.powered() && w.resources.all_off() && w.resources.unbalanced == 0);
  CHECK(!w.lines.enabled[0] && !w.lines.enabled[1]);
  CHECK(w.log.in_order({"clock_disable rgmu@506a000 core", "clock_disable rgmu@506a000 gmu", "power_off rgmu@506a000 cx"}));
  CHECK(!w.power.power_down().ok());   // already down
  // A thousand cycles stay balanced.
  for (int i = 0; i < 1000; ++i) {
    if (!w.power.power_up(w.fw(), i & 1).ok()) CHECK(false);
    (void)w.power.power_down();
  }
  CHECK(w.resources.all_off() && w.resources.unbalanced == 0 && w.rgmu.violations.empty());
  // A failure at each resource step and at the start undoes everything.
  const char* failures[][2] = {{"power_on", "cx"}, {"clock_set_rate", "gmu"}, {"clock_enable", "gmu"}, {"clock_enable", "core"}};
  for (const auto& failure : failures) {
    w.resources.fail(failure[0], failure[1], ResourceStatus::Failed);
    report = w.power.power_up(w.fw(), false);
    CHECK(!report.ok() && report.resource == ResourceStatus::Failed && w.resources.all_off() && !w.power.powered());
    w.resources.clear_failures();
  }
  w.rgmu.never_init = true;
  w.lines.calls.clear();
  report = w.power.power_up(w.fw(), false);
  CHECK(report.failed == AdrenoGmuRgmuPower::Step::Start && report.start.status == RgmuStatus::InitTimeout);
  CHECK(w.resources.all_off() && w.lines.calls.empty());
  CHECK(w.gmu.peek(w.g(reg::gmu::kGmuGmu2hostIntrMask)) == 0xffffffff);
  // Recovery: halt, fence allowed, then down.
  w.rgmu.never_init = false;
  CHECK(w.power.power_up(w.fw(), false).ok());
  w.gmu.clear_log();
  report = w.power.recover();
  CHECK(!w.power.powered() && w.resources.all_off() && !w.rgmu.running);
  CHECK(w.gmu.wrote_in_order({{w.g(rgmu_reg::kRgmuCxPccCtrl), 0}, {w.g(reg::gmu::kGmuAoAhbFenceCtrl), 0},
                              {w.g(reg::gmu::kGmuGmu2hostIntrMask), 0xffffffff}}));
  // A chip that is not the RGMU is refused.
  AdrenoGmuRgmuPower other;
  CHECK(other.power_up(w.fw(), false).failed == AdrenoGmuRgmuPower::Step::Input);
}

}  // namespace

int main() {
  test_start();
  test_start_failures();
  test_stop();
  test_interrupts();
  test_power_cycle();
  if (g_failed) {
    printf("AdrenoGmuRgmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuRgmuTest: all passed\n");
  return 0;
}
