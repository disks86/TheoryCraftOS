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

// Host test of the render node's INFO ioctl (AmdgpuCore.md 17.1, AmdCoreInfo.hpp): the common rules (zero size or pointer, the copy cut
// to return_size, EFAULT, unknown queries), every query against a device model with known values (HW_IP_INFO per IP type with its
// alignments, ring masks and the absent-block zeros, HW_IP_COUNT with and without a compute partition, every firmware type and index
// rule with the MES version word, the memory queries with pinned memory and the reserved VRAM, READ_MMR_REG through the allow list
// with the reset domain and GFXOFF bracket, DEV_INFO's derived fields (clocks, flags, the VA layout of 48 and 57 bits and old VCE
// firmware, PCI Express generation and lanes), the VCE clock table, VBIOS size/image/info, UVD handles, every sensor with its unit and
// the average-power fallback, RAS, video caps, MAX_IBS, GPUVM_FAULT, UQ_FW_AREAS), runtime PM errors, and every bit of a request
// flipped.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <random>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"

using namespace hardware::amd_core;
using namespace hardware::amd_core::info_err;
namespace d = hardware::amd_core::uapi::drm;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kOut = 0x10000;
constexpr uint64_t kBad = 0xBAD000;

struct Mmr final : IReadMmrSource {
  bool read(uint32_t se, uint32_t sh, uint32_t offset, uint32_t* value) override {
    last_se = se;
    last_sh = sh;
    if (offset < 0x100 || offset >= 0x110) return false;   // the allow list
    *value = 0xA0000000u | offset;
    return true;
  }
  uint32_t last_se = 0, last_sh = 0;
};

struct Device final : IAmdInfoDevice {
  bool accel = true;
  AmdInfoBlock blocks[kInfoBlocks];
  uint32_t rings[d::kAmdgpuHwIpNum] = {1, 8, 2, 1, 1, 2, 3, 1, 8, 1};
  uint32_t slots[d::kAmdgpuHwIpNum] = {2, 8, 4, 0, 0, 0, 0, 0, 0, 0};
  bool pre_vega = false, pre_polaris = false;
  int resume_error = 0;
  int resumes = 0, puts = 0;
  int mmr_open = 0, mmr_brackets = 0;
  Mmr regs;
  AmdInfoMemory mem;
  AmdInfoCounters counts;
  AmdInfoDeviceState state;
  Optional<AmdInfoGfxShadow> shadow_any, shadow_required;
  Optional<AmdInfoSdmaCsa> csa;
  std::vector<uint8_t> bios;
  bool atom = true;
  bool dpm = true;
  std::map<InfoSensor, uint32_t> sensors;
  Optional<uint64_t> ras;
  std::vector<AmdInfoVideoCodec> decode, encode;
  bool has_codecs = true;

  Device() {
    for (uint32_t i = 0; i < kInfoBlocks; ++i) {
      blocks[i].present = blocks[i].valid = true;
      blocks[i].major = 10 + i;
      blocks[i].minor = i;
      blocks[i].discovery = (11u << 16) | (i << 8) | 1;
      blocks[i].instances = 2;
      blocks[i].rings_per_instance = 4;
    }
    mem.real_vram = 1ull << 30;
    mem.visible_vram = 256ull << 20;
    mem.vram_pinned = 16ull << 20;
    mem.visible_pinned = 8ull << 20;
    mem.gtt_size = 2ull << 30;
    mem.gart_pinned = 4ull << 20;
    mem.vram_usage = 100;
    mem.visible_vram_usage = 50;
    mem.gtt_usage = 70;
    counts = {11, 22, 33, 4};
    AmdInfoGfxShadow s{0x1000, 0x100, 0x2000, 0x200, 0x800, 0x80};
    shadow_any = s;
    shadow_required = s;
    csa = AmdInfoSdmaCsa{0x3000, 0x40};
    for (int i = 0; i < 300; ++i) bios.push_back(static_cast<uint8_t>(i));
    sensors[InfoSensor::kGfxSclk] = 180000;
    sensors[InfoSensor::kGfxMclk] = 96000;
    sensors[InfoSensor::kGpuTemp] = 45500;
    sensors[InfoSensor::kGpuLoad] = 37;
    sensors[InfoSensor::kGpuAvgPower] = 123456;
    sensors[InfoSensor::kGpuInputPower] = 150999;
    sensors[InfoSensor::kVddnb] = 900;
    sensors[InfoSensor::kVddgfx] = 1050;
    sensors[InfoSensor::kStablePstateSclk] = 110000;
    sensors[InfoSensor::kStablePstateMclk] = 50000;
    sensors[InfoSensor::kPeakPstateSclk] = 250000;
    sensors[InfoSensor::kPeakPstateMclk] = 125000;
    ras = 0x0000000F00000123ull;
    decode.push_back({d::kAmdgpuInfoVideoCapsCodecIdxHevc, 8192, 4352, 8192 * 4352, 186});
    decode.push_back({d::kAmdgpuInfoVideoCapsCodecIdxAv1, 8192, 4352, 8192 * 4352, 0});
    decode.push_back({42, 1, 1, 1, 1});   // a codec without a slot
    encode.push_back({d::kAmdgpuInfoVideoCapsCodecIdxMpeg4Avc, 4096, 2304, 4096 * 2304, 52});
  }

