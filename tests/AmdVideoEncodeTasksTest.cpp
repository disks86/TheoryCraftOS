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

// Host test of the generated VCE and UVD-ENC encode packets (AmdVideoEncodePackets, docs/Hardware/AMD/VideoCodecs.EncodeCommands.md
// part 3), the task builders and the feedback readers (AmdVideoEncodeTasks, part 2 and VideoCodecs.md 10.5/10.6). Packet lengths and dword
// positions were counted by hand from the document's tables; the VCE tasks are also run through the unit's own kernel IB checker (10.5)
// in VM and physical mode, so the builder and the checker agree on where each buffer and size sits.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdVideoResolver.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoChecker.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodeTasks.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoTestIbs.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using namespace hardware::amd_video::encode;
using amd_video_test::FakeAmdVideoResolver;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Buffer {
  std::vector<uint32_t> words;
  explicit Buffer(size_t n = 4096) : words(n, 0xCCCCCCCCu) {}
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(words.data(), words.size()); }
};

constexpr VcePacketContext kFw40{40}, kFw50{50}, kFw52{52};

// --- generated packets

void test_vce_small_packets() {
  Buffer b;
  DwordWriter w(b.view());
  VceSession s;
  s.stream_handle = 0x1234;
  CHECK(emit(w, s, kFw52));
  CHECK_EQ(w.position(), 3);
  CHECK_EQ(b.words[0], 12);
  CHECK_EQ(b.words[1], 0x00000001);
  CHECK_EQ(b.words[2], 0x1234);
  VceTaskInfo t;
  t.offset_of_next_task_info = 1, t.task_operation = 3, t.reference_picture_dependency = 4, t.collocate_flag_dependency = 5;
  t.feedback_index = 6, t.video_bitstream_ring_index = 7;
  CHECK(emit(w, t, kFw52));
  const uint32_t expected_ti[] = {32, 0x00000002, 1, 3, 4, 5, 6, 7};
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(b.words[3 + i], expected_ti[i]);
  // Context buffer: address hi then lo.
  VceContextBuffer c;
  c.context_address = 0x0000'0012'3456'7000ull;
  CHECK(emit(w, c, kFw52));
  CHECK_EQ(b.words[11], 16);
  CHECK_EQ(b.words[12], 0x05000001);
  CHECK_EQ(b.words[13], 0x12);
  CHECK_EQ(b.words[14], 0x34567000);
  // Bitstream buffer.
  VceBitstreamBuffer bs;
  bs.bitstream_address = 0x1'0000'2000ull, bs.bitstream_size = 0x80000;
  CHECK(emit(w, bs, kFw52));
  CHECK_EQ(b.words[15], 20);
  CHECK_EQ(b.words[16], 0x05000004);
  CHECK_EQ(b.words[17], 1);
  CHECK_EQ(b.words[18], 0x2000);
  CHECK_EQ(b.words[19], 0x80000);
  // Destroy: header only.
  CHECK(emit(w, VceDestroy{}, kFw52));
  CHECK_EQ(b.words[20], 8);
  CHECK_EQ(b.words[21], 0x02000001);
  // Feedback.
  VceFeedbackBuffer fb;
  fb.feedback_address = 0xABCD'0000ull, fb.feedback_ring_size = 1;
  CHECK(emit(w, fb, kFw52));
  const uint32_t expected_fb[] = {20, 0x05000005, 0, 0xABCD0000, 1};
  for (uint32_t i = 0; i < 5; ++i) CHECK_EQ(b.words[22 + i], expected_fb[i]);
  // The configuration packets: lengths from the tables.
  const uint64_t before = w.position();
  CHECK(emit(w, VceConfigExtension{}, kFw52));
  CHECK_EQ(b.words[before], 12);
  CHECK_EQ(b.words[before + 1], 0x04000001);
  uint64_t at = w.position();
  CHECK(emit(w, VceMotionEstimation{}, kFw52));
  CHECK_EQ(b.words[at], 26 * 4);
  CHECK_EQ(b.words[at + 1], 0x04000007);
  at = w.position();
  CHECK(emit(w, VcePicControl{}, kFw52));
  CHECK_EQ(b.words[at], 29 * 4);
  CHECK_EQ(b.words[at + 1], 0x04000002);
  at = w.position();
  CHECK(emit(w, VceRdo{}, kFw52));
  CHECK_EQ(b.words[at], 19 * 4);
  CHECK_EQ(b.words[at + 1], 0x04000008);
  // Rate control: 26 dwords, 28 from firmware 50 (the LCVBR flags last).
  VceRateControl rc;
  rc.rc_method = 1, rc.target_bitrate = 2, rc.lcvbrsatd_based_nonlinear_bit_budget_flag = 0x77, rc.enc_lcvbr_init_qp_flag = 0x66;
  rc.rc_reinit_disable = 0x55;
  at = w.position();
  CHECK(emit(w, rc, kFw40));
  CHECK_EQ(b.words[at], 26 * 4);
  CHECK_EQ(b.words[at + 1], 0x04000005);
  CHECK_EQ(b.words[at + 2], 1);
  CHECK_EQ(b.words[at + 3], 2);
  CHECK_EQ(b.words[at + 25], 0x55);
  at = w.position();
  CHECK(emit(w, rc, kFw50));
  CHECK_EQ(b.words[at], 28 * 4);
  CHECK_EQ(b.words[at + 26], 0x66);
  CHECK_EQ(b.words[at + 27], 0x77);
  CHECK(w.ok());
}

void test_vce_aux_buffer() {
  Buffer b;
  DwordWriter w(b.view());
  CHECK(emit(w, VceAuxBuffer{}, kFw52));
  CHECK_EQ(w.position(), 18);
  CHECK_EQ(b.words[0], 72);
  CHECK_EQ(b.words[1], 0x05000002);
  for (uint32_t i = 0; i < 8; ++i) {
    CHECK_EQ(b.words[2 + i], i * 163840u);
    CHECK_EQ(b.words[10 + i], 163840u);
  }
  CHECK_EQ(kVceDualPipeReserveBytes, 1310720);
}

