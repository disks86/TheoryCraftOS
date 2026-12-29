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

// Host test of the INFO facts of docs/Hardware/AMD/Navi2x.md 17: the device state built from the captures of 1.1 (Navi 21 with a whole
// SE harvested, Van Gogh, Rembrandt, Raphael), the refusals, the IP blocks, the CP firmware versions and the codec lists of 13, and
// the DEV_INFO bytes AmdgpuCore builds from them.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"

using namespace hardware::amd_navi2x;
namespace core = hardware::amd_core;
using hardware::amd_core::IpVersion;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

// Navi 21 (RX 6800, 1.1): 4 SE x 2 SA, 10 CUs (5 WGPs) per SA, SE 1 fully harvested: 60 CUs; RBs 0xFF0F; 16 TCCs.
GfxTopology navi21_topology() {
  GfxTopology t;
  t.gb_addr_config = 0x00000444;
  t.shader_engines = 4;
  t.arrays_per_se = 2;
  t.rb_per_se = 4;
  t.active_sa_mask = 0xF3;   // SAs 2 and 3 (SE 1) off
  t.active_rb_mask = 0xFF0F;
  t.active_rbs = 12;
  for (uint32_t i = 0; i < kMaxArrays; ++i) t.active_wgp[i] = (t.active_sa_mask >> i & 1) ? 0x1Fu : 0u;
  t.active_cus = 60;
  t.disabled_tcc_mask = 0;
  t.any_se_fully_disabled = true;
  return t;
}

InfoChipInput navi21_input() {
  InfoChipInput in;
  in.device_id = 0x73BF;
  in.pci_revision = 0xC3;
  in.strap_revision = 0x01;
  in.max_cu_per_sa = 10;
  in.num_tcc = 16;
  in.wave_size = 32;
  return in;
}

void test_navi21() {
  const ChipInfo* chip = chip_info(Chip::kNavi21);
  CHECK(chip != nullptr);
  if (!chip) return;
  const GfxTopology t = navi21_topology();
  core::AmdInfoDeviceState s;
  s.vram_type = 7;   // a field this file does not own stays as the caller set it
  CHECK(info_device_state(*chip, t, navi21_input(), s) == InfoStatus::kOk);
  CHECK_EQ(s.device_id, 0x73BF);
  CHECK_EQ(s.pci_rev, 0xC3);
  CHECK_EQ(s.chip_rev, 0x01);
  CHECK_EQ(s.external_rev, 0x29);   // 0x01 + 0x28 (1.2)
  CHECK_EQ(s.family, 143);
  CHECK(!s.apu);
  CHECK_EQ(s.max_shader_engines, 4);
  CHECK_EQ(s.max_sh_per_se, 2);
  CHECK_EQ(s.xclk_10khz, 10000);    // 100 MHz
  CHECK_EQ(s.backend_enable_mask, 0xFF0F);
  CHECK_EQ(s.max_backends_per_se, 4);
  CHECK_EQ(s.max_hw_contexts, 8);
  CHECK_EQ(s.cu_active_number, 60);
  CHECK_EQ(s.cu_bitmap[0], 0x3FF);
  CHECK_EQ(s.cu_bitmap[1], 0x3FF);
  CHECK_EQ(s.cu_bitmap[4], 0);      // SE 1 harvested: the bitmap shows it
  CHECK_EQ(s.cu_bitmap[5], 0);
  CHECK_EQ(s.cu_bitmap[8], 0x3FF);
  CHECK_EQ(s.cu_bitmap[13], 0x3FF);
  CHECK_EQ(s.cu_bitmap[2], 0);      // no third SA
  CHECK_EQ(s.wave_front_size, 32);
  CHECK_EQ(s.max_gprs, 1024);
  CHECK_EQ(s.max_cu_per_sh, 10);
  CHECK_EQ(s.max_texture_channel_caches, 16);
  CHECK_EQ(s.tcc_disabled_mask, 0);
  CHECK_EQ(s.pa_sc_tile_steering_override, 0);
  CHECK_EQ(s.mall_size, 128ull << 20);
  CHECK_EQ(s.vram_type, 7);

  // The DEV_INFO bytes AmdgpuCore builds from the state (AmdgpuCore.Uapi.md drm_amdgpu_info_device).
  uint8_t bytes[core::uapi::drm::drm_amdgpu_info_device::kSize] = {};
  core::build_device_info(s, {}, ByteView(bytes, sizeof(bytes)));
  auto u32 = [&](uint32_t off) { uint32_t x; memcpy(&x, bytes + off, 4); return x; };
  auto u64 = [&](uint32_t off) { uint64_t x; memcpy(&x, bytes + off, 8); return x; };
  CHECK_EQ(u32(0x38), 0x3FF);                       // cu_bitmap[0][0]
  CHECK_EQ(u32(0x38 + 4 * 4), 0);                   // cu_bitmap[1][0]
  CHECK_EQ(u32(0xF0), 32);                          // wave_front_size
  CHECK_EQ(u64(0x198), 128ull << 20);               // mall_size
  CHECK_EQ(u64(0x168), 0);                          // tcc_disabled_mask
}