  bool accel_working() override { return accel; }
  Optional<uint32_t> crtc_index(uint32_t id) override {
    if (id == 77) return 2u;
    return {};
  }
  AmdInfoBlock block(InfoBlock which) override { return blocks[static_cast<uint32_t>(which)]; }
  uint32_t user_rings(uint32_t hw_ip) override { return rings[hw_ip]; }
  uint32_t userq_slots(uint32_t hw_ip) override { return slots[hw_ip]; }
  bool before_vega10() override { return pre_vega; }
  bool before_polaris10() override { return pre_polaris; }
  int runtime_resume() override {
    if (resume_error != 0) return resume_error;
    ++resumes;
    return 0;
  }
  void runtime_put() override { ++puts; }
  uint64_t gpu_clock_counter() override { return 0x0123456789ABCDEFull; }
  AmdInfoFirmware firmware(InfoFirmware which, uint32_t index) override {
    if (which == InfoFirmware::kMes) return {0x7A0B3123u, 0xDEAD};   // feature 0x7A, version 0x123
    if (which == InfoFirmware::kMesKiq) return {0x05001045u, 0xDEAD};
    return {1000u + static_cast<uint32_t>(which) * 10 + index, 500u + static_cast<uint32_t>(which)};
  }
  AmdInfoCounters counters() override { return counts; }
  AmdInfoMemory memory() override { return mem; }
  AmdInfoGds gds() override { return {4096, 64, 16}; }
  void mmr_begin() override {
    ++mmr_open;
    ++mmr_brackets;
  }
  void mmr_end() override { --mmr_open; }
  IReadMmrSource& mmr() override { return regs; }
  void device_state(AmdInfoDeviceState& out) override { out = state; }
  Optional<AmdInfoGfxShadow> gfx_shadow(bool required) override { return required ? shadow_required : shadow_any; }
  Optional<AmdInfoSdmaCsa> sdma_csa() override { return csa; }
  Optional<AmdInfoVceClock> vce_clock_state(uint32_t index) override {
    if (index == 1 || index == 4) return {};
    return AmdInfoVceClock{100 + index, 200 + index, 300 + index};
  }
  ConstByteView vbios() override { return ConstByteView(bios.data(), bios.size()); }
  Optional<AmdInfoVbiosAtom> vbios_atom() override {
    if (!atom) return {};
    static const char name[] = "ATOMBIOS NAVI31 XTX";
    static char pn[80];
    memset(pn, 'P', sizeof(pn));   // longer than its field: cut at 64
    static const char ver[] = "022.001.002.008.000001";
    static const char date[] = "2023/05/04 10:20";
    AmdInfoVbiosAtom a;
    a.name = ConstByteView(reinterpret_cast<const uint8_t*>(name), sizeof(name) - 1);
    a.part_number = ConstByteView(reinterpret_cast<const uint8_t*>(pn), sizeof(pn));
    a.version_string = ConstByteView(reinterpret_cast<const uint8_t*>(ver), sizeof(ver) - 1);
    a.date = ConstByteView(reinterpret_cast<const uint8_t*>(date), sizeof(date) - 1);
    a.version = 0x22;
    return a;
  }
  uint32_t uvd_max_handles() override { return 10; }
  uint32_t uvd_used_handles() override { return 3; }
  bool dpm_enabled() override { return dpm; }
  int read_sensor(InfoSensor s, uint32_t* value) override {
    auto it = sensors.find(s);
    if (it == sensors.end()) return -22;
    *value = it->second;
    return 0;
  }
  Optional<uint64_t> ras_features() override { return ras; }
  Optional<ArrayView<const AmdInfoVideoCodec>> video_codecs(bool enc) override {
    if (!has_codecs) return {};
    const std::vector<AmdInfoVideoCodec>& v = enc ? encode : decode;
    return ArrayView<const AmdInfoVideoCodec>(v.data(), v.size());
  }
};

struct File final : IAmdInfoFile {
  std::vector<uint8_t> user = std::vector<uint8_t>(4096, 0xEE);
  uint64_t copied = 0;
  bool partitioned = false;
  uint32_t masks[3] = {0x3, 0x1, 0x6};
  int partition_error = 0;
  bool copy_to_user(uint64_t address, ConstByteView bytes) override {
    if (address == kBad || address < kOut || address - kOut + bytes.size() > user.size()) return false;
    memcpy(user.data() + (address - kOut), bytes.data(), bytes.size());
    copied = bytes.size();
    return true;
  }
  AmdInfoGpuvmFault gpuvm_fault() override { return {0x7FFF00001000ull, 0x00040B51, 1}; }
  bool in_partition() override { return partitioned; }
  int partition_instances(InfoPartitionBlock block, uint32_t* mask) override {
    if (partition_error != 0) return partition_error;
    *mask = masks[static_cast<uint32_t>(block)];
    return 0;
  }
  void reset() {
    std::fill(user.begin(), user.end(), 0xEE);
    copied = 0;
  }
  uint32_t u32(uint64_t at = 0) const { return uint32_t(user[at]) | uint32_t(user[at + 1]) << 8 | uint32_t(user[at + 2]) << 16 | uint32_t(user[at + 3]) << 24; }
  uint64_t u64(uint64_t at = 0) const { return uint64_t(u32(at)) | uint64_t(u32(at + 4)) << 32; }
  uint64_t field(const uapi::UapiField& f, uint32_t index = 0) const {
    return uapi_get(ConstByteView(user.data(), user.size()), f, index).value_or(~0ull);
  }
};

struct Request {
  uint8_t b[d::drm_amdgpu_info::kSize] = {};
  Request(uint32_t query, uint32_t size = 4096, uint64_t out = kOut) {
    (void)uapi_put(ByteView(b, sizeof(b)), d::drm_amdgpu_info::return_pointer, out);
    (void)uapi_put(ByteView(b, sizeof(b)), d::drm_amdgpu_info::return_size, size);
    (void)uapi_put(ByteView(b, sizeof(b)), d::drm_amdgpu_info::query, query);
  }
  Request& set(const uapi::UapiField& f, uint64_t v) {
    (void)uapi_put(ByteView(b, sizeof(b)), f, v);
    return *this;
  }
  ConstByteView v() const { return ConstByteView(b, sizeof(b)); }
};

struct Rig {
  Device dev;
  File file;
  int run(const Request& r) {
    file.reset();
    return amd_info_ioctl(r.v(), dev, file);
  }
};

namespace i = d::drm_amdgpu_info;

void test_common_rules() {
  Rig r;
  CHECK(r.run(Request(d::kAmdgpuInfoAccelWorking, 0)) == kEinval);
  CHECK(r.run(Request(d::kAmdgpuInfoAccelWorking, 4, 0)) == kEinval);
  CHECK(r.run(Request(0x99)) == kEinval);
  CHECK(r.run(Request(0x04)) == kEinval);   // a gap in the numbers
  CHECK(amd_info_ioctl(ConstByteView(Request(0).b, 31), r.dev, r.file) == kEinval);
  CHECK(r.run(Request(d::kAmdgpuInfoAccelWorking)) == 0 && r.file.copied == 4 && r.file.u32() == 1);
  r.dev.accel = false;
  CHECK(r.run(Request(d::kAmdgpuInfoAccelWorking)) == 0 && r.file.u32() == 0);
  // The copy is cut to return_size.
  CHECK(r.run(Request(d::kAmdgpuInfoTimestamp, 3)) == 0 && r.file.copied == 3 && r.file.user[0] == 0xEF && r.file.user[3] == 0xEE);
  CHECK(r.run(Request(d::kAmdgpuInfoTimestamp, 100)) == 0 && r.file.copied == 8 && r.file.u64() == 0x0123456789ABCDEFull);
  CHECK(r.run(Request(d::kAmdgpuInfoTimestamp, 8, kBad)) == kEfault);
  // CRTC.
  CHECK(r.run(Request(d::kAmdgpuInfoCrtcFromId).set(i::mode_crtc_id, 77)) == 0 && r.file.u32() == 2);
  CHECK(r.run(Request(d::kAmdgpuInfoCrtcFromId).set(i::mode_crtc_id, 78)) == kEinval);
  // Counters.
  CHECK(r.run(Request(d::kAmdgpuInfoNumBytesMoved)) == 0 && r.file.u64() == 11);
  CHECK(r.run(Request(d::kAmdgpuInfoNumEvictions)) == 0 && r.file.u64() == 22);
  CHECK(r.run(Request(d::kAmdgpuInfoNumVramCpuPageFaults)) == 0 && r.file.u64() == 33);
  CHECK(r.run(Request(d::kAmdgpuInfoVramLostCounter)) == 0 && r.file.copied == 4 && r.file.u32() == 4);
  CHECK(r.run(Request(d::kAmdgpuInfoMaxIbs)) == 0 && r.file.copied == 40 && r.file.u32(0) == 192 && r.file.u32(4) == 125 &&
        r.file.u32(8) == 49 && r.file.u32(32) == 16 && r.file.u32(36) == 49);
}

