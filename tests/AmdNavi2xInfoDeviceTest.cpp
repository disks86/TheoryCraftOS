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

// Host test of the GC 10.3 INFO device (docs/Hardware/AMD/Navi2x.md 17, AmdgpuCore.md 17.1): AmdNavi2xInfoDevice answering AmdgpuCore's
// amd_info_ioctl from the facts and a fake host. The READ_MMR_REG allow list at the discovered bases (SDMA1 only with a second
// instance, the cached GB_ADDR_CONFIG, the GFXOFF hold around the reads, a refused hold), FW_VERSION, GDS, HW_IP_INFO / COUNT, the
// sensors from a Sienna Cichlid metrics table of each layout (the 15 % deep-sleep rule, units, overflow, a refused transfer, an
// unknown layout, the APUs' missing pstate table), VDDGFX through the SVI register, VIDEO_CAPS, the absent queries, the attach
// refusals, and a detach that waits for answers in progress while other threads query.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xInfoDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRegisters.hpp"

using namespace hardware::amd_navi2x;
namespace core = hardware::amd_core;
namespace fw = hardware::amd_fw;
namespace d = hardware::amd_core::uapi::drm;
using hardware::amd_core::IpVersion;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr int kEinval = -22, kEnoent = -2, kEopnotsupp = -95;

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

// --- the Sienna Cichlid metrics table, built from the companion's field offsets

struct Metrics {
  std::vector<uint8_t> bytes;
  const char* prefix = "SmuMetrics_V2.";
  explicit Metrics(fw::MetricsLayout layout) {
    fw::SmuTableInfo info;
    if (!fw::swsmu_table(fw::swsmu::Backend::SiennaCichlid, fw::swsmu::Table::SmuMetrics, &info)) printf("no metrics table\n");
    bytes.assign(info.bytes, 0);
    prefix = layout == fw::MetricsLayout::SiennaV1 ? "SmuMetrics." : layout == fw::MetricsLayout::SiennaV2 ? "SmuMetrics_V2." : "SmuMetrics_V3.";
  }
  bool set(const char* field, int64_t value) {
    char path[96];
    snprintf(path, sizeof(path), "%s%s", prefix, field);
    fw::SmuField f;
    if (!fw::swsmu_table_field(fw::swsmu::Backend::SiennaCichlid, fw::swsmu::Table::SmuMetrics, StringView(path), &f)) return false;
    return fw::write_field(ByteView(bytes.data(), bytes.size()), f, value);
  }
};

// --- the host

class FakeHost final : public IInfoDeviceHost {
 public:
  Optional<uint64_t> timestamp() override { return clock; }
  uint32_t ready_rings(uint32_t hw_ip) override { return hw_ip < 10 ? rings[hw_ip] : 0; }
  core::AmdInfoMemory memory() override { return mem; }
  uint32_t vram_lost() override { return lost; }
  uint32_t read_register(uint32_t dword) override {
    reads.push_back(dword);
    reads_while_held += holds > releases;
    const auto it = regs.find(dword);
    return it == regs.end() ? 0 : it->second;
  }
  bool hold_gfxoff(bool hold) override {
    if (hold && !hold_ok) return false;
    (hold ? holds : releases)++;
    return true;
  }
  fw::SmuStatus read_metrics(ByteView out, uint32_t* bytes, fw::MetricsLayout* layout) override {
    ++metric_reads;
    if (metrics_status != fw::SmuStatus::Ok) return metrics_status;
    if (out.size() < table.size()) return fw::SmuStatus::InvalidArgument;
    for (uint64_t i = 0; i < table.size(); ++i) out[i] = table[i];
    *bytes = static_cast<uint32_t>(table.size());
    *layout = metrics_layout;
    return fw::SmuStatus::Ok;
  }
  Optional<uint32_t> svi_telemetry() override { return svi; }

  Optional<uint64_t> clock = uint64_t{0x123456789ull};
  uint32_t rings[10] = {1, 0xFF, 0xF, 0, 0, 0, 1, 3, 1, 0};
  core::AmdInfoMemory mem;
  uint32_t lost = 0;
  std::map<uint32_t, uint32_t> regs;
  std::vector<uint32_t> reads;
  int holds = 0, releases = 0, reads_while_held = 0;
  bool hold_ok = true;
  std::vector<uint8_t> table;
  fw::MetricsLayout metrics_layout = fw::MetricsLayout::SiennaV2;
  fw::SmuStatus metrics_status = fw::SmuStatus::Ok;
  int metric_reads = 0;
  Optional<uint32_t> svi;
};

class FakeFile final : public core::IAmdInfoFile {
 public:
  bool copy_to_user(uint64_t address, ConstByteView bytes) override {
    if (address != kAddress || bytes.size() > sizeof(out)) return false;
    memcpy(out, bytes.data(), bytes.size());
    copied = bytes.size();
    return true;
  }
  core::AmdInfoGpuvmFault gpuvm_fault() override { return {}; }
  bool in_partition() override { return false; }
  int partition_instances(core::InfoPartitionBlock, uint32_t* mask) override { *mask = 0; return kEinval; }

  static constexpr uint64_t kAddress = 0x7000'0000'1000ull;
  uint8_t out[512] = {};
  uint64_t copied = 0;
  uint32_t u32(uint32_t off = 0) const { uint32_t x; memcpy(&x, out + off, 4); return x; }
  uint64_t u64(uint32_t off = 0) const { uint64_t x; memcpy(&x, out + off, 8); return x; }
};

// One INFO call: drm_amdgpu_info (AmdgpuCore.Uapi.md): return_pointer, return_size, query, then the query's words.
int info(core::IAmdInfoDevice& dev, FakeFile& file, uint32_t query, uint32_t size, std::initializer_list<uint32_t> words = {}) {
  uint8_t args[32] = {};
  const uint64_t pointer = FakeFile::kAddress;
  memcpy(args, &pointer, 8);
  memcpy(args + 8, &size, 4);
  memcpy(args + 12, &query, 4);
  uint32_t off = 16;
  for (uint32_t w : words) {
    memcpy(args + off, &w, 4);
    off += 4;
  }
  memset(file.out, 0, sizeof(file.out));
  file.copied = 0;
  return core::amd_info_ioctl(ConstByteView(args, sizeof(args)), dev, file);
}

Navi2xIdentity identity(Chip chip, uint32_t sdma_instances) {
  Navi2xIdentity id;
  id.chip = chip;
  id.info = chip_info(chip);
  id.sdma_instances = sdma_instances;
  return id;
}

