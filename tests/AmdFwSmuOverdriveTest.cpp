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

// Host test of AmdFwSmuOverdrive against docs/Hardware/AMD/FirmwarePspSmu.md sections 15.3.1 and 15.7: the custom activity-monitor
// coefficients per back end (field order, the "given" flag, the table argument with the custom workload bit, SetWorkloadMask, the
// Arcturus firmware gate, refusal before any transfer), the classic overdrive of Navi 1x and the Sienna Cichlid class (limits, the voltage
// curve in mV x 4 with the GetVoltageByDpm default, the 11.0.7 VddGfxOffset gate, upload only on change), the FeatureCtrlMask overdrive of
// 13.0.0, 13.0.7 and 14.0.2 (offered features and limits from the PPTable, the commit mask rule, boot comparison, PPT 0, resume, a failed
// upload), and the PPTable thermal limits. The PMFW model keeps one table per transfer argument, as the firmware does.
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeAmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuOverdrive.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::SentMessage;
using amd_fw_test::SwsmuRig;
using swsmu::Backend;
using swsmu::Message;
using swsmu::Table;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// The firmware's tables, by transfer argument, moved through the driver table on TransferTableSmu2Dram / TransferTableDram2Smu.
struct FwTables {
  SwsmuRig& rig;
  std::vector<uint8_t> driver = std::vector<uint8_t>(0x4000, 0);
  std::map<uint32_t, std::vector<uint8_t>> tables;
  int uploads = 0;

  explicit FwTables(SwsmuRig& r) : rig(r) {
    rig.output(Message::TransferTableSmu2Dram, [this](uint32_t arg) {
      auto& t = tables[arg];
      if (!t.empty()) memcpy(driver.data(), t.data(), t.size());
      return 0u;
    });
    rig.output(Message::TransferTableDram2Smu, [this](uint32_t arg) {
      auto& t = tables[arg];
      if (t.empty()) t.resize(0x200);
      memcpy(t.data(), driver.data(), t.size());
      ++uploads;
      return 0u;
    });
  }
  ByteView view() { return ByteView(driver.data(), driver.size()); }
  uint32_t argument(Table table, uint16_t sub) const {
    return (uint32_t{sub} << 16) | rig.smu->map().tables[static_cast<uint32_t>(table)].number;
  }
  std::vector<uint8_t>& table(Table t, uint16_t sub, uint32_t bytes) {
    auto& v = tables[argument(t, sub)];
    v.resize(bytes);
    return v;
  }
};

SmuField field(Backend backend, Table table, const char* path) {
  SmuField f;
  if (!swsmu_table_field(backend, table, path, &f)) printf("no field %s\n", path);
  return f;
}
int64_t read_at(const std::vector<uint8_t>& bytes, const SmuField& f, uint32_t index = 0) {
  SmuField e = f;
  e.offset += index * f.element_bytes;
  e.elements = 1;
  int64_t v = 0;
  if (!read_field(ConstByteView(bytes.data(), bytes.size()), e, &v)) return -999999;
  return v;
}
void write_at(std::vector<uint8_t>& bytes, const SmuField& f, int64_t value, uint32_t index = 0) {
  SmuField e = f;
  e.offset += index * f.element_bytes;
  e.elements = 1;
  if (!write_field(ByteView(bytes.data(), bytes.size()), e, value)) printf("write_at failed\n");
}
uint32_t table_bytes(Backend backend, Table table) {
  SmuTableInfo info;
  return swsmu_table(backend, table, &info) ? info.bytes : 0;
}

// --- custom profile

void test_layouts() {
  ActivityMonitorLayout l;
  CHECK(activity_monitor_layout(Backend::Navi10, &l) && l.clocks == 3 && l.values_per_clock() == 10 && StringView(l.clock_names[1]) == "Soc");
  CHECK(activity_monitor_layout(Backend::SiennaCichlid, &l) && l.values_per_clock() == 10 && StringView(l.clock_names[1]) == "Fclk");
  CHECK(activity_monitor_layout(Backend::Arcturus, &l) && l.clocks == 2 && StringView(l.field_names[1]) == "UseRlcBusy");
  CHECK(activity_monitor_layout(Backend::Smu13_0_0, &l) && l.values_per_clock() == 9);
  CHECK(activity_monitor_layout(Backend::Smu14_0_2, &l) && l.values_per_clock() == 9);
  CHECK(activity_monitor_layout(Backend::Smu13_0_7, &l) && l.values_per_clock() == 8 && StringView(l.field_names[0]) == "ActiveHystLimit");
  CHECK(!activity_monitor_layout(Backend::Vangogh, &l));
  CHECK(!activity_monitor_layout(Backend::Renoir, &l));
}

struct ProfileCase {
  Chip chip;
  IpVersion mp1;
  const char* wrapper;   // "DpmActivityMonitorCoeffInt." or ""
};

