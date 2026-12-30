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

// UVD decoding from user space on an R600/R700 (R600R700/AmdR600UvdMessages and AmdR600UvdCs; docs/Hardware/AMD/R600R700.md 13.2 and 17,
// the ruvd_msg layout of VideoCodecs.DecodeMessages.md): the DPB sizes worked by hand from the legacy formula, the NV12 target of both
// field modes, dt_surf_tile_config, the create/decode/destroy messages field by field for H.264 and VC-1 (simple, main, advanced), the
// IBs word by word, the stream handles; then ring 3 end to end on the made-up board (tests/FakeAmdR600Board.hpp, FakeAmdR600Uvd.hpp):
// a Mesa-shaped create checked by RadeonKmsCore's stream check over this chip's VCPU buffer, scheduled on the UVD ring and seen by the
// UVD model with its handle and size; decode IBs with every buffer; the decode clocks raised for the work and switched off after the
// idle second; the destroy messages when the client closes; refusals (not started, clocks failing, unknown handle, bad IB length, the
// segment rule); every truncated prefix and every single-bit flip of the IB and of the message going through the check.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <mutex>
#include <utility>
#include <vector>
#include "FakeAmdR600Board.hpp"
#include "FakeAmdR600Uvd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdMessages.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
namespace ud = hardware::amd_r600::uvd_decode;
using amd_radeon::RingIndex;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

uint32_t le32(const uint8_t* bytes, uint32_t offset) { uint32_t v; memcpy(&v, bytes + offset, 4); return v; }

AmdR600EngineConfig engine_with_banks(uint32_t banks) {
  AmdR600EngineConfig engine;
  engine.banks = banks;
  engine.tile_pipes = 2;
  engine.group_bytes = 256;
  return engine;
}

// RadeonKmsCore.md 13.1: the kernel's minimum DPB of a decode (written here from that table, on the 16-aligned size the message carries).
uint64_t kernel_image(uint64_t w, uint64_t h) { return (w * h + w * h / 2 + 1023) / 1024 * 1024; }
uint64_t h264_kernel_minimum(uint32_t width, uint32_t height) {
  const uint64_t w = (width + 15) / 16 * 16, h = (height + 15) / 16 * 16, wmb = w / 16, hmb = (h / 16 + 1) / 2 * 2;
  return 17 * kernel_image(w, h) + wmb * hmb * 17 * 192 + wmb * hmb * 32;
}
uint64_t vc1_kernel_minimum(uint32_t width, uint32_t height) {
  const uint64_t w = (width + 15) / 16 * 16, h = (height + 15) / 16 * 16, wmb = w / 16, hmb = (h / 16 + 1) / 2 * 2;
  const uint64_t larger = wmb > hmb ? wmb : hmb;
  return 3 * kernel_image(w, h) + wmb * hmb * 128 + wmb * 64 + wmb * 128 + (larger * 7 * 16 + 63) / 64 * 64;
}

void test_sizes() {
  uint32_t dpb = 0;
  // H.264 1920 x 1080 with 16 references: w 1920, h 1088, image 3133440, 120 x 68 macroblocks, refs 17.
  CHECK(ud::dpb_bytes(ud::Codec::H264, 1920, 1080, 16, &dpb) && dpb == 3133440u * 17 + 120u * 68 * 17 * 192 + 120u * 68 * 32);
  CHECK(dpb == 80163840u);
  // Fewer references still count 17.
  uint32_t few = 0;
  CHECK(ud::dpb_bytes(ud::Codec::H264, 1920, 1080, 2, &few) && few == dpb);
  // VC-1 720 x 480 with 2 references: image 519168 (518400 rounded to 1 KiB), 45 x 30 macroblocks, refs 5.
  CHECK(ud::dpb_bytes(ud::Codec::Vc1, 720, 480, 2, &dpb) && dpb == 519168u * 5 + 45u * 30 * 128 + 45u * 64 + 45u * 128 + 5056u);
  // VC-1 with more references: refs = max + 1.
  CHECK(ud::dpb_bytes(ud::Codec::Vc1, 720, 480, 6, &dpb) && dpb == 519168u * 7 + 45u * 30 * 128 + 45u * 64 + 45u * 128 + 5056u);
  // A height that is an odd number of macroblocks: hmb rounded to even (176 x 144: 11 x 9 -> 10).
  CHECK(ud::dpb_bytes(ud::Codec::H264, 176, 144, 1, &dpb) && dpb == 38912u * 17 + 11u * 10 * 17 * 192 + 11u * 10 * 32);
  // Each H.264 size at least the kernel's minimum (17 references).
  for (uint32_t w : {16u, 176u, 720u, 1280u, 1920u, 2048u}) {
    for (uint32_t h : {16u, 144u, 480u, 720u, 1088u, 1152u}) {
      CHECK(ud::dpb_bytes(ud::Codec::H264, w, h, 0, &dpb) && dpb >= h264_kernel_minimum(w, h));
      CHECK(ud::dpb_bytes(ud::Codec::Vc1, w, h, 0, &dpb) && dpb >= vc1_kernel_minimum(w, h));
    }
  }
  CHECK(!ud::dpb_bytes(ud::Codec::H264, 0, 16, 1, &dpb) && !ud::dpb_bytes(ud::Codec::H264, 2049, 16, 1, &dpb));
  CHECK(!ud::dpb_bytes(ud::Codec::H264, 16, 1153, 1, &dpb) && !ud::dpb_bytes(ud::Codec::Vc1, 16, 16, 33, &dpb));

  CHECK(ud::initial_bitstream_bytes(1920, 1088) == 1920u * 1088 * 2);
  uint64_t padded = 0;
  CHECK(ud::padded_bitstream_bytes(1, &padded) && padded == 128 && ud::padded_bitstream_bytes(256, &padded) && padded == 256);
  CHECK(ud::padded_bitstream_bytes(0, &padded) && padded == 0 && !ud::padded_bitstream_bytes(~0ull, &padded));
}