void test_vce_create_packet() {
  Buffer b;
  VceCreate c;
  c.enc_use_circular_buffer = 1, c.profile_idc = 66, c.level_idc = 41, c.enc_pic_struct_restriction = 0;
  c.width = 1918, c.height = 1080, c.luma_pitch = 2048, c.chroma_pitch = 2048, c.luma_rows = 1080;
  c.addrmode_arraymode_disrdo_distwoinstants = vce_create_addr_mode(52);
  c.enc_pre_encode_context_buffer_offset = 0xA1, c.enc_pre_encode_input_luma_buffer_offset = 0xA2;
  c.enc_pre_encode_input_chroma_buffer_offset = 0xA3, c.enc_pre_encode_mode_chromaflag_vbaqmode_scenechangesensitivity = 0xA4;
  DwordWriter w(b.view());
  CHECK(emit(w, c, kFw52));
  const uint32_t expected[] = {0x40, 0x01000001, 1, 66, 41, 0, 1920, 1088, 2048, 2048, 1088 / 8, 0x01000201, 0xA1, 0xA2, 0xA3, 0xA4};
  CHECK_EQ(w.position(), 16);
  for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(b.words[i], expected[i]);
  // Before firmware 52: no pre-encode dwords, address mode 0.
  CHECK_EQ(vce_create_addr_mode(50), 0);
  DwordWriter w2(b.view());
  c.addrmode_arraymode_disrdo_distwoinstants = vce_create_addr_mode(50);
  CHECK(emit(w2, c, kFw50));
  CHECK_EQ(w2.position(), 12);
  CHECK_EQ(b.words[0], 0x30);
  CHECK_EQ(b.words[11], 0);
  // A width that cannot be aligned within 32 bits: nothing written.
  Buffer b3;
  DwordWriter w3(b3.view());
  c.width = 0xFFFFFFF1u;
  CHECK(!emit(w3, c, kFw52));
  CHECK_EQ(w3.position(), 0);
  CHECK_EQ(b3.words[0], 0xCCCCCCCCu);
}

VceEncode sample_encode() {
  VceEncode e;
  e.insert_headers = 0x11, e.picture_structure = 0, e.bitstream_size = 0x100000, e.force_refresh_map = 0x13, e.insert_aud = 1;
  e.end_of_sequence = 0, e.end_of_stream = 0;
  e.luma_address = 0x2000000, e.chroma_address = 0x3000000;
  e.luma_rows = 1080, e.luma_pitch = 2048, e.chroma_pitch = 2048;
  e.picture_type = 3, e.idr = 1, e.enc_idr_pic_id = 5, e.referenced = 1;
  for (uint32_t i = 0; i < 4; ++i) {
    e.enc_ref_list_modification_op[i] = 0x100 + i, e.enc_ref_list_modification_num[i] = 0x110 + i;
    e.enc_decoded_picture_marking_op[i] = 0x200 + i, e.enc_decoded_picture_marking_num[i] = 0x210 + i;
    e.enc_decoded_picture_marking_idx[i] = 0x220 + i;
    e.enc_decoded_ref_base_picture_marking_op[i] = 0x300 + i, e.enc_decoded_ref_base_picture_marking_num[i] = 0x310 + i;
  }
  e.l0_enc_pic_type = 0x41, e.l0_frame_number = 0x42, e.l0_picture_order_count = 0x43, e.l0_luma_offset = 0x44, e.l0_chroma_offset = 0x45;
  e.luma_offset = 0x51, e.chroma_offset = 0x52, e.enable_intra_refresh = 0x5E;
  e.aq_variance_en = 0x60, e.context_in_sfb = 0x69;
  return e;
}

void test_vce_encode_packet() {
  Buffer b;
  DwordWriter w(b.view());
  const VceEncode e = sample_encode();
  CHECK(emit(w, e, kFw52));
  CHECK_EQ(w.position(), 98);
  CHECK_EQ(b.words[0], 98 * 4);
  CHECK_EQ(b.words[1], 0x03000001);
  CHECK_EQ(b.words[2], 0x11);
  CHECK_EQ(b.words[4], 0x100000);
  CHECK_EQ(b.words[9], 0);
  CHECK_EQ(b.words[10], 0x2000000);
  CHECK_EQ(b.words[12], 0x3000000);
  CHECK_EQ(b.words[13], 1088);   // rows aligned to 16
  CHECK_EQ(b.words[14], 2048);
  CHECK_EQ(b.words[15], 2048);
  CHECK_EQ(b.words[18], 3);
  CHECK_EQ(b.words[19], 1);
  CHECK_EQ(b.words[20], 5);
  CHECK_EQ(b.words[22], 1);
  // The reference-list loop: op, num per entry; marking: op, num, idx per entry; base marking: op, num.
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK_EQ(b.words[27 + 2 * i], 0x100 + i);
    CHECK_EQ(b.words[28 + 2 * i], 0x110 + i);
    CHECK_EQ(b.words[35 + 3 * i], 0x200 + i);
    CHECK_EQ(b.words[36 + 3 * i], 0x210 + i);
    CHECK_EQ(b.words[37 + 3 * i], 0x220 + i);
    CHECK_EQ(b.words[47 + 2 * i], 0x300 + i);
    CHECK_EQ(b.words[48 + 2 * i], 0x310 + i);
  }
  // L0[0]: structure 0, then the L0 fields.
  const uint32_t l0[] = {0, 0x41, 0x42, 0x43, 0x44, 0x45};
  for (uint32_t i = 0; i < 6; ++i) CHECK_EQ(b.words[55 + i], l0[i]);
  // L0[1]: the unused slot (structure, type, frame, POC 0; offsets 0xffffffff), not the L0 fields again.
  const uint32_t l0_1[] = {0, 0, 0, 0, 0xFFFFFFFFu, 0xFFFFFFFFu};
  for (uint32_t i = 0; i < 6; ++i) CHECK_EQ(b.words[61 + i], l0_1[i]);
  // L1[0]: absent.
  const uint32_t l1[] = {0, 0, 0, 0, 0xFFFFFFFFu, 0xFFFFFFFFu};
  for (uint32_t i = 0; i < 6; ++i) CHECK_EQ(b.words[67 + i], l1[i]);
  CHECK_EQ(b.words[73], 0x51);
  CHECK_EQ(b.words[74], 0x52);
  CHECK_EQ(b.words[87], 0x5E);
  CHECK_EQ(b.words[88], 0x60);
  CHECK_EQ(b.words[97], 0x69);
  // Firmware 50: no AQ / context-in-SFB dwords.
  DwordWriter w2(b.view());
  CHECK(emit(w2, e, kFw50));
  CHECK_EQ(w2.position(), 88);
  CHECK_EQ(b.words[0], 88 * 4);
}