InfoDeviceFacts navi21_facts() {
  InfoDeviceFacts f;
  f.state.device_id = 0x73BF;
  f.state.family = 143;
  f.state.dpm_enabled = true;
  f.gfx = info_gfx_block(v(10, 3, 0), true);
  f.sdma = info_sdma_block(*chip_info(Chip::kNavi21), v(5, 2, 0), true);
  f.vcn = info_vcn_block(v(3, 0, 0), 2, true);
  f.jpeg = info_jpeg_block(Chip::kNavi21, v(3, 0, 0), 1, true);
  f.firmware.set_cp(CpFirmwareVersions{0x70, 0x80, 0x90, 0x2A});
  f.firmware.set_sdma(0x50, 0x3, 4);
  f.firmware.set(core::InfoFirmware::kSmc, 0x3A4900, 0);
  f.gb_addr_config = 0x00000444;
  if (!video_caps(v(3, 0, 0), false, &f.video)) printf("no VCN 3.0 lists\n");
  f.sensors = true;
  DpmClockTable gfx, uclk;
  gfx.valid = uclk.valid = true;
  gfx.count = 2; gfx.mhz[0] = 500; gfx.mhz[1] = 2575;
  uclk.count = 4; uclk.mhz[0] = 96; uclk.mhz[3] = 1000;
  f.pstates_known = info_pstate_clocks(v(11, 0, 7), gfx, uclk, &f.pstates);
  f.smu_backend = fw::swsmu::Backend::SiennaCichlid;
  return f;
}

uint32_t gc_word(const reg::Reg& r) { return GcBases{}.segment[r.segment] + r.index; }

void test_mmr_list() {
  InfoMmrList list;
  CHECK(list.build(identity(Chip::kNavi21, 4)));
  CHECK_EQ(list.count(), 19);
  CHECK(list.allowed(0x08010 / 4));                        // GRBM_STATUS at the default bases
  CHECK(list.allowed(gc_word(reg::gc::kGrbmStatusSe3)));
  CHECK(list.allowed(gc_word(reg::gc::kCpCpcStatus)));
  CHECK(list.allowed(0x04A14 / 4));                        // SDMA0_STATUS_REG
  uint32_t sdma1 = 0;
  CHECK(sdma_register_word(identity(Chip::kNavi21, 4), 1, reg::sdma::kSdma0StatusReg.index, &sdma1));
  CHECK(list.allowed(sdma1));
  CHECK_EQ(list.gb_addr_config_word(), 0x098F8 / 4);
  CHECK(!list.allowed(0x08008 / 4 + 1));                   // a neighbour of GRBM_STATUS2
  CHECK(!list.allowed(0));
  // Navi 24 has one SDMA instance: no SDMA1 entry.
  InfoMmrList one;
  CHECK(one.build(identity(Chip::kNavi24, 1)));
  CHECK_EQ(one.count(), 18);
  CHECK(!one.allowed(sdma1));
  // Moved bases (from the discovery table) move every entry.
  Navi2xIdentity moved = identity(Chip::kNavi21, 2);
  moved.gc_bases.segment[0] += 0x100;
  InfoMmrList m;
  CHECK(m.build(moved));
  CHECK(m.allowed(0x08010 / 4 + 0x100));
  CHECK(!m.allowed(0x08010 / 4));
  // No SDMA instance: refused, empty.
  InfoMmrList none;
  CHECK(!none.build(identity(Chip::kNavi21, 0)));
  CHECK_EQ(none.count(), 0);
}

void test_pstates() {
  DpmClockTable gfx, uclk;
  gfx.valid = uclk.valid = true;
  gfx.count = 2; gfx.mhz[0] = 500; gfx.mhz[1] = 2589;
  uclk.count = 1; uclk.mhz[0] = 875;
  InfoPstateClocks p;
  CHECK(info_pstate_clocks(v(11, 0, 11), gfx, uclk, &p));
  CHECK_EQ(p.gfx_standard, 1825); CHECK_EQ(p.uclk_standard, 1000); CHECK_EQ(p.gfx_peak, 2589); CHECK_EQ(p.uclk_peak, 875);
  CHECK(info_pstate_clocks(v(11, 0, 12), gfx, uclk, &p));
  CHECK_EQ(p.gfx_standard, 1950); CHECK_EQ(p.uclk_standard, 676);
  CHECK(info_pstate_clocks(v(11, 0, 13), gfx, uclk, &p));
  CHECK_EQ(p.gfx_standard, 2200); CHECK_EQ(p.uclk_standard, 1000);
  uclk.valid = false;   // UCLK DPM off: peak 0
  CHECK(info_pstate_clocks(v(11, 0, 7), gfx, uclk, &p));
  CHECK_EQ(p.uclk_peak, 0);
  // The APUs (11.5, 13.0.x) keep no pstate table: every clock 0, as the reference answers.
  for (IpVersion apu : {v(11, 5, 0), v(11, 5, 2), v(13, 0, 1), v(13, 0, 3), v(13, 0, 5), v(13, 0, 8)}) {
    p.gfx_standard = p.gfx_peak = p.uclk_standard = p.uclk_peak = 7;
    CHECK(info_pstate_clocks(apu, gfx, uclk, &p));
    CHECK_EQ(p.gfx_standard, 0); CHECK_EQ(p.gfx_peak, 0); CHECK_EQ(p.uclk_standard, 0); CHECK_EQ(p.uclk_peak, 0);
  }
  // Not a GC 10.3 MP1 version (Navi 1x's 11.0.0, 13.0.4 of GC 11): refused, `out` unchanged.
  p = InfoPstateClocks{};
  CHECK(!info_pstate_clocks(v(11, 0, 9), gfx, uclk, &p));
  CHECK(!info_pstate_clocks(v(11, 0, 0), gfx, uclk, &p));
  CHECK(!info_pstate_clocks(v(13, 0, 4), gfx, uclk, &p));
  CHECK_EQ(p.gfx_standard, 0);
}

void test_firmware_table() {
  InfoFirmwareTable t;
  t.set_cp(CpFirmwareVersions{0x70, 0x80, 0x90, 0x2A});
  t.set_sdma(0x50, 3, 2);
  CHECK_EQ(t.get(core::InfoFirmware::kMe, 0).version, 0x70);
  CHECK_EQ(t.get(core::InfoFirmware::kMe, 0).feature, 0x2A);
  CHECK_EQ(t.get(core::InfoFirmware::kMec2, 0).version, 0x90);   // one MEC image for both
  CHECK_EQ(t.get(core::InfoFirmware::kSdma, 1).version, 0x50);
  CHECK_EQ(t.get(core::InfoFirmware::kSdma, 1).feature, 3);
  CHECK_EQ(t.get(core::InfoFirmware::kSdma, 2).version, 0);       // no third instance
  CHECK_EQ(t.get(core::InfoFirmware::kMes, 0).version, 0);        // no MES on GC 10.3
  CHECK_EQ(t.get(static_cast<core::InfoFirmware>(200), 0).version, 0);
}