void test_hw_ip() {
  Rig r;
  namespace f = d::drm_amdgpu_info_hw_ip;
  auto info = [&](uint32_t ip, uint32_t inst = 0) {
    return r.run(Request(d::kAmdgpuInfoHwIpInfo).set(i::query_hw_ip_type, ip).set(i::query_hw_ip_ip_instance, inst));
  };
  CHECK(info(d::kAmdgpuHwIpGfx, 1) == kEinval);
  CHECK(info(d::kAmdgpuHwIpNum) == kEinval);
  CHECK(info(d::kAmdgpuHwIpGfx) == 0 && r.file.copied == f::kSize);
  CHECK(r.file.field(f::hw_ip_version_major) == 10 && r.file.field(f::hw_ip_version_minor) == 0);
  CHECK(r.file.field(f::ip_discovery_version) == ((11u << 16) | 1) && r.file.field(f::capabilities_flags) == 0);
  CHECK(r.file.field(f::available_rings) == 1 && r.file.field(f::userq_num_slots) == 2);
  CHECK(r.file.field(f::ib_start_alignment) == 32 && r.file.field(f::ib_size_alignment) == 32);
  // COMPUTE: 8 rings capped at its 4 entity slots.
  CHECK(info(d::kAmdgpuHwIpCompute) == 0 && r.file.field(f::available_rings) == 0xF && r.file.field(f::userq_num_slots) == 8);
  CHECK(info(d::kAmdgpuHwIpDma) == 0 && r.file.field(f::available_rings) == 3 && r.file.field(f::hw_ip_version_major) == 11 &&
        r.file.field(f::ib_start_alignment) == 256 && r.file.field(f::ib_size_alignment) == 4 && r.file.field(f::userq_num_slots) == 4);
  CHECK(info(d::kAmdgpuHwIpUvd) == 0 && r.file.field(f::ib_size_alignment) == 64 && r.file.field(f::userq_num_slots) == 0);
  CHECK(info(d::kAmdgpuHwIpVce) == 0 && r.file.field(f::ib_size_alignment) == 4 && r.file.field(f::hw_ip_version_major) == 13);
  CHECK(info(d::kAmdgpuHwIpUvdEnc) == 0 && r.file.field(f::available_rings) == 1 && r.file.field(f::ib_size_alignment) == 4);
  CHECK(info(d::kAmdgpuHwIpVcnDec) == 0 && r.file.field(f::available_rings) == 1 && r.file.field(f::ib_size_alignment) == 64 &&
        r.file.field(f::hw_ip_version_major) == 14);
  CHECK(info(d::kAmdgpuHwIpVcnEnc) == 0 && r.file.field(f::ib_size_alignment) == 4);
  CHECK(info(d::kAmdgpuHwIpVcnJpeg) == 0 && r.file.field(f::hw_ip_version_major) == 15 && r.file.field(f::ib_size_alignment) == 64);
  CHECK(info(d::kAmdgpuHwIpVpe) == 0 && r.file.field(f::hw_ip_version_major) == 16 && r.file.field(f::ib_size_alignment) == 4);
  // Without a JPEG block VCN_JPEG answers from VCN.
  r.dev.blocks[static_cast<uint32_t>(InfoBlock::kJpeg)].present = false;
  CHECK(info(d::kAmdgpuHwIpVcnJpeg) == 0 && r.file.field(f::hw_ip_version_major) == 14);
  // No rings: available 0. Before Vega 10: no discovery version.
  r.dev.rings[d::kAmdgpuHwIpGfx] = 0;
  r.dev.pre_vega = true;
  CHECK(info(d::kAmdgpuHwIpGfx) == 0 && r.file.field(f::available_rings) == 0 && r.file.field(f::ip_discovery_version) == 0);
  // An absent or invalid block: zeros, success.
  r.dev.blocks[static_cast<uint32_t>(InfoBlock::kVpe)].valid = false;
  CHECK(info(d::kAmdgpuHwIpVpe) == 0 && r.file.copied == f::kSize);
  for (uint32_t k = 0; k < f::kSize; ++k) CHECK(r.file.user[k] == 0);

  // HW_IP_COUNT.
  auto count = [&](uint32_t ip, uint32_t* out) {
    const int e = r.run(Request(d::kAmdgpuInfoHwIpCount).set(i::query_hw_ip_type, ip));
    *out = r.file.u32();
    return e;
  };
  uint32_t n = 0;
  CHECK(count(d::kAmdgpuHwIpGfx, &n) == 0 && n == 1);
  CHECK(count(d::kAmdgpuHwIpCompute, &n) == 0 && n == 1);
  CHECK(count(d::kAmdgpuHwIpVce, &n) == 0 && n == 1);
  CHECK(count(d::kAmdgpuHwIpDma, &n) == 0 && n == 2);
  CHECK(count(d::kAmdgpuHwIpUvd, &n) == 0 && n == 2);
  CHECK(count(d::kAmdgpuHwIpVcnDec, &n) == 0 && n == 2);
  r.dev.blocks[static_cast<uint32_t>(InfoBlock::kVpe)].valid = true;
  CHECK(count(d::kAmdgpuHwIpVpe, &n) == 0 && n == 2);
  r.dev.blocks[static_cast<uint32_t>(InfoBlock::kVpe)].valid = false;
  CHECK(count(d::kAmdgpuHwIpVcnJpeg, &n) == 0 && n == 2);   // no JPEG block: VCN's instances
  r.dev.blocks[static_cast<uint32_t>(InfoBlock::kJpeg)].present = true;
  CHECK(count(d::kAmdgpuHwIpVcnJpeg, &n) == 0 && n == 8);   // 2 instances * 4 rings
  CHECK(count(d::kAmdgpuHwIpVpe, &n) == kEinval);            // not valid
  CHECK(count(d::kAmdgpuHwIpNum, &n) == kEinval);
  // A compute partition.
  r.file.partitioned = true;
  CHECK(count(d::kAmdgpuHwIpGfx, &n) == 0 && n == 2);       // mask 0x3
  CHECK(count(d::kAmdgpuHwIpDma, &n) == 0 && n == 1);
  CHECK(count(d::kAmdgpuHwIpVcnDec, &n) == 0 && n == 2);    // mask 0x6
  CHECK(count(d::kAmdgpuHwIpVcnJpeg, &n) == 0 && n == 8);
  CHECK(count(d::kAmdgpuHwIpUvd, &n) == kEinval);
  CHECK(count(d::kAmdgpuHwIpVce, &n) == kEinval);
  r.file.partition_error = -19;
  CHECK(count(d::kAmdgpuHwIpGfx, &n) == -19);
}