void test_custom_profile_every_backend() {
  // Every back end of the table: every value given, every field lands where the companion puts it.
  const ProfileCase cases[] = {
      {Chip::Other, ip(11, 0, 0), ""},
      {Chip::Other, ip(11, 0, 7), "DpmActivityMonitorCoeffInt."},
      {Chip::Arcturus, ip(11, 0, 2), ""},
      {Chip::Other, ip(13, 0, 0), "DpmActivityMonitorCoeffInt."},
      {Chip::Other, ip(13, 0, 7), "DpmActivityMonitorCoeffInt."},
      {Chip::Other, ip(14, 0, 2), "DpmActivityMonitorCoeffInt."},
  };
  for (const ProfileCase& c : cases) {
    SwsmuRig rig(c.chip, c.mp1);
    CHECK(rig.ok);
    if (!rig.ok) continue;
    rig.control->set_smu_version(0x00FFFFFF);
    FwTables fw(rig);
    const Backend backend = rig.traits.backend;
    ActivityMonitorLayout layout;
    CHECK(activity_monitor_layout(backend, &layout));
    const uint32_t bytes = table_bytes(backend, Table::ActivityMonitorCoeff);
    const uint8_t custom = rig.workload(swsmu::Workload::Custom);
    CHECK(custom != 0xFF);
    std::vector<uint8_t>& fw_table = fw.table(Table::ActivityMonitorCoeff, custom, bytes);
    memset(fw_table.data(), 0x11, bytes);
    std::vector<int64_t> input;
    for (uint32_t k = 0; k < layout.clocks; ++k) {
      input.push_back(1);
      for (uint32_t f = 0; f < layout.fields; ++f) input.push_back(1 + k * 16 + f);
    }
    const SmuStatus status = set_custom_profile(*rig.control, rig.gpu, fw.view(), ArrayView<const int64_t>(input.data(), input.size()),
                                                workload_bit(swsmu::Workload::Video));   // every back end of the table has VIDEO
    CHECK(status == SmuStatus::Ok);
    if (status != SmuStatus::Ok) printf("  back end %s: %s\n", rig.smu->map().name, smu_status_name(status));
    for (uint32_t k = 0; k < layout.clocks; ++k) {
      for (uint32_t f = 0; f < layout.fields; ++f) {
        char path[96];
        snprintf(path, sizeof(path), "%s%s_%s", c.wrapper, layout.clock_names[k], layout.field_names[f]);
        CHECK_EQ(read_at(fw_table, field(backend, Table::ActivityMonitorCoeff, path)), 1 + k * 16 + f);
      }
    }
    // Read with the custom bit, written back with it, then SetWorkloadMask with the custom and video bits.
    const uint32_t arg = fw.argument(Table::ActivityMonitorCoeff, custom);
    CHECK(rig.fw->sent.size() >= 3);
    if (rig.fw->sent.size() >= 3) {
      CHECK(rig.fw->sent[0] == rig.msg(Message::TransferTableSmu2Dram, arg));
      CHECK(rig.fw->sent[1] == rig.msg(Message::TransferTableDram2Smu, arg));
      const uint32_t mask = (1u << custom) | (1u << rig.workload(swsmu::Workload::Video));
      CHECK(rig.fw->sent.back() == rig.msg(Message::SetWorkloadMask, mask));
    }
  }
}

