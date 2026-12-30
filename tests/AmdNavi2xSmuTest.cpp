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

// Host test of the SMU path of GC 10.3 (docs/Hardware/AMD/Navi2x.md 15.1, 15.4, 15.6, 15.7; FirmwarePspSmu.md 6.5, 6.8, 7.3, 15.4, 15.6,
// 15.9, 15.10) against the firmware unit's PMFW model (tests/FakeAmdFwSmu.hpp, unchanged): the back end per MP1 version, the firmware
// device over the discovery table and the NBIO SMN pair, the bring-up with this chip's hooks (DPM level tables, APU power-up, thermal
// range), the metrics temperatures, the GFXOFF vote with CPU-access holds (also from four threads), the resets and the suspend plan, and
// the failure paths (no mailbox, refused messages, allocation failure, a dead device).
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "FakeAmdNavi2xSmu.hpp"
#include "FakeAmdNavi2xNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"

using namespace hardware::amd_navi2x;
namespace fw = hardware::amd_fw;
namespace sw = hardware::amd_fw::swsmu;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwSmu;
using amd_fw_test::SentMessage;
using hardware::amd_core::DiscoveryTable;
using fw::SmuStatus;
using navi2xtest::Rig;
using navi2xtest::v;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_backends() {
  sw::Backend b = sw::Backend::Count;
  for (uint8_t r : {7, 11, 12, 13}) {
    CHECK(navi2x_smu_backend(v(11, 0, r), &b));
    CHECK(b == sw::Backend::SiennaCichlid);
  }
  CHECK(!navi2x_smu_backend(v(11, 0, 0), &b));   // Navi 10: not this family
  CHECK(navi2x_smu_backend(v(11, 5, 0), &b) && b == sw::Backend::Vangogh);
  CHECK(navi2x_smu_backend(v(11, 5, 2), &b) && b == sw::Backend::Vangogh);
  CHECK(!navi2x_smu_backend(v(11, 5, 1), &b));
  for (uint8_t r : {1, 3, 8}) {
    CHECK(navi2x_smu_backend(v(13, 0, r), &b));
    CHECK(b == sw::Backend::YellowCarp);
  }
  CHECK(navi2x_smu_backend(v(13, 0, 5), &b) && b == sw::Backend::Smu13_0_5);
  CHECK(!navi2x_smu_backend(v(13, 0, 0), &b));
  CHECK(!navi2x_smu_backend(v(13, 0, 4), &b));
  CHECK(dpm_feature_of(sw::Clock::Vclk, false) == sw::Feature::MmDpmPg);
  CHECK(dpm_feature_of(sw::Clock::Dclk, true) == sw::Feature::VcnDpm);
  CHECK(dpm_feature_of(sw::Clock::Gfxclk, false) == sw::Feature::DpmGfxclk);
  CHECK(fw_version(v(11, 0, 7)) == fw::ip(11, 0, 7));
}

void test_setup() {
  {
    Rig rig(v(10, 3, 0), v(11, 0, 7), false);
    CHECK(rig.status == SmuSetupStatus::kOk);
    CHECK(rig.setup.traits.backend == sw::Backend::SiennaCichlid);
    CHECK(rig.smu->pmfw_running());
    rig.gpu.smn[fw::mp1_smn(rig.setup.traits.firmware_flags)] = 0;
    CHECK(!rig.smu->pmfw_running());
  }
  {
    Rig rig(v(10, 3, 0), v(13, 0, 0), false);   // an MP1 version of another family
    CHECK(rig.status == SmuSetupStatus::kNotNavi2x);
  }
  {  // MP1 segments missing: the mailbox cannot be reached.
    FakeAmdFwGpu gpu;
    SmuSetup setup;
    CHECK(prepare_smu(gpu, v(10, 3, 0), v(11, 0, 7), v(0, 0, 0), false, false, 0, &setup) == SmuSetupStatus::kNoMailbox);
  }
  CHECK(smu_setup_status_name(SmuSetupStatus::kNoMailbox) != nullptr);
}