void test_firmware() {
  Rig r;
  namespace f = d::drm_amdgpu_info_firmware;
  auto fw = [&](uint32_t type, uint32_t index, uint32_t* ver, uint32_t* feat, uint32_t inst = 0) {
    const int e = r.run(Request(d::kAmdgpuInfoFwVersion)
                            .set(i::query_fw_fw_type, type)
                            .set(i::query_fw_index, index)
                            .set(i::query_fw_ip_instance, inst));
    *ver = static_cast<uint32_t>(r.file.field(f::ver));
    *feat = static_cast<uint32_t>(r.file.field(f::feature));
    return e;
  };
  uint32_t v = 0, ft = 0;
  auto expect = [&](uint32_t type, InfoFirmware which, bool feature, uint32_t index = 0) {
    const int e = fw(type, index, &v, &ft);
    const uint32_t w = static_cast<uint32_t>(which);
    const uint32_t at = which == InfoFirmware::kSdma ? index : 0;
    return e == 0 && v == 1000 + w * 10 + at && ft == (feature ? 500 + w : 0);
  };
  CHECK(fw(d::kAmdgpuInfoFwVce, 0, &v, &ft, 1) == kEinval);
  CHECK(expect(d::kAmdgpuInfoFwVce, InfoFirmware::kVce, true));
  CHECK(expect(d::kAmdgpuInfoFwUvd, InfoFirmware::kUvd, false));
  CHECK(expect(d::kAmdgpuInfoFwVcn, InfoFirmware::kVcn, false));
  CHECK(expect(d::kAmdgpuInfoFwGmc, InfoFirmware::kGmc, false));
  CHECK(expect(d::kAmdgpuInfoFwGfxMe, InfoFirmware::kMe, true));
  CHECK(expect(d::kAmdgpuInfoFwGfxPfp, InfoFirmware::kPfp, true));
  CHECK(expect(d::kAmdgpuInfoFwGfxCe, InfoFirmware::kCe, true));
  CHECK(expect(d::kAmdgpuInfoFwGfxRlc, InfoFirmware::kRlc, true));
  CHECK(expect(d::kAmdgpuInfoFwGfxRlcRestoreListCntl, InfoFirmware::kRlcSrlc, true));
  CHECK(expect(d::kAmdgpuInfoFwGfxRlcRestoreListGpmMem, InfoFirmware::kRlcSrlg, true));
  CHECK(expect(d::kAmdgpuInfoFwGfxRlcRestoreListSrmMem, InfoFirmware::kRlcSrls, true));
  CHECK(expect(d::kAmdgpuInfoFwGfxRlcp, InfoFirmware::kRlcp, true));
  CHECK(expect(d::kAmdgpuInfoFwGfxRlcv, InfoFirmware::kRlcv, true));
  CHECK(expect(d::kAmdgpuInfoFwGfxMec, InfoFirmware::kMec1, true, 0));
  CHECK(expect(d::kAmdgpuInfoFwGfxMec, InfoFirmware::kMec2, true, 1));
  CHECK(fw(d::kAmdgpuInfoFwGfxMec, 2, &v, &ft) == kEinval);
  CHECK(expect(d::kAmdgpuInfoFwSmc, InfoFirmware::kSmc, false));
  CHECK(expect(d::kAmdgpuInfoFwMp5, InfoFirmware::kMp5, false));
  CHECK(expect(d::kAmdgpuInfoFwTa, InfoFirmware::kTaXgmi, true, 2));
  CHECK(expect(d::kAmdgpuInfoFwTa, InfoFirmware::kTaRas, true, 3));
  CHECK(expect(d::kAmdgpuInfoFwTa, InfoFirmware::kTaHdcp, true, 4));
  CHECK(expect(d::kAmdgpuInfoFwTa, InfoFirmware::kTaDtm, true, 5));
  CHECK(expect(d::kAmdgpuInfoFwTa, InfoFirmware::kTaRap, true, 6));
  CHECK(expect(d::kAmdgpuInfoFwTa, InfoFirmware::kTaSecureDisplay, true, 7));
  CHECK(fw(d::kAmdgpuInfoFwTa, 1, &v, &ft) == kEinval && fw(d::kAmdgpuInfoFwTa, 8, &v, &ft) == kEinval);
  CHECK(expect(d::kAmdgpuInfoFwSdma, InfoFirmware::kSdma, true, 1));
  CHECK(fw(d::kAmdgpuInfoFwSdma, 2, &v, &ft) == kEinval);
  CHECK(expect(d::kAmdgpuInfoFwSos, InfoFirmware::kSos, true));
  CHECK(expect(d::kAmdgpuInfoFwAsd, InfoFirmware::kAsd, true));
  CHECK(expect(d::kAmdgpuInfoFwDmcu, InfoFirmware::kDmcu, false));
  CHECK(expect(d::kAmdgpuInfoFwDmcub, InfoFirmware::kDmcub, false));
  CHECK(expect(d::kAmdgpuInfoFwToc, InfoFirmware::kToc, true));
  CHECK(expect(d::kAmdgpuInfoFwCap, InfoFirmware::kCap, true));
  CHECK(expect(d::kAmdgpuInfoFwImu, InfoFirmware::kImu, false));
  CHECK(expect(d::kAmdgpuInfoFwVpe, InfoFirmware::kVpe, true));
  CHECK(fw(d::kAmdgpuInfoFwMes, 0, &v, &ft) == 0 && v == 0x123 && ft == 0x7A);
  CHECK(fw(d::kAmdgpuInfoFwMesKiq, 0, &v, &ft) == 0 && v == 0x045 && ft == 0x05);
  CHECK(fw(0x09, 0, &v, &ft) == kEinval && fw(0x1E, 0, &v, &ft) == kEinval && fw(0, 0, &v, &ft) == kEinval);
}