void test_apus() {
  // Van Gogh: 1 x 1, 8 CUs, 2 RBs, 4 TCCs, no MALL, family 144, APU.
  const ChipInfo* vgh = chip_info(Chip::kVanGogh);
  CHECK(vgh != nullptr);
  if (!vgh) return;
  GfxTopology t;
  t.shader_engines = 1;
  t.arrays_per_se = 1;
  t.rb_per_se = 2;
  t.active_sa_mask = 0x1;
  t.active_rb_mask = 0x3;
  t.active_wgp[0] = 0xF;
  InfoChipInput in;
  in.device_id = 0x163F;
  in.pci_revision = 0xAE;
  in.strap_revision = 0x00;
  in.max_cu_per_sa = 8;
  in.num_tcc = 4;
  in.wave_size = 32;
  core::AmdInfoDeviceState s;
  CHECK(info_device_state(*vgh, t, in, s) == InfoStatus::kOk);
  CHECK_EQ(s.family, 144);
  CHECK(s.apu);
  CHECK_EQ(s.external_rev, 0x01);
  CHECK_EQ(s.cu_active_number, 8);
  CHECK_EQ(s.cu_bitmap[0], 0xFF);
  CHECK_EQ(s.mall_size, 0);
  CHECK_EQ(s.backend_enable_mask, 0x3);

  // Rembrandt: 1 x 2, 6 CUs per SA; external revision 0x20 for 0x1681; family 146.
  const ChipInfo* yc = chip_info(Chip::kRembrandt);
  CHECK(yc != nullptr);
  if (!yc) return;
  t = GfxTopology{};
  t.shader_engines = 1;
  t.arrays_per_se = 2;
  t.active_sa_mask = 0x3;
  t.active_wgp[0] = 0x7;
  t.active_wgp[1] = 0x7;
  in.device_id = 0x1681;
  in.strap_revision = 0x02;
  in.max_cu_per_sa = 6;
  CHECK(info_device_state(*yc, t, in, s) == InfoStatus::kOk);
  CHECK_EQ(s.family, 146);
  CHECK_EQ(s.external_rev, 0x20);
  CHECK_EQ(s.cu_active_number, 12);
  CHECK_EQ(s.cu_bitmap[0], 0x3F);
  CHECK_EQ(s.cu_bitmap[1], 0x3F);

  // Raphael (GC 10.3.6): family 149, 2 CUs.
  const ChipInfo* raphael = chip_info(Chip::kRaphael);
  CHECK(raphael != nullptr);
  if (!raphael) return;
  t = GfxTopology{};
  t.shader_engines = 1;
  t.arrays_per_se = 1;
  t.active_sa_mask = 0x1;
  t.active_wgp[0] = 0x1;
  in.device_id = 0x164E;
  in.strap_revision = 0x01;
  in.max_cu_per_sa = 2;
  CHECK(info_device_state(*raphael, t, in, s) == InfoStatus::kOk);
  CHECK_EQ(s.family, 149);
  CHECK_EQ(s.cu_active_number, 2);
  CHECK_EQ(chip_info(Chip::kMendocino)->family, 151);
}

