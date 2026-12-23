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

// Host test of the AMD video unit's per-stream buffer sizes (AmdVideoSurfaces) against docs/Hardware/AMD/VideoCodecs.md section 9.3:
// decode context sizes, DPB alignment, encoder session alignment and the encoder DPB / metadata layouts, every value worked out by hand
// below, and the refusals of out-of-range input.
#include <stdio.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoSurfaces.hpp"

using namespace hardware::amd_video;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = %llu, expected %llu\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_decode_contexts() {
  uint64_t bytes = 0;
  // H.264 1920x1080, 17 refs: 120 x 68 MBs x 192 = 1 566 720 (already 256-aligned), x 17.
  CHECK(avc_context_bytes(1920, 1080, 17, &bytes));
  CHECK_EQ(bytes, 26634240);
  // A size that needs the 256 alignment: 16x16, one MB: 192 -> 256.
  CHECK(avc_context_bytes(16, 16, 2, &bytes));
  CHECK_EQ(bytes, 512);
  // HEVC 8-bit: (2175 / 16) x (1335 / 16) x 16 x 17 + 52 KiB = 135 x 83 x 16 x 17 + 53248.
  CHECK(hevc_context_bytes(1920, 1080, 17, false, &bytes));
  CHECK_EQ(bytes, 3101008);
  // HEVC 10-bit: 1920 x 1088, wctb 30, hctb 17, row 7680, m = ceil(8704 / 2048) = 5:
  // 17 x 7680 x 17 + 256 x 96 + 2 x (5 x 4096 + 1024).
  CHECK(hevc_context_bytes(1920, 1080, 17, true, &bytes));
  CHECK_EQ(bytes, 2287104);
  // VP9.
  CHECK(vp9_context_bytes(VcnModel::Vcn20, false, &bytes));
  CHECK_EQ(bytes, 11520 + 557056 + 10027008 + 262144);
  CHECK(vp9_context_bytes(VcnModel::Vcn40, true, &bytes));
  CHECK_EQ(bytes, 11520 + 557056 + 10027008 + 262144 + 65536);
  CHECK(vp9_context_bytes(VcnModel::Vcn10, false, &bytes));
  CHECK_EQ(bytes, 11520 + 262144 + 4718592 + 65536);
  CHECK(!vp9_context_bytes(VcnModel::None, false, &bytes));
  // AV1: the document's three results.
  CHECK_EQ(av1_context_bytes(Av1ContextVersion::V0), 36416512);
  CHECK_EQ(av1_context_bytes(Av1ContextVersion::V1), 36389888);
  CHECK_EQ(av1_context_bytes(Av1ContextVersion::V2), 36688896);
  CHECK(av1_context_version(VcnModel::Vcn30).value() == Av1ContextVersion::V0);
  CHECK(av1_context_version(VcnModel::Vcn40).value() == Av1ContextVersion::V1);
  CHECK(av1_context_version(VcnModel::Vcn403).value() == Av1ContextVersion::V1);
  CHECK(av1_context_version(VcnModel::Vcn50).value() == Av1ContextVersion::V2);
  CHECK(av1_context_version(VcnModel::Vcn502).value() == Av1ContextVersion::V2);
  CHECK(!av1_context_version(VcnModel::Vcn20).has_value() && !av1_context_version(VcnModel::Vcn10).has_value());
  CHECK_EQ(kDecodeSessionContextBytes, 131072);
  // Refusals: sizes and reference counts out of range.
  CHECK(!avc_context_bytes(0, 16, 1, &bytes) && !avc_context_bytes(16, 16385, 1, &bytes));
  CHECK(!avc_context_bytes(16, 16, 0, &bytes) && !avc_context_bytes(16, 16, 18, &bytes));
  CHECK(!hevc_context_bytes(16384 + 1, 16, 1, true, &bytes) && !hevc_context_bytes(16, 16, 0, false, &bytes));
  // The largest accepted input stays exact (no wrap): 16384 x 16384, 17 refs.
  CHECK(avc_context_bytes(16384, 16384, 17, &bytes));
  CHECK_EQ(bytes, uint64_t{17} * 1024 * 1024 * 192);
}