struct Memory final : IFwMemory {
  void hdp_flush() override { ++flushes; }
  void hdp_invalidate() override { ++invalidates; }
  bool allocate(uint64_t bytes, uint64_t, fw::Placement, fw::GpuBuffer* out) override {
    ++allocations;
    storage.assign(bytes, 0);
    out->cpu = ByteView(storage.data(), bytes);
    out->gpu_address = 0x8000'0000'0000;
    return true;
  }
  void release(fw::GpuBuffer& buffer) override {
    if (buffer.valid()) ++releases;
    buffer = fw::GpuBuffer{};
  }
  uint64_t vram_bytes() const override { return 16ull << 30; }
  int flushes = 0, invalidates = 0, allocations = 0, releases = 0;
  std::vector<uint8_t> storage;
};

void test_fw_device() {
  auto table = std::make_unique<DiscoveryTable>();
  table->valid = true;
  auto add = [&](hardware::amd_core::Ip ip, std::initializer_list<uint32_t> bases, uint8_t instance = 0) {
    auto& e = table->entries[table->entry_count++];
    e.hw_id = hardware::amd_core::kIpHardwareId[static_cast<uint32_t>(ip)];
    e.instance = instance;
    e.version = v(1, 0, 0);
    for (uint32_t base : bases) e.base[e.base_count++] = base;
    e.bases_listed = e.base_count;
  };
  navi2xtest::FakeNbio nbio;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio(nbio.bar, time);
  Memory memory;
  {
    AmdNavi2xFwDevice device(mmio, memory);
    CHECK(!device.load_bases(*table));   // no MP0, no MP1
  }
  add(hardware::amd_core::Ip::kMp0, {0x16000, 0x2400000});
  add(hardware::amd_core::Ip::kMp1, {0x16000, 0x2400000});
  add(hardware::amd_core::Ip::kThm, {0x16600});
  add(hardware::amd_core::Ip::kSmuio, {0x16800, 0x16A00});
  add(hardware::amd_core::Ip::kGc, {0x1260, 0xA000, 0x1C000});
  add(hardware::amd_core::Ip::kNbio, {0x0000, 0x0014, 0x0D20, 0x10400});
  AmdNavi2xFwDevice device(mmio, memory);
  CHECK(device.load_bases(*table));
  uint32_t base = 0;
  CHECK(device.segment_base(fw::Ip::Mp1, 0, 1, &base) && base == 0x2400000);
  CHECK(device.segment_base(fw::Ip::Thm, 0, 0, &base) && base == 0x16600);
  CHECK(device.segment_base(fw::Ip::Smuio, 0, 1, &base) && base == 0x16A00);
  CHECK(device.segment_base(fw::Ip::Gc, 0, 2, &base) && base == 0x1C000);
  CHECK(device.segment_base(fw::Ip::Nbio, 0, 2, &base) && base == 0x0D20);
  CHECK(!device.segment_base(fw::Ip::Thm, 0, 1, &base));
  CHECK(!device.segment_base(fw::Ip::Pwr, 0, 0, &base));   // not listed
  CHECK(!device.segment_base(fw::Ip::Mp1, 1, 0, &base));   // no second instance
  CHECK(!device.segment_base(fw::Ip::Mp1, 0, 200, &base));
  CHECK(&device.registers() == &nbio.bar);
  // SMN through the PCIE pair.
  nbio.smn[0x03B10024] = 0x1234;
  CHECK_EQ(device.smn_read32(0x03B10024), 0x1234);
  device.smn_write32(0x03B10028, 0x55);
  CHECK_EQ(nbio.smn[0x03B10028], 0x55);
  // HDP and memory go to the platform.
  device.hdp_flush();
  device.hdp_invalidate();
  fw::GpuBuffer buffer;
  CHECK(device.allocate(0x1000, 0x1000, fw::Placement::Vram, &buffer) && buffer.valid());
  device.release(buffer);
  CHECK(memory.flushes == 1 && memory.invalidates == 1 && memory.allocations == 1 && memory.releases == 1);
  CHECK_EQ(device.vram_bytes(), 16ull << 30);
  nbio.set_dead(true);
  CHECK_EQ(device.smn_read32(0x03B10024), 0xFFFFFFFF);
}