void test_memory() {
  Rig r;
  const uint64_t vram = (1ull << 30) - (16ull << 20) - (8ull << 20);
  CHECK(r.run(Request(d::kAmdgpuInfoVramUsage)) == 0 && r.file.u64() == 100);
  r.dev.mem.vram_manager_used = false;
  CHECK(r.run(Request(d::kAmdgpuInfoVramUsage)) == 0 && r.file.u64() == 0);
  CHECK(r.run(Request(d::kAmdgpuInfoVisVramUsage)) == 0 && r.file.u64() == 50);
  CHECK(r.run(Request(d::kAmdgpuInfoGttUsage)) == 0 && r.file.u64() == 70);
  {
    namespace f = d::drm_amdgpu_info_gds;
    CHECK(r.run(Request(d::kAmdgpuInfoGdsConfig)) == 0 && r.file.copied == f::kSize);
    CHECK(r.file.field(f::gds_gfx_partition_size) == 0 && r.file.field(f::compute_partition_size) == 4096 &&
          r.file.field(f::gds_total_size) == 4096 && r.file.field(f::gws_per_gfx_partition) == 0 &&
          r.file.field(f::gws_per_compute_partition) == 64 && r.file.field(f::oa_per_compute_partition) == 16 &&
          r.file.field(f::oa_per_gfx_partition) == 0);
  }
  {
    namespace f = d::drm_amdgpu_info_vram_gtt;
    CHECK(r.run(Request(d::kAmdgpuInfoVramGtt)) == 0 && r.file.copied == f::kSize);
    CHECK(r.file.field(f::vram_size) == vram && r.file.field(f::vram_cpu_accessible_size) == (248ull << 20) &&
          r.file.field(f::gtt_size) == (2ull << 30) - (4ull << 20));
  }
  {
    namespace f = d::drm_amdgpu_memory_info;
    r.dev.mem.vram_manager_used = true;
    CHECK(r.run(Request(d::kAmdgpuInfoMemory)) == 0 && r.file.copied == f::kSize);
    CHECK(r.file.field(f::vram_total_heap_size) == (1ull << 30) && r.file.field(f::vram_usable_heap_size) == vram &&
          r.file.field(f::vram_heap_usage) == 100 && r.file.field(f::vram_max_allocation) == vram * 3 / 4);
    CHECK(r.file.field(f::cpu_accessible_vram_total_heap_size) == (256ull << 20) &&
          r.file.field(f::cpu_accessible_vram_usable_heap_size) == (248ull << 20) &&
          r.file.field(f::cpu_accessible_vram_heap_usage) == 50 &&
          r.file.field(f::cpu_accessible_vram_max_allocation) == (248ull << 20) * 3 / 4);
    CHECK(r.file.field(f::gtt_total_heap_size) == (2ull << 30) && r.file.field(f::gtt_heap_usage) == 70 &&
          r.file.field(f::gtt_max_allocation) == ((2ull << 30) - (4ull << 20)) * 3 / 4);
    // max_allocation for sizes not divisible by 4, and a small VRAM: CPU-visible capped by the usable VRAM, nothing negative.
    r.dev.mem.gtt_size = 4099;
    r.dev.mem.gart_pinned = 0;
    r.dev.mem.real_vram = 10ull << 20;
    r.dev.mem.vram_pinned = 0;
    CHECK(r.run(Request(d::kAmdgpuInfoMemory)) == 0 && r.file.field(f::gtt_max_allocation) == 4099ull * 3 / 4 &&
          r.file.field(f::vram_usable_heap_size) == (2ull << 20) &&
          r.file.field(f::cpu_accessible_vram_usable_heap_size) == (2ull << 20));
    r.dev.mem.real_vram = 1ull << 20;
    CHECK(r.run(Request(d::kAmdgpuInfoMemory)) == 0 && r.file.field(f::vram_usable_heap_size) == 0 &&
          r.file.field(f::cpu_accessible_vram_usable_heap_size) == 0);
  }
}

void test_read_mmr() {
  Rig r;
  auto mmr = [&](uint32_t offset, uint32_t count, uint32_t instance, uint32_t size = 4096) {
    return r.run(Request(d::kAmdgpuInfoReadMmrReg, size)
                     .set(i::read_mmr_reg_dword_offset, offset)
                     .set(i::read_mmr_reg_count, count)
                     .set(i::read_mmr_reg_instance, instance));
  };
  CHECK(mmr(0x100, 4, 0xFFFFFFFF) == 0 && r.file.copied == 16 && r.file.u32(0) == 0xA0000100u && r.file.u32(12) == 0xA0000103u);
  CHECK(r.dev.regs.last_se == 0xFFFFFFFFu && r.dev.regs.last_sh == 0xFFFFFFFFu);
  CHECK(r.dev.mmr_open == 0 && r.dev.mmr_brackets == 1 && r.dev.resumes == 1 && r.dev.puts == 1);
  CHECK(mmr(0x100, 4, 0x0102) == 0 && r.dev.regs.last_se == 2 && r.dev.regs.last_sh == 1);
  CHECK(mmr(0x100, 4, 0xFF, 6) == 0 && r.file.copied == 6);
  CHECK(mmr(0x10E, 4, 0xFFFF) == kEfault && r.file.copied == 0 && r.dev.mmr_open == 0);   // 0x110 is not allowed
  CHECK(mmr(0x100, 129, 0xFFFF) == kEinval && r.dev.mmr_brackets == 4);
  CHECK(mmr(0x100, 1, 0x0004) == kEinval);   // SE 4
  CHECK(mmr(0x100, 1, 0x0200) == kEinval);   // array 2
  r.dev.resume_error = -16;
  CHECK(mmr(0x100, 1, 0xFFFF) == -16 && r.dev.mmr_brackets == 4);
  r.dev.resume_error = 0;
  CHECK(mmr(0x100, 1, 0xFFFF, 4) == 0);
  r.file.reset();
  CHECK(amd_info_ioctl(Request(d::kAmdgpuInfoReadMmrReg, 4, kBad).set(i::read_mmr_reg_dword_offset, 0x100).set(i::read_mmr_reg_count, 1).v(),
                       r.dev, r.file) == kEfault);
}

