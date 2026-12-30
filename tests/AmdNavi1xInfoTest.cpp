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

// Host test of what a Navi1x kernel reports to user mode (Navi1x.md 17, 13's codec limits, 11.11's registers), first as the unit's
// values (device state, IP blocks, firmware versions, codec tables, the HDP page) and then end to end through AmdgpuCore's INFO ioctl
// against the unit's register model: DEV_INFO, HW_IP_INFO for every IP type, FW_VERSION, VIDEO_CAPS, TIMESTAMP from the 15.2 counter,
// READ_MMR_REG broadcast and on one SE/array with the GFXOFF bracket (and a refused bracket), SENSOR without DPM, and four threads
// reading registers at once. Failure paths: bad topologies, images Navi1x does not have, a register off the 11.11 list, Cyan
// Skillfish's missing video.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xUserRegisters.hpp"

using namespace hardware::amd_navi1x;
namespace core = hardware::amd_core;
namespace d = hardware::amd_core::uapi::drm;
using navi1xtest::FakeAmdNavi1xDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kOut = 0x1000;

GcConfig navi10_config() {
  GcConfig c;
  c.rb_bitmap = 0xFFFF;
  c.active_rbs = 16;
  c.tile_steering = 0x00122000;
  for (uint32_t se = 0; se < 2; ++se) {
    for (uint32_t sa = 0; sa < 2; ++sa) c.cu_bitmap[se][sa] = 0x3FF;
  }
  c.cu_bitmap[1][1] = 0x0FF;   // one WGP harvested
  c.active_cus = 38;
  return c;
}

InfoChipInput navi10_input() {
  InfoChipInput in;
  in.device_id = 0x731F;
  in.pci_revision = 0xC1;
  in.strap_revision = 2;
  in.xclk_10khz = 10000;
  in.tcc_disabled_mask = 0x8;
  return in;
}

void test_device_state() {
  const ChipInfo& chip = chip_info(Chip::kNavi10);
  core::AmdInfoDeviceState s;
  s.vram_type = 7;   // owned by the memory side: kept
  CHECK(info_device_state(chip, chip.gc_info, navi10_config(), navi10_input(), s) == InfoStatus::kOk);
  CHECK(s.device_id == 0x731F && s.chip_rev == 2 && s.pci_rev == 0xC1 && s.family == 0x8F);
  CHECK(s.external_rev == external_revision(chip, 2));
  CHECK(s.max_shader_engines == chip.gc_info.shader_engines && s.max_sh_per_se == chip.gc_info.sh_per_se);
  CHECK(s.backend_enable_mask == 0xFFFF && s.max_backends_per_se == chip.gc_info.rb_per_se && s.max_hw_contexts == 8);
  CHECK(s.cu_active_number == 38 && s.cu_bitmap[0] == 0x3FF && s.cu_bitmap[1] == 0x3FF && s.cu_bitmap[4] == 0x3FF &&
        s.cu_bitmap[5] == 0x0FF && s.cu_bitmap[2] == 0 && s.cu_bitmap[8] == 0);
  CHECK(s.va_bits == 48 && s.max_pfn == (1ull << 36) && s.cpu_page_size == 4096 && !s.apu && !s.sriov_vf);
  CHECK(s.wave_front_size == chip.gc_info.wave_size && s.max_gprs == chip.gc_info.gprs && s.max_cu_per_sh == chip.gc_info.cu_per_sh);
  CHECK(s.max_texture_channel_caches == chip.gc_info.tccs && s.max_gs_threads == chip.gc_info.max_gs_threads);
  CHECK(s.pa_sc_tile_steering_override == 0x00122000 && s.tcc_disabled_mask == 0x8 && s.xclk_10khz == 10000);
  CHECK(s.vram_type == 7);

  // Bad topologies leave the state as it was.
  core::AmdInfoDeviceState before;
  before.device_id = 0x1234;
  GcInfo bad = chip.gc_info;
  bad.shader_engines = 0;
  core::AmdInfoDeviceState t = before;
  CHECK(info_device_state(chip, bad, navi10_config(), navi10_input(), t) == InfoStatus::kBadTopology && t.device_id == 0x1234);
  bad = chip.gc_info;
  bad.shader_engines = 5;
  CHECK(info_device_state(chip, bad, navi10_config(), navi10_input(), t) == InfoStatus::kBadTopology);
  bad = chip.gc_info;
  bad.sh_per_se = 3;
  CHECK(info_device_state(chip, bad, navi10_config(), navi10_input(), t) == InfoStatus::kBadTopology);
  bad = chip.gc_info;
  bad.cu_per_sh = 0;
  CHECK(info_device_state(chip, bad, navi10_config(), navi10_input(), t) == InfoStatus::kBadTopology && t.device_id == 0x1234);
  // Cyan Skillfish's table has no GC information: only a discovery record can supply it.
  CHECK(info_device_state(chip_info(Chip::kCyanSkillfish), chip_info(Chip::kCyanSkillfish).gc_info, navi10_config(), navi10_input(), t) ==
        InfoStatus::kBadTopology);
  InfoChipInput vf = navi10_input();
  vf.virtual_function = true;
  CHECK(info_device_state(chip_info(Chip::kNavi12), chip_info(Chip::kNavi12).gc_info, navi10_config(), vf, t) == InfoStatus::kOk &&
        t.sriov_vf);
}