void test_target() {
  const AmdR600EngineConfig engine = engine_with_banks(4);
  ud::Target t;
  CHECK(ud::target_layout(1920, 1080, false, engine, &t));
  CHECK(t.width == 1920 && t.height == 1088 && !t.interlaced);
  CHECK(t.luma_pitch >= 1920 && t.luma_pitch % 256 == 0 && t.chroma_pitch >= 960 && t.chroma_pitch % 128 == 0);
  CHECK(t.luma_rows == 1088 && t.chroma_rows == 544);
  CHECK(t.luma_top == 0 && t.luma_bottom == 0 && t.chroma_bottom == t.chroma_top);
  CHECK(t.chroma_top >= uint64_t{t.luma_pitch} * 1088 && t.chroma_top % 256 == 0);
  CHECK(t.bytes == t.chroma_top + uint64_t{t.chroma_pitch} * 544 * 2);
  // Interlaced: two layers per plane, height aligned per field (540 -> 544), bottom one slice after top.
  ud::Target f;
  CHECK(ud::target_layout(1920, 1080, true, engine, &f));
  CHECK(f.interlaced && f.height == 1088 && f.luma_rows == 544 && f.chroma_rows == 272);
  CHECK(f.luma_bottom == uint64_t{f.luma_pitch} * 544 && f.chroma_bottom == f.chroma_top + uint64_t{f.chroma_pitch} * 272 * 2);
  CHECK(f.chroma_top >= 2 * f.luma_bottom && f.bytes == f.chroma_top + 2 * uint64_t{f.chroma_pitch} * 272 * 2);
  // Small and odd sizes.
  CHECK(ud::target_layout(1, 1, false, engine, &t) && t.width == 16 && t.height == 16 && t.luma_pitch % 256 == 0);
  CHECK(!ud::target_layout(0, 16, false, engine, &t) && !ud::target_layout(2050, 16, false, engine, &t));
  CHECK(!ud::target_layout(16, 1153, true, engine, &t));

  CHECK(ud::surface_tile_config(engine_with_banks(4)) == 1u << 9);
  CHECK(ud::surface_tile_config(engine_with_banks(8)) == 2u << 9);
  CHECK(ud::surface_tile_config(engine_with_banks(2)) == 0);
  CHECK(ud::surface_tile_config(engine_with_banks(16)) == 3u << 9);
  CHECK(ud::surface_tile_config(engine_with_banks(5)) == 2u << 9);   // any other count: 8
}

ud::H264Picture sample_h264() {
  ud::H264Picture p;
  p.profile_idc = 100;
  p.level_idc = 41;
  p.direct_8x8_inference = true;
  p.frame_mbs_only = true;
  p.transform_8x8_mode = true;
  p.deblocking_filter_control_present = true;
  p.weighted_bipred_idc = 2;
  p.entropy_coding_mode = true;
  p.log2_max_frame_num_minus4 = 5;
  p.pic_order_cnt_type = 0;
  p.log2_max_pic_order_cnt_lsb_minus4 = 2;
  p.chroma_format = 1;
  p.pic_init_qp_minus26 = -3;
  p.chroma_qp_index_offset = -2;
  p.second_chroma_qp_index_offset = 4;
  p.num_slice_groups_minus1 = 0;
  p.slice_group_change_rate_minus1 = 0x1234;
  for (int l = 0; l < 6; ++l) for (int i = 0; i < 16; ++i) p.scaling_list_4x4[l][i] = static_cast<uint8_t>(16 + l * 16 + i);
  for (int l = 0; l < 2; ++l) for (int i = 0; i < 64; ++i) p.scaling_list_8x8[l][i] = static_cast<uint8_t>(100 + l * 64 + i);
  p.num_ref_frames = 4;
  p.num_ref_idx_l0_active_minus1 = 3;
  p.num_ref_idx_l1_active_minus1 = 1;
  p.frame_num = 7;
  for (int i = 0; i < 16; ++i) p.frame_num_list[i] = 100 + i;
  p.curr_field_order_cnt[0] = 14;
  p.curr_field_order_cnt[1] = -15;
  for (int i = 0; i < 16; ++i) {
    p.field_order_cnt_list[i][0] = 2 * i;
    p.field_order_cnt_list[i][1] = -(2 * i + 1);
  }
  return p;
}

