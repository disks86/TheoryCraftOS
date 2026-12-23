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

// The power side of the GMU-wrapper parts (AdrenoA6xxWrapperPower; docs/Hardware/Qualcomm/AdrenoA6xx.md 15.2, 15.5, 15.6 step 3) against the
// register model and the resource-control fake, on an A610 (SM6115) and an A619 "holi" (SM6375):
// - resume steps 1-4 in the documented order (OPP, cx, gx, the GPU node's clocks, the wrapper node's clocks; SPTPRAC on the holi only);
// - suspend steps 1-4: the GBIF bus halt with GX (the holi's RBBM_GPR0_CNTL halt first), the clocks, GX, the OPP and CX released;
// - a resource failure at every step, and a holi SPTPRAC that never reports on, leave nothing on;
// - force_off: the CX collapse through the domain provider (Ok, Timeout) and without one (Unsupported, never faked);
// - the frequency table from the core clock rate, and an incomplete configuration.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using driver::ResourceStatus;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x6a000;   // the wrapper node's `gmu` window at GPU base + 0x6a000 (4.1)
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

void add(driver::PlatformDevice& device, driver::PlatformReferenceKind kind, const char* name) {
  driver::PlatformReference reference;
  reference.kind = kind;
  (void)reference.name.assign(name);
  device.references[device.reference_count++] = reference;
}

class FakeDomains final : public adreno_gmu::IAdrenoGmuDomains {
 public:
  ResourceStatus force_off_and_wait(const driver::PlatformDevice& device, StringView domain, uint64_t timeout_us) override {
    calls.push_back(std::string(device.name.c_str()) + " " + std::string(domain.data(), domain.size()) + " " + std::to_string(timeout_us));
    return answer;
  }
  ResourceStatus synchronized_off(const driver::PlatformDevice&, StringView) override { return ResourceStatus::Unsupported; }
  std::vector<std::string> calls;
  ResourceStatus answer = ResourceStatus::Ok;
};

struct Board {
  RegisterModel gpu{"gpu", 0x40000};
  RegisterModel gmu{"gmu", 0x30000};
  drivertest::FakeDriverTime time;
  drivertest::EventLog log;
  drivertest::FakeResourceControl resources{log};
  driver::PlatformDevice gpu_device, gmu_device;
  ChipInfo chip;
  adreno_gmu::AdrenoGmuRegisterMap map;
  bool sptprac_answers = true;
  bool ok = true;

  Board(uint32_t chip_id, const char* soc) {
    StringView machine[1] = {StringView(soc)};
    ok &= find_chip(chip_id, ArrayView<const StringView>(machine, 1), &chip);
    (void)gpu_device.name.assign("gpu@5900000");
    (void)gmu_device.name.assign("gmu@596a000");
    using Kind = driver::PlatformReferenceKind;
    for (const char* clock : {"core", "iface", "mem_iface", "alt_mem_iface", "gmu", "xo"}) add(gpu_device, Kind::Clock, clock);
    add(gmu_device, Kind::Clock, "gmu");
    add(gmu_device, Kind::PowerDomain, "cx");
    add(gmu_device, Kind::PowerDomain, "gx");
    resources.set_rate(gpu_device, "core", 600'000'000);
    if (!ok) return;
    adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces;
    spaces.gpu = &gpu;
    spaces.gmu = &gmu;
    spaces.gmu_offset = kGmuOffset;
    ok &= map.bind(*chip.gmu, adreno_gmu::PowerControl::Wrapper, spaces) == adreno_gmu::AdrenoGmuRegisterMap::Status::Ok;
    // 15.5: the acknowledges follow the requests; the holi's GX reset status answers its RBBM_GPR0_CNTL halt.
    gpu.define(W(kRbbmGbifHalt)).on_write([this](uint64_t v) { gpu.poke(W(kRbbmGbifHaltAck), v & 1); });
    gpu.define(W(kGbifHalt)).on_write([this](uint64_t v) { gpu.poke(W(kGbifHaltAck), v & 3); });
    gpu.define(W(kRbbmGpr0Cntl)).on_write([this](uint64_t v) { gpu.poke(W(kRbbmVbifGxResetStatus), v == 0x1e0 ? 0xf0 : 0); });
    // 15.2: SPTPRAC power on answers (status & 0x38) == 0x28, power off bit 2.
    const uint64_t control = map.gmu_byte(adreno_gmu::reg::gmu::kGmuGxSptpracPowerControl);
    const uint64_t status = map.gmu_byte(adreno_gmu::reg::gmu::kGmuSptpracPwrClkStatusA6xx);
    gmu.define(control).on_write([this, status](uint64_t v) {
      if (!sptprac_answers) return;
      if (v == adreno_gmu::kSptpracPowerOn) gmu.poke(status, 0x28);
      if (v == adreno_gmu::kSptpracPowerOff) gmu.poke(status, 0x4);
    });
    if (!ok) printf("board setup failed for %08x\n", chip_id);
  }

