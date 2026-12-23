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

// Host test of the AMD video engine catalogue (AmdVideoCatalog) against docs/Hardware/AMD/VideoCodecs.md sections 1, 4.2, 4.3, 8.1 and 17:
// every expected value below was read from the document's tables by hand.
#include <stdio.h>
#include <string.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"

using namespace hardware;
using namespace hardware::amd_video;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr IpVersion V(uint8_t a, uint8_t b, uint8_t c) { return IpVersion{a, b, c}; }

bool name_is(bool ok, const FirmwareName& name, const char* expected) { return ok && strcmp(name.c_str(), expected) == 0; }

void test_chips() {
  CHECK(chip_video(Chip::Tahiti).uvd == V(3, 1, 0) && chip_video(Chip::Tahiti).vce == V(1, 0, 0));
  CHECK(chip_video(Chip::Oland).uvd.present() && !chip_video(Chip::Oland).vce.present());   // Oland: UVD 3.1 only
  CHECK(!chip_video(Chip::Hainan).uvd.present() && !chip_video(Chip::Hainan).vce.present());
  CHECK(chip_video(Chip::Aruba).radeon_only && chip_video(Chip::Aruba).vce == V(1, 0, 0));
  CHECK(chip_video(Chip::Kaveri).uvd == V(4, 2, 0) && chip_video(Chip::Kaveri).vce == V(2, 0, 0));
  CHECK(chip_video(Chip::Tonga).uvd == V(5, 0, 0) && chip_video(Chip::Tonga).vce == V(3, 0, 0));
  CHECK(chip_video(Chip::Carrizo).vce == V(3, 1, 0) && chip_video(Chip::Stoney).uvd == V(6, 2, 0));
  CHECK(chip_video(Chip::VegaM).uvd == V(6, 3, 0) && chip_video(Chip::VegaM).vce == V(3, 4, 0));
  CHECK(chip_video(Chip::Vega20).uvd == V(7, 2, 0) && chip_video(Chip::Vega20).uvd_instances == 2 && chip_video(Chip::Vega20).vce == V(4, 1, 0));
  CHECK(chip_video(Chip::Arcturus).vcn == V(2, 5, 0) && chip_video(Chip::Arcturus).vcn_instances == 2);
  CHECK(chip_video(Chip::CyanSkillfish).vcn_instances == 0);
  CHECK(chip_video(Chip::BeigeGoby).vcn == V(3, 0, 33) && !chip_video(Chip::BeigeGoby).jpeg.present());
  CHECK(strcmp(chip_name(Chip::Mendocino), "Mendocino") == 0);
}

