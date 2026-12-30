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

// Host test of the GC 11 INFO answers (AmdNavi3xInfoDevice: Navi3x.md 17.1, 15.6; AmdgpuCore's amd_info_ioctl) over a fake device host
// and a register model of the GC registers: FW_VERSION from parsed headers, the MMR allow list with its shader-engine selects and the
// GFXOFF hold, the metrics-table sensors and pstates of MP1 13.0.0 / 13.0.7 at the companion's field offsets, DEV_INFO, VBIOS, GDS, memory,
// the answers of a detached device, attach refusals, and queries from four threads while the device is attached and detached.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfoDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfoHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreTables.hpp"
#include <memory>
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_navi3x;
using amd_core::InfoFirmware;
using amd_core::InfoSensor;
using amd_fw::swsmu::Backend;
using amd_fw::swsmu::Table;
using drivertest::RegisterModel;
namespace d = hardware::amd_core::uapi::drm;
namespace gcr = hardware::amd_navi3x::reg::gc;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kOut = 0x10000;
constexpr uint64_t kBarBytes = 0x100000;

struct File final : amd_core::IAmdInfoFile {
  std::vector<uint8_t> user = std::vector<uint8_t>(4096, 0);
  bool copy_to_user(uint64_t address, ConstByteView bytes) override {
    if (address < kOut || address - kOut + bytes.size() > user.size()) return false;
    memcpy(user.data() + (address - kOut), bytes.data(), bytes.size());
    return true;
  }
  amd_core::AmdInfoGpuvmFault gpuvm_fault() override { return {}; }
  bool in_partition() override { return false; }
  int partition_instances(amd_core::InfoPartitionBlock, uint32_t*) override { return -22; }
  uint32_t u32(uint32_t at) const { uint32_t v; memcpy(&v, user.data() + at, 4); return v; }
  uint64_t u64(uint32_t at) const { uint64_t v; memcpy(&v, user.data() + at, 8); return v; }
};

int ask(amd_core::IAmdInfoDevice& device, File& file, uint32_t query, uint32_t size, std::initializer_list<uint32_t> words = {}) {
  uint8_t args[32] = {};
  const uint64_t out = kOut;
  memcpy(args, &out, 8);
  memcpy(args + 8, &size, 4);
  memcpy(args + 12, &query, 4);
  uint32_t at = 16;
  for (uint32_t w : words) {
    memcpy(args + at, &w, 4);
    at += 4;
  }
  std::fill(file.user.begin(), file.user.end(), 0);
  return amd_core::amd_info_ioctl(ConstByteView(args, sizeof(args)), device, file);
}

int sensor(amd_core::IAmdInfoDevice& device, File& file, uint32_t type, uint32_t* value) {
  const int r = ask(device, file, d::kAmdgpuInfoSensor, 4, {type});
  *value = file.u32(0);
  return r;
}

void put_field(std::vector<uint8_t>& table, Backend b, Table t, const char* path, int64_t value) {
  amd_fw::SmuField f;
  const bool found = amd_fw::swsmu_table_field(b, t, StringView(path), &f);
  CHECK(found);
  if (found) CHECK(amd_fw::write_field(ByteView(table.data(), table.size()), f, value));
}

uint32_t table_bytes(Backend b, Table t) {
  amd_fw::SmuTableInfo info;
  return amd_fw::swsmu_table(b, t, &info) ? info.bytes : 0;
}

struct Host final : IInfoDeviceHost {
  RegisterModel mmio{"gc", kBarBytes};
  AmdNavi3xGc g{mmio, reg::GcHeader::Gc1100};
  bool have_gc = true;
  uint64_t tsc = 0x123456789ABull;
  bool tsc_ok = true;
  std::vector<uint8_t> metrics;
  amd_fw::SmuStatus metrics_status = amd_fw::SmuStatus::Ok;
  std::atomic<int> metrics_reads{0};
  amd_fw::SmuStatus gfxoff_status = amd_fw::SmuStatus::Ok;
  std::vector<bool> gfxoff;   // the calls, in order (main thread only)
  std::atomic<int> gfxoff_calls{0};
  uint32_t oversized_metrics = 0;