void test_device_info() {
  namespace f = d::drm_amdgpu_info_device;
  Rig r;
  AmdInfoDeviceState& s = r.dev.state;
  s.device_id = 0x744C;
  s.chip_rev = 0xC8;
  s.external_rev = 0x2A;
  s.pci_rev = 0xC8;
  s.family = d::kAmdgpuFamilyGc1100;
  s.max_shader_engines = 6;
  s.max_sh_per_se = 2;
  s.xclk_10khz = 10000;   // 100 MHz
  s.dpm_enabled = true;
  s.dpm_sclk_max = 250000;
  s.dpm_mclk_max = 125000;
  s.dpm_sclk_min = 50000;
  s.dpm_mclk_min = 9600;
  s.default_sclk = 1;
  s.default_mclk = 2;
  s.backend_enable_mask = 0xFFFF;
  s.max_backends_per_se = 4;
  s.max_hw_contexts = 8;
  s.apu = false;
  s.mcbp = true;
  s.tmz = true;
  s.trunc_coord = true;
  s.max_pfn = uint64_t{1} << 36;   // 48-bit VM
  s.fragment_size = 9;
  s.cpu_page_size = 4096;
  s.cu_active_number = 96;
  s.cu_ao_mask = 0xF0F0;
  s.ce_ram_size = 0;
  for (uint32_t k = 0; k < 16; ++k) {
    s.cu_bitmap[k] = 0x1000 + k;
    s.cu_ao_bitmap[k] = 0x2000 + k;
  }
  s.vram_type = d::kAmdgpuVramTypeGddr6;
  s.vram_bit_width = 384;
  s.wave_front_size = 32;
  s.max_gprs = 1536;
  s.max_cu_per_sh = 8;
  s.max_texture_channel_caches = 24;
  s.pa_sc_tile_steering_override = 0x77;
  s.tcc_disabled_mask = 0x100000000ull;
  s.pcie_gen_mask = 0x000F000F | 0x00100000;   // ASIC gen 1-4, platform gen 1-5: gen 4
  s.pcie_mlw_mask = 0x003F002F;                // ASIC x1/2/4/8/x16 (no x12), platform up to x16: 16
  s.tcp_cache_size = 32;
  s.gl1c_size_per_instance = 256;
  s.gl1c_per_sa = 2;
  s.gl2c_per_gpu = 6144;
  s.mall_size = 96ull << 20;
  s.userq_ip_mask = 0x7;
  CHECK(r.run(Request(d::kAmdgpuInfoDevInfo)) == 0 && r.file.copied == f::kSize && r.dev.resumes == 1 && r.dev.puts == 1);
  CHECK(r.file.field(f::device_id) == 0x744C && r.file.field(f::chip_rev) == 0xC8 && r.file.field(f::external_rev) == 0x2A &&
        r.file.field(f::family) == d::kAmdgpuFamilyGc1100 && r.file.field(f::num_shader_engines) == 6 &&
        r.file.field(f::num_shader_arrays_per_engine) == 2);
  CHECK(r.file.field(f::gpu_counter_freq) == 100000 && r.file.field(f::max_engine_clock) == 2500000 &&
        r.file.field(f::max_memory_clock) == 1250000 && r.file.field(f::min_engine_clock) == 500000 &&
        r.file.field(f::min_memory_clock) == 96000);
  CHECK(r.file.field(f::num_rb_pipes) == 24 && r.file.field(f::enabled_rb_pipes_mask) == 0xFFFF && r.file.field(f::num_hw_gfx_contexts) == 8);
  CHECK(r.file.field(f::ids_flags) == (d::kAmdgpuIdsFlagsPreemption | d::kAmdgpuIdsFlagsTmz | d::kAmdgpuIdsFlagsConformantTruncCoord |
                                       d::kAmdgpuIdsFlagsGangSubmit));
  const uint64_t vm = (uint64_t{1} << 48) - (64 * 1024 + 4 * 1024 * 1024);
  CHECK(r.file.field(f::virtual_address_offset) == 0x10000 && r.file.field(f::virtual_address_max) == 0x0000800000000000ull);
  CHECK(r.file.field(f::high_va_offset) == 0xFFFF800000000000ull && r.file.field(f::high_va_max) == (0xFFFF800000000000ull | vm));
  CHECK(r.file.field(f::virtual_address_alignment) == 4096 && r.file.field(f::gart_page_size) == 4096 &&
        r.file.field(f::pte_fragment_size) == 2 * 1024 * 1024);
  CHECK(r.file.field(f::cu_active_number) == 96 && r.file.field(f::cu_ao_mask) == 0xF0F0 && r.file.field(f::cu_bitmap, 15) == 0x100F &&
        r.file.field(f::cu_ao_bitmap, 3) == 0x2003);
  CHECK(r.file.field(f::vram_type) == d::kAmdgpuVramTypeGddr6 && r.file.field(f::vram_bit_width) == 384 &&
        r.file.field(f::wave_front_size) == 32 && r.file.field(f::num_shader_visible_vgprs) == 1536 &&
        r.file.field(f::num_cu_per_sh) == 8 && r.file.field(f::num_tcc_blocks) == 24);
  CHECK(r.file.field(f::pa_sc_tile_steering_override) == 0x77 && r.file.field(f::tcc_disabled_mask) == 0x100000000ull);
  CHECK(r.file.field(f::pcie_gen) == 4 && r.file.field(f::pcie_num_lanes) == 16);
  CHECK(r.file.field(f::tcp_cache_size) == 32 && r.file.field(f::gl1c_cache_size) == 512 && r.file.field(f::gl2c_cache_size) == 6144 &&
        r.file.field(f::mall_size) == (96ull << 20));
  CHECK(r.file.field(f::shadow_size) == 0x1000 && r.file.field(f::csa_alignment) == 0x200 && r.file.field(f::userq_ip_mask) == 7);
  CHECK(r.file.field(f::prim_buf_gpu_addr) == 0 && r.file.field(f::pad) == 0 && r.file.field(f::enabled_rb_pipes_mask_hi) == 0);

  // Without DPM the default clocks; an APU VF with old VCE firmware: 40-bit VA, no upper half; a 16 KiB CPU page; pre-Navi steering 0.
  s.dpm_enabled = false;
  s.default_sclk = 80000;
  s.default_mclk = 40000;
  s.apu = true;
  s.sriov_vf = true;
  s.mcbp = s.tmz = s.trunc_coord = false;
  s.vce_fw_version = (52u << 24) | (4u << 16);
  s.cpu_page_size = 16384;
  s.family = d::kAmdgpuFamilyAi;
  r.dev.shadow_required.reset();   // CP GFX shadowing off: no shadow fields in DEV_INFO
  CHECK(r.run(Request(d::kAmdgpuInfoDevInfo, 0x170)) == 0 && r.file.copied == 0x170);   // an older, shorter structure
  CHECK(r.file.field(f::max_engine_clock) == 800000 && r.file.field(f::max_memory_clock) == 400000);
  CHECK(r.file.user[0x170] == 0xEE);   // nothing past return_size
  CHECK(r.run(Request(d::kAmdgpuInfoDevInfo)) == 0);
  CHECK(r.file.field(f::min_engine_clock) == 800000 && r.file.field(f::min_memory_clock) == 400000);
  CHECK(r.file.field(f::ids_flags) == (d::kAmdgpuIdsFlagsFusion | (uint64_t{d::kAmdgpuIdsFlagsModeVf} << d::kAmdgpuIdsFlagsModeShift)));
  CHECK(r.file.field(f::virtual_address_max) == (uint64_t{1} << 40) && r.file.field(f::high_va_offset) == 0 &&
        r.file.field(f::high_va_max) == 0);
  CHECK(r.file.field(f::virtual_address_alignment) == 16384 && r.file.field(f::gart_page_size) == 16384);
  CHECK(r.file.field(f::pa_sc_tile_steering_override) == 0 && r.file.field(f::shadow_size) == 0 && r.file.field(f::csa_size) == 0);
  // Passthrough wins over VF in the mode field; VCE firmware 53.45 or later keeps the full VA; a 57-bit VM splits at its own hole.
  s.passthrough = true;
  s.vce_fw_version = (53u << 24) | (45u << 16);
  s.max_pfn = uint64_t{1} << 45;
  s.va_bits = 57;
  CHECK(r.run(Request(d::kAmdgpuInfoDevInfo)) == 0);
  CHECK(r.file.field(f::ids_flags) == (d::kAmdgpuIdsFlagsFusion | (uint64_t{d::kAmdgpuIdsFlagsModePt} << d::kAmdgpuIdsFlagsModeShift)));
  const uint64_t vm57 = (uint64_t{1} << 57) - (64 * 1024 + 4 * 1024 * 1024);
  CHECK(r.file.field(f::virtual_address_max) == 0x0100000000000000ull && r.file.field(f::high_va_offset) == 0xFF00000000000000ull &&
        r.file.field(f::high_va_max) == (0xFF00000000000000ull | vm57));
  // A VM smaller than the reserved top: no VA at all, nothing wraps.
  s.max_pfn = 16;
  CHECK(r.run(Request(d::kAmdgpuInfoDevInfo)) == 0 && r.file.field(f::virtual_address_max) == 0 && r.file.field(f::high_va_max) == 0);
  // Runtime PM failure.
  r.dev.resume_error = -13;
  CHECK(r.run(Request(d::kAmdgpuInfoDevInfo)) == -13 && r.file.copied == 0);
  CHECK(r.run(Request(d::kAmdgpuInfoTimestamp)) == -13);
  r.dev.resume_error = 0;

  // PCI Express helpers.
  CHECK(info_pcie_gen(0) == 0 && info_pcie_gen(0x00010001) == 1 && info_pcie_gen(0x001F0003) == 2 && info_pcie_gen(0x000F0000) == 0);
  CHECK(info_pcie_lanes(0) == 1 && info_pcie_lanes(0x00400040) == 32 && info_pcie_lanes(0x00100030) == 12 &&
        info_pcie_lanes(0x000F0008) == 8 && info_pcie_lanes(0x00070004) == 4 && info_pcie_lanes(0x00030002) == 2 &&
        info_pcie_lanes(0x00010001) == 1);
}