void test_messages() {
  std::vector<uint8_t> message(ud::kMessageBytes + 16, 0xAA);
  ByteView view(message.data(), message.size());
  // Create (13.2 sequence 1).
  CHECK(ud::create_message(view, 0x1234, ud::Codec::H264, 1920, 1080, 80163840) == ud::Status::Ok);
  CHECK(le32(message.data(), 0) == 3556 && le32(message.data(), 4) == 0 && le32(message.data(), 8) == 0x1234);
  CHECK(le32(message.data(), 0x10) == 0 && le32(message.data(), 0x14) == 0);
  CHECK(le32(message.data(), 0x1C) == 1920 && le32(message.data(), 0x20) == 1088 && le32(message.data(), 0x28) == 80163840);
  bool rest_zero = true;
  for (uint32_t i = 0x2C; i < ud::kMessageBytes; ++i) rest_zero &= message[i] == 0;
  CHECK(rest_zero && message[ud::kMessageBytes] == 0xAA);   // cleared up to the structure, nothing behind it
  CHECK(ud::create_message(view, 9, ud::Codec::Vc1, 720, 480, 1000) == ud::Status::Ok && le32(message.data(), 0x10) == 1);
  CHECK(le32(message.data(), 0x1C) == 720 && le32(message.data(), 0x20) == 480);
  CHECK(ud::create_message(view, 0, ud::Codec::H264, 16, 16, 1) == ud::Status::BadHandle);
  CHECK(ud::create_message(view.first(100), 1, ud::Codec::H264, 16, 16, 1) == ud::Status::ShortBuffer);
  CHECK(ud::create_message(view, 1, ud::Codec::H264, 4096, 16, 1) == ud::Status::BadSize);
  CHECK(ud::create_message(view, 1, ud::Codec::H264, 16, 16, 0) == ud::Status::BadSize);
  // Destroy (sequence 3).
  CHECK(ud::destroy_message(view, 0x55) == ud::Status::Ok && le32(message.data(), 0) == 3556 && le32(message.data(), 4) == 2 &&
        le32(message.data(), 8) == 0x55 && le32(message.data(), 0x10) == 0);
  CHECK(ud::destroy_message(view, 0) == ud::Status::BadHandle);

  // H.264 decode.
  const AmdR600EngineConfig engine = engine_with_banks(8);
  ud::Target target;
  CHECK(ud::target_layout(1920, 1080, true, engine, &target));
  ud::DecodeCommon common;
  common.handle = 0x1234;
  common.feedback_number = 3;
  common.width = 1920;
  common.height = 1080;
  common.dpb_bytes = 80163840;
  common.bitstream_bytes = 4096;
  common.target = &target;
  common.surf_tile_config = ud::surface_tile_config(engine);
  const ud::H264Picture p = sample_h264();
  CHECK(ud::h264_decode_message(view, common, p) == ud::Status::Ok);
  const uint8_t* m = message.data();
  CHECK(le32(m, 0) == 3556 && le32(m, 4) == 1 && le32(m, 8) == 0x1234 && le32(m, 0xC) == 3);
  CHECK(le32(m, 0x10) == 0 && le32(m, 0x14) == 1 && le32(m, 0x18) == 1920 && le32(m, 0x1C) == 1088 && le32(m, 0x24) == 80163840);
  CHECK(le32(m, 0x34) == 1920 && le32(m, 0x44) == (2u << 9) && le32(m, 0x58) == 4096);
  CHECK(le32(m, 0x70) == target.luma_pitch && le32(m, 0x74) == 0 && le32(m, 0x78) == 0 && le32(m, 0x7C) == 1);
  CHECK(le32(m, 0x80) == 0 && le32(m, 0x84) == target.luma_bottom && le32(m, 0x88) == target.chroma_top &&
        le32(m, 0x8C) == target.chroma_bottom && le32(m, 0x90) == (2u << 9));
  CHECK(m[0xCE0] == 1);
  const uint8_t* b = m + 0xE0;
  CHECK(le32(b, 0) == 2 && le32(b, 4) == 41);
  CHECK(le32(b, 8) == (1u | 1u << 2));                                    // direct_8x8, frame_mbs_only
  CHECK(le32(b, 0xC) == (1u | 1u << 3 | 2u << 4 | 1u << 8));               // transform_8x8, deblocking control, bipred 2, CABAC
  CHECK(b[0x10] == 1 && b[0x11] == 0 && b[0x12] == 0 && b[0x13] == 5 && b[0x14] == 0 && b[0x15] == 2 && b[0x16] == 4);
  CHECK(b[0x17] == 0 && static_cast<int8_t>(b[0x18]) == -3 && b[0x19] == 0 && static_cast<int8_t>(b[0x1A]) == -2 && b[0x1B] == 4);
  CHECK(b[0x1C] == 0 && b[0x1D] == 0 && b[0x1E] == 3 && b[0x1F] == 1 && (b[0x20] | b[0x21] << 8) == 0x1234);
  CHECK(b[0x24] == 16 && b[0x24 + 5 * 16 + 15] == 16 + 80 + 15 && b[0x84] == 100 && b[0x84 + 127] == static_cast<uint8_t>(100 + 127));
  CHECK(le32(b, 0x104) == 7 && le32(b, 0x108) == 100 && le32(b, 0x108 + 60) == 115);
  CHECK(static_cast<int32_t>(le32(b, 0x148)) == 14 && static_cast<int32_t>(le32(b, 0x14C)) == -15);
  CHECK(static_cast<int32_t>(le32(b, 0x150 + 15 * 8)) == 30 && static_cast<int32_t>(le32(b, 0x154 + 15 * 8)) == -31);
  CHECK(le32(b, 0x1D0) == 7 && le32(b, 0x1D4) == 0);
  bool refs_zero = true;
  for (uint32_t i = 0x1D8; i < 0x1E8; ++i) refs_zero &= b[i] == 0;
  CHECK(refs_zero);
  // Profiles: 66 and 77; refusals of profiles and values.
  ud::H264Picture q = p;
  q.profile_idc = 66;
  CHECK(ud::h264_decode_message(view, common, q) == ud::Status::Ok && le32(m + 0xE0, 0) == 0);
  q.profile_idc = 77;
  CHECK(ud::h264_decode_message(view, common, q) == ud::Status::Ok && le32(m + 0xE0, 0) == 1);
  for (uint32_t bad : {0u, 88u, 110u, 118u, 122u, 244u}) {
    q.profile_idc = bad;
    CHECK(ud::h264_decode_message(view, common, q) == ud::Status::BadProfile);
  }
  q = p;
  q.pic_init_qp_minus26 = -129;
  CHECK(ud::h264_decode_message(view, common, q) == ud::Status::BadValue);
  q = p;
  q.num_ref_frames = 17;
  CHECK(ud::h264_decode_message(view, common, q) == ud::Status::BadValue);
  q = p;
  q.slice_group_change_rate_minus1 = 0x10000;
  CHECK(ud::h264_decode_message(view, common, q) == ud::Status::BadValue);
  q = p;
  q.weighted_bipred_idc = 3;
  CHECK(ud::h264_decode_message(view, common, q) == ud::Status::BadValue);
  ud::DecodeCommon c2 = common;
  c2.bitstream_bytes = 100;   // not padded
  CHECK(ud::h264_decode_message(view, c2, p) == ud::Status::BadSize);
  c2 = common;
  c2.target = nullptr;
  CHECK(ud::h264_decode_message(view, c2, p) == ud::Status::BadSize);
  c2 = common;
  c2.handle = 0;
  CHECK(ud::h264_decode_message(view, c2, p) == ud::Status::BadHandle);
  CHECK(ud::h264_decode_message(view.first(ud::kMessageBytes - 1), common, p) == ud::Status::ShortBuffer);

  // VC-1: simple and main in macroblocks, advanced in samples; the flags of 13.2.
  ud::Vc1Picture v;
  v.profile = ud::Vc1Profile::Main;
  v.postprocflag = v.interlace = v.finterpflag = true;
  v.range_mapy_flag = true;
  v.range_mapy = 5;
  v.range_mapuv = 3;
  v.multires = true;
  v.maxbframes = 7;
  v.overlap = true;
  v.quantizer = 2;
  v.vstransform = true;
  v.syncmarker = v.loopfilter = v.extended_mv = true;
  v.dquant = 1;
  ud::DecodeCommon vc = common;
  vc.width = 720;
  vc.height = 480;
  CHECK(ud::target_layout(720, 480, false, engine, &target));
  CHECK(ud::vc1_decode_message(view, vc, v) == ud::Status::Ok);
  CHECK(le32(m, 0x10) == 1 && le32(m, 0x18) == 45 && le32(m, 0x1C) == 30 && le32(m, 0x7C) == 0 && le32(m, 0x84) == 0);
  CHECK(le32(m + 0xE0, 0) == 1 && le32(m + 0xE0, 4) == 2);
  CHECK(le32(m + 0xE0, 8) == (1u << 7 | 1u << 5 | 1u << 3));
  CHECK(le32(m + 0xE0, 0xC) == (1u << 31 | 5u << 28 | 3u << 24 | 1u << 21 | 7u << 16 | 1u << 11 | 2u << 9 | 1u | 1u << 20 | 1u << 5 |
                                1u << 3 | 1u << 1));
  CHECK(le32(m + 0xE0, 0x10) == 0 && le32(m + 0xE0, 0x14) == 1);
  v.profile = ud::Vc1Profile::Simple;
  CHECK(ud::vc1_decode_message(view, vc, v) == ud::Status::Ok && le32(m + 0xE0, 4) == 1 && le32(m, 0x18) == 45);
  CHECK((le32(m + 0xE0, 0xC) & (1u << 20 | 1u << 5 | 1u << 3 | 1u << 1)) == 0);   // main/advanced-only flags left out
  v.profile = ud::Vc1Profile::Advanced;
  CHECK(ud::vc1_decode_message(view, vc, v) == ud::Status::Ok && le32(m + 0xE0, 4) == 4 && le32(m, 0x18) == 720 && le32(m, 0x1C) == 480);
  v.maxbframes = 8;
  CHECK(ud::vc1_decode_message(view, vc, v) == ud::Status::BadValue);
}