  Optional<uint64_t> timestamp() override { return tsc_ok ? Optional<uint64_t>(tsc) : Optional<uint64_t>(); }
  uint32_t ready_rings(uint32_t hw_ip) override { return hw_ip == d::kAmdgpuHwIpGfx ? 1 : hw_ip == d::kAmdgpuHwIpCompute ? 4 : 2; }
  amd_core::AmdInfoMemory memory() override {
    amd_core::AmdInfoMemory m;
    m.real_vram = 24ull << 30;
    m.visible_vram = 256ull << 20;
    m.vram_pinned = 64ull << 20;
    m.visible_pinned = 64ull << 20;
    m.gtt_size = 512ull << 20;
    m.gart_pinned = 4ull << 20;
    m.vram_usage = 64ull << 20;
    m.gtt_usage = 4ull << 20;
    return m;
  }
  uint32_t vram_lost() override { return 3; }
  AmdNavi3xGc* gc() override { return have_gc ? &g : nullptr; }
  amd_fw::SmuStatus set_gfxoff(bool allow) override {
    ++gfxoff_calls;
    if (gfxoff_calls < 1000) gfxoff.push_back(allow);
    return gfxoff_status;
  }
  uint32_t metrics_bytes() override { return oversized_metrics ? oversized_metrics : static_cast<uint32_t>(metrics.size()); }
  amd_fw::SmuStatus read_metrics(ByteView out) override {
    ++metrics_reads;
    if (out.size() != metrics.size()) return amd_fw::SmuStatus::InvalidArgument;
    if (metrics_status == amd_fw::SmuStatus::Ok) memcpy(out.data(), metrics.data(), metrics.size());
    return metrics_status;
  }
};

DpmClockTable dpm(amd_fw::swsmu::Clock clock, std::initializer_list<uint32_t> levels) {
  DpmClockTable t;
  t.clock = clock;
  for (uint32_t v : levels) t.mhz[t.count++] = v;
  return t;
}

struct Fixture {
  Gc11Firmware gc_fw;
  amd_fw::PspContainer sos;
  amd_fw::TaContainer ta;
  uint8_t ta_bytes[4] = {1, 2, 3, 4};
  DpmClockTable gfx = dpm(amd_fw::swsmu::Clock::Count, {500, 1500, 2500});
  DpmClockTable uclk = dpm(amd_fw::swsmu::Clock::Count, {96, 456, 772, 1249});
  std::vector<uint8_t> pptable;
  std::vector<uint8_t> vbios;
  amd_atom::AmdAtomImage atom;
  InfoDeviceFacts facts;

  Fixture() {
    gc_fw.cp = CpArchitecture::kRs64;
    gc_fw.pfp.header.ucode_version = 0x11;
    gc_fw.pfp.feature_version = 0x21;
    gc_fw.me.header.ucode_version = 0x12;
    gc_fw.me.feature_version = 0x22;
    gc_fw.mec.header.ucode_version = 0x13;
    gc_fw.mec.feature_version = 0x23;
    gc_fw.mec_f32.header.ucode_version = 0x99;   // not used with RS64
    gc_fw.rlc.header.ucode_version = 0x14;
    gc_fw.rlc.feature_version = 0x24;
    gc_fw.rlc.restore_list_cntl = {0x31, 0x41, {}};
    gc_fw.rlc.restore_list_gpm = {0x32, 0x42, {}};
    gc_fw.rlc.restore_list_srm = {0x33, 0x43, {}};
    gc_fw.rlc.rlcp = {0x34, 0x44, {}};
    gc_fw.rlc.rlcv = {0x35, 0x45, {}};
    gc_fw.has_imu = true;
    gc_fw.imu.header.ucode_version = 0x15;
    gc_fw.sdma.header.ucode_version = 0x16;
    gc_fw.sdma.feature_version = 0x26;
    sos.header.ucode_version = 0x00300001;
    sos.images[static_cast<uint32_t>(amd_fw::PspImage::Sos)].version = 0x00300042;
    sos.images[static_cast<uint32_t>(amd_fw::PspImage::Toc)].version = 0x77;
    ta.images[static_cast<uint32_t>(amd_fw::TaImage::Asd)] = {ConstByteView(ta_bytes, 4), 0x21000};
    ta.images[static_cast<uint32_t>(amd_fw::TaImage::Hdcp)] = {ConstByteView(ta_bytes, 4), 0x17000};

    pptable.assign(table_bytes(Backend::Smu13_0_0, Table::Pptable), 0);
    put_field(pptable, Backend::Smu13_0_0, Table::Pptable, "SkuTable.DriverReportedClocks.BaseClockAc", 1900);
    put_field(pptable, Backend::Smu13_0_0, Table::Pptable, "SkuTable.DriverReportedClocks.GameClockAc", 2300);

    amdatomtest::ImageBuilder b;
    vbios = b.build();
    CHECK(atom.open(ConstByteView(vbios.data(), vbios.size())) == amd_atom::AtomError::None);

    FirmwareVersionInputs in;
    in.gc = &gc_fw;
    in.sos = &sos;
    in.ta = &ta;
    in.sos_version = 0x00300050;
    in.smu_version = 0x004E5A00;
    in.mes_word = 0x52000071;
    in.mes_kiq_word = 0x52000068;
    in.sdma_instances = 2;
    facts.firmware.fill(in);

    facts.state.device_id = 0x744C;
    facts.state.family = 145;
    facts.state.max_shader_engines = 6;
    CommonStateInputs common;
    common.xclk_khz = 100000;
    common.gfx = &gfx;
    common.uclk = &uclk;
    common.dpm = true;
    common.memory = amd_atom::AtomMemoryKind::Gddr6;
    common.memory_width_bits = 384;
    fill_common_state(common, &facts.state);

    facts.gc = amd_core::IpVersion{11, 0, 0};
    facts.sdma = amd_core::IpVersion{6, 0, 0};
    facts.sdma_instances = 2;
    facts.vcn = amd_core::IpVersion{4, 0, 0};
    facts.vcn_instances = 2;
    facts.jpeg = amd_core::IpVersion{4, 0, 0};
    facts.jpeg_instances = 2;
    facts.jpeg_rings_per_instance = 1;
    facts.gb_addr_config = 0x00000544;
    facts.vbios = ConstByteView(vbios.data(), vbios.size());
    facts.atom = &atom;
    facts.smu_backend = Backend::Smu13_0_0;
    CHECK(pstate_clocks(Backend::Smu13_0_0, ConstByteView(pptable.data(), pptable.size()), &gfx, &uclk, &facts.pstates));
  }
};