void test_dpb_alignment() {
  CHECK_EQ(uvd_dpb_alignment(UvdModel::Uvd42), 16);
  CHECK_EQ(uvd_dpb_alignment(UvdModel::Uvd60), 16);
  CHECK_EQ(uvd_dpb_alignment(UvdModel::Uvd70), 32);
  CHECK_EQ(vcn_dpb_alignment(VcnModel::Vcn10, DecodeCodec::Hevc10, 1920), 32);   // before VCN 2
  CHECK_EQ(vcn_dpb_alignment(VcnModel::Vcn20, DecodeCodec::Hevc10, 1920), 64);
  CHECK_EQ(vcn_dpb_alignment(VcnModel::Vcn30, DecodeCodec::Vp9, 33), 64);
  CHECK_EQ(vcn_dpb_alignment(VcnModel::Vcn30, DecodeCodec::Av1, 32), 32);        // narrow
  CHECK_EQ(vcn_dpb_alignment(VcnModel::Vcn40, DecodeCodec::Avc, 1920), 32);
  CHECK_EQ(vcn_dpb_alignment(VcnModel::Vcn40, DecodeCodec::Hevc, 1920), 32);
  CHECK_EQ(vcn_dpb_alignment(VcnModel::Vcn50, DecodeCodec::Avc, 16), 64);        // VCN 5 always 64
  CHECK_EQ(vcn_dpb_alignment(VcnModel::Vcn501, DecodeCodec::Other, 16), 64);
}

void test_encode_alignment() {
  auto a = encode_alignment(EncodeEngine::Vce, EncodeCodec::H264, {});
  CHECK(a.has_value() && a.value().width == 16 && a.value().height == 16);
  CHECK(!encode_alignment(EncodeEngine::Vce, EncodeCodec::Hevc, {}).has_value());
  a = encode_alignment(EncodeEngine::UvdEnc, EncodeCodec::Hevc, {});
  CHECK(a.has_value() && a.value().width == 64 && a.value().height == 16);
  CHECK(!encode_alignment(EncodeEngine::UvdEnc, EncodeCodec::H264, {}).has_value());
  a = encode_alignment(EncodeEngine::Vcn, EncodeCodec::H264, {1, 0, 0});
  CHECK(a.has_value() && a.value().width == 16 && a.value().height == 16);
  a = encode_alignment(EncodeEngine::Vcn, EncodeCodec::Hevc, {3, 0, 0});
  CHECK(a.has_value() && a.value().width == 64 && a.value().height == 16);
  CHECK(!encode_alignment(EncodeEngine::Vcn, EncodeCodec::Av1, {3, 0, 0}).has_value());
  a = encode_alignment(EncodeEngine::Vcn, EncodeCodec::Av1, {4, 0, 0});
  CHECK(a.has_value() && a.value().width == 64 && a.value().height == 16);
  a = encode_alignment(EncodeEngine::Vcn, EncodeCodec::Av1, {5, 0, 1});
  CHECK(a.has_value() && a.value().width == 8 && a.value().height == 2);
  a = encode_alignment(EncodeEngine::Vcn, EncodeCodec::Av1, {5, 3, 0});
  CHECK(a.has_value() && a.value().width == 1 && a.value().height == 1);
  CHECK(!encode_alignment(EncodeEngine::Vcn, EncodeCodec::H264, {0, 0, 0}).has_value());   // no VCN

  EncodeSessionSize s;
  CHECK(encode_session_size(EncodeEngine::Vcn, EncodeCodec::H264, {3, 0, 0}, 1920, 1080, &s) && s.width == 1920 && s.height == 1088);
  CHECK(encode_session_size(EncodeEngine::Vcn, EncodeCodec::Hevc, {3, 0, 0}, 1921, 1080, &s) && s.width == 1984 && s.height == 1088);
  // AV1 with height alignment 16: 1080 is a multiple of 8 but not of 16 -> 1082.
  CHECK(encode_session_size(EncodeEngine::Vcn, EncodeCodec::Av1, {4, 0, 0}, 1920, 1080, &s) && s.width == 1920 && s.height == 1082);
  CHECK(encode_session_size(EncodeEngine::Vcn, EncodeCodec::Av1, {4, 0, 0}, 1920, 1078, &s) && s.height == 1088);
  CHECK(encode_session_size(EncodeEngine::Vcn, EncodeCodec::Av1, {5, 0, 0}, 1919, 1079, &s) && s.width == 1920 && s.height == 1080);
  CHECK(encode_session_size(EncodeEngine::Vcn, EncodeCodec::Av1, {5, 3, 0}, 1919, 1079, &s) && s.width == 1919 && s.height == 1079);
  CHECK(!encode_session_size(EncodeEngine::Vcn, EncodeCodec::Av1, {3, 0, 0}, 1920, 1080, &s));
  CHECK(!encode_session_size(EncodeEngine::Vce, EncodeCodec::H264, {}, 0, 1080, &s));
  CHECK(!encode_session_size(EncodeEngine::Vce, EncodeCodec::H264, {}, 16385, 1080, &s));
}