void test_models() {
  CHECK(uvd_model(V(3, 1, 0)) == UvdModel::Uvd31 && uvd_model(V(4, 2, 0)) == UvdModel::Uvd42 && uvd_model(V(6, 3, 0)) == UvdModel::Uvd60);
  CHECK(uvd_model(V(7, 2, 0)) == UvdModel::Uvd70 && uvd_model(V(8, 0, 0)) == UvdModel::None);
  CHECK(vce_model(V(3, 4, 0)) == VceModel::Vce30 && vce_model(V(4, 1, 0)) == VceModel::Vce40 && vce_model(V(5, 0, 0)) == VceModel::None);
  CHECK(vcn_model(V(1, 0, 1)) == VcnModel::Vcn10);
  CHECK(vcn_model(V(2, 0, 0)) == VcnModel::Vcn20 && vcn_model(V(2, 0, 2)) == VcnModel::Vcn20 && vcn_model(V(2, 2, 0)) == VcnModel::Vcn20);
  CHECK(vcn_model(V(2, 0, 3)) == VcnModel::None);   // Cyan Skillfish (quirk 11)
  CHECK(vcn_model(V(2, 6, 0)) == VcnModel::Vcn25 && vcn_model(V(3, 1, 2)) == VcnModel::Vcn30);
  CHECK(vcn_model(V(4, 0, 4)) == VcnModel::Vcn40 && vcn_model(V(4, 0, 3)) == VcnModel::Vcn403 && vcn_model(V(4, 0, 6)) == VcnModel::Vcn405);
  CHECK(vcn_model(V(4, 0, 1)) == VcnModel::None);
  CHECK(vcn_model(V(5, 0, 0)) == VcnModel::Vcn50 && vcn_model(V(5, 3, 0)) == VcnModel::Vcn50 && vcn_model(V(5, 0, 1)) == VcnModel::Vcn501);
  CHECK(vcn_model(V(5, 0, 2)) == VcnModel::Vcn502 && vcn_model(V(6, 0, 0)) == VcnModel::None);
  CHECK(jpeg_model(V(3, 0, 33)) == JpegModel::None && jpeg_model(V(3, 0, 0)) == JpegModel::Jpeg30);
  CHECK(jpeg_model(V(5, 3, 0)) == JpegModel::Jpeg53 && jpeg_model(V(5, 0, 2)) == JpegModel::Jpeg501 && jpeg_model(V(1, 0, 0)) == JpegModel::Jpeg10);

  const VcnTraits t403 = vcn_traits(V(4, 0, 3));
  CHECK(t403.unified_queue && t403.jpeg_rings == 8 && t403.jpeg_per_instance && t403.normalized_offsets && t403.mmsch == MmschVersion::V4_0_3);
  const VcnTraits t501 = vcn_traits(V(5, 0, 1));
  CHECK(t501.jpeg_rings == 10 && t501.mmsch == MmschVersion::V5 && t501.smu_tile_power);
  const VcnTraits t30 = vcn_traits(V(3, 0, 33));
  CHECK(t30.encode_rings == 0 && t30.jpeg_rings == 0 && t30.decode_ring);
  CHECK(vcn_traits(V(3, 0, 0)).encode_rings == 2 && vcn_traits(V(3, 0, 0)).mmsch == MmschVersion::V3);
  CHECK(vcn_traits(V(1, 0, 0)).mmsch == MmschVersion::None && !vcn_traits(V(1, 0, 0)).doorbells);
  CHECK(vcn_traits(V(2, 5, 0)).mmsch == MmschVersion::V1_1 && vcn_traits(V(2, 0, 0)).mmsch == MmschVersion::V2);
  CHECK(vcn_traits(V(4, 0, 5)).ipx_dldo && vcn_traits(V(5, 0, 0)).ipx_dldo && !vcn_traits(V(4, 0, 0)).ipx_dldo);
  CHECK(vcn_traits(V(4, 0, 0)).mmsch == MmschVersion::V4);
}

void test_harvest() {
  CHECK(instance_harvested(0x2) && !instance_harvested(0x1) && !instance_harvested(0));
  CHECK(vce_fuse_from_apu_macro(0x18000000) == 3 && vce_fuse_from_apu_macro(0x08000000) == 1 && vce_fuse_from_apu_macro(0x07FFFFFF) == 0);
  CHECK(vce_harvest(Chip::Fiji, 0) == kVceHarvestPipe1 && vce_harvest(Chip::Stoney, 1) == kVceHarvestPipe1);
  CHECK(vce_harvest(Chip::Polaris10, 0) == kVceHarvestPipe1 && vce_harvest(Chip::Polaris11, 1) == kVceHarvestPipe0);
  CHECK(vce_harvest(Chip::VegaM, 3) == 3 && vce_harvest(Chip::Tonga, 0) == 0 && vce_harvest(Chip::Carrizo, 2) == 2);
  CHECK(vce_harvest(Chip::Tahiti, 3) == 0);
  CHECK(vcn_queue_disable(0x80).encode && !vcn_queue_disable(0x80).decode);
  CHECK(vcn_queue_disable(0x40).decode && !vcn_queue_disable(0x40).encode && vcn_queue_disable(0xC5).unified());
  const PolarisUvd off = polaris_uvd(true, 0);
  CHECK(!off.uvd && !off.encode_rings);
  CHECK(polaris_uvd(false, 0).encode_rings);   // a version of 0 counts as supported
  CHECK(polaris_uvd(false, (1u << 24) | (130u << 16) | (16u << 8)).encode_rings);
  CHECK(!polaris_uvd(false, (1u << 24) | (130u << 16) | (15u << 8)).encode_rings);
}