std::vector<uint8_t> metrics_13_0_0(uint32_t activity) {
  std::vector<uint8_t> m(table_bytes(Backend::Smu13_0_0, Table::SmuMetrics), 0);
  put_field(m, Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AverageGfxclkFrequencyPostDs", 600);
  put_field(m, Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AverageGfxclkFrequencyPreDs", 2400);
  put_field(m, Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AverageGfxActivity", activity);
  put_field(m, Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.CurrClock[2]", 1249);
  put_field(m, Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.CurrClock[0]", 7);   // GFXCLK: not what GFX_MCLK reads
  put_field(m, Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AverageSocketPower", 287);
  put_field(m, Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AvgVoltage[0]", 1050);
  put_field(m, Backend::Smu13_0_0, Table::SmuMetrics, "SmuMetrics.AvgTemperature[0]", 55);
  return m;
}

void test_firmware_table() {
  Fixture f;
  const InfoFirmwareTable& t = f.facts.firmware;
  CHECK(t.get(InfoFirmware::kPfp, 0).version == 0x11 && t.get(InfoFirmware::kPfp, 0).feature == 0x21);
  CHECK(t.get(InfoFirmware::kMe, 0).version == 0x12 && t.get(InfoFirmware::kMe, 0).feature == 0x22);
  CHECK(t.get(InfoFirmware::kMec1, 0).version == 0x13 && t.get(InfoFirmware::kMec1, 1).version == 0);
  CHECK(t.get(InfoFirmware::kMec2, 0).version == 0);
  CHECK(t.get(InfoFirmware::kRlc, 0).version == 0x14 && t.get(InfoFirmware::kRlcSrlc, 0).feature == 0x41);
  CHECK(t.get(InfoFirmware::kRlcSrlg, 0).version == 0x32 && t.get(InfoFirmware::kRlcSrls, 0).version == 0x33);
  CHECK(t.get(InfoFirmware::kRlcp, 0).version == 0x34 && t.get(InfoFirmware::kRlcv, 0).feature == 0x45);
  CHECK(t.get(InfoFirmware::kImu, 0).version == 0x15 && t.get(InfoFirmware::kImu, 0).feature == 0);
  CHECK(t.get(InfoFirmware::kSdma, 0).version == 0x16 && t.get(InfoFirmware::kSdma, 1).feature == 0x26);
  CHECK(t.get(InfoFirmware::kSdma, 2).version == 0);
  CHECK(t.get(InfoFirmware::kSos, 0).version == 0x00300050 && t.get(InfoFirmware::kSos, 0).feature == 0x00300042);
  CHECK(t.get(InfoFirmware::kToc, 0).version == 0x77 && t.get(InfoFirmware::kToc, 0).feature == 0x77);
  CHECK(t.get(InfoFirmware::kAsd, 0).version == 0x21000 && t.get(InfoFirmware::kTaHdcp, 0).feature == 0x17000);
  CHECK(t.get(InfoFirmware::kTaRas, 0).version == 0);
  CHECK(t.get(InfoFirmware::kSmc, 0).version == 0x004E5A00 && t.get(InfoFirmware::kSmc, 0).feature == 0);
  CHECK(t.get(InfoFirmware::kMes, 0).version == 0x52000071 && t.get(InfoFirmware::kMesKiq, 0).version == 0x52000068);
  CHECK(t.get(InfoFirmware::kCe, 0).version == 0 && t.get(InfoFirmware::kVcn, 0).version == 0 && t.get(InfoFirmware::kGmc, 0).version == 0);

  // F32 CP firmware takes the v1.0 headers; no IMU file reports 0; the container's sOS version without a running one.
  FirmwareVersionInputs in;
  Gc11Firmware f32 = f.gc_fw;
  f32.cp = CpArchitecture::kF32;
  f32.mec_f32.feature_version = 0x98;
  f32.has_imu = false;
  in.gc = &f32;
  in.sos = &f.sos;
  in.sdma_instances = 1;
  InfoFirmwareTable u;
  u.fill(in);
  CHECK(u.get(InfoFirmware::kMec1, 0).version == 0x99 && u.get(InfoFirmware::kMec1, 0).feature == 0x98);
  CHECK(u.get(InfoFirmware::kImu, 0).version == 0 && u.get(InfoFirmware::kSos, 0).version == 0x00300001);
  CHECK(u.get(InfoFirmware::kSdma, 1).version == 0 && u.get(InfoFirmware::kAsd, 0).version == 0);
  // Nothing loaded: all zeros.
  InfoFirmwareTable none;
  none.fill(FirmwareVersionInputs{});
  CHECK(none.get(InfoFirmware::kMe, 0).version == 0 && none.get(InfoFirmware::kSos, 0).version == 0);
}

void test_pstates_and_sensors() {
  Fixture f;
  CHECK(f.facts.pstates.gfx_peak == 2300 && f.facts.pstates.gfx_standard == 1900);
  CHECK(f.facts.pstates.uclk_peak == 1249 && f.facts.pstates.uclk_standard == 1249);
  ConstByteView pp(f.pptable.data(), f.pptable.size());
  PstateClocks p;
  // Driver clocks at or above the top GFXCLK level, or zero, fall back to the level.
  std::vector<uint8_t> high = f.pptable;
  put_field(high, Backend::Smu13_0_0, Table::Pptable, "SkuTable.DriverReportedClocks.GameClockAc", 2500);
  put_field(high, Backend::Smu13_0_0, Table::Pptable, "SkuTable.DriverReportedClocks.BaseClockAc", 0);
  CHECK(pstate_clocks(Backend::Smu13_0_0, ConstByteView(high.data(), high.size()), &f.gfx, &f.uclk, &p));
  CHECK(p.gfx_peak == 2500 && p.gfx_standard == 2500);
  // No DPM tables: zeros; 13.0.7 has the same field.
  CHECK(pstate_clocks(Backend::Smu13_0_7, pp, nullptr, nullptr, &p) && p.gfx_peak == 0 && p.uclk_standard == 0);
  // An APU back end, a truncated table.
  CHECK(!pstate_clocks(Backend::Smu13_0_4, pp, &f.gfx, &f.uclk, &p));
  CHECK(!pstate_clocks(Backend::Smu13_0_0, pp.first(16), &f.gfx, &f.uclk, &p));
  CHECK(dpm_max_mhz(&f.gfx) == 2500 && dpm_min_mhz(&f.uclk) == 96 && dpm_max_mhz(nullptr) == 0);
  DpmClockTable bad = f.gfx;
  bad.count = kMaxDpmLevels + 1;
  CHECK(dpm_max_mhz(&bad) == 0 && dpm_min_mhz(&bad) == 0);

  SensorReader r;
  uint32_t v = 0;
  CHECK(!r.ready() && r.read(ConstByteView(), InfoSensor::kGpuLoad, p, &v) == -22);
  CHECK(!r.init(Backend::Smu13_0_4) && !r.init(Backend::Smu14_0_0) && !r.ready());
  for (Backend b : {Backend::Smu13_0_0, Backend::Smu13_0_7}) {
    CHECK(r.init(b));
    std::vector<uint8_t> m(table_bytes(b, Table::SmuMetrics), 0);
    put_field(m, b, Table::SmuMetrics, "SmuMetrics.AverageGfxActivity", 15);
    put_field(m, b, Table::SmuMetrics, "SmuMetrics.AverageGfxclkFrequencyPostDs", 600);
    put_field(m, b, Table::SmuMetrics, "SmuMetrics.AverageGfxclkFrequencyPreDs", 2400);
    ConstByteView mv(m.data(), m.size());
    CHECK(r.read(mv, InfoSensor::kGfxSclk, f.facts.pstates, &v) == 0 && v == 60000);   // at the threshold: post-deep-sleep clock
    put_field(m, b, Table::SmuMetrics, "SmuMetrics.AverageGfxActivity", 16);
    CHECK(r.read(mv, InfoSensor::kGfxSclk, f.facts.pstates, &v) == 0 && v == 240000);
    CHECK(r.read(mv.first(8), InfoSensor::kGfxSclk, f.facts.pstates, &v) == -22);   // truncated copy
  }
}

void test_detached() {
  AmdNavi3xInfoDevice dev;
  File file;
  CHECK(!dev.attached());
  CHECK(ask(dev, file, d::kAmdgpuInfoAccelWorking, 4) == 0 && file.u32(0) == 0);
  CHECK(ask(dev, file, d::kAmdgpuInfoDevInfo, d::drm_amdgpu_info_device::kSize) == AmdNavi3xInfoDevice::kEnodev);
  CHECK(ask(dev, file, d::kAmdgpuInfoTimestamp, 8) == AmdNavi3xInfoDevice::kEnodev);
  CHECK(ask(dev, file, d::kAmdgpuInfoVbios, 4, {d::kAmdgpuInfoVbiosSize}) == 0 && file.u32(0) == 0);
  CHECK(ask(dev, file, d::kAmdgpuInfoGdsConfig, 32) == 0 && file.u32(d::drm_amdgpu_info_gds::gds_total_size.offset) == 0);
  // Refusals: no GC, an oversized metrics table.
  Fixture f;
  Host h;
  h.have_gc = false;
  CHECK(!dev.attach(f.facts, h) && !dev.attached());
  h.have_gc = true;
  h.oversized_metrics = kMaxMetricsBytes + 4;
  CHECK(!dev.attach(f.facts, h) && !dev.attached());
}

void test_attached() {
  Fixture f;
  Host h;
  h.metrics = metrics_13_0_0(40);
  AmdNavi3xInfoDevice dev;
  File file;
  CHECK(dev.attach(f.facts, h) && dev.attached());
  CHECK(ask(dev, file, d::kAmdgpuInfoAccelWorking, 4) == 0 && file.u32(0) == 1);
  CHECK(ask(dev, file, d::kAmdgpuInfoTimestamp, 8) == 0 && file.u64(0) == 0x123456789ABull);
  h.tsc_ok = false;
  CHECK(ask(dev, file, d::kAmdgpuInfoTimestamp, 8) == 0 && file.u64(0) == 0);

  // HW_IP_COUNT: GFX 1, SDMA 2; VCN present but not valid (H2), UVD absent.
  CHECK(ask(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpGfx}) == 0 && file.u32(0) == 1);
  CHECK(ask(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpDma}) == 0 && file.u32(0) == 2);
  CHECK(ask(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpVcnDec}) == -22);
  CHECK(ask(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpUvd}) == -22);
  const amd_core::AmdInfoBlock g = dev.block(amd_core::InfoBlock::kGfx);
  CHECK(g.present && g.valid && g.major == 11 && g.minor == 0 && g.discovery == 0x0B0000);
  const amd_core::AmdInfoBlock j = dev.block(amd_core::InfoBlock::kJpeg);
  CHECK(j.present && !j.valid && j.rings_per_instance == 1 && j.instances == 2);
  CHECK(!dev.block(amd_core::InfoBlock::kVpe).present && !dev.block(amd_core::InfoBlock::kVce).present);
  CHECK(dev.user_rings(d::kAmdgpuHwIpCompute) == 4 && dev.user_rings(d::kAmdgpuHwIpVcnDec) == 0 && dev.userq_slots(d::kAmdgpuHwIpGfx) == 0);

  // FW_VERSION through the ioctl: query type, ip instance, index.
  CHECK(ask(dev, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwGfxMe, 0, 0}) == 0 && file.u32(0) == 0x12 && file.u32(4) == 0x22);
  CHECK(ask(dev, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwSdma, 0, 1}) == 0 && file.u32(0) == 0x16);
  CHECK(ask(dev, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwSdma, 0, 2}) == -22);
  CHECK(ask(dev, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwMes, 0, 0}) == 0 && file.u32(0) == 0x071 && file.u32(4) == 0x52);
  CHECK(ask(dev, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwSos, 0, 0}) == 0 && file.u32(0) == 0x00300050);

  // GDS, VRAM_GTT, VRAM_LOST_COUNTER.
  CHECK(ask(dev, file, d::kAmdgpuInfoGdsConfig, 32) == 0 && file.u32(d::drm_amdgpu_info_gds::gds_total_size.offset) == kGdsBytes);
  CHECK(file.u32(d::drm_amdgpu_info_gds::gws_per_compute_partition.offset) == kGwsEntries);
  CHECK(file.u32(d::drm_amdgpu_info_gds::oa_per_compute_partition.offset) == kOaEntries);
  CHECK(ask(dev, file, d::kAmdgpuInfoVramGtt, 24) == 0 && file.u64(0) == (24ull << 30) - (64ull << 20) - amd_core::kInfoVmReservedVram);
  CHECK(ask(dev, file, d::kAmdgpuInfoVramLostCounter, 4) == 0 && file.u32(0) == 3);
  CHECK(ask(dev, file, d::kAmdgpuInfoNumBytesMoved, 8) == 0 && file.u64(0) == 0);

  // DEV_INFO.
  namespace di = d::drm_amdgpu_info_device;
  CHECK(ask(dev, file, d::kAmdgpuInfoDevInfo, di::kSize) == 0);
  CHECK(file.u32(di::device_id.offset) == 0x744C && file.u32(di::family.offset) == 145);
  CHECK(file.u32(di::gpu_counter_freq.offset) == 100000);
  CHECK(file.u64(di::max_engine_clock.offset) == 2500000);   // kHz
  CHECK(file.u32(di::vram_type.offset) == d::kAmdgpuVramTypeGddr6 && file.u32(di::vram_bit_width.offset) == 384);
  CHECK(file.u32(di::shadow_size.offset) == 73728 && file.u32(di::csa_size.offset) == 484);
  CHECK(file.u32(di::pte_fragment_size.offset) == (1u << kVmFragmentLog2) * 4096);

  // VBIOS: size, image from an offset, ATOM info.
  CHECK(ask(dev, file, d::kAmdgpuInfoVbios, 4, {d::kAmdgpuInfoVbiosSize}) == 0 && file.u32(0) == f.vbios.size());
  CHECK(ask(dev, file, d::kAmdgpuInfoVbios, 16, {d::kAmdgpuInfoVbiosImage, 0x30}) == 0 && memcmp(file.user.data(), f.vbios.data() + 0x30, 16) == 0);
  CHECK(ask(dev, file, d::kAmdgpuInfoVbios, d::drm_amdgpu_info_vbios::kSize, {d::kAmdgpuInfoVbiosInfo}) == 0);
  CHECK(file.u32(d::drm_amdgpu_info_vbios::version.offset) == f.atom.firmware_revision());
  CHECK(memcmp(file.user.data() + d::drm_amdgpu_info_vbios::name.offset, f.atom.strings().name, strlen(f.atom.strings().name)) == 0);

  // READ_MMR_REG: GRBM_STATUS by broadcast (no select written), GB_ADDR_CONFIG from GC init, SE 1 / SA 0 selected and broadcast after.
  const uint32_t status = reg::gc_dword(gcr::GrbmStatus::kRegister), addr = reg::gc_dword(gcr::GbAddrConfig::kRegister);
  const uint64_t index_at = reg::gc_byte(gcr::GrbmGfxIndex::kRegister);
  std::vector<uint32_t> selects;
  h.mmio.define(index_at).on_write([&](uint64_t v) { selects.push_back(static_cast<uint32_t>(v)); });
  h.mmio.poke(reg::gc_byte(gcr::GrbmStatus::kRegister), 0xA5A5);
  h.gfxoff.clear();
  CHECK(ask(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {status, 1, 0xFFFFFFFFu}) == 0 && file.u32(0) == 0xA5A5 && selects.empty());
  CHECK(h.gfxoff.size() == 2 && !h.gfxoff[0] && h.gfxoff[1]);
  h.mmio.poke(reg::gc_byte(gcr::GbAddrConfig::kRegister), 0xDEAD);
  CHECK(ask(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {addr, 1, 0xFFFFFFFFu}) == 0 && file.u32(0) == 0x544);
  CHECK(ask(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {status, 1, 1u | 0u << 8}) == 0 && file.u32(0) == 0xA5A5);
  using I = gcr::GrbmGfxIndex;
  CHECK(selects.size() == 2 && selects[0] == (I::kSeIndex.place(1) | I::kSaIndex.place(0) | I::kInstanceBroadcastWrites.place(1)) &&
        selects[1] == 0xE0000000u);
  selects.clear();
  CHECK(ask(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {status, 1, 0xFFu | 1u << 8}) == 0);   // SE broadcast, SA 1
  CHECK(selects.size() == 2 && selects[0] == (I::kSeBroadcastWrites.place(1) | I::kSaIndex.place(1) | I::kInstanceBroadcastWrites.place(1)));
  // Two registers where the second is not on the list: EFAULT; a register outside the list.
  CHECK(ask(dev, file, d::kAmdgpuInfoReadMmrReg, 8, {reg::gc_dword(gcr::GrbmStatus2::kRegister), 2, 0xFFFFFFFFu}) == -14);
  CHECK(ask(dev, file, d::kAmdgpuInfoReadMmrReg, 8, {status, 2, 0xFFFFFFFFu}) == 0);   // GRBM_STATUS, GRBM_STATUS_SE0
  CHECK(ask(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {0x1000, 1, 0xFFFFFFFFu}) == -14);
  // An MP1 that does not drive GFXOFF by messages: nothing to give back.
  h.gfxoff.clear();
  h.gfxoff_status = amd_fw::SmuStatus::NotSupported;
  CHECK(ask(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {status, 1, 0xFFFFFFFFu}) == 0 && h.gfxoff.size() == 1);
  h.gfxoff_status = amd_fw::SmuStatus::Ok;

  // SENSOR.
  uint32_t v = 0;
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorGfxSclk, &v) == 0 && v == 2400);       // busy: the pre-deep-sleep clock, MHz
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorGfxMclk, &v) == 0 && v == 1249);
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorGpuLoad, &v) == 0 && v == 40);
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorGpuAvgPower, &v) == 0 && v == 287);    // watts
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorVddgfx, &v) == 0 && v == 1050);
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorPeakPstateGfxSclk, &v) == 0 && v == 2300);
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorStablePstateGfxSclk, &v) == 0 && v == 1900);
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorPeakPstateGfxMclk, &v) == 0 && v == 1249);
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorGpuTemp, &v) == -22);                 // not reported by 13.0.0
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorVddnb, &v) == -22);
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorGpuInputPower, &v) == -22);
  const int reads = h.metrics_reads;
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorPeakPstateGfxMclk, &v) == 0 && h.metrics_reads == reads);   // no metrics transfer
  h.metrics_status = amd_fw::SmuStatus::Timeout;
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorGpuLoad, &v) == -22);
  h.metrics_status = amd_fw::SmuStatus::Ok;

  // Without DPM (no SMU): sensors report ENOENT, DEV_INFO the boot clocks.
  dev.detach();
  CHECK(!dev.attached() && ask(dev, file, d::kAmdgpuInfoAccelWorking, 4) == 0 && file.u32(0) == 0);
  InfoDeviceFacts nodpm = f.facts;
  CommonStateInputs common;
  common.boot_sclk_10khz = 150000;
  common.boot_mclk_10khz = 100000;
  common.xclk_khz = 100000;
  fill_common_state(common, &nodpm.state);
  nodpm.smu_backend = Backend::Count;
  CHECK(dev.attach(nodpm, h));
  CHECK(sensor(dev, file, d::kAmdgpuInfoSensorGfxSclk, &v) == -2);
  CHECK(ask(dev, file, d::kAmdgpuInfoDevInfo, di::kSize) == 0 && file.u64(di::max_engine_clock.offset) == 1500000);
  dev.detach();
}