// Brings a Sienna Cichlid SMU up (the answers of navi2xtest::SmuPrimed).
struct Started {
  explicit Started(Rig& rig) : primed(rig), inputs(primed.inputs) {
    ok = rig.smu->read_versions() == SmuStatus::Ok && rig.smu->setup_driver_table(primed.pp_bytes) == SmuStatus::Ok &&
         rig.smu->start(inputs, &report) == SmuStatus::Ok;
    if (!ok) printf("  start stopped at %s\n", fw::swsmu_start_step_name(report.failed_step));
  }
  navi2xtest::SmuPrimed primed;
  SmuStartInputs& inputs;
  fw::SwsmuStartReport report;
  bool ok = false;
};

void test_start_and_dpm() {
  Rig rig(v(10, 3, 0), v(11, 0, 7), false);
  CHECK(rig.status == SmuSetupStatus::kOk);
  // Before the versions and the driver table the bring-up is refused.
  fw::SwsmuStartReport report;
  CHECK(rig.smu->start(SmuStartInputs{}, &report) == SmuStatus::InvalidArgument);
  CHECK(!rig.smu->started());
  Started s(rig);
  CHECK(s.ok);
  CHECK(rig.smu->started());
  CHECK_EQ(rig.smu->smu_version(), 0x003A4900);
  CHECK(rig.smu->driver_table().valid());
  // The driver table address went to the SMU before the power-play table.
  CHECK(rig.sent_in_order({rig.msg(sw::Message::GetSmuVersion, 0), rig.msg(sw::Message::EnableAllSmuFeatures, 0)}));
  CHECK(rig.count(sw::Message::TransferTableDram2Smu) >= 1);
  // No APU power-up on a discrete chip.
  CHECK_EQ(rig.count(sw::Message::PowerUpVcn), 0);
  // The DPM tables: GFXCLK fine-grained (minimum and maximum), UCLK four levels, SOCCLK off.
  const DpmClockTable& gfx = rig.smu->dpm_table(sw::Clock::Gfxclk);
  CHECK(gfx.valid && gfx.fine_grained);
  CHECK_EQ(gfx.count, 2);
  CHECK_EQ(gfx.min_mhz(), 500);
  CHECK_EQ(gfx.max_mhz(), 2500);
  const DpmClockTable& uclk = rig.smu->dpm_table(sw::Clock::Uclk);
  CHECK(uclk.valid && !uclk.fine_grained);
  CHECK_EQ(uclk.count, 4);
  CHECK_EQ(uclk.mhz[1], 456);
  CHECK_EQ(uclk.max_mhz(), 1000);
  CHECK(!rig.smu->dpm_table(sw::Clock::Socclk).valid);
  CHECK(!rig.smu->dpm_table(sw::Clock::Mclk).valid);   // not one of the clocks the tables are built for
  CHECK_EQ(s.report.shutdown_c, 118);
  CHECK(s.report.thermal_interrupts);

  // A level count above the table's 16 levels is refused; a failed level read stops the bring-up.
  const uint32_t uclk_id = rig.clock_id(sw::Clock::Uclk);
  rig.output(sw::Message::GetDpmFreqByIndex, [uclk_id](uint32_t a) -> uint32_t { return (a >> 16) == uclk_id && (a & 0xFF) == 0xFF ? 17 : 0x80000002u; });
  CHECK(rig.smu->start(s.inputs, &report) == SmuStatus::InvalidArgument);
  CHECK(report.failed_step == fw::SwsmuStartStep::DpmTables);
  CHECK(!rig.smu->started());
  rig.respond(sw::Message::GetDpmFreqByIndex, 0xFF);
  CHECK(rig.smu->start(s.inputs, &report) == SmuStatus::Failed);
}