void test_blocks() {
  const ChipInfo& n10 = chip_info(Chip::kNavi10);
  core::AmdInfoBlock gfx = info_block(n10, core::InfoBlock::kGfx, true);
  CHECK(gfx.present && gfx.valid && gfx.major == 10 && gfx.minor == 1);
  CHECK(gfx.discovery == (uint32_t{n10.gc.major} << 16 | uint32_t{n10.gc.minor} << 8 | n10.gc.revision));
  CHECK(!info_block(n10, core::InfoBlock::kGfx, false).valid && info_block(n10, core::InfoBlock::kGfx, false).present);
  core::AmdInfoBlock sdma = info_block(n10, core::InfoBlock::kSdma, true);
  CHECK(sdma.major == 5 && sdma.minor == 0 && sdma.instances == 2);
  core::AmdInfoBlock vcn = info_block(n10, core::InfoBlock::kVcn, true);
  CHECK(vcn.present && vcn.major == 2 && vcn.minor == 0 && vcn.instances == 1);
  core::AmdInfoBlock jpeg = info_block(chip_info(Chip::kNavi14), core::InfoBlock::kJpeg, true);
  CHECK(jpeg.present && jpeg.major == 2 && jpeg.minor == 0 && jpeg.instances == 1 && jpeg.rings_per_instance == 1);
  CHECK(!info_block(n10, core::InfoBlock::kUvd, true).present && !info_block(n10, core::InfoBlock::kVce, true).present &&
        !info_block(n10, core::InfoBlock::kVpe, true).present);
  const ChipInfo& cs = chip_info(Chip::kCyanSkillfish);
  CHECK(!info_block(cs, core::InfoBlock::kVcn, true).present && !info_block(cs, core::InfoBlock::kJpeg, true).present);
  CHECK(info_block(cs, core::InfoBlock::kGfx, true).minor == 1);   // 10.1 "regardless"
}