void test_common_state() {
  amd_core::AmdInfoDeviceState s;
  CommonStateInputs in;
  in.xclk_khz = 99810;
  fill_common_state(in, &s);
  CHECK(s.xclk_10khz == 9981 && !s.dpm_enabled && s.dpm_sclk_max == 0 && s.va_bits == 48 && s.max_pfn == (1ull << 36));
  CHECK(s.vram_type == d::kAmdgpuVramTypeUnknown && s.cpu_page_size == 4096);
  CHECK(vram_type_code(amd_atom::AtomMemoryKind::Lpddr5) == d::kAmdgpuVramTypeLpddr5);
  CHECK(vram_type_code(amd_atom::AtomMemoryKind::Ddr5) == d::kAmdgpuVramTypeDdr5);
  CHECK(vram_type_code(amd_atom::AtomMemoryKind::Hbm3) == d::kAmdgpuVramTypeHbm);
  CHECK(vram_type_code(amd_atom::AtomMemoryKind::Hbm3e) == d::kAmdgpuVramTypeHbm3e);
  CHECK(vram_type_code(amd_atom::AtomMemoryKind::Lpddr4) == d::kAmdgpuVramTypeLpddr4);
}

// build_info_facts from a discovery table, GC init's facts and the firmware, without an SMU or a video BIOS.
void test_build_facts() {
  auto table = std::make_unique<amd_core::DiscoveryTable>();
  auto add = [&](amd_core::Ip ip, uint8_t instance, amd_core::IpVersion v) {
    amd_core::IpEntry& e = table->entries[table->entry_count++];
    e.hw_id = amd_core::kIpHardwareId[static_cast<uint32_t>(ip)];
    e.instance = instance;
    e.version = v;
  };
  table->valid = true;
  add(amd_core::Ip::kGc, 0, amd_core::IpVersion{11, 0, 0});
  add(amd_core::Ip::kSdma0, 0, amd_core::IpVersion{6, 0, 0});
  add(amd_core::Ip::kSdma0, 1, amd_core::IpVersion{6, 0, 0});
  add(amd_core::Ip::kVcn, 0, amd_core::IpVersion{4, 0, 0});
  add(amd_core::Ip::kVcn, 1, amd_core::IpVersion{4, 0, 0});
  table->gc.present = true;
  table->gc.num_se = 6;
  table->gc.num_sa_per_se = 2;
  table->gc.num_rb_per_se = 4;
  table->gc.max_cu_per_sa = 10;
  table->gc.wave_size = 32;
  table->gc.num_gprs = 1536;
  table->gc.num_gl2c = 24;
  GcStepFacts gc;
  ActiveUnits& u = gc.constants.units;
  u.rb_mask = 0xFFFFFF;
  u.rb_count = 24;
  u.sa_mask = 0xFFF;
  for (uint32_t se = 0; se < 6; ++se) {
    for (uint32_t sa = 0; sa < 2; ++sa) u.wgp_mask[se][sa] = 0x1F;
  }
  u.cu_count = 120;
  gc.constants.tcc_disabled = 1;
  gc.addr_config.raw = 0x544;
  Fixture f;
  InfoFactsInputs in;
  in.chip = &chip_info(Chip::kNavi31);
  in.table = table.get();
  in.device_id = 0x744C;
  in.pci_revision = 0xC8;
  in.gc = &gc;
  in.firmware.gc = &f.gc_fw;
  in.firmware.mes_word = 0x71;
  in.mes_running = true;
  InfoDeviceFacts facts;
  CHECK(build_info_facts(in, &facts) == InfoFactsError::kNone);
  CHECK(facts.state.device_id == 0x744C && facts.state.max_shader_engines == 6 && facts.state.backend_enable_mask == 0xFFFFFF);
  CHECK(facts.state.wave_front_size == 32 && facts.state.tcc_disabled_mask == 1 && facts.state.userq_ip_mask == 0);
  CHECK(!facts.state.dpm_enabled && facts.state.va_bits == 48 && facts.state.xclk_10khz == 0);
  CHECK(facts.gc.major == 11 && facts.sdma_instances == 2 && facts.vcn_instances == 2 && facts.jpeg_rings_per_instance == 1);
  CHECK(facts.vpe.major == 0 && facts.gb_addr_config == 0x544 && facts.smu_backend == Backend::Count && !facts.atom);
  CHECK(facts.firmware.get(InfoFirmware::kMe, 0).version == 0x12 && facts.firmware.get(InfoFirmware::kSdma, 1).version == 0x16);
  CHECK(facts.firmware.get(InfoFirmware::kSmc, 0).version == 0 && facts.firmware.get(InfoFirmware::kMes, 0).version == 0x71);
  // Refusals: no GC facts, no table, units that do not match their mask, a discovery binary that is not one.
  InfoFactsInputs bad = in;
  bad.gc = nullptr;
  CHECK(build_info_facts(bad, &facts) == InfoFactsError::kBadConfig);
  bad = in;
  bad.table = nullptr;
  CHECK(build_info_facts(bad, &facts) == InfoFactsError::kBadConfig);
  GcStepFacts wrong = gc;
  wrong.constants.units.rb_count = 23;
  bad = in;
  bad.gc = &wrong;
  CHECK(build_info_facts(bad, &facts) == InfoFactsError::kDeviceState);
  const uint8_t junk[4] = {1, 2, 3, 4};
  bad = in;
  bad.discovery_binary = ConstByteView(junk, 4);
  CHECK(build_info_facts(bad, &facts) == InfoFactsError::kCacheInfo);
  CHECK(strcmp(info_facts_error_name(InfoFactsError::kCacheInfo), "discovery cache table") == 0);
}