void test_short_views() {
  // Every packet refuses a view one dword short and reports it through the writer.
  const VceEncode e = sample_encode();
  for (uint32_t n = 0; n < 98; ++n) {
    Buffer b(n);
    DwordWriter w(b.view());
    CHECK(!emit(w, e, kFw52));
    CHECK(!w.ok());
  }
  Buffer exact(98);
  DwordWriter w(exact.view());
  CHECK(emit(w, e, kFw52));
  UvdEncCtx ctx;
  for (uint32_t n : {0u, 1u, 2u, 100u, 148u}) {
    Buffer b(n);
    DwordWriter wc(b.view());
    CHECK(!emit(wc, ctx));
  }
  Buffer exact_ctx(149);
  DwordWriter wc(exact_ctx.view());
  CHECK(emit(wc, ctx));
  CHECK_EQ(exact_ctx.words[0], 149 * 4);
}

void test_uvd_enc_packets() {
  Buffer b;
  DwordWriter w(b.view());
  UvdEncSessionInfo si;
  si.session_address = 0x1'2345'6000ull;
  CHECK(emit(w, si));
  const uint32_t expected_si[] = {24, 1, 0, 0x00010001, 1, 0x23456000};
  for (uint32_t i = 0; i < 6; ++i) CHECK_EQ(b.words[i], expected_si[i]);
  // Slice header: 16 template dwords, then 16 (instruction, bits) pairs.
  UvdEncSliceHeader sh;
  for (uint32_t i = 0; i < 16; ++i) sh.header_template[i] = 0x1000 + i, sh.instruction[i] = 0x2000 + i, sh.num_bits[i] = 0x3000 + i;
  uint64_t at = w.position();
  CHECK(emit(w, sh));
  CHECK_EQ(b.words[at], 50 * 4);
  CHECK_EQ(b.words[at + 1], 0x0000000B);
  CHECK_EQ(b.words[at + 2], 0x1000);
  CHECK_EQ(b.words[at + 17], 0x100F);
  CHECK_EQ(b.words[at + 18], 0x2000);
  CHECK_EQ(b.words[at + 19], 0x3000);
  CHECK_EQ(b.words[at + 48], 0x200F);
  CHECK_EQ(b.words[at + 49], 0x300F);
  // Context: reserved 0, then pairs per reconstructed picture.
  UvdEncCtx ctx;
  ctx.context_address = 0x55'0000'0000ull | 0x1000, ctx.swizzle_mode = 2, ctx.rec_luma_pitch = 0x800, ctx.rec_chroma_pitch = 0x801;
  ctx.num_reconstructed_pictures = 2;
  for (uint32_t i = 0; i < 34; ++i) {
    ctx.reconstructed_pictures_luma_offset[i] = 0x10000 + i, ctx.reconstructed_pictures_chroma_offset[i] = 0x20000 + i;
    ctx.pre_encode_reconstructed_pictures_luma_offset[i] = 0x30000 + i;
    ctx.pre_encode_reconstructed_pictures_chroma_offset[i] = 0x40000 + i;
  }
  ctx.pre_encode_picture_luma_pitch = 0x900, ctx.pre_encode_picture_chroma_pitch = 0x901;
  ctx.pre_encode_input_picture_luma_offset = 0x5000, ctx.pre_encode_input_picture_chroma_offset = 0x5001;
  at = w.position();
  CHECK(emit(w, ctx));
  CHECK_EQ(b.words[at], 149 * 4);
  CHECK_EQ(b.words[at + 1], 0x10);
  CHECK_EQ(b.words[at + 2], 0x55);
  CHECK_EQ(b.words[at + 3], 0x1000);
  CHECK_EQ(b.words[at + 4], 0);
  CHECK_EQ(b.words[at + 5], 2);
  CHECK_EQ(b.words[at + 6], 0x800);
  CHECK_EQ(b.words[at + 7], 0x801);
  CHECK_EQ(b.words[at + 8], 2);
  CHECK_EQ(b.words[at + 9], 0x10000);
  CHECK_EQ(b.words[at + 10], 0x20000);
  CHECK_EQ(b.words[at + 75], 0x10021);
  CHECK_EQ(b.words[at + 76], 0x20021);
  CHECK_EQ(b.words[at + 77], 0x900);
  CHECK_EQ(b.words[at + 78], 0x901);
  CHECK_EQ(b.words[at + 79], 0x30000);
  CHECK_EQ(b.words[at + 80], 0x40000);
  CHECK_EQ(b.words[at + 146], 0x40021);
  CHECK_EQ(b.words[at + 147], 0x5000);
  CHECK_EQ(b.words[at + 148], 0x5001);
  // Encode parameters: the input addresses after the type and size.
  UvdEncEncodeParams ep;
  ep.pic_type = 2, ep.allowed_max_bitstream_size = 0x1000, ep.luma_address = 0x7'0000'0100ull, ep.chroma_address = 0x8'0000'0200ull;
  ep.input_pic_luma_pitch = 0x780, ep.input_pic_chroma_pitch = 0x781, ep.input_pic_addr_mode = 1, ep.input_pic_swizzle_mode = 6;
  ep.reference_picture_index = 0xFFFFFFFFu, ep.reconstructed_picture_index = 1;
  at = w.position();
  CHECK(emit(w, ep));
  const uint32_t expected_ep[] = {56, 0x0C, 2, 0x1000, 7, 0x100, 8, 0x200, 0x780, 0x781, 1, 6, 0xFFFFFFFFu, 1};
  for (uint32_t i = 0; i < 14; ++i) CHECK_EQ(b.words[at + i], expected_ep[i]);
  // The preset operation takes its id from the field.
  UvdEncOpPreset preset;
  preset.command = kRencUvdIbOpSetQualityEncodingMode;
  at = w.position();
  CHECK(emit(w, preset));
  CHECK_EQ(b.words[at], 8);
  CHECK_EQ(b.words[at + 1], 0x08000008);
  CHECK(w.ok());
  CHECK_EQ(kGeneratedPacketCount, 38);
}

