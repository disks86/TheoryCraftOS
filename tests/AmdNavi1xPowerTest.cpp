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

// Host test of the SMU 11 bring-up and power run time of Navi1x.md 15.6 (AmdNavi1xPower), against the unit's register model and the SMU 11
// model of tests/FakeAmdNavi1xSmu11.hpp. Covered: the bring-up order (display count, driver table address, PPTable_t upload with the
// overlay, BTC, allowed mask, PCIe levels, EnableAllSmuFeatures, the enabled mask, DPM tables, the thermal alert, the minimum DCEF deep-sleep
// clock, the MP1 software interrupt), the allowed mask's "secure" input from SMN, the DPM tables for enabled and disabled features, the UMC
// workaround's three outcomes and its firmware thresholds, GFXOFF allow/disallow and the counted access bracket, the metrics temperature,
// the interrupt classification and the MP1 acknowledge, BACO from the table and the strap, Cyan Skillfish, and failures at each step
// (PMFW not running, a refused message, no memory, a broken table) with everything given back.
#include <stdio.h>
#include <algorithm>
#include <map>
#include <memory>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "FakeAmdNavi1xSmu11.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xInfoPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xReset.hpp"

using namespace hardware::amd_navi1x;
namespace fw = hardware::amd_fw;
namespace pp = smu::pptable;
namespace ppt = smu::powerplay;
namespace feat = smu::feature;
using navi1xtest::FakeAmdNavi1xDevice;
using navi1xtest::FakeAmdNavi1xSmu11;
using Msg = fw::swsmu::Message;
using Clk = fw::swsmu::Clock;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratch0 = 0x5C9;

class FakeMemory final : public IAmdNavi1xGpuMemory {
 public:
  bool allocate(uint64_t bytes, uint64_t alignment, fw::Placement, fw::GpuBuffer* out) override {
    if (fail_after == 0) return false;
    if (fail_after > 0) --fail_after;
    auto block = std::make_unique<std::vector<uint8_t>>(bytes + alignment, 0);
    uint8_t* start = block->data();
    start += (alignment - (reinterpret_cast<uintptr_t>(start) % alignment)) % alignment;
    out->cpu = ByteView(start, bytes);
    out->gpu_address = 0x1'8000'0000ull + 0x100'0000ull * next_;
    out->cookie = ++next_;
    views[out->gpu_address] = out->cpu;
    blocks[out->cookie] = std::move(block);
    return true;
  }
  void release(fw::GpuBuffer& buffer) override {
    views.erase(buffer.gpu_address);
    blocks.erase(buffer.cookie);
    buffer = fw::GpuBuffer{};
  }
  ByteView at(uint64_t gpu) const {
    const auto found = views.find(gpu);
    return found == views.end() ? ByteView() : found->second;
  }
  std::map<uint64_t, std::unique_ptr<std::vector<uint8_t>>> blocks;
  std::map<uint64_t, ByteView> views;
  int fail_after = -1;   // allocations left before refusing (-1: never refuse)
  uint64_t next_ = 0;
};

void put16(std::vector<uint8_t>& b, uint32_t at, uint32_t v) {
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}
void put32(std::vector<uint8_t>& b, uint32_t at, uint32_t v) {
  put16(b, at, v & 0xFFFF);
  put16(b, at + 2, v >> 16);
}

// A whole power-play table and smc_dpm_info (headers included).
struct Tables {
  std::vector<uint8_t> powerplay = std::vector<uint8_t>(ppt::kBytes, 0);
  std::vector<uint8_t> dpm_info = std::vector<uint8_t>(smu::smc_dpm_info_v4_5::kBytes, 0);
  explicit Tables(uint32_t caps) {
    put32(powerplay, ppt::kPlatformCaps.offset, caps);
    put16(powerplay, ppt::kSoftwareShutdownTemp.offset, 105);
    const uint32_t base = ppt::kSmcPptable.offset;
    powerplay[base + pp::kPcieGenSpeed.offset] = 1;
    powerplay[base + pp::kPcieGenSpeed.offset + 1] = 3;
    powerplay[base + pp::kPcieLaneCount.offset] = 6;
    powerplay[base + pp::kPcieLaneCount.offset + 1] = 6;
    for (uint32_t i = 4; i < dpm_info.size(); ++i) dpm_info[i] = static_cast<uint8_t>(i);
  }
  VbiosPowerTables view(uint8_t dpm_crev = 5) const {
    VbiosPowerTables t;
    t.powerplay = ConstByteView(powerplay.data(), powerplay.size());
    t.powerplay_frev = 12;
    t.dpm_info = ConstByteView(dpm_info.data(), dpm_info.size());
    t.dpm_info_frev = 4;
    t.dpm_info_crev = dpm_crev;
    return t;
  }
};

struct Bench {
  FakeAmdNavi1xDevice dev;
  AmdNavi1xGmc gmc{dev.gc};
  FakeMemory memory;
  IpLayout layout;
  std::unique_ptr<AmdNavi1xFwDevice> device;
  SmuSetup setup;
  std::unique_ptr<AmdNavi1xSmu> smu;
  std::unique_ptr<FakeAmdNavi1xSmu11> fw11;
  std::unique_ptr<AmdNavi1xPower> power;
  Tables tables{ppt::kPpPlatformCapBaco};
  PowerSetup ps;
  bool ok = false;