void test_caps() {
  const CapsPair tahiti = video_caps(Chip::Tahiti);
  CHECK(tahiti.decode[CapsCodec::Avc].valid && tahiti.decode[CapsCodec::Avc].max_width == 2048 && tahiti.decode[CapsCodec::Avc].max_level == 41);
  CHECK(tahiti.decode.valid_count() == 4 && tahiti.encode.valid_count() == 1 && tahiti.encode[CapsCodec::Avc].max_height == 1152);
  CHECK(video_caps(Chip::Oland).encode.valid_count() == 0 && video_caps(Chip::Hainan).decode.valid_count() == 0);
  CHECK(video_caps(Chip::Topaz).decode.valid_count() == 0);
  const CapsPair tonga = video_caps(Chip::Tonga);
  CHECK(tonga.decode[CapsCodec::Mpeg2].max_width == 1920 && tonga.decode[CapsCodec::Avc].max_level == 52 && !tonga.decode[CapsCodec::Hevc].valid);
  CHECK(tonga.encode[CapsCodec::Avc].max_height == 2304);
  const CapsPair fiji = video_caps(Chip::Fiji);
  CHECK(fiji.decode[CapsCodec::Hevc].max_level == 186 && fiji.decode[CapsCodec::Jpeg].valid && fiji.encode.valid_count() == 1);
  const CapsPair polaris = video_caps(Chip::Polaris10);
  CHECK(polaris.encode[CapsCodec::Hevc].valid && polaris.encode[CapsCodec::Avc].max_height == 4096 && polaris.decode[CapsCodec::Jpeg].valid);
  const CapsPair vega = video_caps(Chip::Vega10);
  CHECK(vega.decode.valid_count() == 5 && !vega.decode[CapsCodec::Jpeg].valid && vega.encode.valid_count() == 2);
  const CapsPair raven = video_caps(Chip::Raven);
  CHECK(raven.decode[CapsCodec::Jpeg].max_width == 8192 && raven.decode[CapsCodec::Vp9].max_width == 4096);
  const CapsPair navi = video_caps(Chip::Navi10);
  CHECK(navi.decode[CapsCodec::Hevc].max_height == 4352 && navi.decode[CapsCodec::Vp9].valid && !navi.decode[CapsCodec::Av1].valid);
  const CapsPair renoir = video_caps(Chip::Renoir);
  CHECK(renoir.decode[CapsCodec::Jpeg].max_width == 16384 && renoir.decode[CapsCodec::Hevc].max_width == 8192);
  CHECK(renoir.decode[CapsCodec::Mpeg2].valid && renoir.decode[CapsCodec::Avc].max_pixels_per_frame == 4096u * 4096u);

  CapsPair caps;
  CHECK(video_caps(V(3, 0, 0), 0, 0, &caps) && caps.decode[CapsCodec::Av1].valid && caps.encode[CapsCodec::Hevc].max_width == 8192);
  CHECK(video_caps(V(3, 0, 0), 1, 0, &caps) && !caps.decode[CapsCodec::Av1].valid && caps.decode[CapsCodec::Mpeg2].valid);
  CHECK(video_caps(V(3, 1, 1), 0, 0, &caps) && !caps.decode[CapsCodec::Mpeg2].valid && caps.decode[CapsCodec::Av1].valid);
  CHECK(video_caps(V(3, 0, 33), 0, 0, &caps) && caps.decode.valid_count() == 3 && caps.encode.valid_count() == 0);
  CHECK(video_caps(V(4, 0, 0), 0, 0, &caps) && caps.encode[CapsCodec::Av1].valid && caps.decode.valid_count() == 5);
  CHECK(video_caps(V(4, 0, 2), 1, 0, &caps) && !caps.encode[CapsCodec::Av1].valid && !caps.decode[CapsCodec::Av1].valid);
  CHECK(video_caps(V(4, 0, 3), 0, 0, &caps) && caps.encode.valid_count() == 0 && caps.decode[CapsCodec::Av1].valid);
  CHECK(video_caps(V(5, 0, 0), 1, 0, &caps) && caps.encode[CapsCodec::Av1].valid);   // no instance split on 5.0
  CHECK(video_caps(V(5, 0, 1), 0, 0, &caps) && caps.encode.valid_count() == 0);
  CHECK(!video_caps(V(2, 0, 3), 0, 0, &caps) && !video_caps(V(9, 9, 9), 0, 0, &caps));
  CHECK(video_caps(V(4, 0, 0), 0, kCodecDisableAv1 | kCodecDisableH264, &caps));
  CHECK(!caps.decode[CapsCodec::Av1].valid && !caps.decode[CapsCodec::Avc].valid && !caps.encode[CapsCodec::Avc].valid);
  CHECK(caps.decode[CapsCodec::Hevc].valid && caps.decode[CapsCodec::Vp9].valid);
  CHECK(video_caps(V(4, 0, 0), 0, kCodecDisableVp9 | kCodecDisableHevc, &caps) && !caps.decode[CapsCodec::Vp9].valid && !caps.encode[CapsCodec::Hevc].valid);
  CHECK(ib_alignment(HwIp::Uvd).size_bytes == 64 && ib_alignment(HwIp::VcnEnc).size_bytes == 4 && ib_alignment(HwIp::Vce).start_bytes == 256);
}

