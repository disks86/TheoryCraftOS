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

// The powerplay managers of docs/Hardware/AMD/FirmwarePspSmu.md section 7.6 (Vega 10, Vega 12, Vega 20, Raven) against a powerplay
// firmware model: the generated per-table layouts, the per-table buffers and transfers, the start checks, the three enable sequences,
// the Raven run time with the GFXOFF poll, and the PPTable thermal limits of 15.7.
#include <stdio.h>
#include <string.h>
#include <map>
#include <memory>
#include <vector>
#include "FakeAmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPowerplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMessages.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwSmu;
using amd_fw_test::SentMessage;
using swsmu::Table;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

namespace v10 = ppsmc::vega10_ppsmc;
namespace v12 = ppsmc::vega12_ppsmc;
namespace v20 = ppsmc::vega20_ppsmc;
namespace rv = ppsmc::rv_ppsmc;

constexpr uint32_t kMp1Seg0 = 0x16000, kPwrSeg0 = 0x8000;

// One chip with its powerplay mailbox, a firmware model that keeps every table by TABLE_* number and moves it through the buffer whose
// address the last SetDriverDramAddrHigh/Low named.
struct Rig {
  FakeAmdFwGpu gpu;
  drivertest::FakeDriverTime time;
  SmuTraits traits;
  ResolvedMailbox mailbox;
  std::unique_ptr<FakeAmdFwSmu> fw;
  std::unique_ptr<LegacyMailbox> smu;
  std::unique_ptr<AmdFwPowerplay> pp;
  PowerplayMessages m{};
  uint32_t high = 0, low = 0;
  std::map<uint32_t, std::vector<uint8_t>> tables;   // by full transfer argument
  bool ok = false;

  explicit Rig(Chip chip, DeviceId id = {}) {
    gpu.set_segment(Ip::Mp1, 0, kMp1Seg0);
    gpu.set_segment(Ip::Pwr, 0, kPwrSeg0);
    if (!smu_traits(chip, IpVersion{}, false, &traits) || !resolve_mailbox(gpu, traits.mailbox, &mailbox)) return;
    fw = std::make_unique<FakeAmdFwSmu>(gpu, mailbox);
    gpu.mmio.poke(mailbox.response, 1);
    smu = std::make_unique<LegacyMailbox>(gpu.mmio, time, mailbox, LegacyKind::Powerplay, 5000);
    pp = std::make_unique<AmdFwPowerplay>(gpu, time, *smu, chip, id, 2000);
    m = pp->messages();
    if (traits.firmware_flags) gpu.smn[mp1_smn(traits.firmware_flags)] = 1;
    fw->outputs[m.set_driver_dram_high] = [this](uint32_t a) { high = a; return 0u; };
    fw->outputs[m.set_driver_dram_low] = [this](uint32_t a) { low = a; return 0u; };
    fw->outputs[m.smu2dram] = [this](uint32_t a) {
      auto& t = tables[a];
      ByteView b = gpu.buffer_at((uint64_t{high} << 32) | low, t.size());
      if (!t.empty() && !b.empty()) memcpy(b.data(), t.data(), t.size());
      return 0u;
    };
    fw->outputs[m.dram2smu] = [this](uint32_t a) {
      auto& t = tables[a];
      if (t.empty()) t.resize(table_size(a & 0xFFFF));
      ByteView b = gpu.buffer_at((uint64_t{high} << 32) | low, t.size());
      if (!b.empty()) memcpy(t.data(), b.data(), t.size());
      return 0u;
    };
    ok = true;
  }
  uint32_t table_size(uint32_t number) const {
    for (uint32_t i = 0; i < powerplay_table_count(pp->chip()); ++i) {
      PowerplayTableInfo info;
      if (powerplay_table_at(pp->chip(), i, &info) && info.number == number) return info.bytes;
    }
    return 0;
  }
  std::vector<uint32_t> numbers() const {
    std::vector<uint32_t> v;
    for (const SentMessage& s : fw->sent) v.push_back(s.number);
    return v;
  }
  bool sent(uint32_t number, uint32_t argument) const {
    for (const SentMessage& s : fw->sent) {
      if (s.number == number && s.argument == argument) return true;
    }
    return false;
  }
  int index_of(uint32_t number) const {
    for (size_t i = 0; i < fw->sent.size(); ++i) {
      if (fw->sent[i].number == number) return static_cast<int>(i);
    }
    return -1;
  }
};

uint32_t info_bytes(PowerplayChip chip, Table table) {
  PowerplayTableInfo info;
  return powerplay_table(chip, table, &info) ? info.bytes : 0;
}

// --- generated layouts

