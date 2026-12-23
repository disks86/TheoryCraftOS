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

// Host test of AmdFwSmuTables against docs/Hardware/AMD/FirmwarePspSmu.md section 6.8 and the table companions: table sizes and domains
// per back end (values from the companions' headings), the interface-version check, the driver-table plan, field lookups by header name
// (offsets from the companion tables, multi-dimensional indices, bounds), field reads and writes with sign extension, range checks and bit
// fields, truncated buffers, and the 1 ms metrics cache.
#include <stdio.h>
#include <vector>
#include "FakeAmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::SwsmuRig;
using swsmu::Backend;
using swsmu::Message;
using swsmu::Table;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_table_lists() {
  SmuTableInfo info;
  // 13.0.0 (smu13_driver_if_v13_0_0.h): SmuMetricsExternal_t 392 bytes, PPTable_t 3972, OverDriveTableExternal_t 140, the tool table.
  CHECK(StringView(swsmu_interface_header(Backend::Smu13_0_0)) == "smu13_driver_if_v13_0_0.h");
  CHECK(swsmu_table(Backend::Smu13_0_0, Table::SmuMetrics, &info) && info.size == SmuTableSize::Fixed && info.bytes == 392 && info.vram_only);
  CHECK(swsmu_table(Backend::Smu13_0_0, Table::Pptable, &info) && info.bytes == 3972);
  CHECK(swsmu_table(Backend::Smu13_0_0, Table::Overdrive, &info) && info.bytes == 140);
  CHECK(swsmu_table(Backend::Smu13_0_0, Table::Pmstatuslog, &info) && info.size == SmuTableSize::Tool && info.bytes == 0x19000);
  CHECK(swsmu_table(Backend::Smu13_0_0, Table::Wifiband, &info) && info.size == SmuTableSize::Undocumented && info.bytes == 0);
  CHECK(!swsmu_table(Backend::Smu13_0_0, Table::Dpmclocks, &info));
  uint32_t combo = 0;
  CHECK(swsmu_combo_pptable(Backend::Smu13_0_0, &combo) && combo == 0x4000);
  CHECK(swsmu_combo_pptable(Backend::Smu14_0_2, &combo) && combo == 0x4000);
  CHECK(!swsmu_combo_pptable(Backend::Navi10, &combo));
  // Sienna Cichlid: the power-play table is sized at run time.
  CHECK(swsmu_table(Backend::SiennaCichlid, Table::Pptable, &info) && info.size == SmuTableSize::Variable);
  CHECK(swsmu_table(Backend::SiennaCichlid, Table::SmuMetrics, &info) && info.bytes == 200);   // SmuMetricsExternal_t, 200 bytes
  // Renoir: watermarks, DPM clocks and metrics only.
  CHECK(swsmu_table(Backend::Renoir, Table::Dpmclocks, &info) && info.bytes > 0);
  CHECK(!swsmu_table(Backend::Renoir, Table::Pmstatuslog, &info));
  // 13.0.12 uses the table set of 13.0.6; VRAM or GTT there.
  CHECK(StringView(swsmu_interface_header(Backend::Smu13_0_12)) == "smu13_driver_if_v13_0_6.h");
  CHECK(swsmu_table(Backend::Smu13_0_12, Table::I2cCommands, &info) && !info.vram_only && info.bytes == 52);
  // Every back end the maps know has a table list.
  for (uint32_t b = 0; b < swsmu::kBackendCount; ++b) CHECK(swsmu_interface_header(static_cast<Backend>(b)) != nullptr);
  CHECK(swsmu_interface_header(Backend::Count) == nullptr);
}