uint32_t db(IpVersion v, RingKind k, uint32_t j, uint32_t ring, bool sriov) {
  const Optional<uint32_t> index = doorbell_index(v, k, j, ring, sriov, 0x100);
  return index.has_value() ? index.value() : 0xFFFFFFFFu;
}

void test_doorbells() {
  constexpr uint32_t D = 0x100, kNo = 0xFFFFFFFFu;
  CHECK_EQ(db(V(1, 0, 0), RingKind::Decode, 0, 0, false), kNo);
  CHECK_EQ(db(V(2, 0, 0), RingKind::Decode, 0, 0, false), D);
  CHECK_EQ(db(V(2, 0, 0), RingKind::Encode, 0, 1, false), D + 3);
  CHECK_EQ(db(V(2, 0, 0), RingKind::Encode, 0, 0, true), D + 1);
  CHECK_EQ(db(V(2, 0, 0), RingKind::Encode, 0, 1, true), kNo);   // one encode ring under SR-IOV (quirk 22)
  CHECK_EQ(db(V(2, 0, 0), RingKind::Jpeg, 0, 0, false), D + 1);
  CHECK_EQ(db(V(2, 0, 0), RingKind::Jpeg, 0, 0, true), kNo);
  CHECK_EQ(db(V(2, 5, 0), RingKind::Decode, 1, 0, false), D + 8);
  CHECK_EQ(db(V(2, 5, 0), RingKind::Decode, 1, 0, true), D + 2);
  CHECK_EQ(db(V(2, 6, 0), RingKind::Encode, 1, 1, false), D + 2 + 1 + 8);
  CHECK_EQ(db(V(2, 6, 0), RingKind::Encode, 1, 1, true), D + 1 + 1 + 2);
  CHECK_EQ(db(V(2, 5, 0), RingKind::Jpeg, 1, 0, true), D + 1 + 8);
  CHECK_EQ(db(V(3, 0, 0), RingKind::Decode, 1, 0, true), D + 3);           // D + j * (nenc + 1)
  CHECK_EQ(db(V(3, 0, 0), RingKind::Encode, 1, 0, true), D + 3 + 1);
  CHECK_EQ(db(V(3, 0, 0), RingKind::Encode, 1, 1, false), D + 2 + 1 + 8);
  CHECK_EQ(db(V(3, 0, 0), RingKind::Jpeg, 0, 0, false), D + 1);
  CHECK_EQ(db(V(3, 0, 33), RingKind::Encode, 0, 0, false), kNo);
  CHECK_EQ(db(V(4, 0, 0), RingKind::Unified, 1, 0, false), D + 2 + 8);
  CHECK_EQ(db(V(4, 0, 0), RingKind::Unified, 1, 0, true), D + 2 + 1);
  CHECK_EQ(db(V(4, 0, 0), RingKind::Jpeg, 0, 0, true), D + 4);
  CHECK_EQ(db(V(4, 0, 0), RingKind::Encode, 0, 0, false), kNo);
  CHECK_EQ(db(V(4, 0, 5), RingKind::Jpeg, 1, 0, false), D + 1 + 8);
  CHECK_EQ(db(V(5, 3, 0), RingKind::Jpeg, 1, 0, false), D + 1);
  CHECK_EQ(db(V(4, 0, 3), RingKind::Unified, 2, 0, false), D + 18);
  CHECK_EQ(db(V(4, 0, 3), RingKind::Unified, 2, 0, true), D + 64);
  CHECK_EQ(db(V(4, 0, 3), RingKind::Jpeg, 1, 7, false), D + 1 + 7 + 9);
  CHECK_EQ(db(V(4, 0, 3), RingKind::Jpeg, 1, 3, true), D + 4 + 3 + 32);
  CHECK_EQ(db(V(4, 0, 3), RingKind::Jpeg, 1, 4, true), D + 8 + 4 + 32);
  CHECK_EQ(db(V(4, 0, 3), RingKind::Jpeg, 0, 8, false), kNo);
  CHECK_EQ(db(V(5, 0, 1), RingKind::Unified, 3, 0, false), D + 33);
  CHECK_EQ(db(V(5, 0, 2), RingKind::Jpeg, 1, 9, false), D + 1 + 9 + 11);
  CHECK_EQ(db(V(5, 0, 1), RingKind::Jpeg, 1, 9, true), D + 2 + 9 + 32);
  CHECK_EQ(db(V(5, 0, 1), RingKind::Unified, 4, 0, false), kNo);
}