void test_ibs_and_handles() {
  uint32_t words[40];
  for (uint32_t& w : words) w = 0x12345678;
  uint32_t count = 0;
  CHECK(ud::message_ib(ArrayView<uint32_t>(words, 40), {2, 0x40}, &count) && count == 16);
  CHECK(words[0] == 0xEF10 >> 2 && words[1] == 0x40 && words[2] == 0xEF14 >> 2 && words[3] == 8 && words[4] == 0xEF0C >> 2 && words[5] == 0);
  for (uint32_t i = 6; i < 16; ++i) CHECK(words[i] == 0x80000000u);
  CHECK(words[16] == 0x12345678);
  const ud::DecodeBuffers buffers{{0, 0}, {1, 0}, {2, 0x80}, {3, 0}, {0, 0x1000}};
  CHECK(ud::decode_ib(ArrayView<uint32_t>(words, 40), buffers, &count) && count == 32);
  const uint32_t expected[] = {0x3BC4, 0, 0x3BC5, 0, 0x3BC3, 0,          0x3BC4, 0, 0x3BC5, 4, 0x3BC3, 2,
                               0x3BC4, 0x80, 0x3BC5, 8, 0x3BC3, 0x200, 0x3BC4, 0, 0x3BC5, 12, 0x3BC3, 4,
                               0x3BC4, 0x1000, 0x3BC5, 0, 0x3BC3, 6,   0x3BC6, 1};
  bool same = true;
  for (uint32_t i = 0; i < 32; ++i) same &= words[i] == expected[i];
  CHECK(same);
  CHECK(!ud::message_ib(ArrayView<uint32_t>(words, 15), {0, 0}, &count) && !ud::decode_ib(ArrayView<uint32_t>(words, 31), buffers, &count));

  CHECK(ud::HandleSource::reverse_bits(1) == 0x80000000u && ud::HandleSource::reverse_bits(0x12345678) == 0x1E6A2C48u);
  ud::HandleSource source(1);
  CHECK(source.next() == (0x80000000u ^ 1) && source.next() == (0x80000000u ^ 2));
  ud::HandleSource zero(0x80000000u);   // reversed: 1; 1 ^ 1 = 0 is skipped
  CHECK(zero.next() == 3 && zero.next() == 2);
}