  explicit Bench(Chip chip = Chip::kNavi10, uint16_t pci_device = 0x731F, bool pmfw = true) {
    fixed_layout(chip_info(chip), &layout);
    device = std::make_unique<AmdNavi1xFwDevice>(dev.gc, gmc, layout, &memory);
    dev.enable_smn();
    fw11 = std::make_unique<FakeAmdNavi1xSmu11>(dev, pmfw, chip == Chip::kCyanSkillfish ? fw::swsmu::Backend::CyanSkillfish
                                                                                       : fw::swsmu::Backend::Navi10);
    fw11->memory = [this](uint64_t gpu) { return memory.at(gpu); };
    fw11->if_version = chip == Chip::kNavi10 ? 0x37 : chip == Chip::kCyanSkillfish ? 8 : 0x38;
    ok = smu_setup(*device, chip_info(chip), pci_device, layout, &setup);
    if (!ok) return;
    smu = std::make_unique<AmdNavi1xSmu>(*device, dev.time, setup, kScratch0);
    power = std::make_unique<AmdNavi1xPower>(*device, dev.time, *smu, setup, chip_info(chip));
    ps.pci_device = pci_device;
    ps.pci_revision = 0xC2;
    ps.tables = tables.view(chip == Chip::kNavi12 ? 7 : 5);
    ps.boot = BootClocks{80000, 60000, 50000, 0, 0, 30000};
    ps.pcie_cap = fw::PcieLevel{2, 5};   // a Gen3 x8 slot: both levels are clamped
    const uint8_t gfx = FakeAmdNavi1xSmu11::clock_id(Clk::Gfxclk), mem = FakeAmdNavi1xSmu11::clock_id(Clk::Uclk);
    fw11->levels[gfx] = {500, 1200, 1900};
    fw11->levels[mem] = {100, 500, 750};
    fw11->levels[FakeAmdNavi1xSmu11::clock_id(Clk::Socclk)] = {300, 1000};
    fw11->levels[FakeAmdNavi1xSmu11::clock_id(Clk::Dcefclk)] = {400, 700};
    fw11->levels[FakeAmdNavi1xSmu11::clock_id(Clk::Vclk)] = {200, 980};
    fw11->levels[FakeAmdNavi1xSmu11::clock_id(Clk::Dclk)] = {150, 850};
  }
};

void test_bring_up_order() {
  Bench b;
  CHECK(b.ok);
  PowerReport report;
  CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
  CHECK(report.failed_step == PowerStep::kNone && b.power->running());
  CHECK(report.if_version_expected && report.smu.smu_version == 0x002A3C00);
  const FakeAmdNavi1xSmu11& f = *b.fw11;
  // The document's order.
  const Msg order[] = {Msg::GetDriverIfVersion, Msg::GetSmuVersion, Msg::NumOfDisplays, Msg::SetDriverDramAddrHigh, Msg::SetDriverDramAddrLow,
                       Msg::TransferTableDram2Smu, Msg::RunBtc, Msg::SetAllowedFeaturesMaskHigh, Msg::SetAllowedFeaturesMaskLow,
                       Msg::OverridePcieParameters, Msg::EnableAllSmuFeatures, Msg::GetDpmFreqByIndex, Msg::SetMinDeepSleepDcefclk};
  size_t last = 0;
  for (Msg m : order) {
    const size_t at = f.first(m);
    CHECK(at != SIZE_MAX && at >= last);
    if (at != SIZE_MAX) last = at;
  }
  CHECK(f.sent_with(Msg::NumOfDisplays, 0));
  CHECK(f.sent_with(Msg::SetMinDeepSleepDcefclk, 300));
  // The uploaded PPTable_t: the embedded table with the overlay and, GFXOFF being allowed on revision 0xC2, the debug override.
  const auto up = f.uploaded.find(0);
  CHECK(up != f.uploaded.end());
  if (up != f.uploaded.end()) {
    CHECK(up->second.size() >= pp::kBytes);
    CHECK(up->second[pp::kI2cControllers.offset] == 4 && up->second[pp::kI2cControllers.offset + 195] == 199);
    CHECK((up->second[pp::kDebugOverrides.offset + 1] & 0x02) != 0);
  }
  // The allowed mask was the one computed; the enabled one is what the firmware says.
  CHECK(f.allowed == report.allowed_features && b.power->enabled_features() == f.enabled);
  CHECK((report.allowed_features & (uint64_t{1} << feat::kGfxoff)) != 0);
  CHECK((report.allowed_features & (uint64_t{1} << feat::kAthubPg)) != 0);
  // PCIe: level i as i << 16 | gen << 8 | width, clamped to the slot (generation index 2, width index 5).
  CHECK(f.sent_with(Msg::OverridePcieParameters, (0u << 16) | (1u << 8) | 5u));
  CHECK(f.sent_with(Msg::OverridePcieParameters, (1u << 16) | (2u << 8) | 5u));
  CHECK(f.count(Msg::OverridePcieParameters) == 2);
  // The DPM tables.
  const DpmTable& gfx = b.power->dpm(DpmClock::kGfx);
  CHECK(gfx.from_firmware && gfx.levels == 3 && gfx.lowest() == 500 && gfx.highest() == 1900 && gfx.max_mhz == 1900);
  const DpmTable& vclk = b.power->dpm(DpmClock::kVclk);
  CHECK(vclk.from_firmware && vclk.levels == 2 && vclk.highest() == 980);   // VCN_PG is enabled: from the firmware
  CHECK(b.power->dpm(DpmClock::kDclk).max_mhz == 850 && b.power->dpm(DpmClock::kMem).highest() == 750);
  // The thermal alert (THM) and the MP1 software interrupt: ID 0xFE, VALID 0, INT_MASK clear.
  CHECK(report.smu.thermal_interrupts);
  const uint32_t sw_int = static_cast<uint32_t>(b.dev.bar.peek(reg::mp::kMp1SmnIhSwInt));
  CHECK((sw_int & 0xFF) == 0xFE && (sw_int & 0x100) == 0);
  CHECK((b.dev.bar.peek(reg::mp::kMp1SmnIhSwIntCtrl) & 1) == 0);
  // The tables live in memory until stop().
  CHECK(b.memory.blocks.size() >= 1 && f.driver_table == b.memory.views.begin()->first);
  b.power->stop();
  CHECK(!b.power->running() && b.memory.blocks.empty());
  CHECK((b.dev.bar.peek(reg::mp::kMp1SmnIhSwIntCtrl) & 1) == 1);
}