void test_if_version() {
  CHECK(check_driver_if_version(Backend::Smu13_0_0, 0x3D) == IfVersionCheck::Match);
  CHECK(check_driver_if_version(Backend::Smu13_0_0, 0x3C) == IfVersionCheck::Mismatch);
  CHECK(check_driver_if_version(Backend::Smu13_0_7, 0x35) == IfVersionCheck::Match);
  CHECK(check_driver_if_version(Backend::SiennaCichlid, 0x40) == IfVersionCheck::Match);
  CHECK(check_driver_if_version(Backend::Smu13_0_6, 0x08042024) == IfVersionCheck::Match);
  CHECK(check_driver_if_version(Backend::Navi10, 0x35) == IfVersionCheck::Unknown);   // the companion gives no version constant
}

void test_transfer_check() {
  CHECK(check_table_transfer(Backend::Smu13_0_0, Table::SmuMetrics, 392, 0x4000) == SmuStatus::Ok);
  CHECK(check_table_transfer(Backend::Smu13_0_0, Table::SmuMetrics, 391, 0x4000) == SmuStatus::InvalidArgument);
  CHECK(check_table_transfer(Backend::Smu13_0_0, Table::Pptable, 3972, 0x800) == SmuStatus::InvalidArgument);   // larger than the buffer
  CHECK(check_table_transfer(Backend::Smu13_0_0, Table::Pmstatuslog, 0x19000, 0x20000) == SmuStatus::NotSupported);
  CHECK(check_table_transfer(Backend::Smu13_0_0, Table::Dpmclocks, 16, 0x4000) == SmuStatus::NotSupported);
  CHECK(check_table_transfer(Backend::SiennaCichlid, Table::Pptable, 2000, 0x1000) == SmuStatus::Ok);
  CHECK(check_table_transfer(Backend::SiennaCichlid, Table::Pptable, 0, 0x1000) == SmuStatus::InvalidArgument);
}

void test_plan() {
  DriverTablePlan plan;
  // 13.0.0: the 16 KiB combo table is the largest; WIFIBAND is undocumented so a run-time size is required.
  CHECK(!driver_table_plan(Backend::Smu13_0_0, false, 0, &plan));
  CHECK(driver_table_plan(Backend::Smu13_0_0, false, 100, &plan));
  CHECK(plan.bytes == 0x4000 && plan.placement == Placement::Vram && plan.has_tool_table && plan.tool_bytes == 0x19000 && plan.runtime_sized);
  CHECK(driver_table_plan(Backend::Smu13_0_0, false, 0x4001, &plan) && plan.bytes == 0x5000);
  // Navi 1x: all fixed; the largest table rounded to a page.
  CHECK(driver_table_plan(Backend::Navi10, false, 0, &plan));
  CHECK(!plan.runtime_sized && plan.bytes == 0x1000 && plan.placement == Placement::Vram);
  // 13.0.6 class: the APU has no tool table and every other table takes GTT; the dGPU's tool table needs VRAM.
  CHECK(driver_table_plan(Backend::Smu13_0_6, true, 0x2000, &plan));
  CHECK(plan.placement == Placement::VramOrGtt && !plan.has_tool_table && plan.bytes == 0x2000);
  CHECK(driver_table_plan(Backend::Smu13_0_6, false, 0x2000, &plan));
  CHECK(plan.placement == Placement::Vram && plan.has_tool_table);
  CHECK(driver_table_plan(Backend::Smu15_0_8, true, 0x1800, &plan) && plan.placement == Placement::Vram && plan.bytes == 0x2000);
  CHECK(!driver_table_plan(Backend::Count, false, 0x1000, &plan));
}

