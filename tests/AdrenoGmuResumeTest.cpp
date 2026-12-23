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

// The GMU power cycle (AdrenoGmu/AdrenoGmuResume, docs/Hardware/Qualcomm/AdrenoGmu.md sections 7.2, 15.5, 15.11 and 15.12) against register
// models, the GMU firmware model and the resource-control model: the resume order of clocks, domains, bandwidth and interrupts, a failure at every
// resource step and at the firmware and HFI starts with the exact undo, slumber cycles that leave nothing on, recovery, and the wrapper power path.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <utility>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuMemory.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuResume.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::FakeAdrenoGmuFirmware;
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

struct Domains final : IAdrenoGmuDomains {
  std::vector<std::string> calls;
  ResourceStatus answer = ResourceStatus::Ok;
  ResourceStatus force_off_and_wait(const driver::PlatformDevice&, StringView domain, uint64_t timeout_us) override {
    calls.push_back("force_off " + std::string(domain.data(), domain.size()) + " " + std::to_string(timeout_us));
    return answer;
  }
  ResourceStatus synchronized_off(const driver::PlatformDevice&, StringView domain) override {
    calls.push_back("sync_off " + std::string(domain.data(), domain.size()));
    return answer;
  }
};

void add(driver::PlatformDevice& device, driver::PlatformReferenceKind kind, const char* name) {
  driver::PlatformReference reference;
  reference.kind = kind;
  (void)reference.name.assign(name);
  device.references[device.reference_count++] = reference;
}