void test_firmware_and_codecs() {
  FirmwareVersions v;
  v.me = 1, v.me_feature = 2, v.pfp = 3, v.pfp_feature = 4, v.ce = 5, v.ce_feature = 6, v.mec = 7, v.mec_feature = 8;
  v.mec2 = 9, v.mec2_feature = 10, v.rlc = 11, v.rlc_feature = 12, v.rlc_srlc = 13, v.rlc_srlg = 14, v.rlc_srls = 15;
  v.sdma = 16, v.sdma1 = 17, v.smc = 18, v.vcn = 19, v.sos = 20, v.asd = 21;
  auto is = [&](core::InfoFirmware w, uint32_t index, uint32_t ver, uint32_t feat) {
    Optional<core::AmdInfoFirmware> f = info_firmware(v, w, index);
    return f.has_value() && f->version == ver && f->feature == feat;
  };
  CHECK(is(core::InfoFirmware::kMe, 0, 1, 2) && is(core::InfoFirmware::kPfp, 0, 3, 4) && is(core::InfoFirmware::kCe, 0, 5, 6));
  CHECK(is(core::InfoFirmware::kMec1, 0, 7, 8) && is(core::InfoFirmware::kMec2, 0, 9, 10) && is(core::InfoFirmware::kRlc, 0, 11, 12));
  CHECK(is(core::InfoFirmware::kRlcSrlc, 0, 13, 0) && is(core::InfoFirmware::kRlcSrlg, 0, 14, 0) && is(core::InfoFirmware::kRlcSrls, 0, 15, 0));
  CHECK(is(core::InfoFirmware::kSdma, 0, 16, 0) && is(core::InfoFirmware::kSdma, 1, 17, 0) && !info_firmware(v, core::InfoFirmware::kSdma, 2).has_value());
  CHECK(is(core::InfoFirmware::kSmc, 0, 18, 0) && is(core::InfoFirmware::kVcn, 0, 19, 0) && is(core::InfoFirmware::kSos, 0, 20, 0) &&
        is(core::InfoFirmware::kAsd, 0, 21, 0));
  for (core::InfoFirmware none : {core::InfoFirmware::kVce, core::InfoFirmware::kUvd, core::InfoFirmware::kMes, core::InfoFirmware::kMesKiq,
                                  core::InfoFirmware::kImu, core::InfoFirmware::kVpe, core::InfoFirmware::kRlcp, core::InfoFirmware::kDmcub}) {
    CHECK(!info_firmware(v, none, 0).has_value());
  }

  Optional<ArrayView<const core::AmdInfoVideoCodec>> dec = info_video_codecs(chip_info(Chip::kNavi10), false);
  Optional<ArrayView<const core::AmdInfoVideoCodec>> enc = info_video_codecs(chip_info(Chip::kNavi12), true);
  CHECK(dec.has_value() && dec->size() == 7 && enc.has_value() && enc->size() == 2);
  if (dec.has_value() && dec->size() == 7) {
    const core::AmdInfoVideoCodec& hevc = (*dec)[4];
    CHECK(hevc.type == d::kAmdgpuInfoVideoCapsCodecIdxHevc && hevc.max_width == 8192 && hevc.max_height == 4352 &&
          hevc.max_pixels_per_frame == 8192u * 4352u && hevc.max_level == 186);
    CHECK((*dec)[0].type == d::kAmdgpuInfoVideoCapsCodecIdxMpeg2 && (*dec)[0].max_height == 1088 && (*dec)[0].max_level == 3);
    CHECK((*dec)[3].max_level == 52 && (*dec)[6].type == d::kAmdgpuInfoVideoCapsCodecIdxJpeg && (*dec)[6].max_width == 8192);
  }
  if (enc.has_value() && enc->size() == 2) {
    CHECK((*enc)[0].type == d::kAmdgpuInfoVideoCapsCodecIdxMpeg4Avc && (*enc)[0].max_width == 4096 && (*enc)[0].max_height == 4096);
    CHECK((*enc)[1].type == d::kAmdgpuInfoVideoCapsCodecIdxHevc && (*enc)[1].max_level == 0);
  }
  CHECK(!info_video_codecs(chip_info(Chip::kCyanSkillfish), false).has_value());
  CHECK(info_hdp_flush_page(false).has_value() && *info_hdp_flush_page(false) == 0x7F000 && !info_hdp_flush_page(true).has_value());
}

// --- end to end through amd_info_ioctl -------------------------------------------------------------------------------------------

struct File final : core::IAmdInfoFile {
  std::vector<uint8_t> user = std::vector<uint8_t>(4096, 0xEE);
  uint32_t copied = 0;
  bool copy_to_user(uint64_t address, ConstByteView bytes) override {
    if (address != kOut || bytes.size() > user.size()) return false;
    for (size_t i = 0; i < bytes.size(); ++i) user[i] = bytes[i];
    copied = static_cast<uint32_t>(bytes.size());
    return true;
  }
  core::AmdInfoGpuvmFault gpuvm_fault() override { return {}; }
  bool in_partition() override { return false; }
  int partition_instances(core::InfoPartitionBlock, uint32_t*) override { return core::info_err::kEinval; }
  uint64_t field(const core::uapi::UapiField& f, uint32_t index = 0) const {
    return core::uapi_get(ConstByteView(user.data(), user.size()), f, index).value_or(~0ull);
  }
};

struct Power final : IAmdNavi1xInfoPower {
  std::atomic<int> open{0};
  std::atomic<int> begins{0};
  bool refuse = false;
  bool dpm_enabled() override { return false; }
  int read_sensor(core::InfoSensor, uint32_t*) override { return core::info_err::kEinval; }
  bool begin_gfx_access() override {
    if (refuse) return false;
    ++open;
    ++begins;
    return true;
  }
  void end_gfx_access() override { --open; }
};