void test_apu_power_up() {
  Rig rig(v(10, 3, 1), v(11, 5, 0), true);
  CHECK(rig.status == SmuSetupStatus::kOk);
  if (rig.status != SmuSetupStatus::kOk) return;
  Started s(rig);
  CHECK(s.ok);
  if (rig.number(sw::Message::PowerUpVcn) != sw::kAbsent) CHECK_EQ(rig.count(sw::Message::PowerUpVcn), 1);
  if (rig.number(sw::Message::PowerUpJpeg) != sw::kAbsent) CHECK_EQ(rig.count(sw::Message::PowerUpJpeg), 1);
  CHECK(rig.number(sw::Message::PowerUpVcn) != sw::kAbsent || rig.number(sw::Message::PowerUpJpeg) != sw::kAbsent);
  // A refused power-up stops the bring-up at that step.
  rig.respond(rig.number(sw::Message::PowerUpVcn) != sw::kAbsent ? sw::Message::PowerUpVcn : sw::Message::PowerUpJpeg, 0xFF);
  fw::SwsmuStartReport report;
  CHECK(rig.smu->start(s.inputs, &report) == SmuStatus::Failed);
  CHECK(report.failed_step == fw::SwsmuStartStep::ApuPowerUp);
}

// Navi2x.md 13 (status file: the arguments and the MM_DPM_PG gate are the reference's): the discrete back end names the VCN instance
// in bits 16 and up and sends only while MM_DPM_PG is enabled; the APU back ends power every instance with argument 0, always.
void test_video_power() {
  {
    Rig rig(v(10, 3, 0), v(11, 0, 7), false);
    bool sent = true;
    CHECK(rig.smu->set_vcn_power(0, true, &sent) == SmuStatus::InvalidArgument);   // not started
    CHECK(!sent);
    Started s(rig);
    CHECK(s.ok);
    // MM_DPM_PG off (the primed PMFW enables only GFXCLK and UCLK DPM): Ok, nothing sent.
    CHECK(rig.smu->set_vcn_power(1, true, &sent) == SmuStatus::Ok);
    CHECK(!sent);
    CHECK(rig.smu->set_jpeg_power(true, &sent) == SmuStatus::Ok);
    CHECK(!sent);
    CHECK_EQ(rig.count(sw::Message::PowerUpVcn) + rig.count(sw::Message::PowerUpJpeg), 0);
    const uint8_t bit = rig.feature_bit(sw::Feature::MmDpmPg);
    CHECK(bit < 64);
    uint64_t enabled = 1ull << (bit & 63);
    for (sw::Feature f : {sw::Feature::DpmGfxclk, sw::Feature::DpmUclk}) enabled |= 1ull << (rig.feature_bit(f) & 63);
    rig.output(sw::Message::GetEnabledSmuFeaturesLow, [enabled](uint32_t) { return static_cast<uint32_t>(enabled); });
    rig.output(sw::Message::GetEnabledSmuFeaturesHigh, [enabled](uint32_t) { return static_cast<uint32_t>(enabled >> 32); });
    rig.output(sw::Message::GetEnabledSmuFeatures, [enabled](uint32_t a) { return static_cast<uint32_t>(a ? enabled >> 32 : enabled); });
    CHECK(rig.smu->set_vcn_power(1, true, &sent) == SmuStatus::Ok);
    CHECK(sent);
    CHECK(rig.smu->set_vcn_power(0, false, &sent) == SmuStatus::Ok && sent);
    CHECK(rig.smu->set_jpeg_power(true, &sent) == SmuStatus::Ok && sent);
    CHECK(rig.smu->set_jpeg_power(false) == SmuStatus::Ok);
    CHECK(rig.sent_in_order({rig.msg(sw::Message::PowerUpVcn, 0x10000), rig.msg(sw::Message::PowerDownVcn, 0),
                             rig.msg(sw::Message::PowerUpJpeg, 0), rig.msg(sw::Message::PowerDownJpeg, 0)}));
    CHECK(rig.smu->set_vcn_power(2, true, &sent) == SmuStatus::InvalidArgument);
    CHECK(!sent);
    // A refused message is reported, and nothing counts as sent.
    rig.respond(sw::Message::PowerUpVcn, 0xFF);
    CHECK(rig.smu->set_vcn_power(0, true, &sent) == SmuStatus::Failed);
    CHECK(!sent);
  }
  {
    Rig rig(v(10, 3, 1), v(11, 5, 0), true);
    Started s(rig);
    CHECK(s.ok);
    if (rig.number(sw::Message::PowerUpVcn) != sw::kAbsent) {
      bool sent = false;
      const uint32_t before = rig.count(sw::Message::PowerDownVcn);
      CHECK(rig.smu->set_vcn_power(1, false, &sent) == SmuStatus::Ok && sent);   // no feature gate on the APUs
      CHECK_EQ(rig.count(sw::Message::PowerDownVcn), before + 1);
      CHECK(rig.sent_in_order({rig.msg(sw::Message::PowerDownVcn, 0)}));
    }
    if (rig.number(sw::Message::PowerUpJpeg) == sw::kAbsent) CHECK(rig.smu->set_jpeg_power(true) == SmuStatus::NotSupported);
  }
}