void test_custom_profile_rules() {
  {
    // 13.0.0: only the graphics clock given; FCLK fields keep the firmware's values. Field order of the table.
    SwsmuRig rig(Chip::Other, ip(13, 0, 0));
    FwTables fw(rig);
    const uint8_t custom = rig.workload(swsmu::Workload::Custom);
    std::vector<uint8_t>& t = fw.table(Table::ActivityMonitorCoeff, custom, 124);
    memset(t.data(), 0x22, t.size());
    const int64_t input[] = {1, 60, 1, 500, 0, 1000, 5, 6, 7, /* FCLK not given */ 0, 9, 9, 9, 9, 9, 9, 9, 9};
    CHECK(set_custom_profile(*rig.control, rig.gpu, fw.view(), ArrayView<const int64_t>(input, 18), 0) == SmuStatus::Ok);
    CHECK_EQ(read_at(t, field(Backend::Smu13_0_0, Table::ActivityMonitorCoeff, "DpmActivityMonitorCoeffInt.Gfx_FPS")), 60);
    CHECK_EQ(read_at(t, field(Backend::Smu13_0_0, Table::ActivityMonitorCoeff, "DpmActivityMonitorCoeffInt.Gfx_MinActiveFreq")), 500);
    CHECK_EQ(read_at(t, field(Backend::Smu13_0_0, Table::ActivityMonitorCoeff, "DpmActivityMonitorCoeffInt.Gfx_BoosterFreq")), 1000);
    CHECK_EQ(read_at(t, field(Backend::Smu13_0_0, Table::ActivityMonitorCoeff, "DpmActivityMonitorCoeffInt.Fclk_FPS")), 0x22);
    CHECK(rig.fw->sent.back() == rig.msg(Message::SetWorkloadMask, 1u << custom));

    // A value outside its field (FPS is uint8_t): refused before any transfer.
    rig.fw->sent.clear();
    const int64_t bad[] = {1, 300, 1, 500, 0, 1000, 5, 6, 7, 0, 9, 9, 9, 9, 9, 9, 9, 9};
    CHECK(set_custom_profile(*rig.control, rig.gpu, fw.view(), ArrayView<const int64_t>(bad, 18), 0) == SmuStatus::InvalidArgument);
    CHECK(rig.fw->sent.empty());
    // The wrong number of values.
    CHECK(set_custom_profile(*rig.control, rig.gpu, fw.view(), ArrayView<const int64_t>(input, 17), 0) == SmuStatus::InvalidArgument);
    // A driver table smaller than the table.
    CHECK(set_custom_profile(*rig.control, rig.gpu, fw.view().first(64), ArrayView<const int64_t>(input, 18), 0) == SmuStatus::InvalidArgument);
    CHECK(rig.fw->sent.empty());
    // A failed read: nothing written back, no workload change.
    rig.respond(Message::TransferTableSmu2Dram, 0xFF);
    CHECK(set_custom_profile(*rig.control, rig.gpu, fw.view(), ArrayView<const int64_t>(input, 18), 0) == SmuStatus::Failed);
    CHECK(rig.fw->sent.size() == 1);
    // A failed write-back: no workload change.
    rig.respond(Message::TransferTableSmu2Dram, 1);
    rig.respond(Message::TransferTableDram2Smu, 0xFF);
    rig.fw->sent.clear();
    CHECK(set_custom_profile(*rig.control, rig.gpu, fw.view(), ArrayView<const int64_t>(input, 18), 0) == SmuStatus::Failed);
    CHECK(rig.fw->sent.size() == 2);
  }
  {
    // Arcturus on firmware < 0x360D00: refused, nothing sent.
    SwsmuRig rig(Chip::Arcturus, ip(11, 0, 2));
    FwTables fw(rig);
    rig.control->set_smu_version(0x360C00);
    std::vector<int64_t> input(20, 0);
    CHECK(set_custom_profile(*rig.control, rig.gpu, fw.view(), ArrayView<const int64_t>(input.data(), input.size()), 0) ==
          SmuStatus::NotSupported);
    CHECK(rig.fw->sent.empty());
    rig.control->set_smu_version(0x360D00);
    CHECK(set_custom_profile(*rig.control, rig.gpu, fw.view(), ArrayView<const int64_t>(input.data(), input.size()), 0) == SmuStatus::Ok);
  }
  {
    // 13.0.7: ActiveHystLimit and IdleHystLimit come first.
    SwsmuRig rig(Chip::Other, ip(13, 0, 7));
    FwTables fw(rig);
    const uint8_t custom = rig.workload(swsmu::Workload::Custom);
    std::vector<uint8_t>& t = fw.table(Table::ActivityMonitorCoeff, custom, 124);
    const int64_t input[] = {1, 3, 4, 30, 1, 1, 800, 1500, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(set_custom_profile(*rig.control, rig.gpu, fw.view(), ArrayView<const int64_t>(input, 16), 0) == SmuStatus::Ok);
    CHECK_EQ(read_at(t, field(Backend::Smu13_0_7, Table::ActivityMonitorCoeff, "DpmActivityMonitorCoeffInt.Gfx_ActiveHystLimit")), 3);
    CHECK_EQ(read_at(t, field(Backend::Smu13_0_7, Table::ActivityMonitorCoeff, "DpmActivityMonitorCoeffInt.Gfx_IdleHystLimit")), 4);
    CHECK_EQ(read_at(t, field(Backend::Smu13_0_7, Table::ActivityMonitorCoeff, "DpmActivityMonitorCoeffInt.Gfx_MinActiveFreq")), 800);
    CHECK_EQ(read_at(t, field(Backend::Smu13_0_7, Table::ActivityMonitorCoeff, "DpmActivityMonitorCoeffInt.Gfx_BoosterFreq")), 1500);
  }
  {
    // Van Gogh has no custom-coefficient layout in the document.
    SwsmuRig rig(Chip::Other, ip(11, 5, 0));
    FwTables fw(rig);
    const int64_t input[] = {0};
    CHECK(set_custom_profile(*rig.control, rig.gpu, fw.view(), ArrayView<const int64_t>(input, 1), 0) == SmuStatus::NotSupported);
  }
}

// --- classic overdrive

void test_classic_navi10() {
  SwsmuRig rig(Chip::Other, ip(11, 0, 0));
  CHECK(rig.ok);
  FwTables fw(rig);
  const Backend b = Backend::Navi10;
  CHECK(overdrive_kind(b) == OverdriveKind::Classic);
  std::vector<uint8_t>& t = fw.table(Table::Overdrive, 0, 64);
  write_at(t, field(b, Table::Overdrive, "GfxclkFmin"), 800);
  write_at(t, field(b, Table::Overdrive, "GfxclkFmax"), 1900);
  write_at(t, field(b, Table::Overdrive, "UclkFmax"), 875);
  write_at(t, field(b, Table::Overdrive, "GfxclkFreq2"), 1400);
  write_at(t, field(b, Table::Overdrive, "GfxclkVolt2"), 3600);
  const OdLimit limits[] = {{"GfxclkFmin", 300, 2000}, {"GfxclkFmax", 300, 2200}, {"UclkFmax", 625, 1000},
                            {"GfxclkFreq2", 300, 2200}, {"GfxclkVolt2", 700, 1200}};
  AmdFwOverdrive od(*rig.control, rig.gpu, fw.view());
  CHECK(od.init(ConstByteView(), ArrayView<const OdLimit>(limits, 5)) == SmuStatus::Ok);
  CHECK(od.ready() && od.kind() == OverdriveKind::Classic);
  int64_t v = 0;
  CHECK(od.boot_value("GfxclkFmax", 0, &v) == SmuStatus::Ok && v == 1900);

  // Nothing changed: no upload.
  bool uploaded = true;
  CHECK(od.commit(&uploaded) == SmuStatus::Ok && !uploaded && fw.uploads == 0);
  CHECK(od.set("GfxclkFmax", 0, 2100) == SmuStatus::Ok);
  CHECK(od.set("GfxclkFmax", 0, 2201) == SmuStatus::InvalidArgument);
  CHECK(od.set("GfxclkFmin", 0, 299) == SmuStatus::InvalidArgument);
  CHECK(od.set("GfxclkFreq1", 0, 1000) == SmuStatus::NotSupported);   // no limit given: not offered
  CHECK(od.set("UclkFmin", 0, 700) == SmuStatus::NotSupported);       // not a Navi 1x edit
  CHECK(od.set("GfxclkFmax", 1, 2100) == SmuStatus::InvalidArgument); // scalar
  // A voltage in mV is stored as mV x 4.
  CHECK(od.set("GfxclkVolt2", 0, 1000) == SmuStatus::Ok);
  CHECK(od.get("GfxclkVolt2", 0, &v) == SmuStatus::Ok && v == 4000);
  CHECK(od.set("GfxclkVolt2", 0, 1201) == SmuStatus::InvalidArgument);
  CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded && fw.uploads == 1);
  CHECK_EQ(read_at(t, field(b, Table::Overdrive, "GfxclkFmax")), 2100);
  CHECK_EQ(read_at(t, field(b, Table::Overdrive, "GfxclkVolt2")), 4000);
  CHECK(od.commit(&uploaded) == SmuStatus::Ok && !uploaded && fw.uploads == 1);
  // The same value again: still no upload.
  CHECK(od.set("GfxclkFmax", 0, 2100) == SmuStatus::Ok);
  CHECK(od.commit(&uploaded) == SmuStatus::Ok && !uploaded);

  // No user voltage: GetVoltageByDpm((PPCLK_GFXCLK << 16) | MHz of point 2); the answer is stored as given.
  rig.output(Message::GetVoltageByDpm, [](uint32_t) { return 0x10E5u; });
  rig.fw->sent.clear();
  CHECK(od.set("GfxclkVolt2", 0, 0) == SmuStatus::Ok);
  CHECK(rig.fw->sent.size() == 1 && rig.fw->sent[0] == rig.msg(Message::GetVoltageByDpm, (uint32_t{rig.clock(swsmu::Clock::Gfxclk)} << 16) | 1400));
  CHECK(od.get("GfxclkVolt2", 0, &v) == SmuStatus::Ok && v == 0x10E5);
  rig.respond(Message::GetVoltageByDpm, 0xFF);
  CHECK(od.set("GfxclkVolt2", 0, 0) == SmuStatus::Failed);

  // A failed upload: the change stays to be sent.
  rig.respond(Message::TransferTableDram2Smu, 0xFF);
  CHECK(od.commit(&uploaded) == SmuStatus::Failed && !uploaded);
  rig.respond(Message::TransferTableDram2Smu, 1);
  CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded);
  // Resume sends the user copy again.
  const int before = fw.uploads;
  CHECK(od.resume() == SmuStatus::Ok && fw.uploads == before + 1);

  // Init errors: an unknown limit, an inverted limit, a driver table too small, a failed read.
  AmdFwOverdrive bad(*rig.control, rig.gpu, fw.view());
  const OdLimit unknown[] = {{"Nothing", 0, 1}};
  CHECK(bad.init(ConstByteView(), ArrayView<const OdLimit>(unknown, 1)) == SmuStatus::InvalidArgument);
  const OdLimit inverted[] = {{"GfxclkFmax", 10, 1}};
  CHECK(bad.init(ConstByteView(), ArrayView<const OdLimit>(inverted, 1)) == SmuStatus::InvalidArgument);
  CHECK(!bad.ready());
  CHECK(bad.set("GfxclkFmax", 0, 1) == SmuStatus::InvalidArgument);
  CHECK(bad.commit(&uploaded) == SmuStatus::InvalidArgument);
  AmdFwOverdrive small(*rig.control, rig.gpu, fw.view().first(32));
  CHECK(small.init(ConstByteView(), ArrayView<const OdLimit>(limits, 5)) == SmuStatus::InvalidArgument);
  rig.respond(Message::TransferTableSmu2Dram, 0xFF);
  AmdFwOverdrive failed(*rig.control, rig.gpu, fw.view());
  CHECK(failed.init(ConstByteView(), ArrayView<const OdLimit>(limits, 5)) == SmuStatus::Failed && !failed.ready());
}