void test_detached() {
  AmdNavi2xInfoDevice dev;
  FakeFile file;
  CHECK(!dev.attached());
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoAccelWorking, 4), 0);
  CHECK_EQ(file.u32(), 0);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoTimestamp, 8), AmdNavi2xInfoDevice::kEnodev);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpGfx}), kEinval);   // GFX not present
  CHECK_EQ(dev.gpu_clock_counter(), 0);
  CHECK(!dev.dpm_enabled());
  uint32_t value = 0;
  CHECK_EQ(dev.read_sensor(core::InfoSensor::kGpuLoad, &value), kEinval);
}

void test_attach_refusals() {
  AmdNavi2xInfoDevice dev;
  FakeHost host;
  InfoDeviceFacts facts = navi21_facts();
  CHECK(dev.attach(identity(Chip::kNavi21, 0), facts, host) == InfoAttachStatus::kNoSdma);
  CHECK(!dev.attached());
  VideoCap many[kInfoMaxVideoCodecs + 1] = {};
  facts.video.decode = ArrayView<const VideoCap>(many, kInfoMaxVideoCodecs + 1);
  CHECK(dev.attach(identity(Chip::kNavi21, 4), facts, host) == InfoAttachStatus::kTooManyCodecs);
  CHECK(!dev.attached());
  facts = navi21_facts();
  CHECK(dev.attach(identity(Chip::kNavi21, 4), facts, host) == InfoAttachStatus::kOk);
  CHECK(dev.attach(identity(Chip::kNavi21, 4), facts, host) == InfoAttachStatus::kAlreadyAttached);
  dev.detach();
  CHECK(!dev.attached());
}

void test_queries() {
  AmdNavi2xInfoDevice dev;
  FakeHost host;
  host.mem.real_vram = 16ull << 30;
  host.mem.visible_vram = 256ull << 20;
  host.mem.vram_pinned = 64ull << 20;
  host.mem.gtt_size = 512ull << 20;
  host.lost = 2;
  const InfoDeviceFacts facts = navi21_facts();
  CHECK(dev.attach(identity(Chip::kNavi21, 4), facts, host) == InfoAttachStatus::kOk);
  FakeFile file;

  CHECK_EQ(info(dev, file, d::kAmdgpuInfoAccelWorking, 4), 0);
  CHECK_EQ(file.u32(), 1);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoTimestamp, 8), 0);
  CHECK_EQ(file.u64(), 0x123456789ull);
  host.clock = Optional<uint64_t>();
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoTimestamp, 8), 0);
  CHECK_EQ(file.u64(), 0);   // unreadable: 0
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoVramLostCounter, 4), 0);
  CHECK_EQ(file.u32(), 2);

  // HW_IP_COUNT: GFX 1, SDMA its instances, VCN 2, JPEG instances x rings; no UVD / VCE / VPE.
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpGfx}), 0);
  CHECK_EQ(file.u32(), 1);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpDma}), 0);
  CHECK_EQ(file.u32(), 4);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpVcnDec}), 0);
  CHECK_EQ(file.u32(), 2);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpVcnJpeg}), 0);
  CHECK_EQ(file.u32(), 1);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpUvd}), kEinval);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpVpe}), kEinval);

  // HW_IP_INFO of GFX: 10.3, discovery 10.3.0, the ready rings (1 graphics ring open to users of the one entity slot).
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoHwIpInfo, 40, {d::kAmdgpuHwIpGfx, 0}), 0);
  CHECK_EQ(file.u32(0), 10);
  CHECK_EQ(file.u32(4), 3);
  CHECK_EQ(file.u32(28), 0x000A0300);   // ip_discovery_version
  CHECK_EQ(file.u32(24), 1);            // available_rings
  CHECK_EQ(file.u32(16), 32);           // ib_start_alignment
  CHECK_EQ(file.u32(32), 0);            // no user-queue slots
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoHwIpInfo, 40, {d::kAmdgpuHwIpDma, 0}), 0);
  CHECK_EQ(file.u32(0), 5);
  CHECK_EQ(file.u32(4), 2);
  CHECK_EQ(file.u32(24), 3);            // two entity slots
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoHwIpInfo, 40, {d::kAmdgpuHwIpUvd, 0}), 0);
  CHECK_EQ(file.u32(0), 0);             // absent: zeros

  // FW_VERSION.
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwGfxMe, 0, 0}), 0);
  CHECK_EQ(file.u32(0), 0x70);
  CHECK_EQ(file.u32(4), 0x2A);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwGfxMec, 0, 1}), 0);
  CHECK_EQ(file.u32(0), 0x90);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwSdma, 0, 3}), 0);
  CHECK_EQ(file.u32(0), 0x50);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwSdma, 0, 4}), kEinval);   // past the instances
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwSmc, 0, 0}), 0);
  CHECK_EQ(file.u32(0), 0x3A4900);

  // GDS_CONFIG: 64 KiB, 64 GWS, 16 OA (compute partition fields).
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoGdsConfig, 32), 0);
  CHECK_EQ(file.u32(4), 0x10000);       // compute partition
  CHECK_EQ(file.u32(8), 0x10000);       // total
  CHECK_EQ(file.u32(16), 64);
  CHECK_EQ(file.u32(24), 16);
  CHECK_EQ(file.u32(0), 0);             // the GFX partition fields 0

  // VRAM_GTT from the host's memory.
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoVramGtt, 24), 0);
  CHECK_EQ(file.u64(0), (16ull << 30) - (64ull << 20) - core::kInfoVmReservedVram);
  CHECK_EQ(file.u64(16), 512ull << 20);

  // DEV_INFO from the facts' state.
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoDevInfo, 8), 0);
  CHECK_EQ(file.u32(0), 0x73BF);

  // Absent on this SoC: CRTC (no display yet), VCE clocks, UVD handles, RAS; no GFX shadow / SDMA CSA areas.
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoCrtcFromId, 4, {1}), kEinval);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoRasEnabledFeatures, 8), kEinval);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoUqFwAreas, 24, {d::kAmdgpuHwIpGfx}), kEopnotsupp);
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoUqFwAreas, 24, {d::kAmdgpuHwIpDma}), kEopnotsupp);

  // VIDEO_CAPS: the decode list of VCN 3.0 (AV1 on instance 0) in the UAPI form.
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoVideoCaps, 256, {d::kAmdgpuInfoVideoCapsDecode}), 0);
  const uint32_t av1 = d::kAmdgpuInfoVideoCapsCodecIdxAv1;
  CHECK_EQ(file.u32(av1 * 24), 1);   // valid
  CHECK(file.u32(av1 * 24 + 4) >= 4096);   // max_width
  dev.detach();
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoVideoCaps, 256, {d::kAmdgpuInfoVideoCapsDecode}), kEinval);
}