void test_sensors() {
  Rig rig(v(10, 3, 0), v(11, 0, 7), false);
  uint32_t value = 0;
  CHECK(rig.smu->read_sensor(fw::MetricsSensor::EdgeTemperature, &value) == SmuStatus::InvalidArgument);   // not started
  CHECK_EQ(rig.smu->temperature_millicelsius(), -1);
  {
    uint8_t copy[512] = {};
    uint32_t copied = 7;
    fw::MetricsLayout layout = fw::MetricsLayout::None;
    CHECK(rig.smu->copy_metrics(ByteView(copy, sizeof(copy)), &copied, &layout) == SmuStatus::InvalidArgument);   // not started
    CHECK_EQ(copied, 0);
  }
  Started s(rig);
  CHECK(s.ok);
  // The PMFW fills the driver table with the metrics: every 16-bit field reads 65 (degrees C).
  FakeAmdFwGpu* gpu = &rig.gpu;
  const uint64_t address = rig.smu->driver_table().gpu_address;
  const uint64_t bytes = rig.smu->driver_table().cpu.size();
  uint32_t transfers = 0;
  uint16_t degrees = 65;
  rig.output(sw::Message::TransferTableSmu2Dram, [gpu, address, bytes, &transfers, &degrees](uint32_t) -> uint32_t {
    ByteView table = gpu->buffer_at(address, bytes);
    for (uint64_t i = 0; i + 1 < table.size(); i += 2) {
      table[i] = static_cast<uint8_t>(degrees);
      table[i + 1] = static_cast<uint8_t>(degrees >> 8);
    }
    ++transfers;
    return 0;
  });
  CHECK(rig.smu->read_sensor(fw::MetricsSensor::EdgeTemperature, &value) == SmuStatus::Ok);
  CHECK_EQ(value, 65000);
  CHECK(rig.smu->read_sensor(fw::MetricsSensor::HotspotTemperature, &value) == SmuStatus::Ok);
  CHECK_EQ(value, 65000);
  CHECK_EQ(transfers, 1);   // the second read within 1 ms used the copy
  degrees = 70;
  rig.time.advance(1000);
  CHECK_EQ(rig.smu->temperature_millicelsius(), 70000);
  CHECK_EQ(transfers, 2);
  degrees = 71;
  CHECK(rig.smu->read_sensor(fw::MetricsSensor::EdgeTemperature, &value, true) == SmuStatus::Ok);   // forced
  CHECK_EQ(value, 71000);
  // INFO SENSOR's copy of the whole table (17): the layout read_versions() chose, through the same cache; too small a buffer is refused.
  {
    uint8_t copy[512] = {};
    uint32_t copied = 0;
    fw::MetricsLayout layout = fw::MetricsLayout::None;
    CHECK(rig.smu->copy_metrics(ByteView(copy, 4), &copied, &layout) == SmuStatus::InvalidArgument);
    CHECK_EQ(copied, 0);
    CHECK_EQ(transfers, 3);
    CHECK(rig.smu->copy_metrics(ByteView(copy, sizeof(copy)), &copied, &layout) == SmuStatus::Ok);
    CHECK_EQ(transfers, 3);   // within 1 ms of the forced read: the cached copy
    CHECK(copied > 2 && copied <= sizeof(copy));
    CHECK(layout == fw::MetricsLayout::SiennaV1 || layout == fw::MetricsLayout::SiennaV2 || layout == fw::MetricsLayout::SiennaV3);
    CHECK_EQ(copy[0], 71);
    degrees = 72;
    CHECK(rig.smu->copy_metrics(ByteView(copy, sizeof(copy)), &copied, &layout, true) == SmuStatus::Ok);
    CHECK_EQ(transfers, 4);
    CHECK_EQ(copy[copied - 2], 72);
  }
  // A refused transfer is reported, and the probe gets "unknown".
  rig.respond(sw::Message::TransferTableSmu2Dram, 0xFF);
  rig.time.advance(1000);
  CHECK(rig.smu->read_sensor(fw::MetricsSensor::EdgeTemperature, &value) == SmuStatus::Failed);
  CHECK_EQ(rig.smu->temperature_millicelsius(), -1);
}