void test_fields() {
  SmuField f;
  // 13.0.0 metrics: SmuMetrics_t at 0 of SmuMetricsExternal_t; AvgTemperature uint16_t[13] at 0x78.
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AvgTemperature[1]", &f));
  CHECK(f.offset == 0x7A && f.kind == SmuFieldKind::U16 && f.element_bytes == 2 && f.elements == 1);
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AvgTemperature", &f) && f.offset == 0x78 && f.elements == 13);
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AvgFanRpm", &f) && f.offset == 0x98);
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "MmHubPadding[7]", &f) && f.offset == 0x168 + 28);
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AvgTemperature[13]", &f));
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.Nothing", &f));
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AvgFanRpm.X", &f));
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.", &f));
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AvgTemperature[1", &f));
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AvgTemperature[]", &f));
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AvgTemperature[x]", &f));
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "", &f));
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::Pmstatuslog, "X", &f));   // no structure behind the tool table
  // Nested: PPTable_t.SkuTable (0) .OverDriveLimitsBasicMax (0xBC8) .FeatureCtrlMask (0).
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.FeatureCtrlMask", &f));
  CHECK(f.offset == 0xBC8 && f.kind == SmuFieldKind::U32);
  // Two dimensions: SkuTable.MsgLimits (0xAF8) .Power uint16_t[4][2].
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::Pptable, "SkuTable.MsgLimits.Power[3][1]", &f) && f.offset == 0xAF8 + 2 * 7);
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::Pptable, "SkuTable.MsgLimits.Power[2]", &f) && f.offset == 0xAF8 + 2 * 4 && f.elements == 2);
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::Pptable, "SkuTable.MsgLimits.Power[4][0]", &f));
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::Pptable, "SkuTable.MsgLimits.Power[0][2]", &f));
  CHECK(!swsmu_table_field(Backend::Smu13_0_0, Table::Pptable, "SkuTable.MsgLimits.Power[0][0][0][0]", &f));
  // Overdrive: VoltageOffsetPerZoneBoundary int16_t[6] at 4, GfxclkFmax at 0x16.
  SmuField od;
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::Overdrive, "OverDriveTable.VoltageOffsetPerZoneBoundary[5]", &od));
  CHECK(od.offset == 4 + 10 && od.kind == SmuFieldKind::I16);
}

void test_read_write() {
  std::vector<uint8_t> bytes(392, 0);
  ByteView table(bytes.data(), bytes.size());
  SmuField f;
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AvgTemperature[1]", &f));
  CHECK(write_field(table, f, 0xBEEF));
  CHECK(bytes[0x7A] == 0xEF && bytes[0x7B] == 0xBE);
  int64_t v = 0;
  CHECK(read_field(table, f, &v) && v == 0xBEEF);
  CHECK(!write_field(table, f, 0x10000) && !write_field(table, f, -1));
  // A signed field: sign extension and range.
  SmuField od;
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::Overdrive, "OverDriveTable.VoltageOffsetPerZoneBoundary[5]", &od));
  std::vector<uint8_t> odb(140, 0);
  ByteView odt(odb.data(), odb.size());
  CHECK(write_field(odt, od, -5) && read_field(odt, od, &v) && v == -5);
  CHECK(odb[14] == 0xFB && odb[15] == 0xFF);
  CHECK(write_field(odt, od, -32768) && !write_field(odt, od, -32769) && !write_field(odt, od, 32768));
  // A structure is not a value.
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics", &f) && f.kind == SmuFieldKind::Struct);
  CHECK(!read_field(table, f, &v) && !write_field(table, f, 0));
  // A truncated buffer: the field lies past the end.
  CHECK(swsmu_table_field(Backend::Smu13_0_0, Table::SmuMetrics, "MmHubPadding[7]", &f));
  CHECK(!read_field(ConstByteView(bytes.data(), 0x180), f, &v));
  CHECK(!write_field(ByteView(bytes.data(), 0x183), f, 1));
  CHECK(read_field(ConstByteView(bytes.data(), 0x188), f, &v));
  // Bit fields and the other widths, on hand-made descriptors.
  uint8_t raw[8] = {0x34, 0x12, 0x00, 0x80, 0xFF, 0xFF, 0xFF, 0xFF};
  SmuField bits;
  bits.kind = SmuFieldKind::U32;
  bits.element_bytes = 4;
  bits.bit_low = 8;
  bits.bit_width = 8;
  CHECK(read_field(ConstByteView(raw, 8), bits, &v) && v == 0x12);
  CHECK(write_field(ByteView(raw, 8), bits, 0xAB) && raw[1] == 0xAB && raw[0] == 0x34 && raw[3] == 0x80);
  CHECK(!write_field(ByteView(raw, 8), bits, 0x100));
  bits.bit_low = 30;
  bits.bit_width = 4;   // past the element
  CHECK(!read_field(ConstByteView(raw, 8), bits, &v));
  SmuField i32;
  i32.kind = SmuFieldKind::I32;
  i32.element_bytes = 4;
  CHECK(read_field(ConstByteView(raw, 8), i32, &v) && v == static_cast<int32_t>(0x8000AB34));
  SmuField u64;
  u64.kind = SmuFieldKind::U64;
  u64.element_bytes = 8;
  CHECK(read_field(ConstByteView(raw, 8), u64, &v) && static_cast<uint64_t>(v) == 0xFFFFFFFF8000AB34ull);
  CHECK(!write_field(ByteView(raw, 8), u64, -1));
  SmuField f32;
  f32.kind = SmuFieldKind::F32;
  f32.element_bytes = 4;
  CHECK(write_field(ByteView(raw, 8), f32, 0x3F800000) && read_field(ConstByteView(raw, 8), f32, &v) && v == 0x3F800000);
  SmuField wrong;   // element size that does not match the kind
  wrong.kind = SmuFieldKind::U16;
  wrong.element_bytes = 4;
  CHECK(!read_field(ConstByteView(raw, 8), wrong, &v));
}