void test_read_mmr() {
  AmdNavi2xInfoDevice dev;
  FakeHost host;
  host.regs[0x08010 / 4] = 0xA0000000;
  host.regs[0x08008 / 4] = 0x00000F00;
  host.regs[0x098F8 / 4] = 0xDEAD;   // the cached value is answered, not the register
  CHECK(dev.attach(identity(Chip::kNavi21, 4), navi21_facts(), host) == InfoAttachStatus::kOk);
  FakeFile file;
  // GRBM_STATUS2, (GRBM_CNTL+3 not allowed is not in the run), GRBM_STATUS: two separate single reads, then one run of 1.
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {0x08010 / 4, 1, 0xFFFFFFFFu, 0}), 0);
  CHECK_EQ(file.u32(), 0xA0000000);
  CHECK_EQ(host.holds, 1);
  CHECK_EQ(host.releases, 1);
  CHECK_EQ(host.reads_while_held, 1);
  // A selected SE / SA reads the same register: no instance selection on this SoC, and no GRBM_GFX_INDEX write (only one read).
  host.reads.clear();
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {0x08008 / 4, 1, 0x00000101u, 0}), 0);
  CHECK_EQ(file.u32(), 0x00000F00);
  CHECK_EQ(host.reads.size(), 1);
  CHECK_EQ(host.reads[0], 0x08008 / 4);
  // GB_ADDR_CONFIG answers the value GC init read without a register read.
  host.reads.clear();
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {0x098F8 / 4, 1, 0xFFFFFFFFu, 0}), 0);
  CHECK_EQ(file.u32(), 0x444);
  CHECK(host.reads.empty());
  // A register outside the list (GRBM_STATUS + 1 is GRBM_STATUS_SE0 + ... no: GRBM_CNTL) is refused.
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {0x08000 / 4, 1, 0xFFFFFFFFu, 0}), -14);
  CHECK_EQ(host.holds, host.releases);
  // A refused GFXOFF hold: the reads still run (as the reference does when the vote cannot be changed), nothing is given back.
  host.hold_ok = false;
  const int releases = host.releases;
  CHECK_EQ(info(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {0x08010 / 4, 1, 0xFFFFFFFFu, 0}), 0);
  CHECK_EQ(host.releases, releases);
  dev.detach();
}

void test_sensors(fw::MetricsLayout layout) {
  AmdNavi2xInfoDevice dev;
  FakeHost host;
  Metrics m(layout);
  CHECK(m.set("AverageGfxActivity", 10));
  CHECK(m.set("AverageGfxclkFrequencyPostDs", 300));
  CHECK(m.set("AverageGfxclkFrequencyPreDs", 2400));
  CHECK(m.set("CurrClock[2]", 1000));
  CHECK(m.set("AverageSocketPower", 255));
  CHECK(m.set("TemperatureEdge", 54));
  host.table = m.bytes;
  host.metrics_layout = layout;
  host.svi = uint32_t{0x58u << 16};   // VID 0x58 in SVI0_PLANE0_VDDCOR (bits 24:16)
  CHECK(dev.attach(identity(Chip::kNavi21, 4), navi21_facts(), host) == InfoAttachStatus::kOk);
  FakeFile file;
  auto sensor = [&](uint32_t type) { return info(dev, file, d::kAmdgpuInfoSensor, 4, {type}); };
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), 0);
  CHECK_EQ(file.u32(), 300);                 // 10 % busy: after deep sleep (MHz)
  CHECK(m.set("AverageGfxActivity", 15));
  host.table = m.bytes;
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), 0);
  CHECK_EQ(file.u32(), 300);                 // 15 % is still "not busy"
  CHECK(m.set("AverageGfxActivity", 16));
  host.table = m.bytes;
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), 0);
  CHECK_EQ(file.u32(), 2400);
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuLoad), 0);
  CHECK_EQ(file.u32(), 16);
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxMclk), 0);
  CHECK_EQ(file.u32(), 1000);
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuTemp), 0);
  CHECK_EQ(file.u32(), 54000);
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuAvgPower), 0);
  CHECK_EQ(file.u32(), 255);                 // watts (the INFO answer divides the milliwatts)
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorVddgfx), 0);
  CHECK_EQ(file.u32(), (6200u - 25u * 0x58u) / 4u);
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorStablePstateGfxSclk), 0);
  CHECK_EQ(file.u32(), 1825);
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorStablePstateGfxMclk), 0);
  CHECK_EQ(file.u32(), 1000);
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorPeakPstateGfxSclk), 0);
  CHECK_EQ(file.u32(), 2575);
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorPeakPstateGfxMclk), 0);
  CHECK_EQ(file.u32(), 1000);
  // Not reported on these chips.
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorVddnb), kEinval);
  // GPU_INPUT_POWER falls back to the average power in the INFO query (AmdgpuCore), which this chip reports.
  // A refused metrics transfer, a missing SVI register.
  host.metrics_status = fw::SmuStatus::Failed;
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuLoad), kEinval);
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorPeakPstateGfxSclk), 0);   // no metrics needed
  host.metrics_status = fw::SmuStatus::Ok;
  host.svi = Optional<uint32_t>();
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorVddgfx), kEinval);
  // A table shorter than the fields: refused.
  host.table.resize(8);
  CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuLoad), kEinval);
  dev.detach();
}

// --- the APU metrics tables (Van Gogh legacy and current, Yellow Carp class, 13.0.5), built from the companions' field offsets

struct ApuMetrics {
  std::vector<uint8_t> bytes;
  fw::swsmu::Backend backend;
  bool legacy;
  ApuMetrics(fw::swsmu::Backend b, bool legacy_table) : backend(b), legacy(legacy_table) {
    uint32_t n = 0;
    if (legacy) {
      if (!fw::swsmu_layout_bytes("smu11_driver_if_vangogh.h", "SmuMetrics_legacy_t", &n)) printf("no legacy layout\n");
    } else {
      fw::SmuTableInfo info;
      if (!fw::swsmu_table(b, fw::swsmu::Table::SmuMetrics, &info)) printf("no metrics table\n");
      n = info.bytes;
    }
    bytes.assign(n, 0);
  }
  bool set(const char* path, int64_t value) {
    fw::SmuField f;
    const bool found = legacy ? fw::swsmu_layout_field("smu11_driver_if_vangogh.h", "SmuMetrics_legacy_t", StringView(path), &f)
                              : fw::swsmu_table_field(backend, fw::swsmu::Table::SmuMetrics, StringView(path), &f);
    return found && fw::write_field(ByteView(bytes.data(), bytes.size()), f, value);
  }
};