void test_dpm_tables_disabled() {
  Bench b;
  b.fw11->refuse = (uint64_t{1} << feat::kDpmUclk) | (uint64_t{1} << feat::kDpmSocclk) | (uint64_t{1} << feat::kVcnPg) |
                   (uint64_t{1} << feat::kDpmDcefclk);
  b.ps.pcie_cap = fw::PcieLevel{4, 6};   // a Gen5 x16 slot: the table's own levels stand, nothing is overridden
  PowerReport report;
  CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
  CHECK(b.fw11->count(Msg::OverridePcieParameters) == 0);
  const DpmTable& mem = b.power->dpm(DpmClock::kMem);
  CHECK(!mem.from_firmware && mem.levels == 1 && mem.mhz[0] == 500 && mem.max_mhz == 500);
  CHECK(b.power->dpm(DpmClock::kSoc).mhz[0] == 600 && b.power->dpm(DpmClock::kDcef).mhz[0] == 300);
  CHECK(b.power->dpm(DpmClock::kVclk).levels == 1 && b.power->dpm(DpmClock::kVclk).mhz[0] == 0);
  // No memory DPM: no UMC workaround.
  CHECK(b.fw11->count(Msg::GetUmcFwWa) == 0);
}

void test_umc_workaround() {
  // Reply 0 on new firmware: the dummy-read buffer of 256 KiB, alternating patterns, address given.
  {
    Bench b;
    b.fw11->umc_reply = 0;
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    CHECK(b.fw11->count(Msg::GetUmcFwWa) == 1 && report.umc_dummy_table && !report.umc_dummy_pstate);
    const ByteView dummy = b.memory.at(b.fw11->dummy_table);
    CHECK(dummy.size() == kUmcDummyBytes && b.fw11->dummy_table != 0);
    if (dummy.size() == kUmcDummyBytes) {
      const uint32_t first = dummy[0] | (dummy[1] << 8) | (dummy[2] << 16) | (uint32_t{dummy[3]} << 24);
      const uint32_t second = dummy[0x1000] | (dummy[0x1001] << 8) | (dummy[0x1002] << 16) | (uint32_t{dummy[0x1003]} << 24);
      const uint32_t third = dummy[0x2000] | (dummy[0x2001] << 8) | (dummy[0x2002] << 16) | (uint32_t{dummy[0x2003]} << 24);
      CHECK(first == smu::kNoDbiPrbs7[0] && second == smu::kDbiPrbs7[0] && third == smu::kNoDbiPrbs7[0]);
    }
  }
  // Bit 0: nothing more.
  {
    Bench b;
    b.fw11->umc_reply = kUmcWaNewMcFirmware;
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    CHECK(!report.umc_dummy_table && !report.umc_dummy_pstate && b.fw11->count(Msg::DalEnableDummyPstateChange) == 0);
  }
  // Bit 1 on Navi 10 with a top memory clock of 750 MHz: the hard range twice, then the dummy p-state.
  {
    Bench b;
    b.fw11->umc_reply = kUmcWaHybridCdrDisabled;
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    CHECK(report.umc_dummy_pstate && !report.umc_dummy_table);
    const uint32_t uclk = uint32_t{FakeAmdNavi1xSmu11::clock_id(Clk::Uclk)} << 16;
    CHECK(b.fw11->sent_with(Msg::SetHardMaxByFreq, uclk | 100) && b.fw11->sent_with(Msg::SetHardMaxByFreq, uclk | 750));
    CHECK(b.fw11->first(Msg::DalEnableDummyPstateChange) > b.fw11->first(Msg::SetHardMaxByFreq));
  }
  // Older firmware: step 3 without asking; a top clock above 750 MHz: nothing.
  {
    Bench b;
    b.fw11->smu_version = 0x002A3400;
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    CHECK(b.fw11->count(Msg::GetUmcFwWa) == 0 && report.umc_dummy_pstate);
  }
  {
    Bench b;
    b.fw11->smu_version = 0x002A3400;
    b.fw11->levels[FakeAmdNavi1xSmu11::clock_id(Clk::Uclk)] = {100, 875};
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    CHECK(!report.umc_dummy_pstate && b.fw11->count(Msg::DalEnableDummyPstateChange) == 0);
  }
  // Navi 14 below its threshold, bit 1 set at the threshold: never step 3 (Navi 10 only).
  {
    Bench b(Chip::kNavi14, 0x7340);
    CHECK(b.ok);
    b.fw11->smu_version = 0x00351D00;
    b.fw11->umc_reply = kUmcWaHybridCdrDisabled;
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    CHECK(b.fw11->count(Msg::GetUmcFwWa) == 1 && !report.umc_dummy_pstate && !report.umc_dummy_table);
  }
  // Navi 12: no workaround at all.
  {
    Bench b(Chip::kNavi12, 0x7360);
    CHECK(b.ok);
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    CHECK(b.fw11->count(Msg::GetUmcFwWa) == 0);
  }
  // The dummy buffer cannot be allocated: the start fails and gives everything back.
  {
    Bench b;
    b.memory.fail_after = 2;   // the driver and tool tables only
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) != fw::SmuStatus::Ok);
    CHECK(report.failed_step == PowerStep::kUmcWorkaround && b.memory.blocks.empty() && !b.power->running());
  }
}