void test_layouts() {
  PowerplayChip c;
  CHECK(powerplay_chip(Chip::Vega10, &c) && c == PowerplayChip::Vega10);
  CHECK(powerplay_chip(Chip::Picasso, &c) && c == PowerplayChip::Raven);
  CHECK(powerplay_chip(Chip::Raven2, &c) && c == PowerplayChip::Raven);
  CHECK(!powerplay_chip(Chip::Arcturus, &c));
  CHECK(!powerplay_chip(Chip::Polaris10, &c));

  // The buffers of 7.6 per chip, in its order, with the TABLE_* numbers of the headers.
  struct Want {
    Table table;
    uint16_t number;
    uint32_t bytes;
    bool tool;
  };
  const Want vega10[] = {{Table::Pptable, 0, 800, false}, {Table::Watermarks, 1, 124, false}, {Table::Avfs, 2, 160, false},
                         {Table::Pmstatuslog, 5, 0x19000, true}, {Table::AvfsFuseOverride, 4, 128, false}};
  const Want vega12[] = {{Table::Pptable, 0, 980, false}, {Table::Watermarks, 1, 124, false}, {Table::Pmstatuslog, 5, 0x19000, true},
                         {Table::AvfsFuseOverride, 4, 136, false}, {Table::Overdrive, 9, 28, false}, {Table::SmuMetrics, 6, 88, false}};
  const Want vega20[] = {{Table::Pptable, 0, 1256, false}, {Table::Watermarks, 1, 124, false}, {Table::Pmstatuslog, 5, 0x19000, true},
                         {Table::Overdrive, 9, 32, false}, {Table::SmuMetrics, 6, 96, false}, {Table::ActivityMonitorCoeff, 8, 128, false}};
  const Want raven[] = {{Table::Watermarks, 1, 124, false}, {Table::Dpmclocks, 4, 160, false}};
  struct Case {
    PowerplayChip chip;
    const Want* want;
    uint32_t count;
    bool vram_only;
  };
  const Case cases[] = {{PowerplayChip::Vega10, vega10, 5, true}, {PowerplayChip::Vega12, vega12, 6, true},
                        {PowerplayChip::Vega20, vega20, 6, true}, {PowerplayChip::Raven, raven, 2, false}};
  for (const Case& k : cases) {
    CHECK_EQ(powerplay_table_count(k.chip), k.count);
    for (uint32_t i = 0; i < k.count; ++i) {
      PowerplayTableInfo info;
      CHECK(powerplay_table_at(k.chip, i, &info));
      CHECK(info.table == k.want[i].table);
      CHECK_EQ(info.number, k.want[i].number);
      CHECK_EQ(info.bytes, k.want[i].bytes);
      CHECK(info.tool == k.want[i].tool);
      CHECK(info.vram_only == k.vram_only);
    }
    PowerplayTableInfo info;
    CHECK(!powerplay_table_at(k.chip, k.count, &info));
  }
  PowerplayTableInfo none;
  CHECK(!powerplay_table(PowerplayChip::Vega10, Table::SmuMetrics, &none));
  CHECK(!powerplay_table(PowerplayChip::Raven, Table::Pptable, &none));
  uint32_t v = 0;
  CHECK(powerplay_driver_if_version(PowerplayChip::Vega10, &v) && v == 0xE);
  CHECK(powerplay_driver_if_version(PowerplayChip::Vega12, &v) && v == 0x10);
  CHECK(!powerplay_driver_if_version(PowerplayChip::Vega20, &v));
  CHECK(powerplay_driver_if_version(PowerplayChip::Raven, &v) && v == 0x6);
  CHECK(StringView(powerplay_interface_header(PowerplayChip::Vega12)) == "pm/powerplay/inc/vega12/smu9_driver_if.h");

  // Fields by header name, from each chip's own header (Vega 10 and Vega 12 share the file name smu9_driver_if.h).
  SmuField f;
  CHECK(powerplay_table_field(PowerplayChip::Vega10, Table::Pptable, "TedgeLimit", &f) && f.offset == 0x6 && f.kind == SmuFieldKind::U16);
  CHECK(powerplay_table_field(PowerplayChip::Vega12, Table::Pptable, "TedgeLimit", &f) && f.offset == 0x28);
  CHECK(powerplay_table_field(PowerplayChip::Vega20, Table::Pptable, "PcieLaneCount[1]", &f) && f.offset == 0x25B);
  CHECK(powerplay_table_field(PowerplayChip::Vega20, Table::Overdrive, "OverDrivePct", &f) && f.offset == 0x12 && f.kind == SmuFieldKind::I16);
  CHECK(!powerplay_table_field(PowerplayChip::Vega20, Table::Overdrive, "NoSuchField", &f));
  CHECK(!powerplay_table_field(PowerplayChip::Vega20, Table::Pptable, "PcieLaneCount[2]", &f));   // out of the array
  CHECK(!powerplay_table_field(PowerplayChip::Vega20, Table::Pmstatuslog, "x", &f));              // the tool buffer has no layout
}

// --- buffers and transfers

void test_buffers() {
  Rig r(Chip::Vega20);
  CHECK(r.ok && r.pp->valid());
  CHECK(r.pp->allocate_tables() == SmuStatus::Ok);
  CHECK_EQ(r.gpu.allocations.size(), 6);
  for (const auto& a : r.gpu.allocations) {
    CHECK(a.alignment == 4096 && a.bytes % 4096 == 0 && a.placement == Placement::Vram);
  }
  CHECK_EQ(r.gpu.allocations[2].bytes, 0x19000);
  CHECK(r.pp->buffer(Table::Overdrive) != nullptr && r.pp->buffer(Table::Avfs) == nullptr);
  CHECK_EQ(r.gpu.live_buffers(), 6);
  r.pp->release_tables();
  CHECK_EQ(r.gpu.live_buffers(), 0);
  CHECK(r.pp->buffer(Table::Overdrive) == nullptr);

  // The fourth allocation fails: the three before it are given back.
  r.gpu.fail_allocations_after = 3;
  CHECK(r.pp->allocate_tables() == SmuStatus::Failed);
  CHECK_EQ(r.gpu.live_buffers(), 0);

  // Raven: VRAM or GTT.
  Rig rv(Chip::Raven);
  CHECK(rv.pp->allocate_tables() == SmuStatus::Ok);
  CHECK(rv.gpu.allocations.size() == 2 && rv.gpu.allocations[0].placement == Placement::VramOrGtt);

  // Not a powerplay chip: nothing is allocated or sent.
  FakeAmdFwGpu gpu;
  drivertest::FakeDriverTime time;
  ResolvedMailbox mailbox;
  LegacyMailbox mb(gpu.mmio, time, mailbox, LegacyKind::Powerplay);
  AmdFwPowerplay other(gpu, time, mb, Chip::Other, DeviceId{});
  CHECK(!other.valid());
  CHECK(other.allocate_tables() == SmuStatus::NotSupported && gpu.allocations.empty());
  PowerplayStartReport report;
  CHECK(other.start(&report) == SmuStatus::NotSupported);
}