struct ApuCase {
  const char* name;
  fw::swsmu::Backend backend;
  fw::MetricsLayout layout;
  bool legacy;
  uint32_t expected_bytes;
};

void test_apu_sensors() {
  const ApuCase cases[] = {
      {"vangogh-legacy", fw::swsmu::Backend::Vangogh, fw::MetricsLayout::VangoghLegacy, true, 0x64},
      {"vangogh", fw::swsmu::Backend::Vangogh, fw::MetricsLayout::Vangogh, false, 0xA8},
      {"yellow-carp", fw::swsmu::Backend::YellowCarp, fw::MetricsLayout::Single, false, 0x74},
      {"13.0.5", fw::swsmu::Backend::Smu13_0_5, fw::MetricsLayout::Single, false, 0x24},
  };
  for (const ApuCase& c : cases) {
    printf("  APU sensors: %s\n", c.name);
    ApuMetrics m(c.backend, c.legacy);
    CHECK_EQ(m.bytes.size(), c.expected_bytes);
    const bool vangogh = c.backend == fw::swsmu::Backend::Vangogh;
    const char* p = c.layout == fw::MetricsLayout::Vangogh ? "Current." : "";
    char path[64];
    auto set = [&](const char* field, int64_t value) {
      snprintf(path, sizeof(path), "%s%s", p, field);
      CHECK(m.set(path, value));
    };
    set("GfxclkFrequency", 1600);
    set("MemclkFrequency", 2750);
    set("GfxTemperature", 5467);               // 54.67 degrees: cut to 54
    // Activity: hundredths of a percent, except Van Gogh's current table (whole percent).
    set("GfxActivity", c.layout == fw::MetricsLayout::Vangogh ? 37 : 3799);
    set("CurrentSocketPower", 14250);          // mW
    if (c.layout == fw::MetricsLayout::Vangogh) CHECK(m.set("Average.CurrentSocketPower", 12500));
    set(vangogh ? "Voltage[2]" : "Voltage[0]", 1125);   // VDDGFX, mV
    set("Voltage[1]", 862);                    // VDDNB (VDDSOC), mV
    // A decoy in the other voltage slots, so a wrong index shows.
    if (vangogh) set("Voltage[0]", 9999);

    AmdNavi2xInfoDevice dev;
    FakeHost host;
    host.table = m.bytes;
    host.metrics_layout = c.layout;
    host.svi = uint32_t{0x58u << 16};         // present, but the APUs read VDDGFX from the metrics
    InfoDeviceFacts facts = navi21_facts();
    facts.smu_backend = c.backend;
    CHECK(info_pstate_clocks(c.backend == fw::swsmu::Backend::Vangogh ? v(11, 5, 0) : c.backend == fw::swsmu::Backend::Smu13_0_5
                                 ? v(13, 0, 5) : v(13, 0, 3), DpmClockTable{}, DpmClockTable{}, &facts.pstates));
    facts.pstates_known = true;                // all zeros: the APUs keep no pstate table
    CHECK(dev.attach(identity(Chip::kVanGogh, 1), facts, host) == InfoAttachStatus::kOk);
    FakeFile file;
    auto sensor = [&](uint32_t type) { return info(dev, file, d::kAmdgpuInfoSensor, 4, {type}); };
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), 0);
    CHECK_EQ(file.u32(), 1600);                // MHz (the device answers 10 kHz, the query divides)
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxMclk), 0);
    CHECK_EQ(file.u32(), 2750);
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuTemp), 0);
    CHECK_EQ(file.u32(), 54000);
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuLoad), 0);
    CHECK_EQ(file.u32(), 37);
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorVddgfx), 0);
    CHECK_EQ(file.u32(), 1125);
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorVddnb), 0);
    CHECK_EQ(file.u32(), 862);
    uint32_t value = 0;
    if (c.layout == fw::MetricsLayout::VangoghLegacy) {
      // Average power is the one socket-power reading; no input power.
      CHECK_EQ(dev.read_sensor(core::InfoSensor::kGpuAvgPower, &value), 0);
      CHECK_EQ(value, 14250);
      CHECK_EQ(dev.read_sensor(core::InfoSensor::kGpuInputPower, &value), kEinval);
      CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuInputPower), kEinval);
    } else if (c.layout == fw::MetricsLayout::Vangogh) {
      CHECK_EQ(dev.read_sensor(core::InfoSensor::kGpuAvgPower, &value), 0);
      CHECK_EQ(value, 12500);                  // the Average half
      CHECK_EQ(dev.read_sensor(core::InfoSensor::kGpuInputPower, &value), 0);
      CHECK_EQ(value, 14250);                  // the Current half
    } else {
      // No average power: the INFO query falls back to the input power.
      CHECK_EQ(dev.read_sensor(core::InfoSensor::kGpuAvgPower, &value), kEinval);
      CHECK_EQ(dev.read_sensor(core::InfoSensor::kGpuInputPower, &value), 0);
      CHECK_EQ(value, 14250);
      CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuAvgPower), 0);
      CHECK_EQ(file.u32(), 14);                // watts
    }
    if (c.layout != fw::MetricsLayout::VangoghLegacy) {
      CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuInputPower), 0);
      CHECK_EQ(file.u32(), 14);
    }
    // No pstate table on the APUs: 0, without a metrics read.
    const int reads = host.metric_reads;
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorStablePstateGfxSclk), 0);
    CHECK_EQ(file.u32(), 0);
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorPeakPstateGfxMclk), 0);
    CHECK_EQ(file.u32(), 0);
    CHECK_EQ(host.metric_reads, reads);
    // Hundredths below one degree read 0; the largest 16-bit value converts without overflow.
    set("GfxTemperature", 99);
    host.table = m.bytes;
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuTemp), 0);
    CHECK_EQ(file.u32(), 0);
    set("GfxTemperature", 0xFFFF);
    host.table = m.bytes;
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuTemp), 0);
    CHECK_EQ(file.u32(), 655000);
    // A refused transfer and a truncated copy are refused, the latter at every field past its end.
    host.metrics_status = fw::SmuStatus::Failed;
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorVddgfx), kEinval);
    host.metrics_status = fw::SmuStatus::Ok;
    host.table.resize(4);                      // GfxclkFrequency (offset 0) still inside, the rest not
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), 0);
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorGpuLoad), kEinval);
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorVddnb), kEinval);
    host.table.clear();
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), kEinval);
    // The same chip reporting another layout (a firmware change across a reset): the reader follows it.
    if (vangogh) {
      ApuMetrics other(c.backend, !c.legacy);
      const bool now_current = c.legacy;
      CHECK(other.set(now_current ? "Current.GfxclkFrequency" : "GfxclkFrequency", 800));
      host.table = other.bytes;
      host.metrics_layout = now_current ? fw::MetricsLayout::Vangogh : fw::MetricsLayout::VangoghLegacy;
      CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), 0);
      CHECK_EQ(file.u32(), 800);
    }
    // A layout the back end does not write: refused.
    host.table = m.bytes;
    host.metrics_layout = fw::MetricsLayout::SiennaV2;
    CHECK_EQ(sensor(d::kAmdgpuInfoSensorGfxSclk), kEinval);
    dev.detach();
  }

  // Bit flips in the activity and the clock: whatever the bytes, a reading is a bounded conversion or a refusal, never a wrap.
  {
    InfoSensorReader r;
    CHECK(r.init(fw::swsmu::Backend::YellowCarp, fw::MetricsLayout::Single));
    CHECK(r.reports(core::InfoSensor::kVddgfx) && r.reports(core::InfoSensor::kGpuInputPower));
    CHECK(!r.reports(core::InfoSensor::kGpuAvgPower));
    CHECK(!r.reports(core::InfoSensor::kStablePstateSclk));
    ApuMetrics m(fw::swsmu::Backend::YellowCarp, false);
    InfoPstateClocks pstates;
    for (uint32_t bit = 0; bit < m.bytes.size() * 8; ++bit) {
      std::vector<uint8_t> flipped = m.bytes;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      uint32_t value = 0;
      CHECK_EQ(r.read(ConstByteView(flipped.data(), flipped.size()), core::InfoSensor::kGfxSclk, pstates, &value), 0);
      CHECK(value <= 0xFFFFu * 100u);
      CHECK_EQ(r.read(ConstByteView(flipped.data(), flipped.size()), core::InfoSensor::kGpuLoad, pstates, &value), 0);
      CHECK(value <= 0xFFFFu / 100u);
    }
    // Sienna Cichlid reads VDDGFX from the SVI register; the APUs do not.
    CHECK(InfoSensorReader::vddgfx_from_svi(fw::swsmu::Backend::SiennaCichlid));
    CHECK(!InfoSensorReader::vddgfx_from_svi(fw::swsmu::Backend::Vangogh));
    InfoSensorReader sienna;
    CHECK(sienna.init(fw::swsmu::Backend::SiennaCichlid, fw::MetricsLayout::SiennaV3));
    CHECK(!sienna.reports(core::InfoSensor::kVddgfx) && !sienna.reports(core::InfoSensor::kVddnb));
    CHECK(!sienna.reports(core::InfoSensor::kGpuInputPower) && sienna.reports(core::InfoSensor::kGpuAvgPower));
  }
}