// --- ring 3 on the board

class Clocks final : public IAmdR600UvdClocks {
 public:
  bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    std::lock_guard<std::mutex> guard(mutex);
    calls.push_back({vclk, dclk});
    return !(fail && vclk != 0);
  }
  std::vector<std::pair<uint32_t, uint32_t>> calls;
  std::mutex mutex;
  bool fail = false;
};

// The client's buffers: relocation i is a VRAM range of the board.
class Buffers final : public IAmdR600UvdCsBuffers {
 public:
  explicit Buffers(FakeAmdR600Board& b) : board(b) {}
  bool buffer(uint32_t index, AmdR600UvdCsBuffer* out) override {
    if (index >= list.size()) return false;
    *out = list[index];
    return true;
  }
  bool read(uint32_t index, uint64_t offset, ByteView out) override {
    if (index >= list.size() || offset > list[index].bytes || out.size() > list[index].bytes - offset) return false;
    const uint8_t* p = board.resolve(list[index].gpu_address + offset, out.size());
    if (!p) return false;
    for (size_t i = 0; i < out.size(); ++i) out[i] = p[i];
    return true;
  }
  FakeAmdR600Board& board;
  std::vector<AmdR600UvdCsBuffer> list;
};

struct Rig {
  explicit Rig(const AmdR600Chip& chip)
      : b(chip), model(b.bar, chip.radeon().at_least(Family::RV730)), engine(make_uvd_engine(b.mmio, b.arena)),
        asic(b.mmio, b.arena, config()), buffers(b) {
    b.asic = &asic;
  }
  ~Rig() { b.asic = nullptr; }
  AmdR600AsicConfig config() {
    model.resolve = [this](uint64_t a, uint64_t n) { return b.resolve(a, n); };
    model.on_trap = [this] { if (b.asic) (void)b.asic->service(); };
    std::vector<uint8_t> image(0x3000);
    for (size_t i = 0; i < image.size(); ++i) image[i] = static_cast<uint8_t>(i * 29 + 3);
    b.files.push_back({b.chip.firmware_names().uvd, image});
    b.refresh_source();
    AmdR600AsicConfig c = b.config();
    c.uvd = engine.get();
    c.uvd_clocks = &init_clocks;
    return c;
  }
  uint8_t* vram(uint64_t mc) { return b.resolve(mc, 1); }