void test_refusals() {
  const ChipInfo* chip = chip_info(Chip::kNavi21);
  if (!chip) return;
  core::AmdInfoDeviceState s;
  s.device_id = 0x1234;
  GfxTopology t = navi21_topology();
  t.shader_engines = 5;
  CHECK(info_device_state(*chip, t, navi21_input(), s) == InfoStatus::kBadTopology);
  t = navi21_topology();
  t.arrays_per_se = 3;
  CHECK(info_device_state(*chip, t, navi21_input(), s) == InfoStatus::kBadTopology);
  t.arrays_per_se = 0;
  CHECK(info_device_state(*chip, t, navi21_input(), s) == InfoStatus::kBadTopology);
  t = navi21_topology();
  t.shader_engines = 0;
  CHECK(info_device_state(*chip, t, navi21_input(), s) == InfoStatus::kBadTopology);
  InfoChipInput in = navi21_input();
  in.num_tcc = 0;
  CHECK(info_device_state(*chip, navi21_topology(), in, s) == InfoStatus::kBadInput);
  in = navi21_input();
  in.wave_size = 0;
  CHECK(info_device_state(*chip, navi21_topology(), in, s) == InfoStatus::kBadInput);
  in = navi21_input();
  in.max_cu_per_sa = 0;
  CHECK(info_device_state(*chip, navi21_topology(), in, s) == InfoStatus::kBadInput);
  ChipInfo unknown = *chip;
  unknown.chip = Chip::kUnknown;
  CHECK(info_device_state(unknown, navi21_topology(), navi21_input(), s) == InfoStatus::kBadChip);
  CHECK_EQ(s.device_id, 0x1234);   // nothing written on a failure

  // Out-of-range coordinates and an SA whose mask bit is clear read 0.
  t = navi21_topology();
  CHECK_EQ(info_cu_bitmap(t, 4, 0), 0);
  CHECK_EQ(info_cu_bitmap(t, 0, 2), 0);
  t.active_sa_mask &= ~1u;
  CHECK_EQ(info_cu_bitmap(t, 0, 0), 0);
  CHECK_EQ(info_cu_bitmap(t, 0, 1), 0x3FF);
}

void test_blocks() {
  const core::AmdInfoBlock gfx = info_gfx_block(v(10, 3, 0), true);
  CHECK(gfx.present && gfx.valid);
  CHECK_EQ(gfx.major, 10);
  CHECK_EQ(gfx.minor, 3);
  CHECK_EQ(gfx.discovery, 0x0A0300);
  CHECK_EQ(gfx.instances, 1);
  const core::AmdInfoBlock gfx_down = info_gfx_block(v(10, 3, 4), false);
  CHECK(gfx_down.present && !gfx_down.valid);
  CHECK_EQ(gfx_down.discovery, 0x0A0304);
  CHECK(!info_gfx_block(IpVersion{}, true).present);

  const ChipInfo* n21 = chip_info(Chip::kNavi21);
  const ChipInfo* n24 = chip_info(Chip::kNavi24);
  if (!n21 || !n24) return;
  const core::AmdInfoBlock sdma = info_sdma_block(*n21, v(5, 2, 0), true);
  CHECK(sdma.present && sdma.valid);
  CHECK_EQ(sdma.major, 5);
  CHECK_EQ(sdma.minor, 2);
  CHECK_EQ(sdma.instances, 4);
  CHECK_EQ(sdma.discovery, 0x050200);
  CHECK_EQ(info_sdma_block(*n24, v(5, 2, 5), true).instances, 1);

  const core::AmdInfoBlock vcn = info_vcn_block(v(3, 0, 0), 2, true);
  CHECK(vcn.present && vcn.valid);
  CHECK_EQ(vcn.major, 3);
  CHECK_EQ(vcn.minor, 0);
  CHECK_EQ(vcn.instances, 2);
  CHECK(!info_vcn_block(v(3, 0, 0), 0, true).present);   // every instance harvested

  const core::AmdInfoBlock jpeg = info_jpeg_block(Chip::kNavi21, v(3, 0, 0), 2, true);
  CHECK(jpeg.present && jpeg.valid);
  CHECK_EQ(jpeg.instances, 2);
  CHECK_EQ(jpeg.rings_per_instance, 1);
  const core::AmdInfoBlock no_jpeg = info_jpeg_block(Chip::kNavi24, v(3, 0, 0), 1, true);   // 13: Navi 24 has none
  CHECK(!no_jpeg.present && !no_jpeg.valid);
  CHECK_EQ(no_jpeg.instances, 0);
}