void test_sensor_refusals() {
  FakeFile file;
  // A layout the back end does not write (Van Gogh's on Sienna Cichlid): the metric sensors are refused, and without a pstate table so
  // are the pstate ones.
  {
    AmdNavi2xInfoDevice dev;
    FakeHost host;
    host.table.assign(256, 0);
    host.metrics_layout = fw::MetricsLayout::Vangogh;
    InfoDeviceFacts facts = navi21_facts();
    facts.pstates_known = false;
    CHECK(dev.attach(identity(Chip::kVanGogh, 1), facts, host) == InfoAttachStatus::kOk);
    CHECK_EQ(info(dev, file, d::kAmdgpuInfoSensor, 4, {d::kAmdgpuInfoSensorGpuLoad}), kEinval);
    CHECK_EQ(info(dev, file, d::kAmdgpuInfoSensor, 4, {d::kAmdgpuInfoSensorStablePstateGfxSclk}), kEinval);
    dev.detach();
  }
  // DPM off: ENOENT from the query before any read.
  {
    AmdNavi2xInfoDevice dev;
    FakeHost host;
    InfoDeviceFacts facts = navi21_facts();
    facts.state.dpm_enabled = false;
    facts.sensors = false;
    CHECK(dev.attach(identity(Chip::kNavi21, 4), facts, host) == InfoAttachStatus::kOk);
    CHECK_EQ(info(dev, file, d::kAmdgpuInfoSensor, 4, {d::kAmdgpuInfoSensorGpuLoad}), kEnoent);
    CHECK_EQ(host.metric_reads, 0);
    uint32_t value = 0;
    CHECK_EQ(dev.read_sensor(core::InfoSensor::kGpuLoad, &value), kEinval);
    dev.detach();
  }
  // Overflow of the unit conversion: refused rather than wrapped.
  {
    InfoSensorReader r;
    CHECK(r.init(fw::swsmu::Backend::SiennaCichlid, fw::MetricsLayout::SiennaV1));
    InfoPstateClocks p;
    p.gfx_peak = 0xFFFFFFFFu;
    uint32_t value = 0;
    CHECK_EQ(r.read(ConstByteView(), core::InfoSensor::kPeakPstateSclk, p, &value), kEinval);
    InfoSensorReader none;
    CHECK(!none.init(fw::swsmu::Backend::SiennaCichlid, fw::MetricsLayout::Navi10));
    CHECK(!none.ready());
    CHECK_EQ(none.read(ConstByteView(), core::InfoSensor::kGpuLoad, p, &value), kEinval);
    // Pairs GC 10.3 does not have: a Van Gogh layout under Yellow Carp, Single under Van Gogh, a Navi 1x back end, no back end.
    CHECK(!none.init(fw::swsmu::Backend::YellowCarp, fw::MetricsLayout::Vangogh));
    CHECK(!none.init(fw::swsmu::Backend::Vangogh, fw::MetricsLayout::Single));
    CHECK(!none.init(fw::swsmu::Backend::Navi10, fw::MetricsLayout::Navi10));
    CHECK(!none.init(fw::swsmu::Backend::Count, fw::MetricsLayout::Single));
    CHECK(!none.ready());
    CHECK(!none.reports(core::InfoSensor::kGpuLoad));
  }
}