// --- VCE tasks against the kernel's checker

constexpr uint64_t kFb = 0x100000, kCtx = 0x200000, kBs = 0x1000000, kLuma = 0x2000000, kChroma = 0x3000000;

struct World {
  FakeAmdVideoResolver resolver;
  World() {
    resolver.map(kFb, 2 * 4096, 0x10000000);
    resolver.map(kCtx, 8 << 20, 0x11000000);
    resolver.map(kBs, 1 << 20, 0x12000000);
    resolver.map(kLuma, 4 << 20, 0x13000000);
    resolver.map(kChroma, 2 << 20, 0x14000000);
  }
};

VceCreate sample_create() {
  VceCreate c;
  c.profile_idc = 66, c.level_idc = 41, c.width = 1920, c.height = 1080, c.luma_pitch = 2048, c.chroma_pitch = 2048, c.luma_rows = 1080;
  c.addrmode_arraymode_disrdo_distwoinstants = vce_create_addr_mode(52);
  return c;
}
VceFeedbackBuffer sample_feedback() {
  VceFeedbackBuffer f;
  f.feedback_address = kFb, f.feedback_ring_size = 1;
  return f;
}
VceEncodeTask sample_task(bool dual) {
  VceEncodeTask t;
  t.context.context_address = kCtx;
  t.bitstream.bitstream_address = kBs, t.bitstream.bitstream_size = 0x100000;
  t.encode = sample_encode();
  t.encode.luma_address = kLuma, t.encode.chroma_address = kChroma;
  t.feedback = sample_feedback();
  t.dual_pipe = dual;
  return t;
}

void test_vce_tasks_layout() {
  Buffer b;
  VceConfig config;
  DwordWriter w(b.view());
  CHECK(vce_create_task(w, kFw52, 7, sample_create(), config, sample_feedback()) == EncodeStatus::Ok);
  // session 3, task info 8 (operation create = 0), create 16, config 28 + 3 + 26 + 19 + 29, feedback 5.
  CHECK_EQ(w.position(), 3 + 8 + 16 + 28 + 3 + 26 + 19 + 29 + 5);
  CHECK_EQ(b.words[1], 0x00000001);
  CHECK_EQ(b.words[2], 7);
  CHECK_EQ(b.words[4], 0x00000002);
  CHECK_EQ(b.words[6], 0);   // task operation: create
  CHECK_EQ(b.words[12], 0x01000001);
  CHECK_EQ(b.words[28], 0x04000005);
  CHECK_EQ(b.words[56], 0x04000001);
  CHECK_EQ(b.words[59], 0x04000007);
  CHECK_EQ(b.words[85], 0x04000008);
  CHECK_EQ(b.words[104], 0x04000002);
  CHECK_EQ(b.words[133], 0x05000005);
  // Config: task operation 2, feedback index 0xffffffff.
  DwordWriter wc(b.view());
  CHECK(vce_config_task(wc, kFw52, 7, config) == EncodeStatus::Ok);
  CHECK_EQ(b.words[6], 2);
  CHECK_EQ(b.words[9], 0xFFFFFFFFu);
  CHECK_EQ(wc.position(), 3 + 8 + 28 + 3 + 26 + 19 + 29);
  // Encode, single pipe: session, task info (3), context, bitstream, encode, feedback.
  DwordWriter we(b.view());
  CHECK(vce_encode_task(we, kFw52, 7, sample_task(false)) == EncodeStatus::Ok);
  CHECK_EQ(b.words[6], 3);
  CHECK_EQ(b.words[12], 0x05000001);
  CHECK_EQ(b.words[16], 0x05000004);
  CHECK_EQ(b.words[21], 0x03000001);
  CHECK_EQ(we.position(), 3 + 8 + 4 + 5 + 98 + 5);
  // Dual pipe: the auxiliary buffer sits between the bitstream and the encode packets.
  DwordWriter wd(b.view());
  CHECK(vce_encode_task(wd, kFw52, 7, sample_task(true)) == EncodeStatus::Ok);
  CHECK_EQ(b.words[21], 0x05000002);
  CHECK_EQ(b.words[39], 0x03000001);
  CHECK_EQ(wd.position(), 3 + 8 + 4 + 5 + 18 + 98 + 5);
  // Destroy: session, task info (1), feedback, destroy.
  DwordWriter wx(b.view());
  CHECK(vce_destroy_task(wx, kFw52, 7, sample_feedback()) == EncodeStatus::Ok);
  CHECK_EQ(b.words[6], 1);
  CHECK_EQ(b.words[12], 0x05000005);
  CHECK_EQ(b.words[16], 8);
  CHECK_EQ(b.words[17], 0x02000001);
  CHECK_EQ(wx.position(), 3 + 8 + 5 + 2);
}