struct Request {
  uint8_t b[d::drm_amdgpu_info::kSize] = {};
  explicit Request(uint32_t query, uint32_t size = 4096) {
    (void)core::uapi_put(ByteView(b, sizeof(b)), d::drm_amdgpu_info::return_pointer, kOut);
    (void)core::uapi_put(ByteView(b, sizeof(b)), d::drm_amdgpu_info::return_size, size);
    (void)core::uapi_put(ByteView(b, sizeof(b)), d::drm_amdgpu_info::query, query);
  }
  Request& set(const core::uapi::UapiField& f, uint64_t v) {
    (void)core::uapi_put(ByteView(b, sizeof(b)), f, v);
    return *this;
  }
  ConstByteView v() const { return ConstByteView(b, sizeof(b)); }
};

namespace i = d::drm_amdgpu_info;

InfoSnapshot navi10_snapshot() {
  InfoSnapshot snap;
  const ChipInfo& chip = chip_info(Chip::kNavi10);
  (void)info_device_state(chip, chip.gc_info, navi10_config(), navi10_input(), snap.state);
  snap.firmware.me = 0x9E, snap.firmware.me_feature = 0x23;
  snap.firmware.sdma1 = 0x55;
  snap.accel_working = true;
  snap.gfx_ready = snap.sdma_ready = true;
  snap.user_rings[d::kAmdgpuHwIpGfx] = 1;
  snap.user_rings[d::kAmdgpuHwIpCompute] = 8;
  snap.user_rings[d::kAmdgpuHwIpDma] = 2;
  return snap;
}

void test_ioctl() {
  FakeAmdNavi1xDevice dev;
  Power power;
  AmdNavi1xInfoDevice info(chip_info(Chip::kNavi10), dev.gc, &power, navi10_snapshot());
  File file;
  auto run = [&](const Request& r) { return core::amd_info_ioctl(r.v(), info, file); };

  // DEV_INFO.
  namespace dv = d::drm_amdgpu_info_device;
  CHECK(run(Request(d::kAmdgpuInfoDevInfo)) == 0 && file.copied == dv::kSize);
  CHECK(file.field(dv::family) == 0x8F && file.field(dv::device_id) == 0x731F && file.field(dv::pci_rev) == 0xC1);
  CHECK(file.field(dv::external_rev) == external_revision(chip_info(Chip::kNavi10), 2));
  CHECK(file.field(dv::num_shader_engines) == 2 && file.field(dv::num_hw_gfx_contexts) == 8 && file.field(dv::cu_active_number) == 38);
  CHECK(file.field(dv::cu_bitmap, 5) == 0x0FF && file.field(dv::enabled_rb_pipes_mask) == 0xFFFF);
  CHECK(file.field(dv::pa_sc_tile_steering_override) == 0x00122000 && file.field(dv::gpu_counter_freq) != ~0ull);

  // HW_IP_INFO.
  namespace hw = d::drm_amdgpu_info_hw_ip;
  auto hw_ip = [&](uint32_t type) { return run(Request(d::kAmdgpuInfoHwIpInfo).set(i::query_hw_ip_type, type)); };
  CHECK(hw_ip(d::kAmdgpuHwIpGfx) == 0 && file.field(hw::hw_ip_version_major) == 10 && file.field(hw::hw_ip_version_minor) == 1);
  CHECK(file.field(hw::available_rings) == 1 && file.field(hw::ib_start_alignment) == 32 && file.field(hw::ib_size_alignment) == 32);
  CHECK(hw_ip(d::kAmdgpuHwIpCompute) == 0 && file.field(hw::available_rings) == 0xF);   // four entity slots
  CHECK(hw_ip(d::kAmdgpuHwIpDma) == 0 && file.field(hw::hw_ip_version_major) == 5 && file.field(hw::available_rings) == 3);
  // VCN is not started: its block is present but not valid, so the answer is zeros.
  CHECK(hw_ip(d::kAmdgpuHwIpVcnDec) == 0 && file.field(hw::hw_ip_version_major) == 0 && file.field(hw::available_rings) == 0);
  CHECK(hw_ip(d::kAmdgpuHwIpUvd) == 0 && file.field(hw::hw_ip_version_major) == 0);

  // FW_VERSION.
  namespace fwi = d::drm_amdgpu_info_firmware;
  CHECK(run(Request(d::kAmdgpuInfoFwVersion).set(i::query_fw_fw_type, d::kAmdgpuInfoFwGfxMe)) == 0 && file.field(fwi::ver) == 0x9E &&
        file.field(fwi::feature) == 0x23);
  CHECK(run(Request(d::kAmdgpuInfoFwVersion).set(i::query_fw_fw_type, d::kAmdgpuInfoFwSdma).set(i::query_fw_index, 1)) == 0 &&
        file.field(fwi::ver) == 0x55);
  CHECK(run(Request(d::kAmdgpuInfoFwVersion).set(i::query_fw_fw_type, d::kAmdgpuInfoFwSdma).set(i::query_fw_index, 2)) == core::info_err::kEinval);
  CHECK(run(Request(d::kAmdgpuInfoFwVersion).set(i::query_fw_fw_type, d::kAmdgpuInfoFwMes)) == 0 && file.field(fwi::ver) == 0);

  // VIDEO_CAPS (decode).
  namespace vc = d::drm_amdgpu_info_video_codec_info;
  CHECK(run(Request(d::kAmdgpuInfoVideoCaps).set(i::video_cap_type, d::kAmdgpuInfoVideoCapsDecode)) == 0);
  const uint32_t hevc_at = d::kAmdgpuInfoVideoCapsCodecIdxHevc * vc::kSize;
  CHECK(file.field(vc::valid) == 1 && core::uapi_get(ConstByteView(file.user.data() + hevc_at, vc::kSize), vc::max_level).value_or(0) == 186);
  const uint32_t av1_at = d::kAmdgpuInfoVideoCapsCodecIdxAv1 * vc::kSize;
  CHECK(core::uapi_get(ConstByteView(file.user.data() + av1_at, vc::kSize), vc::valid).value_or(9) == 0);

  // TIMESTAMP: the 15.2 counter.
  dev.bar.poke(reg::smuio::kGoldenTscCountUpper, 0xAB000012u);
  dev.bar.poke(reg::smuio::kGoldenTscCountLower, 0x89ABCDEFu);
  CHECK(run(Request(d::kAmdgpuInfoTimestamp)) == 0 && file.field(core::uapi::UapiField{0, 8, 8, 1, false, true}) == 0x0000001289ABCDEFull);

  // SENSOR: DPM is off.
  CHECK(run(Request(d::kAmdgpuInfoSensor).set(i::sensor_info_type, d::kAmdgpuInfoSensorGpuTemp)) == core::info_err::kEnoent);
  // CRTC: no display.
  CHECK(run(Request(d::kAmdgpuInfoCrtcFromId).set(i::mode_crtc_id, 1)) == core::info_err::kEinval);
}