void test_classic_sienna_gate() {
  for (const uint32_t version : {0x003A2800u, 0x003A2900u}) {
    SwsmuRig rig(Chip::Other, ip(11, 0, 7));
    FwTables fw(rig);
    rig.control->set_smu_version(version);
    (void)fw.table(Table::Overdrive, 0, 52);
    const OdLimit limits[] = {{"VddGfxOffset", -200, 200}, {"UclkFmin", 97, 1000}};
    AmdFwOverdrive od(*rig.control, rig.gpu, fw.view());
    CHECK(od.init(ConstByteView(), ArrayView<const OdLimit>(limits, 2)) == SmuStatus::Ok);
    const SmuStatus s = od.set("VddGfxOffset", 0, -50);
    CHECK(s == (version >= 0x003A2900u ? SmuStatus::Ok : SmuStatus::NotSupported));
    CHECK(od.set("VddGfxOffset", 0, -201) == (version >= 0x003A2900u ? SmuStatus::InvalidArgument : SmuStatus::NotSupported));
    CHECK(od.set("UclkFmin", 0, 500) == SmuStatus::Ok);
    bool uploaded = false;
    CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded);
    int64_t v = 0;
    CHECK(od.get("VddGfxOffset", 0, &v) == SmuStatus::Ok && v == (version >= 0x003A2900u ? -50 : 0));
  }
  // MP1 11.0.11 (same back end) has no firmware gate.
  SwsmuRig rig(Chip::Other, ip(11, 0, 11));
  FwTables fw(rig);
  (void)fw.table(Table::Overdrive, 0, 52);
  const OdLimit limits[] = {{"VddGfxOffset", -200, 200}};
  AmdFwOverdrive od(*rig.control, rig.gpu, fw.view());
  CHECK(od.init(ConstByteView(), ArrayView<const OdLimit>(limits, 1)) == SmuStatus::Ok);
  CHECK(od.set("VddGfxOffset", 0, 100) == SmuStatus::Ok);
}