void test_vce_tasks_checker(bool physical) {
  World world;
  VceSessionTable sessions;
  VceCheckConfig config;
  config.physical = physical;
  IIbResolver* resolver = physical ? &world.resolver : nullptr;
  VceConfig cfg;
  Buffer b;
  {
    DwordWriter w(b.view());
    CHECK(vce_create_task(w, kFw52, 9, sample_create(), cfg, sample_feedback()) == EncodeStatus::Ok);
    CHECK(vce_check_ib(w.written(), config, resolver, sessions, 1) == CheckStatus::Ok);
    CHECK_EQ(sessions.live(), 1);
    if (physical) CHECK_EQ(b.words[3 + 8 + 16 + 28 + 3 + 26 + 19 + 29 + 3], 0x10000000);   // feedback relocated
  }
  {
    DwordWriter w(b.view());
    CHECK(vce_config_task(w, kFw52, 9, cfg) == EncodeStatus::Ok);
    CHECK(vce_check_ib(w.written(), config, resolver, sessions, 1) == CheckStatus::Ok);
  }
  for (bool dual : {false, true}) {
    DwordWriter w(b.view());
    CHECK(vce_encode_task(w, kFw52, 9, sample_task(dual)) == EncodeStatus::Ok);
    CHECK(vce_check_ib(w.written(), config, resolver, sessions, 1) == CheckStatus::Ok);
    if (physical) {
      const uint32_t enc = dual ? 38 : 20;   // the encode packet's size dword
      CHECK_EQ(b.words[14], 0x11000000);         // context
      CHECK_EQ(b.words[18], 0x12000000);         // bitstream
      CHECK_EQ(b.words[enc + 10], 0x13000000);   // luma
      CHECK_EQ(b.words[enc + 12], 0x14000000);   // chroma
    }
  }
  {
    // Another process cannot use the session.
    DwordWriter w(b.view());
    CHECK(vce_encode_task(w, kFw52, 9, sample_task(false)) == EncodeStatus::Ok);
    CHECK(vce_check_ib(w.written(), config, resolver, sessions, 2) == CheckStatus::BadHandle);
  }
  {
    DwordWriter w(b.view());
    CHECK(vce_destroy_task(w, kFw52, 9, sample_feedback()) == EncodeStatus::Ok);
    CHECK(vce_check_ib(w.written(), config, resolver, sessions, 1) == CheckStatus::Ok);
    CHECK_EQ(sessions.live(), 0);
  }
  {
    // An encode without a create: the checker refuses the new session.
    DwordWriter w(b.view());
    CHECK(vce_encode_task(w, kFw52, 10, sample_task(false)) == EncodeStatus::Ok);
    CHECK(vce_check_ib(w.written(), config, resolver, sessions, 1) == CheckStatus::NotCreated);
  }
}

void test_vce_task_refusals() {
  Buffer b;
  VceConfig cfg;
  DwordWriter w(b.view());
  CHECK(vce_create_task(w, kFw52, 0, sample_create(), cfg, sample_feedback()) == EncodeStatus::BadHandle);
  CHECK(vce_create_task(w, VcePacketContext{39}, 1, sample_create(), cfg, sample_feedback()) == EncodeStatus::BadFirmware);
  VceCreate c = sample_create();
  c.width = 0;
  CHECK(vce_create_task(w, kFw52, 1, c, cfg, sample_feedback()) == EncodeStatus::BadValue);
  c = sample_create();
  c.luma_rows = 0xFFFFFFF8u;
  CHECK(vce_create_task(w, kFw52, 1, c, cfg, sample_feedback()) == EncodeStatus::BadValue);
  CHECK(vce_create_task(w, kFw52, 1, sample_create(), cfg, VceFeedbackBuffer{}) == EncodeStatus::BadValue);
  VceEncodeTask t = sample_task(false);
  t.encode.bitstream_size = 0x1000;   // disagrees with the bitstream-buffer packet
  CHECK(vce_encode_task(w, kFw52, 1, t) == EncodeStatus::BadValue);
  t = sample_task(false);
  t.encode.luma_address = 0;
  CHECK(vce_encode_task(w, kFw52, 1, t) == EncodeStatus::BadValue);
  t = sample_task(false);
  t.bitstream.bitstream_size = t.encode.bitstream_size = 0;
  CHECK(vce_encode_task(w, kFw52, 1, t) == EncodeStatus::BadValue);
  CHECK(vce_destroy_task(w, kFw52, 1, VceFeedbackBuffer{}) == EncodeStatus::BadValue);
  CHECK(vce_config_task(w, kFw52, 0, cfg) == EncodeStatus::BadHandle);
  // Nothing was written by a refusal.
  CHECK_EQ(w.position(), 0);
  // Short views: NoSpace at every length short of the task.
  for (uint32_t n = 0; n < 3 + 8 + 4 + 5 + 98 + 5; ++n) {
    Buffer s(n);
    DwordWriter ws(s.view());
    CHECK(vce_encode_task(ws, kFw52, 1, sample_task(false)) == EncodeStatus::NoSpace);
  }
  CHECK(encode_status_name(EncodeStatus::NoSpace) != nullptr);
}

void test_vce_dual_pipe() {
  CHECK(vce_dual_pipe(Chip::Tonga));
  CHECK(vce_dual_pipe(Chip::Fiji));
  CHECK(vce_dual_pipe(Chip::Carrizo));
  CHECK(vce_dual_pipe(Chip::Polaris10));
  CHECK(vce_dual_pipe(Chip::Vega10));
  CHECK(!vce_dual_pipe(Chip::Stoney));
  CHECK(!vce_dual_pipe(Chip::Polaris11));
  CHECK(!vce_dual_pipe(Chip::Polaris12));
  CHECK(!vce_dual_pipe(Chip::VegaM));
  CHECK(!vce_dual_pipe(Chip::Bonaire));
  CHECK(!vce_dual_pipe(Chip::Tahiti));
  CHECK(!vce_dual_pipe(Chip::Raven));
  // Every dual-pipe chip has a VCE.
  for (uint32_t i = 0; i < static_cast<uint32_t>(Chip::Count); ++i) {
    const Chip chip = static_cast<Chip>(i);
    if (vce_dual_pipe(chip)) CHECK(chip_video(chip).vce.present());
  }
}