void test_transfers() {
  Rig r(Chip::Vega20);
  CHECK(r.pp->allocate_tables() == SmuStatus::Ok);
  // Driver to SMU: copy, HDP flush, the table's own address, TransferTableDram2Smu.
  std::vector<uint8_t> od(32);
  for (size_t i = 0; i < od.size(); ++i) od[i] = static_cast<uint8_t>(i + 1);
  CHECK(r.pp->table_to_smu(Table::Overdrive, 0, ConstByteView(od.data(), od.size())) == SmuStatus::Ok);
  const uint64_t address = r.pp->buffer(Table::Overdrive)->gpu_address;
  CHECK(r.fw->sent.size() == 3);
  CHECK(r.fw->sent[0] == (SentMessage{v20::PPSMC_MSG_SetDriverDramAddrHigh, static_cast<uint32_t>(address >> 32)}));
  CHECK(r.fw->sent[1] == (SentMessage{v20::PPSMC_MSG_SetDriverDramAddrLow, static_cast<uint32_t>(address)}));
  CHECK(r.fw->sent[2] == (SentMessage{v20::PPSMC_MSG_TransferTableDram2Smu, 9}));
  CHECK(r.gpu.hdp_flushes == 1);
  CHECK(r.tables[9] == od);

  // SMU to driver, the activity-monitor table of workload bit 4: (4 << 16) | 8, its own buffer, HDP invalidate.
  std::vector<uint8_t>& am = r.tables[(4u << 16) | 8];
  am.assign(128, 0x5A);
  std::vector<uint8_t> out(128);
  r.fw->sent.clear();
  CHECK(r.pp->table_from_smu(Table::ActivityMonitorCoeff, 4, ByteView(out.data(), out.size())) == SmuStatus::Ok);
  CHECK(out == am && r.gpu.hdp_invalidates == 1);
  const uint64_t am_address = r.pp->buffer(Table::ActivityMonitorCoeff)->gpu_address;
  CHECK(am_address != address);
  CHECK(r.sent(v20::PPSMC_MSG_SetDriverDramAddrLow, static_cast<uint32_t>(am_address)));
  CHECK(r.sent(v20::PPSMC_MSG_TransferTableSmu2Dram, (4u << 16) | 8));

  // Refusals: a wrong size, the tool buffer, a table the chip has no buffer for. Nothing is sent.
  r.fw->sent.clear();
  CHECK(r.pp->table_to_smu(Table::Overdrive, 0, ConstByteView(od.data(), 31)) == SmuStatus::InvalidArgument);
  CHECK(r.pp->table_from_smu(Table::Overdrive, 0, ByteView(out.data(), 33)) == SmuStatus::InvalidArgument);
  CHECK(r.pp->table_to_smu(Table::Pmstatuslog, 0, ConstByteView(od.data(), od.size())) == SmuStatus::NotSupported);
  CHECK(r.pp->table_to_smu(Table::Avfs, 0, ConstByteView(od.data(), od.size())) == SmuStatus::NotSupported);
  CHECK(r.fw->sent.empty());

  // A failed transfer: the data is not copied out.
  r.fw->responses[v20::PPSMC_MSG_TransferTableSmu2Dram] = 0xFF;
  std::fill(out.begin(), out.end(), 0);
  CHECK(r.pp->table_from_smu(Table::ActivityMonitorCoeff, 4, ByteView(out.data(), out.size())) == SmuStatus::Failed);
  CHECK(out[0] == 0);
  // A failed address message stops before the transfer.
  r.fw->responses[v20::PPSMC_MSG_SetDriverDramAddrHigh] = 0xFE;
  r.fw->sent.clear();
  CHECK(r.pp->table_to_smu(Table::Overdrive, 0, ConstByteView(od.data(), od.size())) == LegacyMailbox::decode(LegacyKind::Powerplay, 0xFE));
  CHECK(r.pp->table_to_smu(Table::Overdrive, 0, ConstByteView(od.data(), od.size())) != SmuStatus::Ok);
  CHECK(r.fw->sent.size() == 2 && r.fw->sent[1].number == v20::PPSMC_MSG_SetDriverDramAddrHigh);

  // Without buffers.
  Rig fresh(Chip::Vega12);
  CHECK(fresh.pp->table_to_smu(Table::Overdrive, 0, ConstByteView(od.data(), 28)) == SmuStatus::InvalidArgument);
}

// --- start

void test_start_vega10() {
  {
    Rig r(Chip::Vega10, DeviceId{0x6863, 0});
    CHECK(r.pp->allocate_tables() == SmuStatus::Ok);
    r.fw->outputs[v10::PPSMC_MSG_GetDriverIfVersion] = [](uint32_t) { return 0xEu; };
    PowerplayStartReport report;
    CHECK(r.pp->start(&report) == SmuStatus::Ok);
    CHECK(report.if_checked && report.if_version == 0xE);
    const uint64_t tool = r.pp->buffer(Table::Pmstatuslog)->gpu_address;
    CHECK(r.fw->sent == (std::vector<SentMessage>{{v10::PPSMC_MSG_GetDriverIfVersion, 0},
                                                  {v10::PPSMC_MSG_SetToolsDramAddrHigh, static_cast<uint32_t>(tool >> 32)},
                                                  {v10::PPSMC_MSG_SetToolsDramAddrLow, static_cast<uint32_t>(tool)}}));
    // A different interface version stops the start before the tool table.
    r.fw->outputs[v10::PPSMC_MSG_GetDriverIfVersion] = [](uint32_t) { return 0xDu; };
    r.fw->sent.clear();
    CHECK(r.pp->start(&report) == SmuStatus::NotSupported && r.fw->sent.size() == 1);
    // The PMFW not running (flags bit 0 clear): nothing is sent.
    r.gpu.smn[mp1_smn(0x3010028)] = 0;
    r.fw->sent.clear();
    CHECK(r.pp->start(&report) == SmuStatus::NotSupported && r.fw->sent.empty());
  }
  // 0x687F revisions 0xC0, 0xC1, 0xC3 skip the check; 0xC2 does not.
  for (const uint8_t revision : {0xC0, 0xC1, 0xC3, 0xC2}) {
    Rig r(Chip::Vega10, DeviceId{0x687F, revision});
    CHECK(r.pp->allocate_tables() == SmuStatus::Ok);
    r.fw->outputs[v10::PPSMC_MSG_GetDriverIfVersion] = [](uint32_t) { return 0x1u; };
    PowerplayStartReport report;
    const SmuStatus status = r.pp->start(&report);
    if (revision == 0xC2) {
      CHECK(status == SmuStatus::NotSupported && report.if_checked);
    } else {
      CHECK(status == SmuStatus::Ok && !report.if_checked && r.index_of(v10::PPSMC_MSG_GetDriverIfVersion) < 0);
    }
  }
  // No tool buffer yet.
  Rig r(Chip::Vega10, DeviceId{0x687F, 0xC0});
  PowerplayStartReport report;
  CHECK(r.pp->start(&report) == SmuStatus::InvalidArgument);
}