void test_tables_and_sensors() {
  Rig r;
  {
    namespace f = d::drm_amdgpu_info_vce_clock_table;
    namespace e = d::drm_amdgpu_info_vce_clock_table_entry;
    CHECK(r.run(Request(d::kAmdgpuInfoVceClockTable)) == 0 && r.file.copied == f::kSize);
    CHECK(r.file.field(f::num_valid_entries) == 4);
    CHECK(r.file.u32(0) == 100 && r.file.u32(4) == 200 && r.file.u32(8) == 300);
    CHECK(r.file.u32(e::kSize) == 0 && r.file.u32(e::kSize + 8) == 0);   // entry 1 missing
    CHECK(r.file.u32(5 * e::kSize) == 105 && r.file.u32(5 * e::kSize + 8) == 305);
  }
  // VBIOS.
  auto vbios = [&](uint32_t type, uint32_t offset, uint32_t size = 4096) {
    return r.run(Request(d::kAmdgpuInfoVbios, size).set(i::vbios_info_type, type).set(i::vbios_info_offset, offset));
  };
  CHECK(vbios(d::kAmdgpuInfoVbiosSize, 0) == 0 && r.file.copied == 4 && r.file.u32() == 300);
  CHECK(vbios(d::kAmdgpuInfoVbiosImage, 0, 16) == 0 && r.file.copied == 16 && r.file.user[15] == 15);
  CHECK(vbios(d::kAmdgpuInfoVbiosImage, 290) == 0 && r.file.copied == 10 && r.file.user[0] == 290 % 256 && r.file.user[9] == 299 % 256);
  CHECK(vbios(d::kAmdgpuInfoVbiosImage, 299) == 0 && r.file.copied == 1);
  CHECK(vbios(d::kAmdgpuInfoVbiosImage, 300) == kEinval && vbios(d::kAmdgpuInfoVbiosImage, 0xFFFFFFFF) == kEinval);
  {
    namespace f = d::drm_amdgpu_info_vbios;
    CHECK(vbios(d::kAmdgpuInfoVbiosInfo, 0) == 0 && r.file.copied == f::kSize);
    CHECK(memcmp(r.file.user.data(), "ATOMBIOS NAVI31 XTX", 19) == 0 && r.file.user[19] == 0);
    CHECK(r.file.user[f::vbios_pn.offset] == 'P' && r.file.user[f::vbios_pn.offset + 63] == 'P' && r.file.field(f::version) == 0x22);
    CHECK(memcmp(r.file.user.data() + f::vbios_ver_str.offset, "022.001.002.008.000001", 22) == 0);
    CHECK(memcmp(r.file.user.data() + f::date.offset, "2023/05/04 10:20", 16) == 0);
    r.dev.atom = false;
    CHECK(vbios(d::kAmdgpuInfoVbiosInfo, 0) == 0 && r.file.copied == f::kSize);
    for (uint32_t k = 0; k < f::kSize; ++k) CHECK(r.file.user[k] == 0);
  }
  CHECK(vbios(0, 0) == kEinval && vbios(4, 0) == kEinval);
  r.dev.bios.clear();
  CHECK(vbios(d::kAmdgpuInfoVbiosSize, 0) == 0 && r.file.u32() == 0 && vbios(d::kAmdgpuInfoVbiosImage, 0) == kEinval);

  // UVD handles.
  auto handles = [&](uint32_t ip) { return r.run(Request(d::kAmdgpuInfoNumHandles).set(i::query_hw_ip_type, ip)); };
  CHECK(handles(d::kAmdgpuHwIpUvd) == kEnodata);
  r.dev.pre_polaris = true;
  CHECK(handles(d::kAmdgpuHwIpUvd) == 0 && r.file.copied == 8 && r.file.u32(0) == 10 && r.file.u32(4) == 3);
  CHECK(handles(d::kAmdgpuHwIpVce) == kEinval && handles(d::kAmdgpuHwIpGfx) == kEinval);

  // Sensors.
  auto sensor = [&](uint32_t type, uint32_t* value) {
    const int e = r.run(Request(d::kAmdgpuInfoSensor).set(i::sensor_info_type, type));
    *value = r.file.u32();
    return e;
  };
  uint32_t v = 0;
  CHECK(sensor(d::kAmdgpuInfoSensorGfxSclk, &v) == 0 && v == 1800);
  CHECK(sensor(d::kAmdgpuInfoSensorGfxMclk, &v) == 0 && v == 960);
  CHECK(sensor(d::kAmdgpuInfoSensorGpuTemp, &v) == 0 && v == 45500);
  CHECK(sensor(d::kAmdgpuInfoSensorGpuLoad, &v) == 0 && v == 37);
  CHECK(sensor(d::kAmdgpuInfoSensorGpuAvgPower, &v) == 0 && v == 123);
  CHECK(sensor(d::kAmdgpuInfoSensorGpuInputPower, &v) == 0 && v == 150);
  CHECK(sensor(d::kAmdgpuInfoSensorVddnb, &v) == 0 && v == 900);
  CHECK(sensor(d::kAmdgpuInfoSensorVddgfx, &v) == 0 && v == 1050);
  CHECK(sensor(d::kAmdgpuInfoSensorStablePstateGfxSclk, &v) == 0 && v == 1100);
  CHECK(sensor(d::kAmdgpuInfoSensorStablePstateGfxMclk, &v) == 0 && v == 500);
  CHECK(sensor(d::kAmdgpuInfoSensorPeakPstateGfxSclk, &v) == 0 && v == 2500);
  CHECK(sensor(d::kAmdgpuInfoSensorPeakPstateGfxMclk, &v) == 0 && v == 1250);
  CHECK(sensor(0, &v) == kEinval && sensor(0xD, &v) == kEinval);
  // Average power falls back to input power; neither: EINVAL.
  r.dev.sensors.erase(InfoSensor::kGpuAvgPower);
  CHECK(sensor(d::kAmdgpuInfoSensorGpuAvgPower, &v) == 0 && v == 150);
  r.dev.sensors.erase(InfoSensor::kGpuInputPower);
  CHECK(sensor(d::kAmdgpuInfoSensorGpuAvgPower, &v) == kEinval && sensor(d::kAmdgpuInfoSensorGpuInputPower, &v) == kEinval);
  r.dev.sensors.erase(InfoSensor::kVddnb);
  CHECK(sensor(d::kAmdgpuInfoSensorVddnb, &v) == kEinval);
  const int puts = r.dev.puts;
  r.dev.dpm = false;
  CHECK(sensor(d::kAmdgpuInfoSensorGfxSclk, &v) == kEnoent && r.dev.puts == puts + 1);   // PM given back on the error too
  r.dev.resume_error = -5;
  CHECK(sensor(d::kAmdgpuInfoSensorGfxSclk, &v) == -5);
  r.dev.resume_error = 0;

  // RAS.
  CHECK(r.run(Request(d::kAmdgpuInfoRasEnabledFeatures)) == 0 && r.file.copied == 8 && r.file.u64() == 0x0000000F00000123ull);
  r.dev.ras.reset();
  CHECK(r.run(Request(d::kAmdgpuInfoRasEnabledFeatures)) == kEinval);
}