  WrapperPowerConfig config(adreno_gmu::IAdrenoGmuDomains* domains = nullptr) {
    WrapperPowerConfig c;
    c.map = &map;
    c.chip = chip;
    c.time = &time;
    c.platform.resources = &resources;
    c.platform.gmu = &gmu_device;
    c.platform.gpu = &gpu_device;
    c.platform.domains = domains;
    CHECK(wrapper_frequency_table(resources, gpu_device, &c.table));
    c.target_hz = c.table.max_hz();
    return c;
  }
};

const std::vector<std::string> kUpOrder = {
    "set_operating_point gpu@5900000 600000000 0", "power_on gmu@596a000 cx", "power_on gmu@596a000 gx",
    "clock_enable gpu@5900000 core", "clock_enable gpu@5900000 iface", "clock_enable gpu@5900000 mem_iface",
    "clock_enable gpu@5900000 alt_mem_iface", "clock_enable gpu@5900000 gmu", "clock_enable gpu@5900000 xo", "clock_enable gmu@596a000 gmu"};

void test_frequency_table() {
  Board b(0x06010000, "qcom,sm6115");
  adreno_gmu::FrequencyTable table;
  CHECK(wrapper_frequency_table(b.resources, b.gpu_device, &table));
  CHECK(table.count == 2 && table.entry[0].hz == 0 && table.entry[1].hz == 600'000'000 && table.max_hz() == 600'000'000);
  b.resources.set_rate(b.gpu_device, "core", 0);
  CHECK(!wrapper_frequency_table(b.resources, b.gpu_device, &table));
}

void test_a610_cycle() {
  Board b(0x06010000, "qcom,sm6115");
  CHECK(b.ok);
  AdrenoA6xxWrapperPower power(b.config());
  CHECK(!power.powered());
  power.power_down();   // (off: nothing happens)
  CHECK(b.log.events.empty());
  CHECK(power.power_up() && power.powered() && power.last_failure() == WrapperFailure::None && power.power_ups() == 1);
  CHECK(b.log.in_order(kUpOrder));
  CHECK(b.resources.powered(b.gmu_device, "cx") && b.resources.powered(b.gmu_device, "gx"));
  // No SPTPRAC on the A610 (15.2 resume step 4 is the holi's), no LLC (9.6 step 1).
  CHECK(b.gmu.writes_to(b.map.gmu_byte(adreno_gmu::reg::gmu::kGmuGxSptpracPowerControl)).empty());
  // A second power_up changes nothing.
  b.log.clear();
  CHECK(power.power_up() && b.log.events.empty() && power.power_ups() == 1);
  // Suspend steps 1-4: the GBIF halt with GX, then everything released.
  b.gpu.clear_log();
  power.power_down();
  CHECK(!power.powered() && b.resources.all_off() && b.resources.unbalanced == 0);
  CHECK(b.gpu.wrote_in_order({{W(kRbbmGbifHalt), 1}, {W(kGbifHalt), 1}, {W(kGbifHalt), 2}, {W(kGbifHalt), 0}}));
  CHECK(b.gpu.writes_to(W(kRbbmGpr0Cntl)).empty());
  CHECK(power.last_halt().result == adreno_gmu::HaltResult::Ok);
  CHECK(b.log.in_order({"clock_disable gpu@5900000 core", "clock_disable gmu@596a000 gmu", "power_off gmu@596a000 gx",
                        "set_operating_point gpu@5900000 0 0", "power_off gmu@596a000 cx"}));
  // Up and down again: balanced.
  CHECK(power.power_up() && power.power_ups() == 2);
  power.power_down();
  CHECK(b.resources.all_off() && b.resources.unbalanced == 0);
}

void test_failures_undo() {
  Board b(0x06010000, "qcom,sm6115");
  AdrenoA6xxWrapperPower power(b.config());
  const char* failures[][2] = {{"set_operating_point", ""}, {"power_on", "cx"},        {"power_on", "gx"},
                               {"clock_enable", "core"},    {"clock_enable", "iface"}, {"clock_enable", "mem_iface"},
                               {"clock_enable", "alt_mem_iface"}, {"clock_enable", "xo"}};
  for (const auto& failure : failures) {
    b.resources.fail(failure[0], failure[1], ResourceStatus::Timeout);
    CHECK(!power.power_up());
    CHECK(!power.powered() && power.last_failure() == WrapperFailure::Resource && power.last_resource() == ResourceStatus::Timeout);
    CHECK(b.resources.all_off() && b.resources.unbalanced == 0);
    b.resources.clear_failures();
  }
  // The wrapper node's own clock (the last step).
  b.resources.fail("clock_enable", "gmu", ResourceStatus::Failed, true);
  CHECK(!power.power_up() && b.resources.all_off() && power.last_resource() == ResourceStatus::Failed);
  b.resources.clear_failures();
  CHECK(power.power_up() && power.last_failure() == WrapperFailure::None);
  power.power_down();
  CHECK(b.resources.all_off());
}