// --- FeatureCtrlMask overdrive

std::vector<uint8_t> pptable_13(Backend b, uint32_t offered, bool fan_limits) {
  std::vector<uint8_t> pp(table_bytes(b, Table::Pptable), 0);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.FeatureCtrlMask"), offered);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsMin.GfxclkFmax"), 500);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.GfxclkFmax"), 3000);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsMin.GfxclkFmin"), 500);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.GfxclkFmin"), 3000);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsMin.UclkFmax"), 97);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.UclkFmax"), 1500);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsMin.Ppt"), -10);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.Ppt"), 15);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsMin.VoltageOffsetPerZoneBoundary"), -450);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.VoltageOffsetPerZoneBoundary"), 0);
  if (fan_limits) {
    write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.FanLinearTempPoints"), 100);
    write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.FanLinearPwmPoints"), 100);
    write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsMin.FanLinearTempPoints"), 25);
    write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsMin.FanLinearPwmPoints"), 0);
  }
  return pp;
}

void test_feature_mask_13() {
  for (const IpVersion mp1 : {ip(13, 0, 0), ip(13, 0, 7)}) {
    SwsmuRig rig(Chip::Other, mp1);
    CHECK(rig.ok);
    FwTables fw(rig);
    const Backend b = rig.traits.backend;
    CHECK(overdrive_kind(b) == OverdriveKind::FeatureMask);
    std::vector<uint8_t>& t = fw.table(Table::Overdrive, 0, 140);
    const SmuField mask_f = field(b, Table::Overdrive, "OverDriveTable.FeatureCtrlMask");
    const SmuField fmax = field(b, Table::Overdrive, "OverDriveTable.GfxclkFmax");
    const SmuField ppt = field(b, Table::Overdrive, "OverDriveTable.Ppt");
    write_at(t, mask_f, 0xFFFF);   // whatever the firmware holds: cleared in the local copies
    write_at(t, fmax, 2500);
    write_at(t, field(b, Table::Overdrive, "OverDriveTable.UclkFmax"), 1249);
    const uint32_t offered = (1u << od13::kGfxclk) | (1u << od13::kUclk) | (1u << od13::kPpt) | (1u << od13::kFanCurve) |
                             (1u << od13::kGfxVfCurve);
    // No fan limits: FAN_CURVE is not offered even with its bit set.
    std::vector<uint8_t> pp = pptable_13(b, offered, false);
    AmdFwOverdrive od(*rig.control, rig.gpu, fw.view());
    CHECK(od.init(ConstByteView(pp.data(), pp.size()), ArrayView<const OdLimit>()) == SmuStatus::Ok);
    CHECK_EQ(od.offered_features(), offered & ~(1u << od13::kFanCurve));
    int64_t v = 0;
    CHECK(od.get("FeatureCtrlMask", 0, &v) == SmuStatus::Ok && v == 0);
    CHECK(od.boot_value("FeatureCtrlMask", 0, &v) == SmuStatus::Ok && v == 0);
    CHECK(od.set("FanLinearPwmPoints", 2, 50) == SmuStatus::NotSupported);
    CHECK(od.set("FanZeroRpmEnable", 0, 1) == SmuStatus::NotSupported);   // ZERO_FAN not offered
    CHECK(od.set("FeatureCtrlMask", 0, 1) == SmuStatus::NotSupported);    // not an edit
    CHECK(od.set("GfxclkFmax", 0, 3001) == SmuStatus::InvalidArgument);
    CHECK(od.set("GfxclkFmax", 0, 499) == SmuStatus::InvalidArgument);
    CHECK(od.set("VoltageOffsetPerZoneBoundary", 6, -10) == SmuStatus::InvalidArgument);   // 6 zones
    CHECK(od.set("VoltageOffsetPerZoneBoundary", 5, -451) == SmuStatus::InvalidArgument);  // the scalar limit holds for each zone
    CHECK(od.pending_mask() == 0);

    // An edit sets its feature's bit; the commit uploads with that mask and clears it locally.
    CHECK(od.set("GfxclkFmax", 0, 2800) == SmuStatus::Ok);
    CHECK_EQ(od.pending_mask(), 1u << od13::kGfxclk);
    bool uploaded = false;
    CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded && fw.uploads == 1);
    CHECK_EQ(read_at(t, mask_f), 1u << od13::kGfxclk);
    CHECK_EQ(read_at(t, fmax), 2800);
    CHECK_EQ(od.committed_mask(), 1u << od13::kGfxclk);
    CHECK(od.get("FeatureCtrlMask", 0, &v) == SmuStatus::Ok && v == 0);
    // Nothing new: no upload.
    CHECK(od.commit(&uploaded) == SmuStatus::Ok && !uploaded && fw.uploads == 1);

    // A UCLK edit: the mask keeps GFXCLK (still different from boot) and adds UCLK.
    CHECK(od.set("UclkFmax", 0, 1300) == SmuStatus::Ok);
    CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded);
    CHECK_EQ(read_at(t, mask_f), (1u << od13::kGfxclk) | (1u << od13::kUclk));
    // GFXCLK back at its boot value: its bit goes; the mask changed, so the table is sent although its bytes only differ in the mask.
    CHECK(od.set("GfxclkFmax", 0, 2500) == SmuStatus::Ok);
    CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded);
    CHECK_EQ(read_at(t, mask_f), 1u << od13::kUclk);
    // PPT: kept while non-zero, cleared at 0.
    CHECK(od.set("Ppt", 0, 10) == SmuStatus::Ok);
    CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded);
    CHECK_EQ(read_at(t, mask_f), (1u << od13::kUclk) | (1u << od13::kPpt));
    CHECK_EQ(read_at(t, ppt), 10);
    CHECK(od.set("Ppt", 0, 0) == SmuStatus::Ok);
    CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded);
    CHECK_EQ(read_at(t, mask_f), 1u << od13::kUclk);
    // The voltage curve: one zone changed keeps GFX_VF_CURVE.
    CHECK(od.set("VoltageOffsetPerZoneBoundary", 3, -20) == SmuStatus::Ok);
    CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded);
    CHECK_EQ(read_at(t, mask_f), (1u << od13::kUclk) | (1u << od13::kGfxVfCurve));
    CHECK_EQ(read_at(t, field(b, Table::Overdrive, "OverDriveTable.VoltageOffsetPerZoneBoundary"), 3), static_cast<uint64_t>(int64_t{-20}));   // sign-extended (int16_t)

    // A failed upload keeps the edit pending and the committed mask.
    const uint32_t committed = od.committed_mask();
    CHECK(od.set("UclkFmax", 0, 1200) == SmuStatus::Ok);
    rig.respond(Message::TransferTableDram2Smu, 0xFF);
    CHECK(od.commit(&uploaded) == SmuStatus::Failed && !uploaded);
    CHECK(od.committed_mask() == committed && od.pending_mask() == (1u << od13::kUclk));
    CHECK(od.get("FeatureCtrlMask", 0, &v) == SmuStatus::Ok && v == 0);
    rig.respond(Message::TransferTableDram2Smu, 1);
    CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded);
    CHECK_EQ(read_at(t, field(b, Table::Overdrive, "OverDriveTable.UclkFmax")), 1200);

    // Resume: the user copy with the committed mask.
    write_at(t, mask_f, 0);
    write_at(t, fmax, 0);
    CHECK(od.resume() == SmuStatus::Ok);
    CHECK_EQ(read_at(t, mask_f), od.committed_mask());
    CHECK_EQ(read_at(t, field(b, Table::Overdrive, "OverDriveTable.UclkFmax")), 1200);
    CHECK_EQ(read_at(t, fmax), 2500);
    CHECK(od.get("FeatureCtrlMask", 0, &v) == SmuStatus::Ok && v == 0);

    // With fan limits the fan curve is offered.
    std::vector<uint8_t> pp_fan = pptable_13(b, offered, true);
    AmdFwOverdrive fan(*rig.control, rig.gpu, fw.view());
    CHECK(fan.init(ConstByteView(pp_fan.data(), pp_fan.size()), ArrayView<const OdLimit>()) == SmuStatus::Ok);
    CHECK_EQ(fan.offered_features(), offered);
    CHECK(fan.set("FanLinearTempPoints", 5, 101) == SmuStatus::InvalidArgument);
    CHECK(fan.set("FanLinearTempPoints", 5, 24) == SmuStatus::InvalidArgument);
    CHECK(fan.set("FanLinearTempPoints", 5, 90) == SmuStatus::Ok);
    CHECK(fan.set("FanLinearPwmPoints", 5, 100) == SmuStatus::Ok);
    CHECK_EQ(fan.pending_mask(), 1u << od13::kFanCurve);

    // A PPTable shorter than its limit structures.
    AmdFwOverdrive shortpp(*rig.control, rig.gpu, fw.view());
    CHECK(shortpp.init(ConstByteView(pp.data(), 0xB80), ArrayView<const OdLimit>()) == SmuStatus::InvalidArgument);
    CHECK(!shortpp.ready());
  }
}