void test_video_fault_and_queues() {
  Rig r;
  namespace f = d::drm_amdgpu_info_video_caps;
  namespace c = d::drm_amdgpu_info_video_codec_info;
  auto caps = [&](uint32_t type) { return r.run(Request(d::kAmdgpuInfoVideoCaps).set(i::video_cap_type, type)); };
  CHECK(caps(d::kAmdgpuInfoVideoCapsDecode) == 0 && r.file.copied == f::kSize);
  auto at = [&](uint32_t codec, const uapi::UapiField& field) { return r.file.u32(codec * c::kSize + field.offset); };
  CHECK(at(d::kAmdgpuInfoVideoCapsCodecIdxHevc, c::valid) == 1 && at(d::kAmdgpuInfoVideoCapsCodecIdxHevc, c::max_width) == 8192 &&
        at(d::kAmdgpuInfoVideoCapsCodecIdxHevc, c::max_height) == 4352 &&
        at(d::kAmdgpuInfoVideoCapsCodecIdxHevc, c::max_pixels_per_frame) == 8192u * 4352u &&
        at(d::kAmdgpuInfoVideoCapsCodecIdxHevc, c::max_level) == 186);
  CHECK(at(d::kAmdgpuInfoVideoCapsCodecIdxAv1, c::valid) == 1 && at(d::kAmdgpuInfoVideoCapsCodecIdxMpeg2, c::valid) == 0 &&
        at(d::kAmdgpuInfoVideoCapsCodecIdxMpeg4Avc, c::valid) == 0);
  CHECK(caps(d::kAmdgpuInfoVideoCapsEncode) == 0 && at(d::kAmdgpuInfoVideoCapsCodecIdxMpeg4Avc, c::valid) == 1 &&
        at(d::kAmdgpuInfoVideoCapsCodecIdxMpeg4Avc, c::max_level) == 52 && at(d::kAmdgpuInfoVideoCapsCodecIdxHevc, c::valid) == 0);
  CHECK(caps(2) == kEinval);
  r.dev.has_codecs = false;
  CHECK(caps(d::kAmdgpuInfoVideoCapsDecode) == kEinval);

  {
    namespace g = d::drm_amdgpu_info_gpuvm_fault;
    CHECK(r.run(Request(d::kAmdgpuInfoGpuvmFault)) == 0 && r.file.copied == g::kSize);
    CHECK(r.file.field(g::addr) == 0x7FFF00001000ull && r.file.field(g::status) == 0x00040B51 && r.file.field(g::vmhub) == 1);
  }
  {
    namespace u = d::drm_amdgpu_info_uq_metadata;
    auto uq = [&](uint32_t ip, uint64_t out = kOut) {
      r.file.reset();
      return amd_info_ioctl(Request(d::kAmdgpuInfoUqFwAreas, 4096, out).set(i::query_hw_ip_type, ip).v(), r.dev, r.file);
    };
    CHECK(uq(d::kAmdgpuHwIpGfx) == 0 && r.file.copied == u::kSize && r.file.field(u::gfx_shadow_size) == 0x1000 &&
          r.file.field(u::gfx_shadow_alignment) == 0x100 && r.file.field(u::gfx_csa_size) == 0x2000 &&
          r.file.field(u::gfx_csa_alignment) == 0x200);
    CHECK(uq(d::kAmdgpuHwIpCompute) == 0 && r.file.field(u::compute_eop_size) == 0x800 && r.file.field(u::compute_eop_alignment) == 0x80 &&
          r.file.u32(8) == 0);
    CHECK(uq(d::kAmdgpuHwIpDma) == 0 && r.file.field(u::sdma_csa_size) == 0x3000 && r.file.field(u::sdma_csa_alignment) == 0x40);
    CHECK(uq(d::kAmdgpuHwIpVcnDec) == kEinval);
    CHECK(uq(d::kAmdgpuHwIpGfx, kBad) == 0);   // the reference does not report the failed copy
    r.dev.shadow_any.reset();
    r.dev.csa.reset();
    CHECK(uq(d::kAmdgpuHwIpGfx) == kEopnotsupp && uq(d::kAmdgpuHwIpCompute) == kEopnotsupp && uq(d::kAmdgpuHwIpDma) == kEopnotsupp);
  }
}

// Every bit of every query's request flipped: the call returns 0 or one of the errors the interface defines, never copies more than
// return_size or the answer, and leaves the PM and register brackets balanced.
void test_bit_flips() {
  Rig r;
  const uint32_t queries[] = {0x00, 0x01, 0x02, 0x03, 0x05, 0x0E, 0x0F, 0x10, 0x11, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
                              0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24};
  r.dev.pre_polaris = true;
  int calls = 0;
  for (uint32_t q : queries) {
    Request base(q, 64);
    base.set(i::read_mmr_reg_dword_offset, 0x100).set(i::read_mmr_reg_count, 2);
    for (uint32_t bit = 0; bit < d::drm_amdgpu_info::kSize * 8; ++bit) {
      Request flipped = base;
      flipped.b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      r.file.reset();
      const int e = amd_info_ioctl(flipped.v(), r.dev, r.file);
      ++calls;
      CHECK(e == 0 || e == kEinval || e == kEfault || e == kEnodata || e == kEnoent || e == kEopnotsupp);
      const uint64_t size = uapi_get(flipped.v(), i::return_size).value_or(0);
      CHECK(r.file.copied <= size && r.file.copied <= 440);
      CHECK(r.dev.resumes == r.dev.puts && r.dev.mmr_open == 0);
    }
  }
  // Random requests.
  std::mt19937_64 rng(7);
  for (int n = 0; n < 20000; ++n) {
    Request req(0);
    for (uint8_t& b : req.b) b = static_cast<uint8_t>(rng());
    if (n % 2 == 0) req.set(i::return_pointer, kOut + (rng() % 64));
    if (n % 3 == 0) req.set(i::query, rng() % 0x26);
    r.file.reset();
    const int e = amd_info_ioctl(req.v(), r.dev, r.file);
    CHECK(e == 0 || e == kEinval || e == kEfault || e == kEnodata || e == kEnoent || e == kEopnotsupp);
    CHECK(r.dev.resumes == r.dev.puts && r.dev.mmr_open == 0);
  }
  CHECK(calls == 27 * 256);
}

}  // namespace

int main() {
  test_common_rules();
  test_hw_ip();
  test_firmware();
  test_memory();
  test_read_mmr();
  test_device_info();
  test_tables_and_sensors();
  test_video_fault_and_queues();
  test_bit_flips();
  if (g_failed) {
    printf("AmdCoreInfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreInfoTest: all passed\n");
  return 0;
}