void put32(std::vector<uint8_t>& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
void block(std::vector<uint8_t>& out, uint32_t address, uint32_t bytes, uint32_t type, uint32_t value) {
  put32(out, address);
  put32(out, bytes);
  put32(out, type);
  put32(out, value);
  for (uint32_t i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(0x10 + i));
}

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  RegisterModel cx{"cx_mem", 0x2000};
  drivertest::FakeDriverTime time;
  drivertest::EventLog log;
  drivertest::FakeResourceControl resources{log};
  driver::PlatformDevice gmu_device, gpu_device;
  const ChipInfo& info;
  PowerControl power;
  AdrenoGmuRegisterMap map;
  FakeAdrenoGmuFirmware firmware;
  drivertest::FakeAdrenoGmuMemory memory;
  drivertest::FakeAdrenoGmuSecureWorld secure;
  drivertest::FakeAdrenoGmuLlcc llcc;
  AdrenoGmuBuffers buffers;
  AdrenoGmuHfiQueues queues;
  AdrenoGmuHfiChannel channel;
  AdrenoGmuOob oob;
  AdrenoGmuRpmh rpmh;
  AdrenoGmuInterrupts interrupts;
  AdrenoGmuLlc llc;
  Lines lines;
  Domains domains;
  std::vector<uint8_t> file;
  AdrenoGmuImage image;
  FrequencyTable gpu_table, gmu_table;
  BandwidthLevels levels;
  BandwidthTable bandwidth{};
  uint32_t gx_votes[4] = {0, 0x100, 0x200, 0x300}, cx_votes[2] = {0, 0x10}, dependency_votes[4] = {0xffffffff, 0xfffc01ff, 0xfffc02ff, 0xfffc03ff};
  AdrenoGmuDcvs dcvs;
  AdrenoGmuPowerCycle cycle;
  ResumeInput input;

  explicit World(uint32_t id)
      : info(*find_chip(id, {})), power(info.power),
        firmware(gmu, kGmuOffset, power == PowerControl::LegacyGmu ? FakeAdrenoGmuFirmware::Scheme::Legacy : FakeAdrenoGmuFirmware::Scheme::V2) {
    (void)gmu_device.name.assign("gmu@3d6a000");
    (void)gpu_device.name.assign("gpu@3d00000");
    using Kind = driver::PlatformReferenceKind;
    for (const char* clock : {"gmu", "cxo", "axi", "memnoc", "hub"}) add(gmu_device, Kind::Clock, clock);
    add(gmu_device, Kind::PowerDomain, "cx");
    add(gmu_device, Kind::PowerDomain, "gx");
    add(gpu_device, Kind::Interconnect, "gfx-mem");
    for (const char* clock : {"core", "iface"}) add(gpu_device, Kind::Clock, clock);

    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, &cx};
    if (map.bind(info, power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    if (buffers.allocate(info, power, memory) != AdrenoGmuBuffers::Status::Ok) printf("buffers failed\n");
    const IAdrenoGmuMemory::Mapping& hfi = buffers.buffer(AdrenoGmuBuffers::kHfi);
    if (!queues.init(hfi.host, hfi.gmu_address, power == PowerControl::LegacyGmu ? HfiVersion::V1 : HfiVersion::V2)) printf("queues failed\n");
    firmware.set_hfi_memory(hfi.host.data(), hfi.bytes, hfi.gmu_address);
    switch (rscc_location(info)) {
      case RsccLocation::Resource: firmware.attach_rscc(rscc, rsc_stop_status_bit(info), {}); break;
      case RsccLocation::GmuWindow: firmware.attach_rscc(gmu, rsc_stop_status_bit(info), {}, 0x23000); break;
      case RsccLocation::GpuBlock: firmware.attach_rscc(gpu, rsc_stop_status_bit(info), {}, 0x50000); break;
    }
    channel.bind(map, queues, time);
    oob.bind(map, time, power);
    interrupts.bind(map);
    if (power == PowerControl::LegacyGmu) {
      for (uint32_t i = 0; i < 16; ++i) put32(file, 0xc0de0000u + i);
      if (image.parse_raw(ConstByteView(file.data(), file.size())) != GmuImageStatus::Ok) printf("parse failed\n");
    } else {
      block(file, 0, 0, AdrenoGmuImage::kCoreVersion, 0x30020001);
      block(file, 0, 0x10, 0, 0);
      if (image.parse_blocks(ConstByteView(file.data(), file.size()), buffers.layout()) != GmuImageStatus::Ok) printf("parse failed\n");
    }
    gmu.poke(map.gmu_byte(reg::gmu::kGmuCoreFwVersion), 0x30020001);
    gmu.poke(map.gmu_byte(reg::gmu::kGmuSptpracPwrClkStatusA6xx), 0x28);   // legacy SPTPRAC reports on, and GX on
    // Halt acknowledgements follow their requests.
    using namespace reg::gpu;
    for (auto pair : {std::pair<uint32_t, uint32_t>{kGbifHalt, kGbifHaltAck}, {map.set().rbbm_gbif_halt, map.set().rbbm_gbif_halt_ack},
                      {kVbifXinHaltCtrl0, kVbifXinHaltCtrl1}})
      gpu.define(W(pair.first)).on_write([this, pair](uint64_t v) { gpu.poke(W(pair.second), v); });

    gpu_table.count = 4;
    gpu_table.entry[1] = {300'000'000, 0, 2'000'000, 0, 0};
    gpu_table.entry[2] = {500'000'000, 0, 6'000'000, 0, 0};
    gpu_table.entry[3] = {800'000'000, 0, 12'000'000, 0, 0};
    gmu_table.count = 2;
    gmu_table.entry[1] = {200'000'000, 0, 0, 0, 0};
    build_bandwidth_levels(gpu_table, &levels);
    bandwidth.levels = 1;
    dcvs.bind({&info, power, &gpu_table, &levels, &map, &channel, &oob, &resources, &gpu_device, "gfx-mem"});
    llcc.scids = {{LlcSlice::Gpu, 3}};
    llc.bind(&llcc, info, power, true);

    const GmuControl control{&map, &info, power, default_idle_level(info), &time, &channel, &queues, &oob, &rpmh, &interrupts, &lines};
    cycle.bind(control, {&resources, &gmu_device, &gpu_device, "gfx-mem", &domains});
    input.start.chip = &info;
    input.start.power = power;
    input.start.idle = default_idle_level(info);
    input.start.image = &image;
    input.start.buffers = &buffers;
    input.start.top_gx_vote = 0x300;
    input.hfi.perf = {&gpu_table, &gmu_table, ArrayView<const uint32_t>(gx_votes, 4), ArrayView<const uint32_t>(cx_votes, 2),
                  ArrayView<const uint32_t>(dependency_votes, 4)};
    input.hfi.bandwidth = &bandwidth;
    input.dcvs = &dcvs;
    input.llc = &llc;
    input.secure = &secure;
    input.bandwidth_kbytes = 12'000'000;
    input.gmu_scales_bandwidth = gmu_scales_bandwidth(info, levels);
  }
  uint64_t g(uint32_t r) const { return map.gmu_byte(r); }
};

void test_resume_a740() {
  World w(0x43050a01);
  const ResumeReport report = w.cycle.resume(w.input);
  CHECK(report.ok() && report.start.ok() && report.hfi.result == HfiResult::Ok && report.dcvs == DcvsStatus::Ok);
  CHECK(report.secure.ok() && report.secure.ray_tracing && report.llc.gpu == 3);
  const std::string gmu = "gmu@3d6a000", gpu = "gpu@3d00000";
  CHECK(w.log.in_order({"power_on " + gmu + " cx", "power_on " + gmu + " gx", "clock_set_rate " + gmu + " gmu 200000000",
                        "clock_set_rate " + gmu + " hub 200000000", "clock_enable " + gmu + " gmu", "clock_enable " + gmu + " cxo",
                        "clock_enable " + gmu + " axi", "clock_enable " + gmu + " memnoc", "clock_enable " + gmu + " hub",
                        "set_bandwidth " + gpu + " gfx-mem 0 96000000", "set_bandwidth " + gpu + " gfx-mem 0 0"}));
  // The A740 lists BCMs: the GMU votes bandwidth, so the host vote was dropped after boot.
  CHECK(w.input.gmu_scales_bandwidth && !w.cycle.state().bandwidth && w.cycle.state().firmware_running);
  // Interrupts: AO unmasked before the firmware start, GMU2HOST after HFI start; both lines on.
  CHECK(w.gmu.wrote_in_order({{w.g(reg::gmu::kGmuAoHostInterruptMask), 0xffffffd6}, {w.g(reg::gmu::kGmuCm3Sysreset), 0},
                              {w.g(reg::gmu::kGmuGmu2hostIntrMask), 0xff7f7fff}}));
  CHECK(w.lines.enabled[0] && w.lines.enabled[1]);
  // The frequency was sent after HFI start (the last message), and the LLC programmed.
  CHECK(!w.firmware.received.empty() && w.firmware.received.back().id == kHfiGxBwPerfVote);
  CHECK(!w.gpu.writes_to(W(reg::gpu::kGbifScacheCntl1)).empty());
  // Secure init is not repeated at the next resume: a slumber and a second resume make one call in all.
  const SlumberReport stop = w.cycle.suspend({}, &w.llc);
  CHECK(stop.ok() && w.resources.all_off() && w.llcc.none_active() && w.cycle.suspends() == 1);
  CHECK(!w.lines.enabled[0] && !w.lines.enabled[1]);
  CHECK(w.cycle.resume(w.input).ok());
  CHECK(w.secure.calls.empty());   // the A740 needs no secure init at all
  // A thousand slumber/resume cycles leave nothing on and nothing unbalanced.
  for (int i = 0; i < 1000; ++i) {
    if (!w.cycle.suspend({}, &w.llc).ok() || !w.cycle.resume(w.input).ok()) {
      CHECK(false);
      break;
    }
  }
  (void)w.cycle.suspend({}, &w.llc);
  CHECK(w.resources.all_off() && w.resources.unbalanced == 0 && w.cycle.suspends() == 1002 && w.firmware.violations.empty());
}

void test_resume_failures_undo() {
  // A failure at every resource step leaves nothing on.
  const char* steps[][2] = {{"power_on", "cx"}, {"power_on", "gx"}, {"clock_set_rate", "gmu"}, {"clock_set_rate", "hub"},
                            {"clock_enable", "gmu"}, {"clock_enable", "memnoc"}, {"clock_enable", "hub"}, {"set_bandwidth", "gfx-mem"}};
  const ResumeStep expected[] = {ResumeStep::CxDomain, ResumeStep::GxDomain, ResumeStep::ClockRate, ResumeStep::ClockRate,
                                 ResumeStep::Clock,    ResumeStep::Clock,    ResumeStep::Clock,     ResumeStep::Bandwidth};
  for (uint32_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
    World w(0x43050a01);
    w.resources.fail(steps[i][0], steps[i][1], ResourceStatus::Failed);
    const ResumeReport report = w.cycle.resume(w.input);
    CHECK(report.failed == expected[i] && report.resource == ResourceStatus::Failed);
    CHECK(w.resources.all_off() && w.resources.unbalanced == 0 && w.firmware.boots_seen == 0);
    CHECK(!w.cycle.state().cx && !w.cycle.state().gx && w.cycle.state().clocks_enabled == 0);
    // The next try succeeds.
    CHECK(w.cycle.resume(w.input).ok());
  }
  {
    // Firmware start fails: the gmu line is disabled again, the RSC stopped, everything dropped.
    World w(0x43050a01);
    w.firmware.boots = false;
    const ResumeReport report = w.cycle.resume(w.input);
    CHECK(report.failed == ResumeStep::FirmwareStart && report.start.failed == GmuStartStep::Handshake);
    CHECK(w.resources.all_off() && !w.lines.enabled[0] && w.firmware.rsc_sleeps == 1);
    CHECK(w.log.contains("set_bandwidth gpu@3d00000 gfx-mem 0 0"));
  }
  {
    // HFI start fails (the performance table is refused).
    World w(0x43050a01);
    w.firmware.answers[kHfiPerfTable].error = 1;
    const ResumeReport report = w.cycle.resume(w.input);
    CHECK(report.failed == ResumeStep::HfiStart && report.hfi.result == HfiResult::Rejected && report.hfi.failed_message == kHfiPerfTable);
    CHECK(w.resources.all_off() && !w.lines.enabled[0] && !w.lines.enabled[1] && w.firmware.rsc_sleeps == 1);
  }
  {
    // A750: secure init is fatal when the call fails, and made once per boot when it works.
    World w(0x43051401);
    w.secure.init_registers = SecureStatus::Failed;
    ResumeReport report = w.cycle.resume(w.input);
    CHECK(report.failed == ResumeStep::SecureInit && report.secure.result == SecureInitReport::Result::CallFailed && w.resources.all_off());
    w.secure.init_registers = SecureStatus::Ok;
    w.cx.poke(W(reg::cx_misc::kCxMiscSwFuseValue), 4);
    report = w.cycle.resume(w.input);
    CHECK(report.ok() && report.secure.ray_tracing && w.cycle.booted_once());
    (void)w.cycle.suspend({}, &w.llc);
    CHECK(w.cycle.resume(w.input).ok() && w.secure.calls.size() == 2);   // the failed call and the one that worked
  }
  {
    // Incomplete input is refused before anything is touched.
    World w(0x43050a01);
    ResumeInput input = w.input;
    input.dcvs = nullptr;
    CHECK(w.cycle.resume(input).failed == ResumeStep::Input && w.log.size() == 0);
  }
}

void test_resume_a8xx_and_legacy() {
  {
    // A830: no GX reference while running; the slice mask is read; power down forces a synchronised GX off when GX is still on.
    World w(0x44050001);
    const ResumeReport report = w.cycle.resume(w.input);
    if (!report.ok()) printf("a830 resume: %s start %s hfi %s msg %u\n", resume_step_name(report.failed), gmu_start_step_name(report.start.failed),
                             hfi_result_name(report.hfi.result), report.hfi.failed_message);
    CHECK(report.ok() && report.slice_mask == (1u << w.info.max_slices) - 1 && !w.cycle.state().gx);
    CHECK(!w.log.contains("power_on gmu@3d6a000 gx"));
    // A forced off leaves GX on: power down forces the synchronised GX collapse.
    SlumberInput hung;
    hung.gmu_hung = true;
    const SlumberReport stop = w.cycle.suspend(hung, &w.llc);
    CHECK(stop.forced && w.domains.calls == std::vector<std::string>({"sync_off gx"}) && w.resources.all_off());
    // The orderly IFPC slumber: GX already off, no forced collapse.
    CHECK(w.cycle.resume(w.input).ok());
    w.gmu.poke(w.g(w.map.set().rpmh_power_state), 3);
    w.gmu.poke(w.g(w.map.set().gx_status), 0x3);
    CHECK(w.cycle.suspend({}, &w.llc).ok());
    CHECK(w.domains.calls.size() == 1 && w.resources.all_off());
  }
  {
    // A630 legacy: the legacy HFI sequence, no hub clock rate (the A630 family is not the A740 family: 150 MHz), the BOOT_SLUMBER request held.
    World w(0x06030001);
    const ResumeReport report = w.cycle.resume(w.input);
    CHECK(report.ok() && report.start.boot_slumber_held && report.hfi.result == HfiResult::Ok);
    CHECK(w.log.contains("clock_set_rate gmu@3d6a000 hub 150000000"));
    CHECK(w.firmware.received.size() >= 4 && w.firmware.received[0].id == kHfiInit);
    // The legacy DCVS went through registers and the host voted the bandwidth (no BCMs on the A630).
    CHECK(w.firmware.dcvs_requests == 1 && w.cycle.state().bandwidth);
  }
}

// Section 7.2 step 7 through the resume: allowed and reported by the hardware, the TCMs are not rewritten; legacy INIT says "warm".
void test_resume_warm_boot() {
  {
    World w(0x43050a01);
    w.input.allow_warm_boot = true;
    ResumeReport report = w.cycle.resume(w.input);   // retention register reads 0: cold
    CHECK(report.ok() && report.boot == GmuBootKind::Cold && report.start.loaded);
    (void)w.cycle.suspend({}, &w.llc);
    w.cx.poke(W(reg::cx_misc::kCxMiscTcmRetCntl), 1);
    report = w.cycle.resume(w.input);
    CHECK(report.ok() && report.boot == GmuBootKind::Warm && !report.start.loaded);
    (void)w.cycle.suspend({}, &w.llc);
    w.input.allow_warm_boot = false;   // not allowed: cold whatever the register says
    report = w.cycle.resume(w.input);
    CHECK(report.ok() && report.boot == GmuBootKind::Cold && report.start.loaded);
    (void)w.cycle.suspend({}, &w.llc);
    CHECK(w.resources.all_off() && w.resources.unbalanced == 0);
  }
  {
    World w(0x06030001);
    w.input.allow_warm_boot = true;
    w.gmu.poke(w.g(reg::gmu::kGmuGeneral7), 1);
    const ResumeReport report = w.cycle.resume(w.input);
    CHECK(report.ok() && report.boot == GmuBootKind::Warm && !report.start.loaded);
    CHECK(!w.firmware.received.empty() && w.firmware.received[0].id == kHfiInit && w.firmware.received[0].payload.size() == 4 &&
          w.firmware.received[0].payload[3] == 0);   // boot state 0 = warm
  }
}

void test_recovery() {
  {
    World w(0x43050a01);
    CHECK(w.cycle.resume(w.input).ok());
    const AdrenoGmuPowerCycle::RecoveryReport report = w.cycle.recover(true, &w.llc);
    CHECK(report.sqe_halted && report.stop.failed == SlumberStep::GmuHung && report.stop.forced);
    CHECK(report.cx_off == ResourceStatus::Ok && w.domains.calls.back() == "force_off cx 1000000");
    CHECK(w.gpu.writes_to(W(w.map.set().cp_sqe_cntl)) == std::vector<uint64_t>({3}));
    CHECK(w.resources.all_off() && w.llcc.none_active());
    CHECK(w.cycle.resume(w.input).ok());   // step 5
  }
  {
    // Not hung: slumber with GX halted; GX off means the SQE is left alone; no domain provider: reported, not faked.
    World w(0x43050a01);
    CHECK(w.cycle.resume(w.input).ok());
    w.gmu.poke(w.g(w.map.set().gx_status), 0x3);
    AdrenoGmuPowerCycle cycle;
    cycle.bind({&w.map, &w.info, w.power, IdleLevel::Active, &w.time, &w.channel, &w.queues, &w.oob, &w.rpmh, &w.interrupts, &w.lines},
               {&w.resources, &w.gmu_device, &w.gpu_device, "gfx-mem", nullptr});
    const AdrenoGmuPowerCycle::RecoveryReport report = cycle.recover(false, nullptr);
    CHECK(!report.sqe_halted && report.stop.ok() && report.cx_off == ResourceStatus::Unsupported);
    CHECK(w.gpu.writes_to(W(w.map.set().rbbm_gbif_halt)) == std::vector<uint64_t>({1}));
  }
}

void test_wrapper() {
  RegisterModel gpu{"gpu", 0x90000}, gmu{"gmu", 0x30000};
  drivertest::FakeDriverTime time;
  drivertest::EventLog log;
  drivertest::FakeResourceControl resources{log};
  driver::PlatformDevice gmu_device, gpu_device;
  (void)gmu_device.name.assign("gmu@596a000");
  (void)gpu_device.name.assign("gpu@5900000");
  using Kind = driver::PlatformReferenceKind;
  for (const char* clock : {"gmu", "cxo"}) add(gmu_device, Kind::Clock, clock);
  add(gmu_device, Kind::PowerDomain, "cx");
  add(gmu_device, Kind::PowerDomain, "gx");
  for (const char* clock : {"core", "iface", "mem"}) add(gpu_device, Kind::Clock, clock);
  const ChipInfo& a619 = *find_chip(0x06010900, {});
  AdrenoGmuRegisterMap map;
  AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset};
  CHECK(map.bind(a619, PowerControl::Wrapper, spaces) == AdrenoGmuRegisterMap::Status::Ok);
  using namespace reg::gpu;
  for (auto pair : {std::pair<uint32_t, uint32_t>{kGbifHalt, kGbifHaltAck}, {map.set().rbbm_gbif_halt, map.set().rbbm_gbif_halt_ack},
})
    gpu.define(W(pair.first)).on_write([&gpu, pair](uint64_t v) { gpu.poke(W(pair.second), v); });
  gpu.define(W(kRbbmGpr0Cntl)).on_write([&gpu](uint64_t v) { gpu.poke(W(kRbbmVbifGxResetStatus), v == 0x1e0 ? 0xf0 : 0); });
  gmu.poke(map.gmu_byte(reg::gmu::kGmuSptpracPwrClkStatusA6xx), 0x28);
  FrequencyTable table;
  table.count = 3;
  table.entry[1] = {320'000'000, 0, 0, 0, 0};
  table.entry[2] = {600'000'000, 0, 0, 0, 0};
  AdrenoGmuWrapperPower power;
  power.bind(map, a619, time, {&resources, &gmu_device, &gpu_device, {}, nullptr});
  AdrenoGmuWrapperPower::Report report = power.power_up(table, 400'000'000, nullptr);
  CHECK(report.ok() && !report.sptprac_failed && power.powered());
  CHECK(log.in_order({"set_operating_point gpu@5900000 600000000 0", "power_on gmu@596a000 cx", "power_on gmu@596a000 gx",
                      "clock_enable gpu@5900000 core", "clock_enable gpu@5900000 mem", "clock_enable gmu@596a000 gmu",
                      "clock_enable gmu@596a000 cxo"}));
  CHECK(gmu.writes_to(map.gmu_byte(reg::gmu::kGmuGxSptpracPowerControl)) == std::vector<uint64_t>({kSptpracPowerOn}));
  gmu.poke(map.gmu_byte(reg::gmu::kGmuSptpracPwrClkStatusA6xx), 0x4);
  log.clear();
  report = power.power_down(nullptr);
  CHECK(report.ok() && !power.powered() && resources.all_off() && resources.unbalanced == 0);
  CHECK(log.in_order({"clock_disable gpu@5900000 mem", "clock_disable gpu@5900000 core", "clock_disable gmu@596a000 cxo",
                      "clock_disable gmu@596a000 gmu", "power_off gmu@596a000 gx", "set_operating_point gpu@5900000 0 0",
                      "power_off gmu@596a000 cx"}));
  // The holi GX reset, the GBIF halt with GX, SPTPRAC off; no software reset on this path.
  CHECK(gpu.wrote_in_order({{W(kRbbmGpr0Cntl), 0x1e0}, {W(map.set().rbbm_gbif_halt), 1}, {W(kGbifHalt), 1}, {W(kGbifHalt), 2}, {W(kGbifHalt), 0}}));
  CHECK(gpu.writes_to(W(map.set().rbbm_sw_reset_cmd)).empty());
  // A failure at each step undoes the earlier ones.
  const char* failures[][2] = {{"power_on", "cx"}, {"power_on", "gx"}, {"clock_enable", "core"}, {"clock_enable", "mem"},
                               {"clock_enable", "gmu"}, {"clock_enable", "cxo"}};
  for (const auto& failure : failures) {
    resources.fail(failure[0], failure[1], ResourceStatus::Failed);
    CHECK(!power.power_up(table, 400'000'000, nullptr).ok() && resources.all_off() && !power.powered());
    resources.clear_failures();
  }
  // Recovery: bus halt, reset asserted then released (the A619 has a reset line).
  gpu.clear_log();
  (void)power.reset();
  CHECK(gpu.writes_to(W(map.set().rbbm_sw_reset_cmd)) == std::vector<uint64_t>({1, 0}));
}

}  // namespace

int main() {
  test_resume_a740();
  test_resume_failures_undo();
  test_resume_a8xx_and_legacy();
  test_resume_warm_boot();
  test_recovery();
  test_wrapper();
  if (g_failed) {
    printf("AdrenoGmuResumeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuResumeTest: all passed\n");
  return 0;
}