// Queries from three threads while the device detaches and attaches again: every answer is either the attached one or the detached
// one, and detach() never returns while an answer between runtime_resume() and runtime_put() is in progress.
void test_threads() {
  AmdNavi2xInfoDevice dev;
  FakeHost host;
  host.regs[0x08010 / 4] = 0x12345678;
  const Navi2xIdentity id = identity(Chip::kNavi21, 4);
  const InfoDeviceFacts facts = navi21_facts();
  CHECK(dev.attach(id, facts, host) == InfoAttachStatus::kOk);
  std::atomic<bool> stop{false};
  std::atomic<int> bad{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 3; ++t) {
    threads.emplace_back([&] {
      FakeFile file;
      while (!stop.load()) {
        const int r = info(dev, file, d::kAmdgpuInfoReadMmrReg, 4, {0x08010 / 4, 1, 0xFFFFFFFFu, 0});
        if (r == 0 && file.u32() != 0x12345678) ++bad;
        if (r != 0 && r != AmdNavi2xInfoDevice::kEnodev && r != -14) ++bad;
        const int c = info(dev, file, d::kAmdgpuInfoHwIpCount, 4, {d::kAmdgpuHwIpDma});
        if (c == 0 && file.u32() != 4) ++bad;
      }
    });
  }
  for (int i = 0; i < 200; ++i) {
    dev.detach();
    if (dev.attach(id, facts, host) != InfoAttachStatus::kOk) ++bad;
  }
  stop = true;
  for (std::thread& t : threads) t.join();
  CHECK_EQ(bad.load(), 0);
  dev.detach();
  CHECK_EQ(host.holds, host.releases);
}