void test_firmware() {
  CpFirmwareVersions fw;
  fw.me = 0x4A;
  fw.pfp = 0x5B;
  fw.mec = 0x6C;
  fw.me_feature = 0x23;
  auto me = info_cp_firmware(fw, core::InfoFirmware::kMe);
  CHECK(me.has_value());
  if (me) {
    CHECK_EQ(me->version, 0x4A);
    CHECK_EQ(me->feature, 0x23);
  }
  auto pfp = info_cp_firmware(fw, core::InfoFirmware::kPfp);
  CHECK(pfp.has_value() && pfp->version == 0x5B);
  auto mec1 = info_cp_firmware(fw, core::InfoFirmware::kMec1);
  auto mec2 = info_cp_firmware(fw, core::InfoFirmware::kMec2);
  CHECK(mec1.has_value() && mec1->version == 0x6C);
  CHECK(mec2.has_value() && mec2->version == 0x6C);
  CHECK(!info_cp_firmware(fw, core::InfoFirmware::kSos).has_value());
  CHECK(!info_cp_firmware(fw, core::InfoFirmware::kCe).has_value());
}

void test_video() {
  CHECK_EQ(info_codec_index(VideoCodec::kMpeg2), 0);
  CHECK_EQ(info_codec_index(VideoCodec::kMpeg4), 1);
  CHECK_EQ(info_codec_index(VideoCodec::kVc1), 2);
  CHECK_EQ(info_codec_index(VideoCodec::kH264), 3);
  CHECK_EQ(info_codec_index(VideoCodec::kHevc), 4);
  CHECK_EQ(info_codec_index(VideoCodec::kJpeg), 5);
  CHECK_EQ(info_codec_index(VideoCodec::kVp9), 6);
  CHECK_EQ(info_codec_index(VideoCodec::kAv1), 7);
  CHECK_EQ(info_codec_index(static_cast<VideoCodec>(200)), 8);

  VideoCaps caps;
  CHECK(video_caps(v(3, 0, 0), false, &caps));
  core::AmdInfoVideoCodec out[8];
  auto n = info_video_codecs(caps.decode, ArrayView<core::AmdInfoVideoCodec>(out, 8));
  CHECK(n.has_value() && *n == 8);
  CHECK_EQ(out[2].type, 3);   // H.264
  CHECK_EQ(out[2].max_width, 4096);
  CHECK_EQ(out[2].max_height, 4096);
  CHECK_EQ(out[2].max_pixels_per_frame, 4096u * 4096u);
  CHECK_EQ(out[2].max_level, 52);
  CHECK_EQ(out[4].type, 4);   // HEVC level index 186
  CHECK_EQ(out[4].max_level, 186);
  CHECK_EQ(out[7].type, 7);   // AV1
  CHECK_EQ(out[7].max_pixels_per_frame, 8192u * 4352u);

  // Harvested instance 0: no AV1.
  CHECK(video_caps(v(3, 0, 0), true, &caps));
  n = info_video_codecs(caps.decode, ArrayView<core::AmdInfoVideoCodec>(out, 8));
  CHECK(n.has_value() && *n == 7);
  // Navi 24: no encoder, an empty list.
  CHECK(video_caps(v(3, 0, 33), false, &caps));
  n = info_video_codecs(caps.encode, ArrayView<core::AmdInfoVideoCodec>(out, 8));
  CHECK(n.has_value() && *n == 0);
  // Too small an output: refused, nothing written.
  CHECK(video_caps(v(3, 1, 1), false, &caps));
  core::AmdInfoVideoCodec small[2] = {};
  small[0].type = 99;
  CHECK(!info_video_codecs(caps.decode, ArrayView<core::AmdInfoVideoCodec>(small, 2)).has_value());
  CHECK_EQ(small[0].type, 99);
}

}  // namespace

int main() {
  test_navi21();
  test_apus();
  test_refusals();
  test_blocks();
  test_firmware();
  test_video();
  if (g_failed) {
    printf("AmdNavi2xInfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xInfoTest: all passed\n");
  return 0;
}