// --- UVD-ENC tasks

UvdEncTaskHeader sample_header(uint32_t task_id) {
  UvdEncTaskHeader h;
  h.session.session_address = 0x4000'0000ull;
  h.task.task_id = task_id, h.task.allowed_max_num_feedbacks = 1;
  return h;
}

void test_uvd_enc_begin() {
  UvdEncLayer layers[2];
  layers[0].rc_layer_init.target_bit_rate = 0xA0, layers[0].rc_per_pic.qp = 0xB0;
  layers[1].rc_layer_init.target_bit_rate = 0xA1, layers[1].rc_per_pic.qp = 0xB1;
  UvdEncBegin begin;
  begin.header = sample_header(1);
  begin.session_init.aligned_picture_width = 1920;
  begin.layer_control.max_num_temporal_layers = 2, begin.layer_control.num_temporal_layers = 1;
  begin.layers = ArrayView<const UvdEncLayer>(layers, 1);
  Buffer b;
  DwordWriter w(b.view());
  CHECK(uvd_enc_begin_task(w, begin) == EncodeStatus::Ok);
  // session 6 | task info 5, init 2, session init 8, slice 5, spec 9, deblock 8, layer control 4, RC session 4, quality 5,
  // layer {select 3, layer init 10, select 3, per pic 9}, init RC 2, init RC VBV 2.
  const uint32_t task = 5 + 2 + 8 + 5 + 9 + 8 + 4 + 4 + 5 + 25 + 2 + 2;
  CHECK_EQ(w.position(), 6 + task);
  CHECK_EQ(b.words[6], 20);
  CHECK_EQ(b.words[7], 2);
  CHECK_EQ(b.words[8], task * 4);   // the task size, patched
  CHECK_EQ(b.words[9], 1);
  CHECK_EQ(b.words[10], 1);
  CHECK_EQ(b.words[12], 0x08000001);
  CHECK_EQ(b.words[14], 0x03);
  CHECK_EQ(b.words[15], 1920);
  const uint32_t layer = 6 + 5 + 2 + 8 + 5 + 9 + 8 + 4 + 4 + 5;
  CHECK_EQ(b.words[layer + 1], 0x05);
  CHECK_EQ(b.words[layer + 2], 0);
  CHECK_EQ(b.words[layer + 4], 0x09);
  CHECK_EQ(b.words[layer + 5], 0xA0);
  CHECK_EQ(b.words[layer + 14], 0x05);
  CHECK_EQ(b.words[layer + 17], 0x0A);
  CHECK_EQ(b.words[layer + 18], 0xB0);
  CHECK_EQ(b.words[layer + 26], 0x08000004);
  CHECK_EQ(b.words[layer + 28], 0x08000005);
  // Two layers: two blocks, the second selecting layer 1.
  begin.layer_control.num_temporal_layers = 2;
  begin.layers = ArrayView<const UvdEncLayer>(layers, 2);
  DwordWriter w2(b.view());
  CHECK(uvd_enc_begin_task(w2, begin) == EncodeStatus::Ok);
  CHECK_EQ(w2.position(), 6 + task + 25);
  CHECK_EQ(b.words[8], (task + 25) * 4);
  CHECK_EQ(b.words[layer + 25 + 2], 1);
  CHECK_EQ(b.words[layer + 25 + 5], 0xA1);
  CHECK_EQ(b.words[layer + 25 + 18], 0xB1);
  // Refusals.
  DwordWriter w3(b.view());
  begin.layers = ArrayView<const UvdEncLayer>(layers, 1);   // count disagrees
  CHECK(uvd_enc_begin_task(w3, begin) == EncodeStatus::BadValue);
  begin.layers = ArrayView<const UvdEncLayer>(layers, 2);
  begin.layer_control.max_num_temporal_layers = 1;          // more layers than the maximum
  CHECK(uvd_enc_begin_task(w3, begin) == EncodeStatus::BadValue);
  begin.layer_control.max_num_temporal_layers = 2, begin.layer_control.num_temporal_layers = 0;
  begin.layers = ArrayView<const UvdEncLayer>();
  CHECK(uvd_enc_begin_task(w3, begin) == EncodeStatus::BadValue);
  begin.layer_control.num_temporal_layers = 1, begin.layers = ArrayView<const UvdEncLayer>(layers, 1);
  begin.header.session.session_address = 0;
  CHECK(uvd_enc_begin_task(w3, begin) == EncodeStatus::BadValue);
  CHECK_EQ(w3.position(), 0);
  begin.header.session.session_address = 0x4000'0000ull;
  for (uint32_t n = 0; n < 6 + task; ++n) {
    Buffer s(n);
    DwordWriter ws(s.view());
    CHECK(uvd_enc_begin_task(ws, begin) == EncodeStatus::NoSpace);
  }
}

UvdEncPicture sample_picture() {
  UvdEncPicture p;
  p.header = sample_header(2);
  p.params.luma_address = 0x5000'0000ull, p.params.chroma_address = 0x5100'0000ull;
  p.params.reference_picture_index = 0xFFFFFFFFu, p.params.reconstructed_picture_index = 0;
  p.context.context_address = 0x5200'0000ull, p.context.num_reconstructed_pictures = 2;
  p.bitstream.bitstream_address = 0x5300'0000ull, p.bitstream.video_bitstream_buffer_size = 0x100000;
  p.feedback.feedback_address = 0x5400'0000ull, p.feedback.feedback_buffer_size = 40, p.feedback.feedback_data_size = 40;
  return p;
}