// build_info_facts: the facts the engines attach, from the identity, the discovery GC record and the measured topology.
void test_build_facts() {
  Navi2xIdentity id = identity(Chip::kNavi21, 4);
  id.gc = v(10, 3, 0);
  id.sdma = v(5, 2, 0);
  id.vcn = v(3, 0, 0);
  id.mp1 = v(11, 0, 7);
  id.vcn_instances = 2;
  id.vcn_present_mask = 3;
  core::GcInfo gc;
  gc.num_se = 4; gc.num_sa_per_se = 2; gc.num_rb_per_se = 4; gc.max_cu_per_sa = 10; gc.num_gl2c = 16; gc.wave_size = 32;
  GfxTopology t;
  t.gb_addr_config = 0x00000444;
  t.shader_engines = 4;
  t.arrays_per_se = 2;
  t.rb_per_se = 4;
  t.active_sa_mask = 0xFF;
  t.active_rb_mask = 0xFFFF;
  for (uint32_t i = 0; i < kMaxArrays; ++i) t.active_wgp[i] = 0x1F;
  DpmClockTable gfx, uclk;
  gfx.valid = uclk.valid = true;
  gfx.count = 2; gfx.mhz[0] = 500; gfx.mhz[1] = 2250;
  uclk.count = 4; uclk.mhz[0] = 96; uclk.mhz[3] = 1000;
  InfoFactsInput in;
  in.id = &id;
  in.gc = &gc;
  in.topology = &t;
  in.device_id = 0x73BF;
  in.pci_revision = 0xC1;
  in.strap_revision = 1;
  in.gfx_ready = in.sdma_ready = in.vcn_ready = true;
  in.cp = CpFirmwareVersions{0x70, 0x80, 0x90, 0x2A};
  in.sdma_firmware = 0x50;
  in.smc_version = 0x3A4900;
  in.vcn_firmware = 0x0310C000;
  in.gfx_dpm = &gfx;
  in.uclk_dpm = &uclk;
  in.pcie_gen_mask = 0x000F000F;   // gen 4 on both sides (AmdNavi2xPcieLinkTest has the walk)
  in.pcie_mlw_mask = 0x003F003F;   // x16
  InfoDeviceFacts f;
  CHECK(build_info_facts(in, &f) == InfoStatus::kOk);
  CHECK_EQ(f.state.pcie_gen_mask, 0x000F000F);
  CHECK_EQ(f.state.pcie_mlw_mask, 0x003F003F);
  CHECK_EQ(core::info_pcie_gen(f.state.pcie_gen_mask), 4);
  CHECK_EQ(core::info_pcie_lanes(f.state.pcie_mlw_mask), 16);
  CHECK_EQ(f.state.device_id, 0x73BF);
  CHECK_EQ(f.state.pci_rev, 0xC1);
  CHECK_EQ(f.state.family, 143);
  CHECK_EQ(f.state.cu_active_number, 80);
  CHECK_EQ(f.state.va_bits, 48);
  CHECK_EQ(f.state.max_pfn, 1ull << 36);
  CHECK_EQ(f.state.fragment_size, 9);
  CHECK(f.state.dpm_enabled);
  CHECK_EQ(f.state.dpm_sclk_min, 50000);
  CHECK_EQ(f.state.dpm_sclk_max, 225000);
  CHECK_EQ(f.state.dpm_mclk_max, 100000);
  CHECK(f.gfx.valid && f.sdma.valid && f.vcn.valid && f.jpeg.valid);
  CHECK_EQ(f.sdma.instances, 4);
  CHECK_EQ(f.vcn.instances, 2);
  CHECK_EQ(f.jpeg.instances, 1);
  CHECK_EQ(f.jpeg.major, 3);
  CHECK_EQ(f.gb_addr_config, 0x444);
  CHECK(f.video.decode.size() > 0);
  CHECK(f.sensors && f.pstates_known);
  CHECK(f.smu_backend == fw::swsmu::Backend::SiennaCichlid);
  CHECK_EQ(f.pstates.gfx_standard, 1825);
  CHECK_EQ(f.pstates.gfx_peak, 2250);
  CHECK_EQ(f.firmware.get(core::InfoFirmware::kVcn, 0).version, 0x0310C000);
  CHECK_EQ(f.firmware.get(core::InfoFirmware::kSdma, 3).version, 0x50);
  CHECK_EQ(f.firmware.get(core::InfoFirmware::kSmc, 0).version, 0x3A4900);
  CHECK(f.vbios.empty() && f.atom == nullptr);
  bool has_av1 = false;
  for (const VideoCap& c : f.video.decode) has_av1 |= c.codec == VideoCodec::kAv1;
  CHECK(has_av1);
  // No file versions passed: the PSP's images answer zeros.
  CHECK_EQ(f.firmware.get(core::InfoFirmware::kRlc, 0).version, 0);
  CHECK_EQ(f.firmware.get(core::InfoFirmware::kSos, 0).version, 0);

  // The file versions of the PSP's software init: every entry they give, the SDMA feature on every instance, SMC kept from the
  // running PMFW, MEC2 as the file says.
  {
    PspFileVersions files;
    files.set(core::InfoFirmware::kRlc, 0x80, 0x2A);
    files.set(core::InfoFirmware::kRlcSrlc, 0x100, 0x10);
    files.set(core::InfoFirmware::kRlcp, 0x300, 0x30);
    files.set(core::InfoFirmware::kSos, 0x00210001, 0x00210001);
    files.set(core::InfoFirmware::kAsd, 0x00300001, 0x00300001);
    files.set(core::InfoFirmware::kTaRap, 0x00300006, 0x00300006);
    files.set(core::InfoFirmware::kDmcub, 0x01020300, 0);
    files.set(core::InfoFirmware::kPfp, 0x80, 0x22);
    files.set(core::InfoFirmware::kMec2, 0x90, 0x23);
    files.set(core::InfoFirmware::kSdma, 0x50, 0x46);
    files.set(core::InfoFirmware::kSmc, 0x00112233, 7);   // the file's version: not the one reported
    in.files = &files;
    CHECK(build_info_facts(in, &f) == InfoStatus::kOk);
    const auto is = [&](core::InfoFirmware which, uint32_t index, uint32_t version, uint32_t feature) {
      const core::AmdInfoFirmware e = f.firmware.get(which, index);
      return e.version == version && e.feature == feature;
    };
    CHECK(is(core::InfoFirmware::kRlc, 0, 0x80, 0x2A));
    CHECK(is(core::InfoFirmware::kRlcSrlc, 0, 0x100, 0x10));
    CHECK(is(core::InfoFirmware::kRlcp, 0, 0x300, 0x30));
    CHECK(is(core::InfoFirmware::kSos, 0, 0x00210001, 0x00210001));
    CHECK(is(core::InfoFirmware::kAsd, 0, 0x00300001, 0x00300001));
    CHECK(is(core::InfoFirmware::kTaRap, 0, 0x00300006, 0x00300006));
    CHECK(is(core::InfoFirmware::kDmcub, 0, 0x01020300, 0));
    CHECK(is(core::InfoFirmware::kPfp, 0, 0x80, 0x22));
    CHECK(is(core::InfoFirmware::kMec2, 0, 0x90, 0x23));
    CHECK(is(core::InfoFirmware::kMe, 0, 0x70, 0x2A));    // not in the files: from the CP versions
    CHECK(is(core::InfoFirmware::kSdma, 0, 0x50, 0x46) && is(core::InfoFirmware::kSdma, 3, 0x50, 0x46));
    CHECK(is(core::InfoFirmware::kSdma, 4, 0, 0));        // no fifth instance
    CHECK(is(core::InfoFirmware::kSmc, 0, 0x3A4900, 0));  // GetSmuVersion, not the file
    CHECK(is(core::InfoFirmware::kTaXgmi, 0, 0, 0) && is(core::InfoFirmware::kToc, 0, 0, 0));
    in.files = nullptr;
  }

  // VCN instance 0 harvested: no AV1, no JPEG; the remaining instance still decodes.
  id.vcn_instances = 1;
  id.vcn_harvest_mask = 1;
  id.vcn_present_mask = 2;
  CHECK(build_info_facts(in, &f) == InfoStatus::kOk);
  CHECK_EQ(f.vcn.instances, 1);
  CHECK(!f.jpeg.present);
  has_av1 = false;
  for (const VideoCap& c : f.video.decode) has_av1 |= c.codec == VideoCodec::kAv1;
  CHECK(!has_av1);

  // Without DPM: no sensors, no DPM range; the boot clocks of firmware_info.
  hardware::amd_atom::AtomFirmwareInfo fi;
  fi.boot_values_present = true;
  fi.boot_sclk_10khz = 150000;
  fi.boot_mclk_10khz = 87500;
  in.gfx_dpm = in.uclk_dpm = nullptr;
  in.firmware_info = &fi;
  CHECK(build_info_facts(in, &f) == InfoStatus::kOk);
  CHECK(!f.state.dpm_enabled && !f.sensors && !f.pstates_known);
  CHECK_EQ(f.state.default_sclk, 150000);
  CHECK_EQ(f.state.default_mclk, 87500);
  CHECK_EQ(f.state.dpm_sclk_max, 0);

  // A chip without VCN: no lists, the VIDEO_CAPS query then has no table.
  id.vcn = IpVersion{};
  id.vcn_instances = 0;
  id.vcn_present_mask = 0;
  CHECK(build_info_facts(in, &f) == InfoStatus::kOk);
  CHECK(!f.vcn.present);
  CHECK(f.video.decode.empty());

  // Refusals leave `out` alone.
  InfoDeviceFacts untouched;
  untouched.gb_addr_config = 0x1234;
  InfoFactsInput bad = in;
  bad.topology = nullptr;
  CHECK(build_info_facts(bad, &untouched) == InfoStatus::kBadInput);
  bad = in;
  bad.gc = nullptr;
  CHECK(build_info_facts(bad, &untouched) == InfoStatus::kBadInput);
  GfxTopology empty;
  bad = in;
  bad.topology = &empty;
  CHECK(build_info_facts(bad, &untouched) == InfoStatus::kBadTopology);
  core::GcInfo zero;
  bad = in;
  bad.gc = &zero;
  CHECK(build_info_facts(bad, &untouched) == InfoStatus::kBadInput);
  CHECK_EQ(untouched.gb_addr_config, 0x1234);

  // The memory types of AtomBios.md 9.2.
  CHECK_EQ(info_vram_type(hardware::amd_atom::AtomMemoryKind::Gddr6), d::kAmdgpuVramTypeGddr6);
  CHECK_EQ(info_vram_type(hardware::amd_atom::AtomMemoryKind::Lpddr5), d::kAmdgpuVramTypeLpddr5);
  CHECK_EQ(info_vram_type(hardware::amd_atom::AtomMemoryKind::Ddr5), d::kAmdgpuVramTypeDdr5);
  CHECK_EQ(info_vram_type(hardware::amd_atom::AtomMemoryKind::Unknown), d::kAmdgpuVramTypeUnknown);
}

}  // namespace

int main() {
  test_build_facts();
  test_mmr_list();
  test_pstates();
  test_firmware_table();
  test_detached();
  test_attach_refusals();
  test_queries();
  test_read_mmr();
  test_sensors(fw::MetricsLayout::SiennaV1);
  test_sensors(fw::MetricsLayout::SiennaV2);
  test_sensors(fw::MetricsLayout::SiennaV3);
  test_apu_sensors();
  test_sensor_refusals();
  test_threads();
  if (g_failed) {
    printf("AmdNavi2xInfoDeviceTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xInfoDeviceTest: all passed\n");
  return 0;
}