void test_metrics_cache() {
  SwsmuRig rig(Chip::Other, ip(13, 0, 0));
  CHECK(rig.ok);
  std::vector<uint8_t> driver(0x4000, 0x5A), cache(392, 0);
  SmuMetricsCache metrics(rig.time);
  bool refreshed = false;
  const ConstByteView dt(driver.data(), driver.size());
  const ByteView out(cache.data(), cache.size());
  CHECK(metrics.read(*rig.smu, rig.gpu, dt, out, false, &refreshed) == SmuStatus::Ok && refreshed && cache[391] == 0x5A);
  CHECK(rig.fw->sent.size() == 1 && rig.fw->sent[0].number == rig.number(Message::TransferTableSmu2Dram));
  rig.time.advance(999);
  CHECK(metrics.read(*rig.smu, rig.gpu, dt, out, false, &refreshed) == SmuStatus::Ok && !refreshed);
  CHECK(rig.fw->sent.size() == 1);
  CHECK(metrics.read(*rig.smu, rig.gpu, dt, out, true, &refreshed) == SmuStatus::Ok && refreshed);   // forced
  rig.time.advance(1000);
  CHECK(metrics.read(*rig.smu, rig.gpu, dt, out, false, &refreshed) == SmuStatus::Ok && refreshed);
  CHECK(rig.fw->sent.size() == 3);
  // A failed transfer invalidates the copy: the next read transfers again.
  rig.respond(Message::TransferTableSmu2Dram, 0xFF);
  rig.time.advance(1000);
  CHECK(metrics.read(*rig.smu, rig.gpu, dt, out, false, &refreshed) == SmuStatus::Failed && !refreshed);
  rig.respond(Message::TransferTableSmu2Dram, 1);
  CHECK(metrics.read(*rig.smu, rig.gpu, dt, out, false, &refreshed) == SmuStatus::Ok && refreshed);
  metrics.invalidate();
  CHECK(metrics.read(*rig.smu, rig.gpu, dt, out, false, &refreshed) == SmuStatus::Ok && refreshed);
}

}  // namespace

int main() {
  test_table_lists();
  test_if_version();
  test_transfer_check();
  test_plan();
  test_fields();
  test_read_write();
  test_metrics_cache();
  if (g_failed) {
    printf("AmdFwSmuTablesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwSmuTablesTest: all passed\n");
  return 0;
}