void test_uvd_enc_encode() {
  Buffer b;
  UvdEncPicture p = sample_picture();
  DwordWriter w(b.view());
  CHECK(uvd_enc_encode_task(w, p) == EncodeStatus::Ok);
  const uint32_t task = 5 + 3 + 50 + 14 + 149 + 7 + 7 + 5 + 2 + 2;
  CHECK_EQ(w.position(), 6 + task);
  CHECK_EQ(b.words[8], task * 4);
  CHECK_EQ(b.words[12], 0x05);              // the picture's layer select
  CHECK_EQ(b.words[15], 0x0B);              // slice header
  const uint32_t tail = 6 + task;
  CHECK_EQ(b.words[tail - 3], 0x08000007);  // balance (the default preset)
  CHECK_EQ(b.words[tail - 1], 0x08000003);  // OP_ENCODE
  // Rate control resent for both layers, the picture on layer 1.
  UvdEncLayer layers[2];
  layers[0].rc_layer_init.target_bit_rate = 0xA0, layers[1].rc_per_pic.qp = 0xB1;
  p.need_rate_control = true, p.need_rc_per_pic = true;
  p.num_temporal_layers = 2, p.temporal_layer_index = 1;
  p.layers = ArrayView<const UvdEncLayer>(layers, 2);
  p.preset = kRencUvdIbOpSetSpeedEncodingMode;
  DwordWriter w2(b.view());
  CHECK(uvd_enc_encode_task(w2, p) == EncodeStatus::Ok);
  CHECK_EQ(w2.position(), 6 + task + 2 * (3 + 10 + 9));
  CHECK_EQ(b.words[8], (task + 2 * 22) * 4);
  CHECK_EQ(b.words[13], 0);                 // layer 0
  CHECK_EQ(b.words[15], 0x09);
  CHECK_EQ(b.words[16], 0xA0);
  CHECK_EQ(b.words[25], 0x0A);
  CHECK_EQ(b.words[33 + 2], 1);             // layer 1 block
  CHECK_EQ(b.words[33 + 13 + 2], 0xB1);
  CHECK_EQ(b.words[11 + 44 + 2], 1);        // the picture's layer select after both blocks
  CHECK_EQ(b.words[6 + task + 44 - 3], 0x08000006);
  // Only per-picture rate control: no layer-init packets.
  p.need_rate_control = false;
  DwordWriter w3(b.view());
  CHECK(uvd_enc_encode_task(w3, p) == EncodeStatus::Ok);
  CHECK_EQ(w3.position(), 6 + task + 2 * (3 + 9));
  // Refusals.
  DwordWriter wr(b.view());
  UvdEncPicture q = sample_picture();
  q.temporal_layer_index = 1;
  CHECK(uvd_enc_encode_task(wr, q) == EncodeStatus::BadValue);
  q = sample_picture();
  q.need_rc_per_pic = true;            // no layers given
  CHECK(uvd_enc_encode_task(wr, q) == EncodeStatus::BadValue);
  q = sample_picture();
  q.context.num_reconstructed_pictures = 35;
  CHECK(uvd_enc_encode_task(wr, q) == EncodeStatus::BadValue);
  q = sample_picture();
  q.params.reconstructed_picture_index = 2;
  CHECK(uvd_enc_encode_task(wr, q) == EncodeStatus::BadValue);
  q = sample_picture();
  q.params.reference_picture_index = 2;
  CHECK(uvd_enc_encode_task(wr, q) == EncodeStatus::BadValue);
  q = sample_picture();
  q.preset = kRencUvdIbOpEncode;
  CHECK(uvd_enc_encode_task(wr, q) == EncodeStatus::BadValue);
  q = sample_picture();
  q.bitstream.video_bitstream_data_offset = 0x100000;
  CHECK(uvd_enc_encode_task(wr, q) == EncodeStatus::BadValue);
  q = sample_picture();
  q.feedback.feedback_address = 0;
  CHECK(uvd_enc_encode_task(wr, q) == EncodeStatus::BadValue);
  q = sample_picture();
  q.num_temporal_layers = 0;
  CHECK(uvd_enc_encode_task(wr, q) == EncodeStatus::BadValue);
  CHECK_EQ(wr.position(), 0);
  for (uint32_t n = 0; n < 6 + task; n += 7) {
    Buffer s(n);
    DwordWriter ws(s.view());
    CHECK(uvd_enc_encode_task(ws, sample_picture()) == EncodeStatus::NoSpace);
  }
}

void test_uvd_enc_destroy_matches_test_ib() {
  // The destroy task is the kernel's own IB-test destroy IB (AmdVideoTestIbs).
  Buffer a, b;
  DwordWriter wa(a.view()), wb(b.view());
  const UvdEncTaskHeader h = sample_header(3);
  CHECK(uvd_enc_destroy_task(wa, h) == EncodeStatus::Ok);
  EncodeTestIb ib;
  ib.interface_version = enc_op::kUvdEncInterfaceVersion, ib.session_buffer = h.session.session_address;
  ib.task_id = 3, ib.allowed_max_num_feedbacks = 1;
  CHECK(uvd_encode_test_ib(wb, TestMessage::Destroy, ib));
  CHECK_EQ(wa.position(), 13);
  CHECK_EQ(wa.position(), wb.position());
  for (uint32_t i = 0; i < 13; ++i) CHECK_EQ(a.words[i], b.words[i]);
  CHECK_EQ(a.words[8], 28);
  CHECK_EQ(kUvdEncFwInterfaceVersion, enc_op::kUvdEncInterfaceVersion);
  UvdEncTaskHeader bad = h;
  bad.session.session_address = 0;
  DwordWriter wc(a.view());
  CHECK(uvd_enc_destroy_task(wc, bad) == EncodeStatus::BadValue);
  Buffer s(12);
  DwordWriter ws(s.view());
  CHECK(uvd_enc_destroy_task(ws, h) == EncodeStatus::NoSpace);
}