void test_feature_mask_14_0_2() {
  SwsmuRig rig(Chip::Other, ip(14, 0, 2));
  CHECK(rig.ok);
  FwTables fw(rig);
  const Backend b = Backend::Smu14_0_2;
  std::vector<uint8_t>& t = fw.table(Table::Overdrive, 0, 156);
  std::vector<uint8_t> pp(table_bytes(b, Table::Pptable), 0);
  const uint32_t offered = (1u << od14::kGfxclk) | (1u << od14::kUclk) | (1u << od14::kFclk) | (1u << od14::kZeroFan);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.FeatureCtrlMask"), offered);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMin.GfxclkFoffset"), -500);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.GfxclkFoffset"), 1000);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMin.FclkFmax"), 400);
  write_at(pp, field(b, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.FclkFmax"), 2500);
  AmdFwOverdrive od(*rig.control, rig.gpu, fw.view());
  CHECK(od.init(ConstByteView(pp.data(), pp.size()), ArrayView<const OdLimit>()) == SmuStatus::Ok);
  CHECK_EQ(od.offered_features(), offered);
  CHECK(od.set("GfxclkFmax", 0, 2000) == SmuStatus::NotSupported);   // 14.0.2 edits the offset
  CHECK(od.set("GfxclkFoffset", 0, -501) == SmuStatus::InvalidArgument);
  CHECK(od.set("GfxclkFoffset", 0, 200) == SmuStatus::Ok);
  CHECK(od.set("FclkFmax", 0, 2000) == SmuStatus::Ok);
  CHECK(od.set("FanZeroRpmStopTemp", 0, 50) == SmuStatus::Ok);   // no limit in OverDriveLimits_t: bounded by its type
  CHECK(od.set("FanZeroRpmStopTemp", 0, 256) == SmuStatus::InvalidArgument);
  CHECK(od.set("Ppt", 0, 5) == SmuStatus::NotSupported);
  bool uploaded = false;
  CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded);
  const SmuField mask_f = field(b, Table::Overdrive, "FeatureCtrlMask");
  CHECK_EQ(read_at(t, mask_f), (1u << od14::kGfxclk) | (1u << od14::kFclk) | (1u << od14::kZeroFan));
  // FCLK has no clearing rule in the document: the bit stays when the value returns to boot; GFXCLK and ZERO_FAN go.
  CHECK(od.set("GfxclkFoffset", 0, 0) == SmuStatus::Ok);
  CHECK(od.set("FclkFmax", 0, 0) == SmuStatus::InvalidArgument);   // below the minimum limit
  CHECK(od.set("FanZeroRpmStopTemp", 0, 0) == SmuStatus::Ok);
  CHECK(od.commit(&uploaded) == SmuStatus::Ok && uploaded);
  CHECK_EQ(read_at(t, mask_f), 1u << od14::kFclk);
  CHECK_EQ(read_at(t, field(b, Table::Overdrive, "FclkFmax")), 2000);
}