void test_gfxoff_votes() {
  Rig rig(v(10, 3, 0), v(11, 0, 7), false);
  const uint32_t allow = rig.number(sw::Message::AllowGfxOff), disallow = rig.number(sw::Message::DisallowGfxOff);
  CHECK(allow != sw::kAbsent && disallow != sw::kAbsent);
  // The first vote is always sent, the same vote again is not.
  CHECK(rig.smu->set_gfxoff_allowed(false));
  CHECK(rig.fake->sent.size() == 1 && rig.fake->sent.back().number == disallow);
  CHECK(rig.smu->set_gfxoff_allowed(true));
  CHECK(rig.smu->set_gfxoff_allowed(true));
  CHECK_EQ(rig.count(sw::Message::AllowGfxOff), 1);
  CHECK(rig.smu->gfxoff_allowed());
  // Holds: the first sends DisallowGfxOff, the last release AllowGfxOff.
  CHECK(rig.smu->hold_gfxoff());
  CHECK(rig.smu->hold_gfxoff());
  CHECK_EQ(rig.count(sw::Message::DisallowGfxOff), 2);
  CHECK(!rig.smu->gfxoff_allowed());
  CHECK_EQ(rig.smu->gfxoff_holds(), 2);
  CHECK(rig.smu->set_gfxoff_allowed(true));   // the vote cannot override a hold
  CHECK_EQ(rig.count(sw::Message::AllowGfxOff), 1);
  CHECK(rig.smu->release_gfxoff());
  CHECK_EQ(rig.count(sw::Message::AllowGfxOff), 1);
  CHECK(rig.smu->release_gfxoff());
  CHECK_EQ(rig.count(sw::Message::AllowGfxOff), 2);
  CHECK(!rig.smu->release_gfxoff());   // nothing held
  // With the vote off a release sends nothing.
  CHECK(rig.smu->set_gfxoff_allowed(false));
  CHECK(rig.smu->hold_gfxoff());
  CHECK(rig.smu->release_gfxoff());
  CHECK_EQ(rig.count(sw::Message::AllowGfxOff), 2);
  // A refused message leaves the state as it was.
  rig.respond(sw::Message::AllowGfxOff, 0xFF);
  CHECK(!rig.smu->set_gfxoff_allowed(true));
  CHECK(!rig.smu->gfxoff_allowed());
  rig.respond(sw::Message::AllowGfxOff, 1);
  CHECK(rig.smu->set_gfxoff_allowed(true));
  rig.respond(sw::Message::DisallowGfxOff, 0xFF);
  CHECK(!rig.smu->hold_gfxoff());
  CHECK_EQ(rig.smu->gfxoff_holds(), 0);
  CHECK(rig.smu->gfxoff_allowed());
  rig.respond(sw::Message::DisallowGfxOff, 1);
  // The power-gating code votes through IGfxoffControl.
  IGfxoffControl& control = *rig.smu;
  CHECK(control.set_gfxoff_allowed(false));
  CHECK(!rig.smu->gfxoff_allowed());
}