void test_start_vega12_20() {
  {
    Rig r(Chip::Vega12);
    CHECK(r.pp->allocate_tables() == SmuStatus::Ok);
    PowerplayStartReport report;
    CHECK(r.pp->start(&report) == SmuStatus::Ok);
    CHECK(!report.if_checked);
    CHECK(r.numbers() == (std::vector<uint32_t>{v12::PPSMC_MSG_SetToolsDramAddrHigh, v12::PPSMC_MSG_SetToolsDramAddrLow}));
  }
  struct Gate {
    uint32_t version;
    bool ecc, df, socket;
  };
  for (const Gate g : {Gate{0x282000, false, false, false}, Gate{0x282100, true, false, false}, Gate{0x282E00, true, false, true},
                       Gate{0x283200, true, true, false}}) {
    Rig r(Chip::Vega20);
    CHECK(r.traits.firmware_flags == 0x3010024);
    CHECK(r.pp->allocate_tables() == SmuStatus::Ok);
    r.fw->outputs[v20::PPSMC_MSG_GetSmuVersion] = [g](uint32_t) { return g.version; };
    PowerplayStartReport report;
    CHECK(r.pp->start(&report) == SmuStatus::Ok);
    CHECK(report.smu_version == g.version && report.ecc_allowed == g.ecc && report.df_cstate_control == g.df &&
          report.metrics_socket_power == g.socket);
    CHECK(r.numbers() == (std::vector<uint32_t>{v20::PPSMC_MSG_SetToolsDramAddrHigh, v20::PPSMC_MSG_SetToolsDramAddrLow,
                                                 v20::PPSMC_MSG_GetSmuVersion}));
  }
  // Vega 20 reads its own flags address.
  Rig r(Chip::Vega20);
  CHECK(r.pp->allocate_tables() == SmuStatus::Ok);
  r.gpu.smn[mp1_smn(0x3010024)] = 0;
  r.gpu.smn[mp1_smn(0x3010028)] = 1;
  PowerplayStartReport report;
  CHECK(r.pp->start(&report) == SmuStatus::NotSupported);
}

void test_start_raven() {
  struct Case {
    Chip chip;
    uint32_t version, if_version;
    SmuStatus status;
    bool gfxoff;
  };
  const Case cases[] = {{Chip::Raven, 0x1E4400, 6, SmuStatus::Ok, false}, {Chip::Raven, 0x1E4500, 7, SmuStatus::Ok, true},
                        {Chip::Raven2, 0x1E4400, 6, SmuStatus::Ok, true}, {Chip::Picasso, 0x200000, 8, SmuStatus::NotSupported, true}};
  for (const Case& c : cases) {
    Rig r(c.chip);
    r.fw->outputs[rv::PPSMC_MSG_GetSmuVersion] = [c](uint32_t) { return c.version; };
    r.fw->outputs[rv::PPSMC_MSG_GetDriverIfVersion] = [c](uint32_t) { return c.if_version; };
    PowerplayStartReport report;
    CHECK(r.pp->start(&report) == c.status);
    CHECK(report.firmware_version == c.version >> 8 && report.gfxoff_allowed == c.gfxoff && report.if_checked);
    // The version comes first, then the interface version; no flags check and no tool table.
    CHECK(r.numbers() == (std::vector<uint32_t>{rv::PPSMC_MSG_GetSmuVersion, rv::PPSMC_MSG_GetDriverIfVersion}));
    if (!c.gfxoff) CHECK(r.pp->raven_set_gfxoff(true) == SmuStatus::NotSupported);
  }
  // A failed version read.
  Rig r(Chip::Raven);
  r.fw->responses[rv::PPSMC_MSG_GetSmuVersion] = 0xFF;
  PowerplayStartReport report;
  CHECK(r.pp->start(&report) == SmuStatus::Failed && r.fw->sent.size() == 1);
}

// --- enable sequences

void test_enable_vega10() {
  Rig r(Chip::Vega10);
  CHECK(r.pp->allocate_tables() == SmuStatus::Ok);
  std::vector<uint8_t> pptable(800, 0x11), fuse(128, 0x22);
  Vega10EnableConfig config;
  config.telemetry = 0x1234;
  config.pptable = ConstByteView(pptable.data(), pptable.size());
  config.avfs_fuse_override = ConstByteView(fuse.data(), fuse.size());
  config.lock_soc_voltage = true;
  config.floor_soc_voltage = 0x55;
  config.min_deep_sleep_dcefclk = 8;
  config.features = 0x3FFFFFF;
  config.pcie_dpm = false;
  CHECK(r.pp->enable_vega10(config) == SmuStatus::Ok);
  const std::vector<uint32_t> want = {
      v10::PPSMC_MSG_ConfigureTelemetry, v10::PPSMC_MSG_SetFloorSocVoltage, v10::PPSMC_MSG_SetMinDeepSleepDcefclk,
      v10::PPSMC_MSG_SetDriverDramAddrHigh, v10::PPSMC_MSG_SetDriverDramAddrLow, v10::PPSMC_MSG_TransferTableDram2Smu,
      v10::PPSMC_MSG_SetDriverDramAddrHigh, v10::PPSMC_MSG_SetDriverDramAddrLow, v10::PPSMC_MSG_TransferTableDram2Smu,
      v10::PPSMC_MSG_EnableSmuFeatures, v10::PPSMC_MSG_SetFloorSocVoltage, v10::PPSMC_MSG_DisableSmuFeatures};
  CHECK(r.numbers() == want);
  CHECK(r.sent(v10::PPSMC_MSG_ConfigureTelemetry, 0x1234) && r.sent(v10::PPSMC_MSG_SetFloorSocVoltage, 0x55) &&
        r.sent(v10::PPSMC_MSG_SetFloorSocVoltage, 0) && r.sent(v10::PPSMC_MSG_EnableSmuFeatures, 0x3FFFFFF) &&
        r.sent(v10::PPSMC_MSG_DisableSmuFeatures, 1u << kPpFeatureDpmLink) && r.sent(v10::PPSMC_MSG_TransferTableDram2Smu, 0) &&
        r.sent(v10::PPSMC_MSG_TransferTableDram2Smu, 4));
  CHECK(r.tables[0] == pptable && r.tables[4] == fuse);

  // No lock, PCIe DPM on, no fuse override: the plain sequence.
  r.fw->sent.clear();
  config.lock_soc_voltage = false;
  config.pcie_dpm = true;
  config.avfs_fuse_override = ConstByteView();
  CHECK(r.pp->enable_vega10(config) == SmuStatus::Ok);
  CHECK(r.numbers() == (std::vector<uint32_t>{v10::PPSMC_MSG_ConfigureTelemetry, v10::PPSMC_MSG_SetMinDeepSleepDcefclk,
                                               v10::PPSMC_MSG_SetDriverDramAddrHigh, v10::PPSMC_MSG_SetDriverDramAddrLow,
                                               v10::PPSMC_MSG_TransferTableDram2Smu, v10::PPSMC_MSG_EnableSmuFeatures}));
  // A PPTable of the wrong size stops before EnableSmuFeatures.
  r.fw->sent.clear();
  config.pptable = ConstByteView(pptable.data(), 799);
  CHECK(r.pp->enable_vega10(config) == SmuStatus::InvalidArgument);
  CHECK(r.index_of(v10::PPSMC_MSG_EnableSmuFeatures) < 0);
  // The wrong chip.
  Rig r12(Chip::Vega12);
  CHECK(r12.pp->enable_vega10(config) == SmuStatus::NotSupported);
}