void test_gfxoff() {
  Bench b;
  PowerReport report;
  CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
  CHECK(b.power->feature_enabled(feat::kGfxoff));
  CHECK(b.power->allow_gfxoff() == fw::SmuStatus::Ok && b.power->gfxoff_allowed());
  CHECK(b.fw11->count(Msg::AllowGfxOff) == 1);
  CHECK(b.power->allow_gfxoff() == fw::SmuStatus::Ok && b.fw11->count(Msg::AllowGfxOff) == 1);   // already allowed
  // Nested brackets: one disallow at the first begin, one allow at the last end.
  CHECK(b.power->begin_gfx_access() == fw::SmuStatus::Ok);
  CHECK(b.power->begin_gfx_access() == fw::SmuStatus::Ok);
  CHECK(b.fw11->count(Msg::DisallowGfxOff) == 1);
  CHECK(b.power->end_gfx_access() == fw::SmuStatus::Ok && b.fw11->count(Msg::AllowGfxOff) == 1);
  CHECK(b.power->end_gfx_access() == fw::SmuStatus::Ok && b.fw11->count(Msg::AllowGfxOff) == 2);
  CHECK(b.power->end_gfx_access() == fw::SmuStatus::InvalidArgument);   // unbalanced
  // A refused allow at the end of a bracket keeps the count, so GFXOFF stays held off and a retry works.
  CHECK(b.power->begin_gfx_access() == fw::SmuStatus::Ok);
  b.fw11->responses[b.fw11->number(Msg::AllowGfxOff)] = 0xFF;
  CHECK(b.power->end_gfx_access() == fw::SmuStatus::Failed);
  b.fw11->responses.clear();
  CHECK(b.power->end_gfx_access() == fw::SmuStatus::Ok);
  // Disallowing for good inside a bracket sends nothing more; the end of the bracket then sends nothing either.
  CHECK(b.power->begin_gfx_access() == fw::SmuStatus::Ok);
  const size_t disallows = b.fw11->count(Msg::DisallowGfxOff);
  CHECK(b.power->disallow_gfxoff() == fw::SmuStatus::Ok && !b.power->gfxoff_allowed());
  CHECK(b.power->end_gfx_access() == fw::SmuStatus::Ok && b.fw11->count(Msg::DisallowGfxOff) == disallows);
  const size_t allows = b.fw11->count(Msg::AllowGfxOff);
  CHECK(b.fw11->count(Msg::AllowGfxOff) == allows);
  // Allowed again, then stop() disallows it.
  CHECK(b.power->allow_gfxoff() == fw::SmuStatus::Ok);
  b.power->stop();
  CHECK(b.fw11->count(Msg::DisallowGfxOff) == disallows + 1);
  CHECK(b.power->allow_gfxoff() == fw::SmuStatus::NotSupported);   // not running
}

void test_gfxoff_not_allowed() {
  // Navi 10 of PCI revision 0xC1: GFXOFF is neither in the table override nor in the allowed mask, and allow is refused.
  Bench b;
  b.ps.pci_revision = 0xC1;
  PowerReport report;
  CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
  CHECK((report.allowed_features & (uint64_t{1} << feat::kGfxoff)) == 0);
  const auto up = b.fw11->uploaded.find(0);
  CHECK(up != b.fw11->uploaded.end() && (up->second[pp::kDebugOverrides.offset + 1] & 0x02) == 0);
  CHECK(b.power->allow_gfxoff() == fw::SmuStatus::NotSupported && b.fw11->count(Msg::AllowGfxOff) == 0);
  // The access bracket costs nothing then.
  CHECK(b.power->begin_gfx_access() == fw::SmuStatus::Ok && b.power->end_gfx_access() == fw::SmuStatus::Ok);
  CHECK(b.fw11->count(Msg::DisallowGfxOff) == 0);
}