void test_interrupts() {
  Optional<IhSource> s = ring_interrupt(EngineKind::Uvd, V(4, 2, 0), RingKind::Decode, 0, 0);
  CHECK(s.has_value() && s.value().source == 124 && s.value().client == IhClient::Legacy);
  s = ring_interrupt(EngineKind::Uvd, V(6, 3, 0), RingKind::Encode, 0, 1);
  CHECK(s.has_value() && s.value().source == 120);
  CHECK(!ring_interrupt(EngineKind::Uvd, V(5, 0, 0), RingKind::Encode, 0, 0).has_value());
  s = ring_interrupt(EngineKind::Uvd, V(7, 2, 0), RingKind::Decode, 1, 0);
  CHECK(s.has_value() && s.value().client == IhClient::Uvd1 && s.value().source == 124);
  s = ring_interrupt(EngineKind::Vce, V(3, 4, 0), RingKind::Encode, 0, 2);
  CHECK(s.has_value() && s.value().source == 167 && s.value().src_data == 2 && s.value().client == IhClient::Legacy);
  CHECK(!ring_interrupt(EngineKind::Vce, V(2, 0, 0), RingKind::Encode, 0, 2).has_value());
  s = ring_interrupt(EngineKind::Vce, V(4, 0, 0), RingKind::Encode, 0, 1);
  CHECK(s.has_value() && s.value().client == IhClient::Vce0);
  s = ring_interrupt(EngineKind::Vcn, V(1, 0, 0), RingKind::Jpeg, 0, 0);
  CHECK(s.has_value() && s.value().source == 126);
  s = ring_interrupt(EngineKind::Vcn, V(2, 5, 0), RingKind::Jpeg, 1, 0);
  CHECK(s.has_value() && s.value().source == 153 && s.value().client == IhClient::Vcn1);
  s = ring_interrupt(EngineKind::Vcn, V(3, 0, 0), RingKind::Encode, 0, 1);
  CHECK(s.has_value() && s.value().source == 120);
  s = ring_interrupt(EngineKind::Vcn, V(4, 0, 0), RingKind::Unified, 1, 0);
  CHECK(s.has_value() && s.value().source == 119 && s.value().client == IhClient::Vcn1);
  s = ring_interrupt(EngineKind::Vcn, V(4, 0, 3), RingKind::Jpeg, 3, 2);
  CHECK(s.has_value() && s.value().source == 151 && s.value().client == IhClient::Vcn && s.value().instance_from_node);
  s = ring_interrupt(EngineKind::Vcn, V(5, 0, 1), RingKind::Jpeg, 0, 9);
  CHECK(s.has_value() && s.value().source == 178);
  s = ring_interrupt(EngineKind::Vcn, V(5, 0, 1), RingKind::Jpeg, 0, 7);
  CHECK(s.has_value() && s.value().source == 175);
  CHECK(!ring_interrupt(EngineKind::Vcn, V(4, 0, 0), RingKind::Decode, 0, 0).has_value());
  CHECK(has_poison_interrupts(V(2, 6, 0)) && !has_poison_interrupts(V(2, 5, 0)) && has_poison_interrupts(V(5, 0, 0)));
  CHECK(!has_poison_interrupts(V(3, 0, 0)));
}