void test_enable_vega12() {
  Rig r(Chip::Vega12);
  CHECK(r.pp->allocate_tables() == SmuStatus::Ok);
  std::vector<uint8_t> pptable(980, 0x33);
  r.fw->outputs[v12::PPSMC_MSG_GetEnabledSmuFeaturesHigh] = [](uint32_t) { return 0x1u; };
  r.fw->outputs[v12::PPSMC_MSG_GetEnabledSmuFeaturesLow] = [](uint32_t) { return 0x30Fu; };
  r.fw->outputs[v12::PPSMC_MSG_GetMaxDpmFreq] = [](uint32_t a) { return 1000 + (a >> 16); };
  r.fw->outputs[v12::PPSMC_MSG_GetMinDpmFreq] = [](uint32_t a) { return 100 + (a >> 16); };
  const PcieLevel levels[] = {{0, 6}, {3, 6}};
  Vega12EnableConfig config;
  config.allowed_features = 0x0000000123456789ull;
  config.pptable = ConstByteView(pptable.data(), pptable.size());
  config.boot_dcefclk_10khz = 60000;
  config.pcie_levels = ArrayView<const PcieLevel>(levels, 2);
  config.pcie_cap = {2, 4};
  config.pcie_dpm = true;
  config.power_containment = true;
  config.tdp_adjustment = 20;
  config.boot_gfxclk_10khz = 85200;
  config.boot_uclk_10khz = 80000;
  config.boot_socclk_10khz = 60000;
  PowerplayEnableReport report;
  CHECK(r.pp->enable_vega12(config, &report) == SmuStatus::Ok);
  std::vector<SentMessage> want = {{v12::PPSMC_MSG_NumOfDisplays, 0},
                                   {v12::PPSMC_MSG_SetAllowedFeaturesMaskHigh, 0x1},
                                   {v12::PPSMC_MSG_SetAllowedFeaturesMaskLow, 0x23456789},
                                   {v12::PPSMC_MSG_SetMinDeepSleepDcefclk, 600}};
  for (size_t i = 0; i < want.size(); ++i) CHECK(r.fw->sent.size() > i && r.fw->sent[i] == want[i]);
  CHECK(r.tables[0] == pptable);
  const int acg = r.index_of(v12::PPSMC_MSG_RunAcgBtc), all = r.index_of(v12::PPSMC_MSG_EnableAllSmuFeatures);
  CHECK(acg > r.index_of(v12::PPSMC_MSG_TransferTableDram2Smu) && all > acg);
  CHECK(r.index_of(v12::PPSMC_MSG_GetEnabledSmuFeaturesHigh) < r.index_of(v12::PPSMC_MSG_GetEnabledSmuFeaturesLow));
  CHECK_EQ(report.enabled_features, 0x10000030Full);
  // Both levels capped to Gen3 x8: level 0 lowered in width, level 1 in both.
  CHECK(r.sent(v12::PPSMC_MSG_OverridePcieParameters, (0u << 16) | (0u << 8) | 4));
  CHECK(r.sent(v12::PPSMC_MSG_OverridePcieParameters, (1u << 16) | (2u << 8) | 4));
  CHECK(r.sent(v12::PPSMC_MSG_OverDriveSetPercentage, 20));
  for (uint32_t clock = 0; clock < ppclk::kCountVega12; ++clock) {
    CHECK(r.sent(v12::PPSMC_MSG_GetMaxDpmFreq, clock << 16) && r.sent(v12::PPSMC_MSG_GetMinDpmFreq, clock << 16));
    CHECK(report.ranges[clock].max_mhz == 1000 + clock && report.ranges[clock].min_mhz == 100 + clock);
  }
  CHECK(!r.sent(v12::PPSMC_MSG_GetMaxDpmFreq, 10u << 16));
  CHECK(report.boot_gfxclk_mhz == 852 && report.boot_uclk_mhz == 800 && report.boot_socclk_mhz == 600 && report.boot_dcefclk_mhz == 600);
  CHECK(r.index_of(v12::PPSMC_MSG_DisableSmuFeaturesLow) < 0);

  // Without PCIe DPM: every level gets the capped maximum and link DPM is disabled; no power containment.
  r.fw->sent.clear();
  config.pcie_dpm = false;
  config.power_containment = false;
  CHECK(r.pp->enable_vega12(config, &report) == SmuStatus::Ok);
  CHECK(r.sent(v12::PPSMC_MSG_OverridePcieParameters, (0u << 16) | (2u << 8) | 4));
  CHECK(r.sent(v12::PPSMC_MSG_OverridePcieParameters, (1u << 16) | (2u << 8) | 4));
  CHECK(r.sent(v12::PPSMC_MSG_DisableSmuFeaturesLow, 1u << kPpFeatureDpmLink));
  CHECK_EQ(report.enabled_features, 0x10000020Full);
  CHECK(r.index_of(v12::PPSMC_MSG_OverDriveSetPercentage) < 0);

  // A level outside the powerplay range (Gen5) is refused before any override.
  r.fw->sent.clear();
  const PcieLevel gen5[] = {{4, 6}};
  config.pcie_levels = ArrayView<const PcieLevel>(gen5, 1);
  CHECK(r.pp->enable_vega12(config, &report) == SmuStatus::InvalidArgument);
  CHECK(r.index_of(v12::PPSMC_MSG_OverridePcieParameters) < 0);
  // A failing RunAcgBtc stops the sequence there.
  r.fw->sent.clear();
  config.pcie_levels = ArrayView<const PcieLevel>(levels, 2);
  r.fw->responses[v12::PPSMC_MSG_RunAcgBtc] = 0xFD;
  CHECK(r.pp->enable_vega12(config, &report) == SmuStatus::Failed);
  CHECK(r.fw->sent.back().number == v12::PPSMC_MSG_RunAcgBtc);
}