void test_gfxoff_threads() {
  Rig rig(v(10, 3, 0), v(11, 0, 7), false);
  CHECK(rig.smu->set_gfxoff_allowed(true));
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 300; ++i) {
        if (!rig.smu->hold_gfxoff()) ++failures;
        if (!rig.smu->release_gfxoff()) ++failures;
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(rig.smu->gfxoff_holds(), 0);
  CHECK(rig.smu->gfxoff_allowed());
  // The messages alternate: never two of the same kind in a row.
  const uint32_t allow = rig.number(sw::Message::AllowGfxOff);
  for (size_t i = 1; i < rig.fake->sent.size(); ++i) CHECK(rig.fake->sent[i].number != rig.fake->sent[i - 1].number);
  CHECK(rig.fake->sent.back().number == allow);
}

void test_resets_and_suspend() {
  {  // Navi 21: mode 1 through the SMU, 500 ms of no MMIO.
    Rig rig(v(10, 3, 0), v(11, 0, 7), false);
    Started s(rig);
    CHECK(s.ok);
    rig.fake->sent.clear();
    const uint64_t start = rig.time.now_us();
    CHECK(rig.smu->mode1_reset() == SmuStatus::Ok);
    CHECK(rig.fake->sent.size() == 1 && rig.fake->sent[0] == rig.msg(sw::Message::Mode1Reset, 0));
    CHECK(rig.time.now_us() - start >= 500000);
    CHECK(!rig.smu->started());   // the SMU must be brought up again
    rig.respond(sw::Message::Mode1Reset, 0xFF);
    CHECK(rig.smu->mode1_reset() == SmuStatus::Failed);
    // Suspend: S3 disables every feature (no BACO, no custom table); with BACO kept only BACO stays.
    fw::SuspendPlan plan = rig.smu->suspend_plan(fw::SuspendReason::System, false, false);
    CHECK(plan.features == fw::SuspendFeatures::DisableAll);
    CHECK(rig.smu->suspend_plan(fw::SuspendReason::System, true, false).features == fw::SuspendFeatures::Keep);
    rig.fake->sent.clear();
    CHECK(rig.smu->suspend(fw::SuspendReason::System, false, false) == SmuStatus::Ok);
    CHECK(rig.fake->sent.size() == 1 && rig.fake->sent[0].number == rig.number(sw::Message::DisableAllSmuFeatures));
    CHECK(rig.smu->prepare_mp1(fw::Mp1Notice::Unload) == SmuStatus::Ok);
    CHECK(rig.fake->sent.back().number == rig.number(sw::Message::PrepareMp1ForUnload));
  }
  {  // Van Gogh: mode 2 with argument 2; S0ix keeps the SMU features.
    Rig rig(v(10, 3, 1), v(11, 5, 0), true);
    CHECK(rig.smu->mode2_reset() == SmuStatus::Ok);
    CHECK(rig.fake->sent.back() == rig.msg(sw::Message::GfxDeviceDriverReset, 2));
    CHECK(rig.smu->suspend_plan(fw::SuspendReason::S0ix, false, false).features == fw::SuspendFeatures::Keep);
    CHECK(rig.smu->suspend_plan(fw::SuspendReason::System, false, false).notify_rlc);
  }
}

}  // namespace

int main() {
  test_backends();
  test_setup();
  test_fw_device();
  test_start_and_dpm();
  test_apu_power_up();
  test_video_power();
  test_sensors();
  test_gfxoff_votes();
  test_gfxoff_threads();
  test_resets_and_suspend();
  if (g_failed) {
    printf("AmdNavi2xSmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xSmuTest: all passed\n");
  return 0;
}