  FakeAmdR600Board b;
  FakeAmdR600Uvd model;
  UniquePointer<IAmdR600UvdBlock> engine;
  Clocks init_clocks;
  AmdR600Asic asic;
  Buffers buffers;
};

// Copies the IB into the pool and runs it on the UVD ring.
bool run_on_ring(AmdR600Asic& asic, ArrayView<const uint32_t> ib) {
  amd_radeon::PoolAllocation piece;
  if (asic.ib_pool().allocate(static_cast<uint32_t>(ib.size() * 4), 256, &piece) != amd_radeon::PoolStatus::Ok) return false;
  for (size_t i = 0; i < ib.size(); ++i) piece.words[i] = ib[i];
  amd_radeon::IbSubmission submission;
  submission.ring = RingIndex::Uvd;
  submission.address = piece.gpu_address;
  submission.words = static_cast<uint32_t>(ib.size());
  amd_radeon::AmdRadeonSync sync;
  amd_radeon::RingFence fence;
  if (asic.scheduler().schedule(submission, sync, &fence) != amd_radeon::ScheduleStatus::Ok) {
    asic.ib_pool().release(piece, amd_radeon::RingFence{});
    return false;
  }
  const bool ok = asic.scheduler().wait(fence, 2'000'000) == amd_radeon::ScheduleStatus::Ok;
  asic.ib_pool().release(piece, fence);
  return ok;
}