void test_enable_vega20() {
  Rig r(Chip::Vega20);
  CHECK(r.pp->allocate_tables() == SmuStatus::Ok);
  std::vector<uint8_t> pptable(1256, 0x44);
  // UCLK, SOCCLK and DCEFCLK DPM enabled (bits 2, 3, 9), plus link (8).
  r.fw->outputs[v20::PPSMC_MSG_GetEnabledSmuFeaturesHigh] = [](uint32_t) { return 0u; };
  r.fw->outputs[v20::PPSMC_MSG_GetEnabledSmuFeaturesLow] = [](uint32_t) { return 0x30Cu; };
  // DC-mode maximum: UCLK 0 (falls back to GetMaxDpmFreq), the others answer.
  r.fw->outputs[v20::PPSMC_MSG_GetDcModeMaxDpmFreq] = [](uint32_t a) {
    switch (a >> 16) {
      case ppclk::kUclk: return 0u;
      case ppclk::kSocclk: return 900u;
      case ppclk::kDcefclk: return 700u;
      case ppclk::kDispclk: return 1000u;
      case ppclk::kPhyclk: return 600u;
      case ppclk::kPixclk: return 1100u;
      default: return 1u;
    }
  };
  r.fw->outputs[v20::PPSMC_MSG_GetMaxDpmFreq] = [](uint32_t a) { return (a >> 16) == ppclk::kUclk ? 1000u : 0u; };
  r.fw->outputs[v20::PPSMC_MSG_GetPptLimit] = [](uint32_t a) { return a == 0 ? 250u : 0u; };
  // The firmware's overdrive table: GfxclkFmax 2500 (above the limit), UclkFmax 900 (inside), OverDrivePct -30 (below).
  std::vector<uint8_t>& od = r.tables[9];
  od.assign(32, 0);
  SmuField fmax, uclk, pct;
  CHECK(powerplay_table_field(PowerplayChip::Vega20, Table::Overdrive, "GfxclkFmax", &fmax));
  CHECK(powerplay_table_field(PowerplayChip::Vega20, Table::Overdrive, "UclkFmax", &uclk));
  CHECK(powerplay_table_field(PowerplayChip::Vega20, Table::Overdrive, "OverDrivePct", &pct));
  CHECK(write_field(ByteView(od.data(), od.size()), fmax, 2500) && write_field(ByteView(od.data(), od.size()), uclk, 900) &&
        write_field(ByteView(od.data(), od.size()), pct, -30));
  const OdLimit limits[] = {{"GfxclkFmax", 800, 2200}, {"UclkFmax", 800, 1100}, {"OverDrivePct", -20, 20}};

  const PcieLevel levels[] = {{1, 5}, {3, 6}};
  Vega20EnableConfig config;
  config.allowed_features = ~uint64_t{0};
  config.pptable = ConstByteView(pptable.data(), pptable.size());
  config.boot_dcefclk_10khz = 61500;
  config.boot_uclk_10khz = 100000;
  config.boot_socclk_10khz = 90000;
  config.boot_gfxclk_10khz = 150000;
  config.pcie_levels = ArrayView<const PcieLevel>(levels, 2);
  config.pcie_cap = {3, 6};
  config.power_containment = true;
  config.tdp_adjustment = 5;
  config.fclk_gfxclk_ratio = 0;
  config.od8 = ArrayView<const OdLimit>(limits, 3);
  PowerplayEnableReport report;
  CHECK(r.pp->enable_vega20(config, &report) == SmuStatus::Ok);
  const std::vector<uint32_t> head = {v20::PPSMC_MSG_NumOfDisplays, v20::PPSMC_MSG_SetAllowedFeaturesMaskHigh,
                                      v20::PPSMC_MSG_SetAllowedFeaturesMaskLow, v20::PPSMC_MSG_SetMinDeepSleepDcefclk,
                                      v20::PPSMC_MSG_SetDriverDramAddrHigh, v20::PPSMC_MSG_SetDriverDramAddrLow,
                                      v20::PPSMC_MSG_TransferTableDram2Smu, v20::PPSMC_MSG_RunBtc, v20::PPSMC_MSG_RunAfllBtc,
                                      v20::PPSMC_MSG_EnableAllSmuFeatures, v20::PPSMC_MSG_GetEnabledSmuFeaturesHigh,
                                      v20::PPSMC_MSG_GetEnabledSmuFeaturesLow,
                                      // no PCIe override: the cap lowers nothing
                                      v20::PPSMC_MSG_SetUclkFastSwitch, v20::PPSMC_MSG_SetFclkGfxClkRatio};
  const std::vector<uint32_t> numbers = r.numbers();
  CHECK(numbers.size() > head.size() && std::vector<uint32_t>(numbers.begin(), numbers.begin() + head.size()) == head);
  CHECK(r.sent(v20::PPSMC_MSG_SetMinDeepSleepDcefclk, 615) && r.sent(v20::PPSMC_MSG_SetUclkFastSwitch, 1) &&
        r.sent(v20::PPSMC_MSG_SetFclkGfxClkRatio, 0));
  CHECK(report.uvd_gated && report.vce_gated);
  // Step 11: UCLK fell back to GetMaxDpmFreq (1000) and was capped at SOCCLK (900).
  CHECK(r.sent(v20::PPSMC_MSG_GetDcModeMaxDpmFreq, ppclk::kUclk << 16) && r.sent(v20::PPSMC_MSG_GetMaxDpmFreq, ppclk::kUclk << 16));
  CHECK(!r.sent(v20::PPSMC_MSG_GetMaxDpmFreq, ppclk::kSocclk << 16));
  CHECK(report.sustainable_socclk_mhz == 900 && report.sustainable_uclk_mhz == 900);
  CHECK(report.sustainable_dcefclk_mhz == 700 && report.sustainable_dispclk_mhz == 1000 && report.sustainable_phyclk_mhz == 600 &&
        report.sustainable_pixclk_mhz == 1100);
  CHECK(r.sent(v20::PPSMC_MSG_OverDriveSetPercentage, 5));
  // Step 13: read, the two outside fields clamped, uploaded.
  CHECK(r.sent(v20::PPSMC_MSG_TransferTableSmu2Dram, 9) && r.sent(v20::PPSMC_MSG_TransferTableDram2Smu, 9));
  CHECK_EQ(report.od_clamped, 0b101);
  int64_t value = 0;
  CHECK(read_field(ConstByteView(od.data(), od.size()), fmax, &value) && value == 2200);
  CHECK(read_field(ConstByteView(od.data(), od.size()), uclk, &value) && value == 900);
  CHECK(read_field(ConstByteView(od.data(), od.size()), pct, &value) && value == -20);
  // Step 14, last.
  CHECK(r.fw->sent.back() == (SentMessage{v20::PPSMC_MSG_GetPptLimit, 0}) && report.ppt_limit == 250);

  // Without UCLK/SOCCLK/DCEFCLK DPM: no fast switch, the sustainable clocks stay at the boot values (UCLK capped at SOCCLK).
  r.fw->outputs[v20::PPSMC_MSG_GetEnabledSmuFeaturesLow] = [](uint32_t) { return 0x100u; };
  r.fw->sent.clear();
  CHECK(r.pp->enable_vega20(config, &report) == SmuStatus::Ok);
  CHECK(r.index_of(v20::PPSMC_MSG_SetUclkFastSwitch) < 0 && r.index_of(v20::PPSMC_MSG_GetDcModeMaxDpmFreq) < 0);
  CHECK(report.sustainable_uclk_mhz == 900 && report.sustainable_socclk_mhz == 900 && report.sustainable_dcefclk_mhz == 615 &&
        report.sustainable_pixclk_mhz == 615);
  // An OD8 limit naming no field of OverDriveTable_t: refused before the upload.
  const OdLimit bad[] = {{"NoSuchField", 0, 1}};
  config.od8 = ArrayView<const OdLimit>(bad, 1);
  r.fw->sent.clear();
  CHECK(r.pp->enable_vega20(config, &report) == SmuStatus::InvalidArgument);
  CHECK(!r.sent(v20::PPSMC_MSG_TransferTableDram2Smu, 9) && r.index_of(v20::PPSMC_MSG_GetPptLimit) < 0);
  // A failure of EnableAllSmuFeatures stops before the PCIe override.
  config.od8 = ArrayView<const OdLimit>(limits, 3);
  r.fw->responses[v20::PPSMC_MSG_EnableAllSmuFeatures] = 0xFF;
  r.fw->sent.clear();
  CHECK(r.pp->enable_vega20(config, &report) == SmuStatus::Failed && r.fw->sent.back().number == v20::PPSMC_MSG_EnableAllSmuFeatures);
}