void test_firmware_names() {
  FirmwareName name;
  CHECK(name_is(uvd_firmware_name(Chip::Tahiti, &name), name, "amdgpu/tahiti_uvd.bin"));
  CHECK(name_is(uvd_firmware_name(Chip::VegaM, &name), name, "amdgpu/vegam_uvd.bin"));
  CHECK(!uvd_firmware_name(Chip::Hainan, &name) && !uvd_firmware_name(Chip::Raven, &name));
  CHECK(name_is(vce_firmware_name(Chip::Pitcairn, &name), name, "amdgpu/vce_1_0_0.bin"));
  CHECK(name_is(vce_firmware_name(Chip::Vega20, &name), name, "amdgpu/vega20_vce.bin"));
  CHECK(!vce_firmware_name(Chip::Oland, &name));
  CHECK(name_is(vcn_firmware_name_for_chip(Chip::GreenSardine, &name), name, "amdgpu/green_sardine_vcn.bin"));
  CHECK(name_is(vcn_firmware_name_for_chip(Chip::Mendocino, &name), name, "amdgpu/vcn_3_1_2.bin"));
  CHECK(!vcn_firmware_name_for_chip(Chip::CyanSkillfish, &name));
  CHECK(name_is(vcn_firmware_name(V(4, 0, 5), 0, false, SigningVariant::Production, &name), name, "amdgpu/vcn_4_0_5.bin"));
  CHECK(name_is(vcn_firmware_name(V(4, 0, 6), 1, true, SigningVariant::Production, &name), name, "amdgpu/vcn_4_0_6_1.bin"));
  CHECK(name_is(vcn_firmware_name(V(4, 0, 6), 0, true, SigningVariant::Production, &name), name, "amdgpu/vcn_4_0_6.bin"));
  CHECK(name_is(vcn_firmware_name(V(5, 3, 0), 0, false, SigningVariant::PreProduction, &name), name, "amdgpu/vcn_5_3_0_p.bin"));
  CHECK(name_is(vcn_firmware_name(V(5, 3, 0), 0, false, SigningVariant::AlternateKey, &name), name, "amdgpu/vcn_5_3_0_l.bin"));
  CHECK(!vcn_firmware_name(V(5, 3, 0), 0, false, SigningVariant::Both, &name));
  CHECK(!vcn_firmware_name(V(5, 0, 0), 0, false, SigningVariant::PreProduction, &name));
  CHECK(!vcn_firmware_name(V(3, 0, 0), 0, false, SigningVariant::Production, &name));   // named by chip
}

}  // namespace

int main() {
  test_chips();
  test_models();
  test_harvest();
  test_caps();
  test_doorbells();
  test_interrupts();
  test_firmware_names();
  if (g_failed == 0) printf("AmdVideoCatalogTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