void test_secure_and_baco() {
  Bench b;
  b.dev.smn[kMp0FwIntfAddress] = kMp0FwIntfSecure;
  b.ps.strap_revision = 0;
  b.dev.bar.poke(kRccBifStrap0, kStrapPxCapable);
  PowerReport report;
  CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
  CHECK(report.secure && (report.allowed_features & (uint64_t{1} << feat::kDpmUclk)) == 0 &&
        (report.allowed_features & (uint64_t{1} << feat::kDsSocclk)) == 0);
  CHECK(report.baco && b.power->baco_usable());
  b.power->stop();
  CHECK(!b.power->baco_usable());
  // No PX strap: no BACO.
  Bench c;
  PowerReport r2;
  CHECK(c.power->start(c.ps, &r2) == fw::SmuStatus::Ok);
  CHECK(!r2.baco && !r2.secure);
}

void test_metrics() {
  Bench b;
  PowerReport report;
  CHECK(b.power->temperature_millicelsius() == -1);   // not started
  CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
  b.fw11->metrics.assign(smu::metrics::kBytes, 0);
  put16(b.fw11->metrics, smu::metrics::kTemperatureEdge.offset, 47);
  put16(b.fw11->metrics, smu::metrics::kTemperatureHotspot.offset, 61);
  CHECK(b.power->temperature_millicelsius() == 47000);
  uint32_t hotspot = 0;
  CHECK(b.power->read_sensor(fw::MetricsSensor::HotspotTemperature, &hotspot) == fw::SmuStatus::Ok && hotspot == 61000);
  // The copy is kept for 1 ms.
  const size_t transfers = b.fw11->count(Msg::TransferTableSmu2Dram);
  put16(b.fw11->metrics, smu::metrics::kTemperatureEdge.offset, 50);
  CHECK(b.power->temperature_millicelsius() == 47000 && b.fw11->count(Msg::TransferTableSmu2Dram) == transfers);
  b.dev.time.advance(2000);
  CHECK(b.power->temperature_millicelsius() == 50000);
  // A refused transfer: unknown.
  b.dev.time.advance(2000);
  b.fw11->responses[b.fw11->number(Msg::TransferTableSmu2Dram)] = 0xFF;
  CHECK(b.power->temperature_millicelsius() == -1);
}

void test_interrupts() {
  Bench b;
  PowerReport report;
  CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
  hardware::amd_core::IvEntry iv;
  iv.client = ih_client::kThm;
  iv.source = kThmSourceHigh;
  CHECK(b.power->handle_interrupt(iv) == PowerEvent::kOverTemperature);
  iv.source = kThmSourceLow;
  CHECK(b.power->handle_interrupt(iv) == PowerEvent::kUnderTemperature);
  iv.source = 5;
  CHECK(b.power->handle_interrupt(iv) == PowerEvent::kNone);
  iv.client = ih_client::kRomSmuio;
  iv.source = kSmuioSourceCtf;
  CHECK(b.power->handle_interrupt(iv) == PowerEvent::kCriticalTemperature);
  iv.source = 82;
  CHECK(b.power->handle_interrupt(iv) == PowerEvent::kNone);
  // MP1: acknowledged; AC/DC re-enables the AC/DC interrupt.
  iv.client = ih_client::kMp1;
  iv.source = kMp1SourceMessage;
  iv.data[0] = kMp1ContextDc;
  b.dev.bar.poke(reg::mp::kMp1SmnIhSwIntCtrl, 0);
  CHECK(b.power->handle_interrupt(iv) == PowerEvent::kDcPower);
  CHECK((b.dev.bar.peek(reg::mp::kMp1SmnIhSwIntCtrl) & 0x100) != 0);
  CHECK(b.fw11->count(Msg::ReenableAcDcInterrupt) == 1);
  iv.data[0] = kMp1ContextAc;
  CHECK(b.power->handle_interrupt(iv) == PowerEvent::kAcPower && b.fw11->count(Msg::ReenableAcDcInterrupt) == 2);
  iv.data[0] = kMp1ContextThrottling;
  CHECK(b.power->handle_interrupt(iv) == PowerEvent::kThrottling && b.fw11->count(Msg::ReenableAcDcInterrupt) == 2);
  iv.data[0] = 9;
  CHECK(b.power->handle_interrupt(iv) == PowerEvent::kSmuOther);
  iv.source = 0xFD;
  CHECK(b.power->handle_interrupt(iv) == PowerEvent::kNone);
  CHECK(b.power->event_count(PowerEvent::kDcPower) == 1 && b.power->event_count(PowerEvent::kOverTemperature) == 1);
  CHECK(b.power->event_count(PowerEvent::kNone) == 0);
  CHECK(power_event_name(PowerEvent::kThrottling)[0] != '?');
}