// --- Raven run time

void test_raven() {
  Rig r(Chip::Raven2);
  CHECK(r.pp->allocate_tables() == SmuStatus::Ok);
  std::vector<uint8_t>& clocks_fw = r.tables[4];
  clocks_fw.assign(160, 0);
  for (size_t i = 0; i < clocks_fw.size(); ++i) clocks_fw[i] = static_cast<uint8_t>(i);
  r.fw->outputs[rv::PPSMC_MSG_GetMinGfxclkFrequency] = [](uint32_t) { return 200u; };
  r.fw->outputs[rv::PPSMC_MSG_GetMaxGfxclkFrequency] = [](uint32_t) { return 1400u; };
  std::vector<uint8_t> dpm(160);
  RavenClocks clocks;
  CHECK(r.pp->raven_init(ByteView(dpm.data(), dpm.size()), &clocks) == SmuStatus::Ok);
  CHECK(dpm == clocks_fw && clocks.min_gfxclk_mhz == 200 && clocks.max_gfxclk_mhz == 1400);
  CHECK(r.numbers() == (std::vector<uint32_t>{rv::PPSMC_MSG_SetDriverDramAddrHigh, rv::PPSMC_MSG_SetDriverDramAddrLow,
                                               rv::PPSMC_MSG_TransferTableSmu2Dram, rv::PPSMC_MSG_GetMinGfxclkFrequency,
                                               rv::PPSMC_MSG_GetMaxGfxclkFrequency}));
  CHECK(r.pp->raven_init(ByteView(dpm.data(), 100), &clocks) == SmuStatus::InvalidArgument);

  r.fw->sent.clear();
  CHECK(r.pp->raven_setup(false) == SmuStatus::Ok && r.fw->sent.empty());
  CHECK(r.pp->raven_setup(true) == SmuStatus::Ok && r.fw->sent.back() == (SentMessage{rv::PPSMC_MSG_SetGfxCGPG, 1}));
  r.fw->sent.clear();
  CHECK(r.pp->raven_dpm_enable(false, 300, 1200) == SmuStatus::Ok && r.fw->sent.empty());
  CHECK(r.pp->raven_dpm_enable(true, 300, 1200) == SmuStatus::Ok);
  CHECK(r.fw->sent == (std::vector<SentMessage>{{rv::PPSMC_MSG_SetHardMinGfxClk, 300}, {rv::PPSMC_MSG_SetSoftMaxGfxClk, 1200}}));

  // GFXOFF: enable is one message; disable polls PWR_MISC_CNTL_STATUS until bits 2:1 read 2.
  const uint64_t status_reg = r.gpu.at(Ip::Pwr, 0, AmdFwPowerplay::kPwrMiscCntlStatus);
  r.fw->sent.clear();
  CHECK(r.pp->raven_set_gfxoff(true) == SmuStatus::Ok && r.pp->raven_gfxoff_enabled());
  r.gpu.mmio.poke(status_reg, 0x2);   // bits 2:1 = 1: not yet off
  CHECK(r.pp->raven_set_gfxoff(false) == SmuStatus::Timeout);
  CHECK(!r.pp->raven_gfxoff_enabled());
  r.gpu.mmio.poke(status_reg, 0xFFFFFFF9u | 0x4);   // bits 2:1 = 2, other bits set
  CHECK(r.pp->raven_set_gfxoff(false) == SmuStatus::Ok);
  CHECK(r.fw->sent == (std::vector<SentMessage>{{rv::PPSMC_MSG_EnableGfxOff, 0}, {rv::PPSMC_MSG_DisableGfxOff, 0},
                                                {rv::PPSMC_MSG_DisableGfxOff, 0}}));

  // Workload: GFXOFF held off around a non-zero workload while it is on; not for workload 0 or while it is off.
  CHECK(r.pp->raven_set_gfxoff(true) == SmuStatus::Ok);
  r.fw->sent.clear();
  CHECK(r.pp->raven_set_workload(3) == SmuStatus::Ok);
  CHECK(r.fw->sent == (std::vector<SentMessage>{{rv::PPSMC_MSG_DisableGfxOff, 0}, {rv::PPSMC_MSG_ActiveProcessNotify, 8},
                                                {rv::PPSMC_MSG_EnableGfxOff, 0}}));
  CHECK(r.pp->raven_gfxoff_enabled());
  r.fw->sent.clear();
  CHECK(r.pp->raven_set_workload(0) == SmuStatus::Ok);
  CHECK(r.fw->sent == (std::vector<SentMessage>{{rv::PPSMC_MSG_ActiveProcessNotify, 1}}));
  CHECK(r.pp->raven_set_workload(32) == SmuStatus::InvalidArgument);
  // A failed notify still turns GFXOFF back on, and reports the notify's failure.
  r.fw->responses[rv::PPSMC_MSG_ActiveProcessNotify] = 0xFF;
  r.fw->sent.clear();
  CHECK(r.pp->raven_set_workload(2) == SmuStatus::Failed);
  CHECK(r.fw->sent.back() == (SentMessage{rv::PPSMC_MSG_EnableGfxOff, 0}) && r.pp->raven_gfxoff_enabled());
  // GFXOFF that cannot be turned off: the workload is not sent.
  r.gpu.mmio.poke(status_reg, 0);
  r.fw->sent.clear();
  CHECK(r.pp->raven_set_workload(2) == SmuStatus::Timeout);
  CHECK(r.index_of(rv::PPSMC_MSG_ActiveProcessNotify) < 0);

  r.fw->sent.clear();
  CHECK(r.pp->raven_power_vcn(true) == SmuStatus::Ok && r.pp->raven_power_vcn(false) == SmuStatus::Ok);
  CHECK(r.pp->raven_power_sdma(true) == SmuStatus::Ok && r.pp->raven_power_sdma(false) == SmuStatus::Ok);
  CHECK(r.pp->raven_power_gate_mmhub() == SmuStatus::Ok);
  CHECK(r.pp->set_display_count(2) == SmuStatus::Ok && r.pp->set_min_deep_sleep_dcefclk(300) == SmuStatus::Ok);
  CHECK(r.fw->sent == (std::vector<SentMessage>{{rv::PPSMC_MSG_PowerUpVcn, 0}, {rv::PPSMC_MSG_PowerDownVcn, 0},
                                                {rv::PPSMC_MSG_PowerUpSdma, 0}, {rv::PPSMC_MSG_PowerDownSdma, 0},
                                                {rv::PPSMC_MSG_PowerGateMmHub, 0}, {rv::PPSMC_MSG_SetDisplayCount, 2},
                                                {rv::PPSMC_MSG_SetMinDeepSleepDcefclk, 300}}));
  // Raven calls on a Vega.
  Rig v(Chip::Vega20);
  CHECK(v.pp->raven_set_gfxoff(true) == SmuStatus::NotSupported && v.pp->raven_power_vcn(true) == SmuStatus::NotSupported);
  CHECK(v.pp->raven_setup(true) == SmuStatus::NotSupported && v.fw->sent.empty());
  CHECK(r.gpu.mmio.violations().empty());
}