void test_encode_dpb() {
  EncodeDpbLayout l;
  EncodeDpbParams p;
  // H.264 on VCN 3.0, 1920x1080, two pictures: 1920 x 1088, pitch 2048, luma 2048 x 1088, chroma half.
  p.vcn = {3, 0, 0}, p.codec = EncodeCodec::H264, p.width = 1920, p.height = 1080, p.pictures = 2;
  CHECK(encode_dpb_layout(p, &l));
  CHECK_EQ(l.aligned_width, 1920);
  CHECK_EQ(l.aligned_height, 1088);
  CHECK_EQ(l.pitch, 2048);
  CHECK_EQ(l.chroma_pitch, 2048);
  CHECK_EQ(l.luma_bytes, 2228224);
  CHECK_EQ(l.chroma_bytes, 1114112);
  CHECK(!l.has_colocated && !l.has_search_map && !l.has_sdb);
  CHECK_EQ(l.picture[0].luma, 0);
  CHECK_EQ(l.picture[0].chroma, 2228224);
  CHECK_EQ(l.picture[1].luma, 3342336);
  CHECK_EQ(l.dpb_bytes, 6684672);
  CHECK_EQ(l.metadata_bytes, 0);

  // With B frames: colocated = (align(120, 64) / 2) x 68 = 64 x 68 at the start.
  p.b_frames = true, p.pictures = 1;
  CHECK(encode_dpb_layout(p, &l));
  CHECK(l.has_colocated);
  CHECK_EQ(l.colocated_bytes, 4352);
  CHECK_EQ(l.picture[0].luma, 4352);
  CHECK_EQ(l.dpb_bytes, 4352 + 3342336);

  // HEVC 10-bit on VCN 4.0 with 2x pre-encode: search map (40 x 52 + 510) x 4 = 10360 -> 10496; RGB planes 1024 x 768 x 2 each.
  p = EncodeDpbParams{};
  p.vcn = {4, 0, 0}, p.codec = EncodeCodec::Hevc, p.width = 1920, p.height = 1080, p.pictures = 1, p.ten_bit = true;
  p.pre_encode_scale = 2;
  CHECK(encode_dpb_layout(p, &l));
  CHECK_EQ(l.pre_pitch, 1024);
  CHECK_EQ(l.pre_height, 768);
  CHECK_EQ(l.pre_input_pitch, 1024);
  CHECK(l.has_search_map);
  CHECK_EQ(l.search_map_bytes, 10496);
  CHECK_EQ(l.search_map, 0);
  CHECK_EQ(l.rgb[0], 10496);
  CHECK_EQ(l.rgb[1], 10496 + 1572864);
  CHECK_EQ(l.rgb[2], 10496 + 2 * 1572864);
  CHECK_EQ(l.picture[0].luma, 4729088);
  CHECK_EQ(l.picture[0].chroma, 4729088 + 4456448);
  CHECK_EQ(l.pre_picture[0].luma, 11413760);
  CHECK_EQ(l.pre_picture[0].chroma, 12986624);
  CHECK_EQ(l.dpb_bytes, 13773056);
  // The pre-encode pitch workaround: the input planes use the full pitch.
  p.preenc_pitch_workaround = true;
  CHECK(encode_dpb_layout(p, &l));
  CHECK_EQ(l.pre_input_pitch, 2048);
  CHECK_EQ(l.pre_input_plane_bytes, uint64_t{2048} * 768 * 2);

  // H.264 without B frames, 4x pre-encode on VCN 3: pre = ceil(480/16) x ceil(272/16) = 30 x 17, full = 120 x 68;
  // (510 x 4 + 8160) x 4 = 40800 -> 40960.
  p = EncodeDpbParams{};
  p.vcn = {3, 0, 0}, p.codec = EncodeCodec::H264, p.width = 1920, p.height = 1080, p.pictures = 1, p.pre_encode_scale = 4;
  CHECK(encode_dpb_layout(p, &l));
  CHECK_EQ(l.search_map_bytes, 40960);
  p.b_frames = true;   // H.264 with B frames has no search map
  CHECK(encode_dpb_layout(p, &l));
  CHECK(!l.has_search_map && l.has_colocated);

  // AV1 on VCN 3 is refused; on VCN 4 the super-block context comes before the pictures, each with its CDF and CDEF context.
  p = EncodeDpbParams{};
  p.vcn = {3, 0, 0}, p.codec = EncodeCodec::Av1, p.width = 1920, p.height = 1080, p.pictures = 1;
  CHECK(!encode_dpb_layout(p, &l));
  p.vcn = {4, 0, 0};
  CHECK(encode_dpb_layout(p, &l));
  CHECK(l.has_sdb);
  CHECK_EQ(l.sdb, 0);
  CHECK_EQ(l.picture[0].luma, 947200);
  CHECK_EQ(l.picture[0].av1_cdf, 947200 + 2228224 + 1114112);
  CHECK_EQ(l.picture[0].av1_cdef, 947200 + 2228224 + 1114112 + 22528);
  CHECK_EQ(l.dpb_bytes, 947200 + 2228224 + 1114112 + 22528 + 1536);

  // VCN 5.0.1 AV1: the DPB holds the super-block context and the pictures; metadata per picture 1024 + CDF + CDEF = 25088.
  p.vcn = {5, 0, 1};
  CHECK(encode_dpb_layout(p, &l));
  CHECK_EQ(l.chroma_pitch, 1024);
  CHECK_EQ(l.picture[0].luma, 947200);
  CHECK_EQ(l.dpb_bytes, 947200 + 2228224 + 1114112);
  CHECK_EQ(l.picture[0].metadata, 0);
  CHECK_EQ(l.picture[0].av1_cdf, 1024);
  CHECK_EQ(l.picture[0].av1_cdef, 1024 + 22528);
  CHECK_EQ(l.metadata_bytes, 25088);

  // VCN 5 H.264 with B frames, two pictures: metadata block 1024 + 4352 = 5376 (already 256-aligned) each.
  p = EncodeDpbParams{};
  p.vcn = {5, 0, 1}, p.codec = EncodeCodec::H264, p.width = 1920, p.height = 1080, p.pictures = 2, p.b_frames = true;
  CHECK(encode_dpb_layout(p, &l));
  CHECK_EQ(l.picture[0].colocated, 1024);
  CHECK_EQ(l.picture[1].metadata, 5376);
  CHECK_EQ(l.metadata_bytes, 10752);
  // VCN 5.0.0 has no search map; VCN 5.0.1 and 5.3: full x 8 (H.264) or full x 24.
  p.b_frames = false, p.pre_encode_scale = 2, p.pictures = 1;
  p.vcn = {5, 0, 0};
  CHECK(encode_dpb_layout(p, &l));
  CHECK(!l.has_search_map);
  CHECK_EQ(l.picture[0].metadata, 0);
  p.vcn = {5, 3, 0};
  CHECK(encode_dpb_layout(p, &l));
  CHECK_EQ(l.search_map_bytes, 8160 * 8);
  CHECK_EQ(l.picture[0].metadata, 8160 * 8);
  CHECK_EQ(l.pre_picture[0].metadata, 8160 * 8 + 1024);
  p.codec = EncodeCodec::Hevc;   // full = 30 x 17 = 510; 510 x 24 = 12240 -> 12288
  CHECK(encode_dpb_layout(p, &l));
  CHECK_EQ(l.search_map_bytes, 12288);

  // Refusals.
  p = EncodeDpbParams{};
  p.vcn = {3, 0, 0}, p.width = 1920, p.height = 1080, p.pictures = 0;
  CHECK(!encode_dpb_layout(p, &l));
  p.pictures = kEncodeMaxReconstructed + 1;
  CHECK(!encode_dpb_layout(p, &l));
  p.pictures = kEncodeMaxReconstructed;
  CHECK(encode_dpb_layout(p, &l));
  CHECK_EQ(l.dpb_bytes, uint64_t{kEncodeMaxReconstructed} * 3342336);
  p.pre_encode_scale = 3;
  CHECK(!encode_dpb_layout(p, &l));
  p.pre_encode_scale = 0, p.width = 0;
  CHECK(!encode_dpb_layout(p, &l));
  p.width = 16, p.vcn = {0, 0, 0};
  CHECK(!encode_dpb_layout(p, &l));
  // The largest accepted input stays exact: 16384 x 16384 10-bit HEVC, 34 pictures, 4x pre-encode.
  p = EncodeDpbParams{};
  p.vcn = {4, 0, 0}, p.codec = EncodeCodec::Hevc, p.width = 16384, p.height = 16384, p.pictures = kEncodeMaxReconstructed;
  p.ten_bit = true, p.pre_encode_scale = 4;
  CHECK(encode_dpb_layout(p, &l));
  CHECK_EQ(l.luma_bytes, uint64_t{16384} * 16384 * 2);
  CHECK(l.dpb_bytes > uint64_t{34} * 16384 * 16384 * 3);
}

}  // namespace

int main() {
  test_decode_contexts();
  test_dpb_alignment();
  test_encode_alignment();
  test_encode_dpb();
  if (g_failed == 0) printf("AmdVideoSurfacesTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