void test_failures() {
  // The PMFW does not run.
  {
    Bench b(Chip::kNavi10, 0x731F, false);
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Failed);
    CHECK(report.failed_step == PowerStep::kSmu && report.smu.failed_step == fw::SwsmuStartStep::Pmfw && b.memory.blocks.empty());
  }
  // A broken power-play table: nothing sent.
  {
    Bench b;
    b.ps.tables.powerplay_frev = 11;
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) != fw::SmuStatus::Ok);
    CHECK(report.failed_step == PowerStep::kPowerTable && report.table_error == PowerTableError::kPowerPlayRevision);
    CHECK(b.fw11->sent.empty());
  }
  // PCIe levels out of range in the table.
  {
    Bench b;
    b.tables.powerplay[ppt::kSmcPptable.offset + pp::kPcieLaneCount.offset] = 0;
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) != fw::SmuStatus::Ok && report.failed_step == PowerStep::kPowerTable);
  }
  // No memory for the driver table.
  {
    Bench b;
    b.memory.fail_after = 0;
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) != fw::SmuStatus::Ok && report.failed_step == PowerStep::kMemory);
  }
  // Every message of the bring-up refused in turn: the start fails, masks the interrupts and gives every buffer back.
  const Msg refused[] = {Msg::GetSmuVersion, Msg::SetDriverDramAddrLow, Msg::TransferTableDram2Smu, Msg::RunBtc, Msg::SetAllowedFeaturesMaskLow,
                         Msg::OverridePcieParameters, Msg::EnableAllSmuFeatures, Msg::GetDpmFreqByIndex, Msg::GetMaxDpmFreq,
                         Msg::SetMinDeepSleepDcefclk, Msg::GetUmcFwWa, Msg::SetDriverDummyTableDramAddrLow};
  for (Msg m : refused) {
    Bench b;
    b.fw11->responses[b.fw11->number(m)] = 0xFF;
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Failed);
    CHECK(b.memory.blocks.empty() && !b.power->running() && report.failed_step != PowerStep::kNone);
  }
  // A DPM level count the table cannot hold.
  {
    Bench b;
    b.fw11->levels[FakeAmdNavi1xSmu11::clock_id(Clk::Gfxclk)] = std::vector<uint32_t>(17, 100);
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Failed && report.smu.failed_step == fw::SwsmuStartStep::DpmTables);
  }
  // Started twice.
  {
    Bench b;
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::InvalidArgument && !b.power->running());
  }
  CHECK(power_step_name(PowerStep::kUmcWorkaround)[0] != '?');
}

void test_cyan_skillfish() {
  Bench b(Chip::kCyanSkillfish, 0x13FE);
  CHECK(b.ok);
  PowerReport report;
  CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
  CHECK(report.if_version_expected && b.power->running());
  CHECK(b.fw11->count(Msg::TransferTableDram2Smu) == 0 && b.fw11->count(Msg::EnableAllSmuFeatures) == 0 && !b.power->baco_usable());
  CHECK(b.power->request_gfxclk(1500) == fw::SmuStatus::Ok && b.fw11->sent_with(Msg::RequestGfxclk, 1500));
  CHECK(b.power->request_gfxclk(2500) == fw::SmuStatus::InvalidArgument);
  CHECK(b.power->set_gfx_voltage(1000) == fw::SmuStatus::Ok && b.fw11->count(Msg::ForceGfxVid) == 1);
  CHECK(b.power->set_gfx_voltage(fw::AmdFwSmuControl::kNoVoltageOverride) == fw::SmuStatus::Ok && b.fw11->count(Msg::UnforceGfxVid) == 1);
  CHECK(b.power->temperature_millicelsius() == -1);
  // Not on the discrete chips.
  Bench n;
  PowerReport r2;
  CHECK(n.power->start(n.ps, &r2) == fw::SmuStatus::Ok);
  CHECK(n.power->request_gfxclk(1500) == fw::SmuStatus::NotSupported);
}

}  // namespace

// INFO's SMU side (AmdNavi1xInfoPower, Navi1x.md 17 over 15.6): DPM follows the SMU, the edge temperature, the profiling and peak
// clocks in 10 kHz units, the sensors the metrics reader does not expose, and the GFXOFF bracket of READ_MMR_REG.
void test_info_power() {
  Bench b;
  AmdNavi1xInfoPower info(*b.power, chip_info(Chip::kNavi10), 0xC2);
  uint32_t value = 0;
  CHECK(!info.dpm_enabled());
  CHECK(info.read_sensor(hardware::amd_core::InfoSensor::kStablePstateSclk, &value) == hardware::amd_core::info_err::kEinval);
  PowerReport report;
  CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
  CHECK(info.dpm_enabled());
  b.fw11->metrics.assign(smu::metrics::kBytes, 0);
  put16(b.fw11->metrics, smu::metrics::kTemperatureEdge.offset, 52);
  CHECK(info.read_sensor(hardware::amd_core::InfoSensor::kGpuTemp, &value) == 0 && value == 52000);
  CHECK(info.read_sensor(hardware::amd_core::InfoSensor::kStablePstateSclk, &value) == 0 && value == 130000);
  CHECK(info.read_sensor(hardware::amd_core::InfoSensor::kStablePstateMclk, &value) == 0 && value == 62500);
  CHECK(info.read_sensor(hardware::amd_core::InfoSensor::kPeakPstateSclk, &value) == 0 &&
        value == peak_gfx_clock_mhz(chip_info(Chip::kNavi10), 0xC2) * 100);
  CHECK(info.read_sensor(hardware::amd_core::InfoSensor::kPeakPstateMclk, &value) == 0 && value == 75000);   // the top UCLK level
  for (hardware::amd_core::InfoSensor s : {hardware::amd_core::InfoSensor::kGfxSclk, hardware::amd_core::InfoSensor::kGfxMclk,
                                           hardware::amd_core::InfoSensor::kGpuLoad, hardware::amd_core::InfoSensor::kGpuAvgPower,
                                           hardware::amd_core::InfoSensor::kGpuInputPower, hardware::amd_core::InfoSensor::kVddnb,
                                           hardware::amd_core::InfoSensor::kVddgfx}) {
    CHECK(info.read_sensor(s, &value) == hardware::amd_core::info_err::kEinval);
  }
  // A refused metrics transfer: the temperature read fails.
  b.dev.time.advance(2000);
  b.fw11->responses[b.fw11->number(Msg::TransferTableSmu2Dram)] = 0xFF;
  CHECK(info.read_sensor(hardware::amd_core::InfoSensor::kGpuTemp, &value) == hardware::amd_core::info_err::kEinval);
  b.fw11->responses.clear();
  // The bracket: with GFXOFF allowed, a disallow at the begin and an allow at the end; a refused disallow is reported.
  CHECK(b.power->allow_gfxoff() == fw::SmuStatus::Ok);
  const size_t disallows = b.fw11->count(Msg::DisallowGfxOff), allows = b.fw11->count(Msg::AllowGfxOff);
  CHECK(info.begin_gfx_access() && b.fw11->count(Msg::DisallowGfxOff) == disallows + 1);
  info.end_gfx_access();
  CHECK(b.fw11->count(Msg::AllowGfxOff) == allows + 1);
  b.fw11->responses[b.fw11->number(Msg::DisallowGfxOff)] = 0xFF;
  CHECK(!info.begin_gfx_access());
  b.fw11->responses.clear();
  b.power->stop();
  CHECK(!info.dpm_enabled());
  // Cyan Skillfish has no profiles.
  Bench c(Chip::kCyanSkillfish, 0x13FE);
  AmdNavi1xInfoPower cs(*c.power, chip_info(Chip::kCyanSkillfish), 0);
  CHECK(c.power->start(c.ps, &report) == fw::SmuStatus::Ok);
  CHECK(cs.read_sensor(hardware::amd_core::InfoSensor::kStablePstateSclk, &value) == hardware::amd_core::info_err::kEinval);
  CHECK(cs.read_sensor(hardware::amd_core::InfoSensor::kPeakPstateSclk, &value) == hardware::amd_core::info_err::kEinval);
}