// Four threads ask DEV_INFO, SENSOR, READ_MMR_REG and FW_VERSION while the main thread detaches and attaches again: every answer is
// either the attached one or the detached one, never a mix, and the GFXOFF calls stay paired.
void test_threads() {
  Fixture f;
  Host h;
  h.metrics = metrics_13_0_0(40);
  AmdNavi3xInfoDevice dev;
  CHECK(dev.attach(f.facts, h));
  std::atomic<bool> stop{false};
  std::vector<std::thread> threads;
  const uint32_t status = reg::gc_dword(gcr::GrbmStatus::kRegister);
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      File file;
      while (!stop.load()) {
        uint32_t v = 0;
        int r = 0;
        switch (t) {
          case 0:
            r = ask(dev, file, d::kAmdgpuInfoDevInfo, d::drm_amdgpu_info_device::kSize);
            CHECK((r == 0 && file.u32(0) == 0x744C) || r == AmdNavi3xInfoDevice::kEnodev);
            break;
          case 1:
            r = sensor(dev, file, d::kAmdgpuInfoSensorGfxMclk, &v);
            CHECK((r == 0 && v == 1249) || r == -2 || r == AmdNavi3xInfoDevice::kEnodev);
            break;
          case 2:
            r = ask(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {status, 1, 1u});
            CHECK(r == 0 || r == -14 || r == AmdNavi3xInfoDevice::kEnodev);
            break;
          default:
            r = ask(dev, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwGfxMe, 0, 0});
            CHECK(r == 0 && (file.u32(0) == 0x12 || file.u32(0) == 0));
            break;
        }
      }
    });
  }
  for (int i = 0; i < 300; ++i) {
    dev.detach();
    CHECK(dev.attach(f.facts, h));
  }
  stop = true;
  for (std::thread& t : threads) t.join();
  dev.detach();
  CHECK(h.gfxoff_calls % 2 == 0);
}

}  // namespace

int main() {
  test_firmware_table();
  test_pstates_and_sensors();
  test_common_state();
  test_detached();
  test_attached();
  test_build_facts();
  test_threads();
  if (g_failed) {
    printf("AmdNavi3xInfoDeviceTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdNavi3xInfoDeviceTest: all passed\n");
  return 0;
}