// --- 15.7

void test_thermal_limits() {
  for (const PowerplayChip chip : {PowerplayChip::Vega10, PowerplayChip::Vega12, PowerplayChip::Vega20}) {
    std::vector<uint8_t> pp(info_bytes(chip, Table::Pptable), 0);
    SmuField edge, hot, hbm;
    CHECK(powerplay_table_field(chip, Table::Pptable, "TedgeLimit", &edge) && powerplay_table_field(chip, Table::Pptable, "ThotspotLimit", &hot) &&
          powerplay_table_field(chip, Table::Pptable, "ThbmLimit", &hbm));
    const ByteView view(pp.data(), pp.size());
    CHECK(write_field(view, edge, 90) && write_field(view, hot, 105) && write_field(view, hbm, 95));
    PptableThermalLimits out;
    CHECK(powerplay_thermal_limits(chip, ConstByteView(pp.data(), pp.size()), &out) == SmuStatus::Ok);
    CHECK(out.edge_c == 90 && out.hotspot_c == 105 && out.memory_c == 95);
    // Truncated in the middle of the limits.
    CHECK(powerplay_thermal_limits(chip, ConstByteView(pp.data(), hbm.offset + 1), &out) == SmuStatus::InvalidArgument);
    CHECK(powerplay_thermal_limits(chip, ConstByteView(), &out) == SmuStatus::InvalidArgument);
  }
  PptableThermalLimits out;
  CHECK(powerplay_thermal_limits(PowerplayChip::Raven, ConstByteView(), &out) == SmuStatus::NotSupported);
}

}  // namespace

int main() {
  test_layouts();
  test_buffers();
  test_transfers();
  test_start_vega10();
  test_start_vega12_20();
  test_start_raven();
  test_enable_vega10();
  test_enable_vega12();
  test_enable_vega20();
  test_raven();
  test_thermal_limits();
  if (g_failed) {
    printf("AmdFwPowerplayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwPowerplayTest: all passed\n");
  return 0;
}