// 13 "Power": PowerUpVcn with argument 1, PowerDownVcn, PowerUpJpeg and PowerDownJpeg with 0, only while VCN_PG / JPEG_PG are
// enabled; nothing sent (Ok) without them; NotSupported before start; a refused message is reported.
void test_video_power() {
  {
    Bench b;
    CHECK(b.power->video_power(VideoBlock::kVcn, true) == fw::SmuStatus::NotSupported);
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    CHECK(b.power->feature_enabled(feat::kVcnPg) && b.power->feature_enabled(feat::kJpegPg));
    using Sent = FakeAmdNavi1xSmu11::Sent;
    CHECK(b.power->video_power(VideoBlock::kVcn, true) == fw::SmuStatus::Ok);
    CHECK(!b.fw11->sent.empty() && b.fw11->sent.back() == (Sent{b.fw11->number(Msg::PowerUpVcn), 1}));
    CHECK(b.power->video_power(VideoBlock::kJpeg, true) == fw::SmuStatus::Ok);
    CHECK(b.fw11->sent.back() == (Sent{b.fw11->number(Msg::PowerUpJpeg), 0}));
    CHECK(b.power->video_power(VideoBlock::kJpeg, false) == fw::SmuStatus::Ok);
    CHECK(b.fw11->sent.back() == (Sent{b.fw11->number(Msg::PowerDownJpeg), 0}));
    CHECK(b.power->video_power(VideoBlock::kVcn, false) == fw::SmuStatus::Ok);
    CHECK(b.fw11->sent.back() == (Sent{b.fw11->number(Msg::PowerDownVcn), 0}));
    CHECK(b.fw11->number(Msg::PowerUpVcn) == 0x2B && b.fw11->number(Msg::PowerDownJpeg) == 0x2E);
    b.fw11->responses[b.fw11->number(Msg::PowerUpVcn)] = 0xFF;
    CHECK(b.power->video_power(VideoBlock::kVcn, true) != fw::SmuStatus::Ok);
    b.fw11->responses.clear();
    b.power->stop();
    CHECK(b.power->video_power(VideoBlock::kJpeg, true) == fw::SmuStatus::NotSupported);
  }
  {
    // The firmware enables neither power-gating feature: the blocks are never gated and nothing is sent.
    Bench b;
    b.fw11->refuse = (uint64_t{1} << feat::kVcnPg) | (uint64_t{1} << feat::kJpegPg);
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    CHECK(!b.power->feature_enabled(feat::kVcnPg) && !b.power->feature_enabled(feat::kJpegPg));
    const size_t sent = b.fw11->sent.size();
    CHECK(b.power->video_power(VideoBlock::kVcn, true) == fw::SmuStatus::Ok);
    CHECK(b.power->video_power(VideoBlock::kJpeg, false) == fw::SmuStatus::Ok);
    CHECK(b.fw11->sent.size() == sent);
    b.power->stop();
  }
}