void test_ring3(const AmdR600Chip& chip) {
  Rig r(chip);
  CHECK(r.asic.init() == AmdR600AsicStatus::Ok && r.asic.uvd_running());
  Clocks clocks;
  UniquePointer<IAmdR600UvdSubmissions> owner = make_uvd_submissions(r.b.arena, chip, *r.engine, clocks, r.b.time);
  CHECK(owner.get() != nullptr);
  IAmdR600UvdSubmissions& submissions = *owner;
  CHECK(r.engine->buffer_mc() != 0 && !submissions.clocks_up());

  // The client's buffers in VRAM: messages + feedback (reloc 0), DPB (1), bitstream (2), target (3).
  const AmdR600EngineConfig& engine = r.asic.engine();
  ud::Target target;
  CHECK(ud::target_layout(176, 144, false, engine, &target));
  uint32_t dpb = 0;
  CHECK(ud::dpb_bytes(ud::Codec::H264, 176, 144, 1, &dpb));
  const uint64_t message = r.asic.allocate_vram(ud::kMessageBufferBytes, 4096);
  const uint64_t dpb_mc = r.asic.allocate_vram((dpb + 4095) & ~4095u, 4096);
  const uint64_t bits = r.asic.allocate_vram(ud::initial_bitstream_bytes(176, 144), 4096);
  const uint64_t target_mc = r.asic.allocate_vram((target.bytes + 4095) & ~uint64_t{4095}, 4096);
  CHECK(message && dpb_mc && bits && target_mc);
  r.buffers.list = {{message, ud::kMessageBufferBytes}, {dpb_mc, (dpb + 4095) & ~4095u},
                    {bits, ud::initial_bitstream_bytes(176, 144)}, {target_mc, (target.bytes + 4095) & ~uint64_t{4095}}};
  const std::vector<uint32_t> relocs(16, 0);
  ByteView message_view(r.vram(message), ud::kMessageBufferBytes);

  ud::HandleSource handles(4242);
  const uint32_t handle = handles.next();
  CHECK(ud::create_message(message_view, handle, ud::Codec::H264, 176, 144, dpb) == ud::Status::Ok);
  uint32_t ib[32];
  uint32_t words = 0;
  CHECK(ud::message_ib(ArrayView<uint32_t>(ib, 32), {0, 0}, &words));
  amd_radeon::CsError error = amd_radeon::CsError::Ok;
  const uint64_t client = 77;
  CHECK(submissions.check(ArrayView<uint32_t>(ib, words), ArrayView<const uint32_t>(relocs.data(), relocs.size()), true, r.buffers,
                          client, &error) == AmdR600UvdCsStatus::Ok);
  CHECK(submissions.clocks_up() && !clocks.calls.empty() && clocks.calls.back() == (std::pair<uint32_t, uint32_t>{53300, 40000}));
  CHECK(ib[1] == static_cast<uint32_t>(message) && ib[3] == static_cast<uint32_t>(message >> 32));   // relocated in place
  CHECK(submissions.holds(handle, client));
  const size_t seen = r.model.messages().size();
  CHECK(run_on_ring(r.asic, ArrayView<const uint32_t>(ib, words)));
  CHECK(r.model.messages().size() == seen + 1 && r.model.messages().back().handle == handle && r.model.messages().back().type == 0 &&
        r.model.messages().back().width == 176 && r.model.messages().back().height == 144);
  CHECK(r.model.handles().count(handle) == 1 && r.model.bad_addresses() == 0);

  // A decode with every buffer (the feedback at 0x1000 of the message buffer; its size word written first, 13.2 sequence 2).
  ud::DecodeCommon common;
  common.handle = handle;
  common.feedback_number = 1;
  common.width = 176;
  common.height = 144;
  common.dpb_bytes = dpb;
  common.bitstream_bytes = 256;
  common.target = &target;
  common.surf_tile_config = ud::surface_tile_config(engine);
  ud::H264Picture picture = sample_h264();
  CHECK(ud::h264_decode_message(message_view, common, picture) == ud::Status::Ok);
  const uint32_t feedback_size = ud::kFeedbackBytes;
  memcpy(r.vram(message) + ud::kFeedbackOffset, &feedback_size, 4);
  const ud::DecodeBuffers decode{{0, 0}, {1, 0}, {2, 0}, {3, 0}, {0, ud::kFeedbackOffset}};
  CHECK(ud::decode_ib(ArrayView<uint32_t>(ib, 32), decode, &words) && words == 32);
  uint32_t pristine[32];
  memcpy(pristine, ib, sizeof(ib));
  CHECK(submissions.check(ArrayView<uint32_t>(ib, words), ArrayView<const uint32_t>(relocs.data(), relocs.size()), true, r.buffers,
                          client, &error) == AmdR600UvdCsStatus::Ok);
  CHECK(run_on_ring(r.asic, ArrayView<const uint32_t>(ib, words)) && r.model.messages().back().type == 1);
  // Another client cannot decode this handle; an unknown handle is NotFound.
  memcpy(ib, pristine, sizeof(ib));
  CHECK(submissions.check(ArrayView<uint32_t>(ib, words), ArrayView<const uint32_t>(relocs.data(), relocs.size()), true, r.buffers, 78,
                          &error) == AmdR600UvdCsStatus::Refused && error != amd_radeon::CsError::Ok);
  common.handle = handle ^ 0x100;
  CHECK(ud::h264_decode_message(message_view, common, picture) == ud::Status::Ok);
  memcpy(ib, pristine, sizeof(ib));
  CHECK(submissions.check(ArrayView<uint32_t>(ib, words), ArrayView<const uint32_t>(relocs.data(), relocs.size()), true, r.buffers,
                          client, &error) == AmdR600UvdCsStatus::Refused && error == amd_radeon::CsError::NotFound);
  common.handle = handle;
  CHECK(ud::h264_decode_message(message_view, common, picture) == ud::Status::Ok);
  // No relocations, a length that is not a multiple of 16.
  memcpy(ib, pristine, sizeof(ib));
  CHECK(submissions.check(ArrayView<uint32_t>(ib, words), ArrayView<const uint32_t>(relocs.data(), relocs.size()), false, r.buffers,
                          client, &error) == AmdR600UvdCsStatus::Refused && error == amd_radeon::CsError::Invalid);
  memcpy(ib, pristine, sizeof(ib));
  CHECK(submissions.check(ArrayView<uint32_t>(ib, 31), ArrayView<const uint32_t>(relocs.data(), relocs.size()), true, r.buffers,
                          client, &error) == AmdR600UvdCsStatus::Refused && error == amd_radeon::CsError::Invalid);

  // Every truncated prefix and every single-bit flip of the decode IB and of the decode message: never a crash, and nothing that
  // breaks a rule gets through (a flip may still give a valid IB: then it must be one the checker relocated within the buffers).
  for (uint32_t n = 0; n < 32; ++n) {
    memcpy(ib, pristine, sizeof(ib));
    const AmdR600UvdCsStatus s = submissions.check(ArrayView<uint32_t>(ib, n), ArrayView<const uint32_t>(relocs.data(), relocs.size()),
                                                   true, r.buffers, client, &error);
    CHECK(n % 16 == 0 || s == AmdR600UvdCsStatus::Refused);   // 16 and 0 words are whole IBs
  }
  uint32_t accepted = 0;
  for (uint32_t word = 0; word < 32; ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      memcpy(ib, pristine, sizeof(ib));
      ib[word] ^= 1u << bit;
      if (submissions.check(ArrayView<uint32_t>(ib, words), ArrayView<const uint32_t>(relocs.data(), relocs.size()), true, r.buffers,
                            client, &error) == AmdR600UvdCsStatus::Ok) {
        ++accepted;
      }
    }
  }
  std::vector<uint8_t> saved(r.vram(message), r.vram(message) + ud::kMessageBytes);
  uint32_t message_accepted = 0;
  for (uint32_t byte = 0; byte < 128; ++byte) {   // the words the checker reads (0 to 28) and a few behind them
    for (uint32_t bit = 0; bit < 8; ++bit) {
      r.vram(message)[byte] = static_cast<uint8_t>(saved[byte] ^ (1u << bit));
      memcpy(ib, pristine, sizeof(ib));
      if (submissions.check(ArrayView<uint32_t>(ib, words), ArrayView<const uint32_t>(relocs.data(), relocs.size()), true, r.buffers,
                            client, &error) == AmdR600UvdCsStatus::Ok) {
        ++message_accepted;
      }
      r.vram(message)[byte] = saved[byte];
    }
  }
  CHECK(accepted < 32 * 32 && message_accepted < 128 * 8);
  printf("  %s: bit flips accepted: IB %u of 1024, message %u of 1024\n", chip.family_name(), accepted, message_accepted);

  // Idle: the clocks stay up within the second, go off after it.
  r.b.time.advance(kUvdIdleUs / 2);
  CHECK(submissions.idle() && submissions.clocks_up());
  r.b.time.advance(kUvdIdleUs);
  CHECK(!submissions.idle() && !submissions.clocks_up() && clocks.calls.back() == (std::pair<uint32_t, uint32_t>{0, 0}));

  // The client closes: destroy messages for its handles (with the clocks), sessions freed.
  CHECK(submissions.close_client(r.asic.scheduler(), r.asic.ib_pool(), client) == AmdR600UvdStatus::Ok);
  CHECK(r.model.handles().count(handle) == 0 && r.model.messages().back().type == 2);
  CHECK(submissions.session_count() == 0 && submissions.clocks_up());
  CHECK(submissions.close_client(r.asic.scheduler(), r.asic.ib_pool(), client) == AmdR600UvdStatus::Ok);   // nothing left

  // The 256 MiB rule: a message buffer outside the firmware's segment is refused.
  CHECK(ud::create_message(message_view, handles.next(), ud::Codec::H264, 176, 144, dpb) == ud::Status::Ok);
  CHECK(ud::message_ib(ArrayView<uint32_t>(ib, 32), {0, 0}, &words));
  r.buffers.list[0].gpu_address += 256ull << 20;
  CHECK(submissions.check(ArrayView<uint32_t>(ib, words), ArrayView<const uint32_t>(relocs.data(), relocs.size()), true, r.buffers,
                          client, &error) == AmdR600UvdCsStatus::Refused && error == amd_radeon::CsError::Invalid);
  r.buffers.list[0].gpu_address = message;

  // Clocks failing: nothing is checked, no session is taken.
  Clocks broken;
  broken.fail = true;
  UniquePointer<IAmdR600UvdSubmissions> failing_owner = make_uvd_submissions(r.b.arena, chip, *r.engine, broken, r.b.time);
  IAmdR600UvdSubmissions& failing = *failing_owner;
  CHECK(ud::message_ib(ArrayView<uint32_t>(ib, 32), {0, 0}, &words));
  CHECK(failing.check(ArrayView<uint32_t>(ib, words), ArrayView<const uint32_t>(relocs.data(), relocs.size()), true, r.buffers, client,
                      &error) == AmdR600UvdCsStatus::ClockFailed);
  CHECK(failing.session_count() == 0 && !failing.clocks_up() && broken.calls.back() == (std::pair<uint32_t, uint32_t>{0, 0}));

  // Suspended: the ring does not work; the block's stop drops the sessions.
  CHECK(submissions.check(ArrayView<uint32_t>(ib, words), ArrayView<const uint32_t>(relocs.data(), relocs.size()), true, r.buffers,
                          client, &error) == AmdR600UvdCsStatus::Ok);
  CHECK(submissions.session_count() == 1);
  CHECK(r.asic.suspend() == AmdR600AsicStatus::Ok);
  submissions.block_stopped();
  CHECK(submissions.session_count() == 0 && !submissions.clocks_up());
  CHECK(ud::message_ib(ArrayView<uint32_t>(ib, 32), {0, 0}, &words));
  CHECK(submissions.check(ArrayView<uint32_t>(ib, words), ArrayView<const uint32_t>(relocs.data(), relocs.size()), true, r.buffers,
                          client, &error) == AmdR600UvdCsStatus::NotRunning);
  CHECK(r.asic.resume() == AmdR600AsicStatus::Ok);
  r.asic.fini();
}

}  // namespace

int main() {
  test_sizes();
  test_target();
  test_messages();
  test_ibs_and_handles();
  test_ring3(AmdR600Chip::for_tests(Family::RV670, 0x9501));   // UVD 1.0
  test_ring3(AmdR600Chip::for_tests(Family::RV730, 0x9490));   // UVD 2.2
  if (g_failed) {
    printf("AmdR600UvdDecodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600UvdDecodeTest: all passed\n");
  return 0;
}