void test_read_mmr() {
  FakeAmdNavi1xDevice dev;
  Power power;
  AmdNavi1xInfoDevice info(chip_info(Chip::kNavi10), dev.gc, &power, navi10_snapshot());
  File file;
  auto mmr = [&](uint32_t byte, uint32_t count, uint32_t instance) {
    return core::amd_info_ioctl(Request(d::kAmdgpuInfoReadMmrReg)
                                    .set(i::read_mmr_reg_dword_offset, byte / 4)
                                    .set(i::read_mmr_reg_count, count)
                                    .set(i::read_mmr_reg_instance, instance)
                                    .v(),
                                info, file);
  };
  dev.bar.poke(reg::gc::kGbAddrConfig, 0x00000044u);
  CHECK(mmr(reg::gc::kGbAddrConfig, 1, 0xFFFFFFFFu) == 0 && file.copied == 4 && file.field(core::uapi::UapiField{0, 4, 4, 1, false, true}) == 0x44);
  CHECK(power.begins == 1 && power.open == 0 && info.mmr_brackets() == 1);
  // Consecutive allowed registers: the two SDMA status registers are not adjacent, GRBM_STATUS_SE0..3 are.
  CHECK(user_readable_register(reg::gc::kGrbmStatusSe0) && user_readable_register(reg::gc::kGrbmStatusSe1));
  // On one SE and array: GRBM_GFX_INDEX selects SE 1, SA 0 for the read and goes back to broadcast.
  dev.bank_by_instance(reg::gc::kGrbmStatus);
  dev.set_banked(reg::gc::kGrbmStatus, 1, 0, 0xBEEF);
  CHECK(mmr(reg::gc::kGrbmStatus, 1, 0x00000001u) == 0 && file.field(core::uapi::UapiField{0, 4, 4, 1, false, true}) == 0xBEEF);
  CHECK(dev.bar.peek(reg::gc::kGrbmGfxIndex) == kGfxIndexBroadcast);
  // One coordinate broadcast: SE 1 selected, the array broadcast.
  uint32_t seen_index = 0;
  dev.bar.define(reg::gc::kCpStat).on_read([&](uint64_t) -> uint64_t {
    seen_index = static_cast<uint32_t>(dev.bar.peek(reg::gc::kGrbmGfxIndex));
    return 7;
  });
  CHECK(mmr(reg::gc::kCpStat, 1, 0x0000FF01u) == 0 && seen_index == gfx_index_value(1, kAll, kAll));
  // A register off the 11.11 list: EFAULT, nothing read.
  CHECK(mmr(reg::gc::kGrbmGfxIndex, 1, 0xFFFFFFFFu) == core::info_err::kEfault);
  CHECK(mmr(0x0, 1, 0xFFFFFFFFu) == core::info_err::kEfault);
  CHECK(power.open == 0);
  // A refused bracket is not ended.
  power.refuse = true;
  const int begins = power.begins;
  CHECK(mmr(reg::gc::kGbAddrConfig, 1, 0xFFFFFFFFu) == 0 && power.begins == begins && power.open == 0);
  power.refuse = false;
  // The source alone: offsets that would overflow are refused.
  AmdNavi1xMmrSource source(dev.gc);
  uint32_t value = 0;
  CHECK(!source.read(core::kReadMmrBroadcast, core::kReadMmrBroadcast, 0x40000000u, &value));
  CHECK(source.read(core::kReadMmrBroadcast, core::kReadMmrBroadcast, reg::gc::kGbAddrConfig / 4, &value) && value == 0x44);

  // Four threads reading at once: every bracket closes, every answer is the register's.
  std::atomic<int> wrong{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      File own;
      for (int n = 0; n < 200; ++n) {
        const int e = core::amd_info_ioctl(Request(d::kAmdgpuInfoReadMmrReg)
                                               .set(i::read_mmr_reg_dword_offset, reg::gc::kGbAddrConfig / 4)
                                               .set(i::read_mmr_reg_count, 1)
                                               .set(i::read_mmr_reg_instance, 0xFFFFFFFFu)
                                               .v(),
                                           info, own);
        if (e != 0 || own.field(core::uapi::UapiField{0, 4, 4, 1, false, true}) != 0x44) ++wrong;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(wrong == 0 && power.open == 0);
}

void test_no_power() {
  FakeAmdNavi1xDevice dev;
  InfoSnapshot snap = navi10_snapshot();
  AmdNavi1xInfoDevice info(chip_info(Chip::kCyanSkillfish), dev.gc, nullptr, snap);
  File file;
  CHECK(!info.dpm_enabled());
  uint32_t value = 0;
  CHECK(info.read_sensor(core::InfoSensor::kGpuTemp, &value) == core::info_err::kEinval);
  info.mmr_begin();
  info.mmr_end();
  CHECK(info.mmr_brackets() == 0);
  CHECK(core::amd_info_ioctl(Request(d::kAmdgpuInfoVideoCaps).set(i::video_cap_type, d::kAmdgpuInfoVideoCapsDecode).v(), info, file) ==
        core::info_err::kEinval);
  CHECK(core::amd_info_ioctl(Request(d::kAmdgpuInfoHwIpCount).set(i::query_hw_ip_type, d::kAmdgpuHwIpVcnDec).v(), info, file) ==
        core::info_err::kEinval);
  // Cyan Skillfish's counter is at the SMUIO segment 1 registers.
  dev.bar.poke(AmdNavi1xGc::kCyanSkillfishTscUpper, 1);
  dev.bar.poke(AmdNavi1xGc::kCyanSkillfishTscLower, 2);
  CHECK(info.gpu_clock_counter() == 0x100000002ull);
}

}  // namespace

int main() {
  test_device_state();
  test_blocks();
  test_firmware_and_codecs();
  test_ioctl();
  test_read_mmr();
  test_no_power();
  if (g_failed != 0) {
    printf("AmdNavi1xInfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xInfoTest: all passed\n");
  return 0;
}