void test_holi() {
  Board b(0x06010901, "qcom,sm6375");
  CHECK(b.ok);
  AdrenoA6xxWrapperPower power(b.config());
  const uint64_t control = b.map.gmu_byte(adreno_gmu::reg::gmu::kGmuGxSptpracPowerControl);
  CHECK(power.power_up() && power.powered());
  CHECK(b.log.in_order(kUpOrder));
  CHECK(b.gmu.writes_to(control) == std::vector<uint64_t>({adreno_gmu::kSptpracPowerOn}));
  // Suspend: the holi halt (RBBM_GPR0_CNTL, its GX reset status) before the GBIF steps, SPTPRAC off with the GDSC retention bit.
  b.gpu.clear_log();
  b.gmu.clear_log();
  power.power_down();
  CHECK(b.gpu.wrote_in_order({{W(kRbbmGpr0Cntl), 0x1e0}, {W(kGbifHalt), 1}, {W(kGbifHalt), 2}, {W(kGbifHalt), 0}}));
  CHECK(b.gmu.writes_to(control) == std::vector<uint64_t>({adreno_gmu::kSptpracPowerOff}));
  CHECK(!power.sptprac_off_failed() && b.resources.all_off());
  // SPTPRAC never reports on: the power-up fails and nothing stays on (the bus was halted on the way down).
  b.gmu.poke(b.map.gmu_byte(adreno_gmu::reg::gmu::kGmuSptpracPwrClkStatusA6xx), 0);
  b.sptprac_answers = false;
  CHECK(!power.power_up() && !power.powered() && power.last_failure() == WrapperFailure::Sptprac);
  CHECK(b.resources.all_off() && b.resources.unbalanced == 0);
  CHECK(b.time.total_delay_us() >= 100);   // it waited the documented 100 us
  b.sptprac_answers = true;
  CHECK(power.power_up());
  power.power_down();
  CHECK(b.resources.all_off());
}

void test_force_off() {
  {
    // No domain provider: the GPU goes down, the collapse is reported as not confirmed.
    Board b(0x06010000, "qcom,sm6115");
    AdrenoA6xxWrapperPower power(b.config());
    CHECK(power.power_up());
    power.force_off();
    CHECK(!power.powered() && b.resources.all_off() && power.last_collapse() == ResourceStatus::Unsupported);
    // Forced off while already off: still asks for the collapse, touches no resource.
    b.log.clear();
    power.force_off();
    CHECK(b.log.events.empty() && power.last_collapse() == ResourceStatus::Unsupported);
    CHECK(power.power_up());
    power.power_down();
  }
  {
    Board b(0x06010000, "qcom,sm6115");
    FakeDomains domains;
    AdrenoA6xxWrapperPower power(b.config(&domains));
    CHECK(power.power_up());
    power.force_off();
    CHECK(!power.powered() && b.resources.all_off() && power.last_collapse() == ResourceStatus::Ok);
    CHECK(domains.calls == std::vector<std::string>({"gmu@596a000 cx 1000000"}));
    domains.answer = ResourceStatus::Timeout;
    CHECK(power.power_up());
    power.force_off();
    CHECK(power.last_collapse() == ResourceStatus::Timeout && b.resources.all_off());
  }
}

void test_incomplete_config() {
  Board b(0x06010000, "qcom,sm6115");
  WrapperPowerConfig c = b.config();
  c.table.count = 1;   // only the 0 Hz level
  AdrenoA6xxWrapperPower power(c);
  CHECK(!power.power_up() && power.last_failure() == WrapperFailure::Config && b.log.events.empty());
  power.force_off();
  CHECK(power.last_collapse() == ResourceStatus::Failed && b.log.events.empty());
  WrapperPowerConfig none;
  AdrenoA6xxWrapperPower empty(none);
  CHECK(!empty.power_up() && empty.last_failure() == WrapperFailure::Config);
  CHECK(StringView(wrapper_failure_name(WrapperFailure::Sptprac)).equals("SPTPRAC did not power on"));
}

}  // namespace

int main() {
  test_frequency_table();
  test_a610_cycle();
  test_failures_undo();
  test_holi();
  test_force_off();
  test_incomplete_config();
  if (g_failed != 0) {
    printf("AdrenoA6xxPowerTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxPowerTest: all passed\n");
  return 0;
}