void test_display_smu() {
  using Clk = fw::swsmu::Clock;
  const auto id = [](Clk c) { return FakeAmdNavi1xSmu11::clock_id(c); };
  {
    Bench b;
    DisplaySmuClocks c;
    CHECK(b.power->display_clocks(&c) == fw::SmuStatus::NotSupported && c.memory_levels == 0);
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    // UCLK has no DC-mode answer (GetMaxDpmFreq: 750); SOCCLK 900, DCEFCLK 650, DISPCLK 1200, PHYCLK 810; PIXCLK answers 0 twice.
    b.fw11->dc_max[id(Clk::Socclk)] = 900;
    b.fw11->dc_max[id(Clk::Dcefclk)] = 650;
    b.fw11->dc_max[id(Clk::Dispclk)] = 1200;
    b.fw11->dc_max[id(Clk::Phyclk)] = 810;
    CHECK(b.power->display_clocks(&c) == fw::SmuStatus::Ok);
    CHECK(c.memory_levels == 3 && c.memory_level_khz[0] == 100000 && c.memory_level_khz[1] == 500000 && c.memory_level_khz[2] == 750000);
    CHECK(c.have_maxima && c.max_memclk_khz == 750000 && c.max_socclk_khz == 900000 && c.max_dcfclk_khz == 650000);
    CHECK(c.max_dispclk_khz == 1200000 && c.max_phyclk_khz == 810000 && c.max_dppclk_khz == 0 && c.max_dscclk_khz == 0);
    CHECK(b.fw11->sent_with(Msg::GetDcModeMaxDpmFreq, uint32_t{id(Clk::Uclk)} << 16) && b.fw11->sent_with(Msg::GetMaxDpmFreq, uint32_t{id(Clk::Uclk)} << 16));
    CHECK(b.fw11->sent_with(Msg::GetDcModeMaxDpmFreq, uint32_t{id(Clk::Pixclk)} << 16));
    // UCLK above SOCCLK is capped at it.
    b.fw11->dc_max[id(Clk::Uclk)] = 1000;
    CHECK(b.power->display_clocks(&c) == fw::SmuStatus::Ok && c.max_memclk_khz == 900000);
    // A refused message fails the whole answer.
    b.fw11->responses[b.fw11->number(Msg::GetDcModeMaxDpmFreq)] = 0xFF;
    CHECK(b.power->display_clocks(&c) != fw::SmuStatus::Ok && !c.have_maxima && c.memory_levels == 0);
    b.fw11->responses.clear();

    // The watermark table goes to TABLE_WATERMARKS through the driver table.
    std::vector<uint8_t> table(smu::watermarks::kBytes);
    for (size_t i = 0; i < table.size(); ++i) table[i] = static_cast<uint8_t>(i * 7);
    CHECK(b.power->write_watermarks(ConstByteView(table.data(), table.size())) == fw::SmuStatus::Ok);
    CHECK(b.fw11->sent_with(Msg::TransferTableDram2Smu, smu::table::kWatermarks));
    const auto up = b.fw11->uploaded.find(smu::table::kWatermarks);
    CHECK(up != b.fw11->uploaded.end() && up->second.size() >= table.size() && std::equal(table.begin(), table.end(), up->second.begin()));
    CHECK(b.power->write_watermarks(ConstByteView(table.data(), table.size() - 1)) == fw::SmuStatus::InvalidArgument);
    b.fw11->responses[b.fw11->number(Msg::TransferTableDram2Smu)] = 0xFF;
    CHECK(b.power->write_watermarks(ConstByteView(table.data(), table.size())) != fw::SmuStatus::Ok);
    b.fw11->responses.clear();
    b.power->stop();
    CHECK(b.power->display_clocks(&c) == fw::SmuStatus::NotSupported);
    CHECK(b.power->write_watermarks(ConstByteView(table.data(), table.size())) == fw::SmuStatus::NotSupported);
  }
  {
    // Without DPM on UCLK, SOCCLK and DCEFCLK: the boot clocks; DISPCLK and PHYCLK unlimited; nothing asked.
    Bench b;
    b.fw11->refuse = (uint64_t{1} << feat::kDpmUclk) | (uint64_t{1} << feat::kDpmSocclk) | (uint64_t{1} << feat::kDpmDcefclk);
    PowerReport report;
    CHECK(b.power->start(b.ps, &report) == fw::SmuStatus::Ok);
    const size_t sent = b.fw11->sent.size();
    DisplaySmuClocks c;
    CHECK(b.power->display_clocks(&c) == fw::SmuStatus::Ok && b.fw11->sent.size() == sent);
    CHECK(c.memory_levels == 1 && c.memory_level_khz[0] == 500000);
    CHECK(c.max_memclk_khz == 500000 && c.max_socclk_khz == 600000 && c.max_dcfclk_khz == 300000);
    CHECK(c.max_dispclk_khz == 0xFFFFFFFFu && c.max_phyclk_khz == 0xFFFFFFFFu);
    b.power->stop();
  }
  {
    Bench b(Chip::kCyanSkillfish, 0x13FE);
    DisplaySmuClocks c;
    CHECK(b.power->display_clocks(&c) == fw::SmuStatus::NotSupported);
  }
}

int main() {
  test_display_smu();
  test_video_power();
  test_info_power();
  test_bring_up_order();
  test_dpm_tables_disabled();
  test_umc_workaround();
  test_gfxoff();
  test_gfxoff_not_allowed();
  test_secure_and_baco();
  test_metrics();
  test_interrupts();
  test_failures();
  test_cyan_skillfish();
  if (g_failed != 0) {
    printf("AmdNavi1xPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xPowerTest: all passed\n");
  return 0;
}