void test_no_overdrive() {
  SwsmuRig rig(Chip::Renoir, ip(12, 0, 0));
  FwTables fw(rig);
  CHECK(overdrive_kind(rig.traits.backend) == OverdriveKind::None);
  AmdFwOverdrive od(*rig.control, rig.gpu, fw.view());
  CHECK(od.init(ConstByteView(), ArrayView<const OdLimit>()) == SmuStatus::NotSupported);
}

// --- 15.7 thermal limits

void test_thermal_limits() {
  for (const Backend b : {Backend::Smu13_0_0, Backend::Smu13_0_7, Backend::Smu14_0_2}) {
    std::vector<uint8_t> pp(table_bytes(b, Table::Pptable), 0);
    const SmuField limit = field(b, Table::Pptable, b == Backend::Smu14_0_2 ? "CustomSkuTable.TemperatureLimit" : "SkuTable.TemperatureLimit");
    write_at(pp, limit, 95, 0);    // TEMP_EDGE
    write_at(pp, limit, 110, 1);   // TEMP_HOTSPOT
    write_at(pp, limit, 77, 2);    // TEMP_HOTSPOT_G (not used)
    write_at(pp, limit, 105, 4);   // TEMP_MEM
    PptableThermalLimits out;
    CHECK(pptable_thermal_limits(b, ConstByteView(pp.data(), pp.size()), &out) == SmuStatus::Ok);
    CHECK(out.edge_c == 95 && out.hotspot_c == 110 && out.memory_c == 105);
    // Truncated before TEMP_MEM.
    CHECK(pptable_thermal_limits(b, ConstByteView(pp.data(), limit.offset + 8), &out) == SmuStatus::InvalidArgument);
  }
  // Sienna Cichlid class: TEMP_MEM is index 2 of its TemperatureLimit (the run-time sized PPTable laid out as PPTable_t).
  {
    std::vector<uint8_t> pp(1668, 0);
    const SmuField limit = field(Backend::SiennaCichlid, Table::Pptable, "TemperatureLimit");
    CHECK(limit.offset == 0x34 && limit.elements == 10);
    write_at(pp, limit, 100, 0);
    write_at(pp, limit, 110, 1);
    write_at(pp, limit, 98, 2);
    PptableThermalLimits out;
    CHECK(pptable_thermal_limits(Backend::SiennaCichlid, ConstByteView(pp.data(), pp.size()), &out) == SmuStatus::Ok);
    CHECK(out.edge_c == 100 && out.hotspot_c == 110 && out.memory_c == 98);
    CHECK(pptable_thermal_limits(Backend::SiennaCichlid, ConstByteView(pp.data(), 0x38), &out) == SmuStatus::InvalidArgument);
  }
  // Named limits: Navi 1x and Arcturus; Aldebaran without an edge limit.
  for (const Backend b : {Backend::Navi10, Backend::Arcturus, Backend::Aldebaran}) {
    std::vector<uint8_t> pp(table_bytes(b, Table::Pptable), 0);
    if (b != Backend::Aldebaran) write_at(pp, field(b, Table::Pptable, "TedgeLimit"), 91);
    write_at(pp, field(b, Table::Pptable, "ThotspotLimit"), 106);
    const SmuField mem = field(b, Table::Pptable, "TmemLimit");
    write_at(pp, mem, 96);
    PptableThermalLimits out;
    CHECK(pptable_thermal_limits(b, ConstByteView(pp.data(), pp.size()), &out) == SmuStatus::Ok);
    CHECK(out.edge_c == (b == Backend::Aldebaran ? 0 : 91) && out.hotspot_c == 106 && out.memory_c == 96);
    CHECK(pptable_thermal_limits(b, ConstByteView(pp.data(), mem.offset + 1), &out) == SmuStatus::InvalidArgument);
  }
  PptableThermalLimits out;
  CHECK(pptable_thermal_limits(Backend::Renoir, ConstByteView(), &out) == SmuStatus::NotSupported);
  CHECK(pptable_thermal_limits(Backend::Smu13_0_6, ConstByteView(), &out) == SmuStatus::NotSupported);
}

}  // namespace

int main() {
  test_layouts();
  test_custom_profile_every_backend();
  test_custom_profile_rules();
  test_classic_navi10();
  test_classic_sienna_gate();
  test_feature_mask_13();
  test_feature_mask_14_0_2();
  test_no_overdrive();
  test_thermal_limits();
  if (g_failed) {
    printf("AmdFwSmuOverdriveTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwSmuOverdriveTest: all passed\n");
  return 0;
}