// --- feedback

void put(std::vector<uint8_t>& bytes, uint32_t dword, uint32_t value) { memcpy(&bytes[dword * 4], &value, 4); }

void test_vce_feedback() {
  std::vector<uint8_t> fb(40, 0);
  EncodeFeedback f;
  CHECK(read_vce_feedback(ConstByteView(fb.data(), fb.size()), 0, &f) == FeedbackStatus::Pending);
  put(fb, 1, 1);
  put(fb, 4, 5000);
  put(fb, 9, 200);
  CHECK(read_vce_feedback(ConstByteView(fb.data(), fb.size()), 0, &f) == FeedbackStatus::Ready);
  CHECK_EQ(f.bitstream_bytes, 4800);
  CHECK(read_vce_feedback(ConstByteView(fb.data(), fb.size()), 4800, &f) == FeedbackStatus::Ready);
  CHECK(read_vce_feedback(ConstByteView(fb.data(), fb.size()), 4799, &f) == FeedbackStatus::Malformed);
  put(fb, 9, 5001);
  CHECK(read_vce_feedback(ConstByteView(fb.data(), fb.size()), 0, &f) == FeedbackStatus::Malformed);
  for (size_t n = 0; n < 40; ++n) CHECK(read_vce_feedback(ConstByteView(fb.data(), n), 0, &f) == FeedbackStatus::Truncated);
  // Bit flips: never a size larger than the buffer, never past the reader.
  put(fb, 9, 200);
  for (uint32_t bit = 0; bit < 40 * 8; ++bit) {
    std::vector<uint8_t> flipped = fb;
    flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
    EncodeFeedback g;
    const FeedbackStatus s = read_vce_feedback(ConstByteView(flipped.data(), flipped.size()), 8192, &g);
    if (s == FeedbackStatus::Ready) CHECK(g.bitstream_bytes <= 8192);
  }
}

void test_uvd_enc_feedback() {
  std::vector<uint8_t> fb(40, 0);
  // task_id, first, last, status, has_bitstream, offset, size, filler enabled, filler size, extra bytes.
  put(fb, 0, 7), put(fb, 4, 1), put(fb, 5, 0x100), put(fb, 6, 3000), put(fb, 7, 1), put(fb, 8, 16), put(fb, 9, 24);
  EncodeFeedback f;
  CHECK(read_uvd_enc_feedback(ConstByteView(fb.data(), fb.size()), 0x10000, &f) == FeedbackStatus::Ready);
  CHECK_EQ(f.bitstream_offset, 0x100);
  CHECK_EQ(f.bitstream_bytes, 3000 - 24);
  CHECK_EQ(f.filler_bytes, 16);
  CHECK_EQ(f.status, 0);
  // The data must lie inside the bitstream buffer.
  CHECK(read_uvd_enc_feedback(ConstByteView(fb.data(), fb.size()), 0x100 + 2976, &f) == FeedbackStatus::Ready);
  CHECK(read_uvd_enc_feedback(ConstByteView(fb.data(), fb.size()), 0x100 + 2975, &f) == FeedbackStatus::Malformed);
  CHECK(read_uvd_enc_feedback(ConstByteView(fb.data(), fb.size()), 0x80, &f) == FeedbackStatus::Malformed);
  // Extra bytes larger than the size.
  put(fb, 9, 3001);
  CHECK(read_uvd_enc_feedback(ConstByteView(fb.data(), fb.size()), 0, &f) == FeedbackStatus::Malformed);
  put(fb, 9, 24);
  // No bitstream: ready with nothing.
  put(fb, 4, 0);
  CHECK(read_uvd_enc_feedback(ConstByteView(fb.data(), fb.size()), 0, &f) == FeedbackStatus::Ready);
  CHECK_EQ(f.bitstream_bytes, 0);
  put(fb, 4, 1);
  // Statuses.
  put(fb, 3, 0x10000001);
  CHECK(read_uvd_enc_feedback(ConstByteView(fb.data(), fb.size()), 0, &f) == FeedbackStatus::NotEncoded);
  CHECK_EQ(f.status, 0x10000001);
  put(fb, 3, 5);
  CHECK(read_uvd_enc_feedback(ConstByteView(fb.data(), fb.size()), 0, &f) == FeedbackStatus::Failed);
  put(fb, 3, 0);
  for (size_t n = 0; n < 40; ++n) CHECK(read_uvd_enc_feedback(ConstByteView(fb.data(), n), 0, &f) == FeedbackStatus::Truncated);
  for (uint32_t bit = 0; bit < 40 * 8; ++bit) {
    std::vector<uint8_t> flipped = fb;
    flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
    EncodeFeedback g;
    if (read_uvd_enc_feedback(ConstByteView(flipped.data(), flipped.size()), 0x10000, &g) == FeedbackStatus::Ready) {
      CHECK(g.bitstream_offset <= 0x10000);
      CHECK(g.bitstream_bytes <= 0x10000 - g.bitstream_offset);
    }
  }
}

}  // namespace

int main() {
  test_vce_small_packets();
  test_vce_aux_buffer();
  test_vce_create_packet();
  test_vce_encode_packet();
  test_short_views();
  test_uvd_enc_packets();
  test_vce_tasks_layout();
  test_vce_tasks_checker(false);
  test_vce_tasks_checker(true);
  test_vce_task_refusals();
  test_vce_dual_pipe();
  test_uvd_enc_begin();
  test_uvd_enc_encode();
  test_uvd_enc_destroy_matches_test_ib();
  test_vce_feedback();
  test_uvd_enc_feedback();
  if (g_failed != 0) {
    printf("AmdVideoEncodeTasksTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoEncodeTasksTest: all passed\n");
  return 0;
}
