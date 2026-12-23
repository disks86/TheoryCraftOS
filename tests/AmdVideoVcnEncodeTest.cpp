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

// Host test of the generated VCN encode packets (AmdVideoVcnEncodePackets, docs/Hardware/AMD/VideoCodecs.EncodeCommands.md part 3, the
// radeon_vcn_enc_1_2 to _5_0 tables), the per-generation identifiers (part 1), the VCN encode task builders and the feedback reader
// (AmdVideoVcnEncode, VideoCodecs.md 10.6 and 10.7). Packet lengths and dword positions were counted by hand from the document's tables;
// the destroy task of every VCN model is compared with the kernel's own encode test IB (AmdVideoTestIbs), which was written separately
// from section 10.6.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoTestIbs.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnEncode.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using namespace hardware::amd_video::encode;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Buffer {
  std::vector<uint32_t> words;
  explicit Buffer(size_t n = 8192) : words(n, 0xCCCCCCCCu) {}
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(words.data(), words.size()); }
};

constexpr VcnEncodeContext ctx_of(int gen, uint32_t standard = kRencodeEncodeStandardH264) {
  return VcnEncodeContext{static_cast<VcnEncodeGeneration>(gen), standard};
}

// The packets of a task as (identifier, size in bytes) from `from` to `to`, following the size dwords.
std::vector<std::pair<uint32_t, uint32_t>> walk(const Buffer& b, uint64_t from, uint64_t to) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  uint64_t at = from;
  while (at < to) {
    const uint32_t size = b.words[at];
    if (size < 8 || size % 4 != 0) {
      out.push_back({0xDEADu, size});
      break;
    }
    out.push_back({b.words[at + 1], size});
    at += size / 4;
  }
  if (at != to) out.push_back({0xBADu, uint32_t(at)});
  return out;
}

std::vector<uint32_t> ids(const std::vector<std::pair<uint32_t, uint32_t>>& packets) {
  std::vector<uint32_t> out;
  for (auto& p : packets) out.push_back(p.first);
  return out;
}

// --- identifiers

void test_identifiers() {
  const VcnEncodeCommands v1 = vcn_encode_commands(VcnEncodeGeneration::Vcn1);
  const VcnEncodeCommands v2 = vcn_encode_commands(VcnEncodeGeneration::Vcn2);
  const VcnEncodeCommands v4 = vcn_encode_commands(VcnEncodeGeneration::Vcn4);
  const VcnEncodeCommands v5 = vcn_encode_commands(VcnEncodeGeneration::Vcn5);
  CHECK_EQ(v1.session_info, 1);
  CHECK_EQ(v1.slice_header, 0x0a);
  CHECK_EQ(v1.enc_params, 0x0b);
  CHECK_EQ(v1.ctx, 0x0d);
  CHECK_EQ(v1.feedback, 0x10);
  CHECK_EQ(v1.input_format, 0);
  CHECK_EQ(v1.slice_info_h264, 0);
  CHECK_EQ(v2.slice_header, 0x0b);
  CHECK_EQ(v2.enc_params, 0x0f);
  CHECK_EQ(v2.ctx, 0x11);
  CHECK_EQ(v2.bitstream, 0x12);
  CHECK_EQ(v2.feedback, 0x15);
  CHECK_EQ(v2.input_format, 0x0c);
  CHECK_EQ(v2.enc_statistics, 0x19);
  CHECK_EQ(v4.enc_statistics, 0x1a);
  CHECK_EQ(v4.cdf_default_table_av1, 0x19);
  CHECK_EQ(v4.bitstream_instruction_av1, 0x00300002);
  CHECK_EQ(v4.slice_info_h264, 0x00200005);
  CHECK_EQ(v4.slice_info_hevc, 0x00100004);
  CHECK_EQ(v4.rc_per_pic_ex, 0x1d);
  CHECK_EQ(v4.metadata, 0);
  CHECK_EQ(v5.bitstream_instruction_av1, 0x00300003);
  CHECK_EQ(v5.tile_config_av1, 0x00300002);
  CHECK_EQ(v5.slice_info_hevc, 0x00100005);
  CHECK_EQ(v5.enc_params_hevc, 0x00100004);
  CHECK_EQ(v5.ctx_override, 0x1d);
  CHECK_EQ(v5.metadata, 0x1c);
  CHECK_EQ(v5.rc_per_pic_ex, 0);
  const VcnEncodeCommands bad = vcn_encode_commands(static_cast<VcnEncodeGeneration>(9));
  CHECK_EQ(bad.session_info, 0);

  VcnEncodeGeneration g{};
  CHECK(!vcn_encode_generation(VcnModel::None, &g));
  CHECK(vcn_encode_generation(VcnModel::Vcn10, &g) && g == VcnEncodeGeneration::Vcn1);
  CHECK(vcn_encode_generation(VcnModel::Vcn25, &g) && g == VcnEncodeGeneration::Vcn2);
  CHECK(vcn_encode_generation(VcnModel::Vcn30, &g) && g == VcnEncodeGeneration::Vcn3);
  CHECK(vcn_encode_generation(VcnModel::Vcn405, &g) && g == VcnEncodeGeneration::Vcn4);
  CHECK(vcn_encode_generation(VcnModel::Vcn502, &g) && g == VcnEncodeGeneration::Vcn5);
}

// --- packets

void test_session_packets() {
  for (int gen = 1; gen <= 5; ++gen) {
    Buffer b;
    DwordWriter w(b.view());
    VcnEncSessionInfo si;
    si.interface_version = 0x00010009u;
    si.session_address = 0x0000'1234'5678'9000ull;
    CHECK(emit(w, si, ctx_of(gen)));
    CHECK_EQ(b.words[0], 24);
    CHECK_EQ(b.words[1], 1);
    CHECK_EQ(b.words[2], 0x00010009u);
    CHECK_EQ(b.words[3], 0x1234);
    CHECK_EQ(b.words[4], 0x56789000u);
    CHECK_EQ(b.words[5], gen < 3 ? 1u : 0u);   // engine type before the 3.0 emitter, 0 from it on

    VcnEncSessionInit init;
    init.encode_standard = 1, init.aligned_picture_width = 1920, init.aligned_picture_height = 1088, init.padding_width = 0;
    init.padding_height = 8, init.pre_encode_mode = 2, init.pre_encode_chroma_enabled = 1, init.slice_output_enabled = 7;
    init.display_remote = 9, init.wa_flags = 0x55;
    const uint64_t at = w.position();
    CHECK(emit(w, init, ctx_of(gen)));
    const uint32_t expected_bytes[] = {0, 40, 40, 44, 52, 48};
    CHECK_EQ(b.words[at], expected_bytes[gen]);
    CHECK_EQ(b.words[at + 1], 3);
    CHECK_EQ(b.words[at + 4], 1088);
    CHECK_EQ(b.words[at + 8], 1);
    if (gen < 3) {
      CHECK_EQ(b.words[at + 9], 9);       // display_remote follows pre_encode_chroma_enabled
    } else {
      CHECK_EQ(b.words[at + 9], 7);       // slice_output_enabled
      CHECK_EQ(b.words[at + 10], 9);
    }
    if (gen == 4) {
      CHECK_EQ(b.words[at + 11], 0x55);   // WA_flags, then a zero dword
      CHECK_EQ(b.words[at + 12], 0);
    }
    if (gen == 5) CHECK_EQ(b.words[at + 11], 0);
  }
}

void test_ctx_packet_sizes() {
  // Counted from the tables: header 2, address 2, swizzle/pitches/count 4, 34 x 2 offsets, 2 pre-encode pitches, 34 x 2, ...
  const uint32_t expected_dwords[] = {0, 149, 152, 153, 287, 1031};
  for (int gen = 1; gen <= 5; ++gen) {
    Buffer b;
    DwordWriter w(b.view());
    VcnEncCtx c;
    c.context_address = 0x8000'0000ull;
    c.metadata_address = 0x9000'0000ull;
    c.swizzle_mode = 3, c.rec_luma_pitch = 2048, c.rec_chroma_pitch = 2048, c.num_reconstructed_pictures = 2;
    c.reconstructed_pictures_luma_offset[0] = 0x100, c.reconstructed_pictures_chroma_offset[0] = 0x200;
    c.reconstructed_pictures_luma_offset[1] = 0x300, c.reconstructed_pictures_chroma_offset[1] = 0x400;
    c.reconstructed_pictures_frame_context_buffer_offset[1] = 0x40;
    c.colloc_buffer_offset = 0xC0;
    c.two_pass_search_center_map_offset = 0x77;
    c.av1_av1_sdb_intermediate_context_offset = 0x99;
    c.reconstructed_pictures_av1_av1_cdf_frame_context_offset[0] = 0xAA;
    CHECK(emit(w, c, ctx_of(gen, gen >= 4 ? kRencodeEncodeStandardAv1 : kRencodeEncodeStandardH264)));
    CHECK_EQ(w.position(), expected_dwords[gen]);
    CHECK_EQ(b.words[0], expected_dwords[gen] * 4);
    CHECK_EQ(b.words[1], gen == 1 ? 0x0d : 0x11);
    CHECK_EQ(b.words[2], 0);
    CHECK_EQ(b.words[3], 0x80000000u);
    if (gen <= 3) {
      CHECK_EQ(b.words[4], 3);
      CHECK_EQ(b.words[7], 2);
      CHECK_EQ(b.words[8], 0x100);   // luma and chroma interleaved per picture
      CHECK_EQ(b.words[9], 0x200);
      CHECK_EQ(b.words[10], 0x300);
      CHECK_EQ(b.words[11], 0x400);
    }
    if (gen == 1) CHECK_EQ(b.words[148], 0x77);
    if (gen == 3) {
      CHECK_EQ(b.words[76], 0xC0);   // colloc offset right after the first picture loop
      CHECK_EQ(b.words[150], 0x77);
      CHECK_EQ(b.words[151], 0);
      CHECK_EQ(b.words[152], 0);
    }
    if (gen == 4) {
      CHECK_EQ(b.words[8], 0x100);
      CHECK_EQ(b.words[9], 0x200);
      CHECK_EQ(b.words[10], 0xAA);   // AV1: the CDF frame context offset in the picture slot
      CHECK_EQ(b.words[285], 0x77);
      CHECK_EQ(b.words[286], 0x99);  // AV1: the SDB intermediate offset instead of the colloc offset
    }
    if (gen == 5) {
      CHECK_EQ(b.words[4], 2);       // the count comes right after the address
      // Slot 1 starts at 5 + 15: dpb address, luma pitch, dpb address, chroma pitch, dpb address, 0, swizzle, meta + offset.
      CHECK_EQ(b.words[20], 0);
      CHECK_EQ(b.words[21], 0x80000000u);
      CHECK_EQ(b.words[22], 2048);
      CHECK_EQ(b.words[29], 3);
      CHECK_EQ(b.words[30], 0);
      CHECK_EQ(b.words[31], 0x90000040u);
      CHECK_EQ(b.words[1030], 0x99);
    }
  }
  // The legacy H.264 ctx on VCN 4 writes zeros in the AV1 slots and the colloc offset last.
  Buffer b;
  DwordWriter w(b.view());
  VcnEncCtx c;
  c.reconstructed_pictures_av1_av1_cdf_frame_context_offset[0] = 0xAA;
  c.colloc_buffer_offset = 0xC0;
  CHECK(emit(w, c, ctx_of(4)));
  CHECK_EQ(b.words[10], 0);
  CHECK_EQ(b.words[286], 0xC0);
}

void test_ctx_tier2() {
  Buffer b;
  DwordWriter w(b.view());
  VcnEncCtxTier2 c;
  c.num_refs = 2;
  c.reconstructed_pictures_luma_address[1] = 0x1'0000'1000ull;
  c.reconstructed_pictures_chroma_address[1] = 0x1'0000'2000ull;
  c.reconstructed_pictures_luma_pitch[1] = 256, c.reconstructed_pictures_chroma_pitch[1] = 128, c.reconstructed_pictures_swizzle_mode[1] = 9;
  c.reconstructed_pictures_fcb_address[1] = 0x2'0000'0000ull;
  c.fcb_offset_h264_colloc_buffer_offset = 0x66;
  c.pre_encode_reconstructed_pictures_luma_address[1] = 0x3'0000'0000ull;
  CHECK(!emit(w, c, ctx_of(4)));     // tier 2 exists on VCN 5 only
  CHECK(emit(w, c, ctx_of(5)));
  CHECK_EQ(w.position(), 1031);
  CHECK_EQ(b.words[2], 0);           // no DPB buffer: two zero dwords
  CHECK_EQ(b.words[3], 0);
  CHECK_EQ(b.words[4], 2);
  for (uint32_t i = 5; i < 20; ++i) CHECK_EQ(b.words[i], 0);   // slot 0 empty: 15 zeros
  CHECK_EQ(b.words[20], 1);
  CHECK_EQ(b.words[21], 0x1000);
  CHECK_EQ(b.words[22], 256);
  CHECK_EQ(b.words[23], 1);
  CHECK_EQ(b.words[24], 0x2000);
  CHECK_EQ(b.words[25], 128);
  CHECK_EQ(b.words[29], 9);
  CHECK_EQ(b.words[30], 2);
  CHECK_EQ(b.words[31], 0);
  CHECK_EQ(b.words[32], 0x66);       // H.264: colloc then 0
  CHECK_EQ(b.words[33], 0);
  CHECK_EQ(b.words[34], 0);
  // Pre-encode slots are zero without pre_encode_mode, then filled with it.
  const uint64_t pre1 = 5 + 34 * 15 + 15;
  CHECK_EQ(b.words[pre1], 0);
  c.pre_encode_mode = 1;
  DwordWriter w2(b.view());
  CHECK(emit(w2, c, ctx_of(5)));
  CHECK_EQ(b.words[pre1], 3);
  CHECK_EQ(b.words[pre1 + 1], 0);
}

void test_codec_packets() {
  Buffer b;
  DwordWriter w(b.view());
  // CDF default table: VCN 4 writes the address low dword first (address swap), VCN 5 high first.
  VcnEncCdfDefaultTable cdf;
  cdf.use_cdf_default = 1, cdf.cdf_address = 0x0000'00AB'1234'5600ull;
  CHECK(!emit(w, cdf, ctx_of(3, kRencodeEncodeStandardAv1)));
  CHECK(emit(w, cdf, ctx_of(4, kRencodeEncodeStandardAv1)));
  CHECK_EQ(b.words[0], 20);
  CHECK_EQ(b.words[1], 0x19);
  CHECK_EQ(b.words[3], 0x12345600u);
  CHECK_EQ(b.words[4], 0xAB);
  uint64_t at = w.position();
  CHECK(emit(w, cdf, ctx_of(5, kRencodeEncodeStandardAv1)));
  CHECK_EQ(b.words[at + 3], 0xAB);
  CHECK_EQ(b.words[at + 4], 0x12345600u);

  // AV1 spec misc: 12 dwords on VCN 4 (fixed tail 0, 0, ~0, ~0), 50 on VCN 5 (four CDEF strength arrays of 8, one after another).
  VcnEncSpecMiscAv1 sm;
  sm.num_of_tiles = 4, sm.cdef_mode = 1;
  for (uint32_t i = 0; i < 8; ++i) sm.cdef_y_pri_strength[i] = 0x10 + i, sm.cdef_uv_sec_strength[i] = 0x40 + i;
  sm.delta_q_v_ac = 0x5A;
  at = w.position();
  CHECK(emit(w, sm, ctx_of(4, kRencodeEncodeStandardAv1)));
  CHECK_EQ(b.words[at], 48);
  CHECK_EQ(b.words[at + 1], 0x00300001);
  CHECK_EQ(b.words[at + 7], 4);
  CHECK_EQ(b.words[at + 10], 0xFFFFFFFFu);
  CHECK_EQ(b.words[at + 11], 0xFFFFFFFFu);
  at = w.position();
  CHECK(emit(w, sm, ctx_of(5, kRencodeEncodeStandardAv1)));
  CHECK_EQ(b.words[at], 200);
  CHECK_EQ(b.words[at + 7], 0x10);
  CHECK_EQ(b.words[at + 14], 0x17);
  CHECK_EQ(b.words[at + 31], 0x40);
  CHECK_EQ(b.words[at + 38], 0x47);
  CHECK_EQ(b.words[at + 47], 0x5A);

  // AV1 tile config (VCN 5): 2 + 2 + 2 + 16 + 1 + 32 x 2 + 3 = 90 dwords, groups as start/end pairs.
  VcnEncTileConfigAv1 tc;
  tc.num_tile_cols = 2, tc.num_tile_rows = 1, tc.tile_widths[1] = 30, tc.num_tile_groups = 1, tc.tile_groups_start[0] = 0;
  tc.tile_groups_end[0] = 1, tc.tile_size_bytes_minus_1 = 3;
  at = w.position();
  CHECK(!emit(w, tc, ctx_of(4, kRencodeEncodeStandardAv1)));
  CHECK(emit(w, tc, ctx_of(5, kRencodeEncodeStandardAv1)));
  CHECK_EQ(b.words[at], 360);
  CHECK_EQ(b.words[at + 5], 30);
  CHECK_EQ(b.words[at + 22], 1);
  CHECK_EQ(b.words[at + 24], 1);
  CHECK_EQ(b.words[at + 89], 3);

  // HEVC encode params (VCN 5): ref_list0[0], 14 zeros, two counts.
  VcnEncEncodeParamsHevc hp;
  hp.ref_list0_0 = 5, hp.num_active_references_l0 = 1, hp.lsm_reference_pictures_list_index = 2;
  at = w.position();
  CHECK(emit(w, hp, ctx_of(5, kRencodeEncodeStandardHevc)));
  CHECK_EQ(b.words[at], 76);
  CHECK_EQ(b.words[at + 1], 0x00100004);
  CHECK_EQ(b.words[at + 2], 5);
  for (uint32_t i = 3; i < 17; ++i) CHECK_EQ(b.words[at + i], 0);
  CHECK_EQ(b.words[at + 17], 1);
  CHECK_EQ(b.words[at + 18], 2);

  // QP map: the address only when a map type is set, then a zero pitch.
  VcnEncQpMap qp;
  qp.qp_map_address = 0x1234'0000ull;
  at = w.position();
  CHECK(emit(w, qp, ctx_of(2)));
  CHECK_EQ(b.words[at], 24);
  CHECK_EQ(b.words[at + 1], 0x14);
  CHECK_EQ(b.words[at + 4], 0);
  qp.qp_map_type = kRencodeQpMapTypeDelta;
  at = w.position();
  CHECK(emit(w, qp, ctx_of(2)));
  CHECK_EQ(b.words[at + 4], 0x12340000u);
  CHECK_EQ(b.words[at + 5], 0);

  // Slice header: 16 template dwords then 16 (instruction, bits) pairs = 50 dwords.
  VcnEncSliceHeader sh;
  sh.header_template[0] = 0xDEADBEEFu;
  sh.instruction[0] = kRencodeHeaderInstructionCopy, sh.num_bits[0] = 13;
  sh.instruction[1] = kRencodeH264HeaderInstructionFirstMb;
  at = w.position();
  CHECK(emit(w, sh, ctx_of(1)));
  CHECK_EQ(b.words[at], 200);
  CHECK_EQ(b.words[at + 1], 0x0a);
  CHECK_EQ(b.words[at + 2], 0xDEADBEEFu);
  CHECK_EQ(b.words[at + 18], 1);
  CHECK_EQ(b.words[at + 19], 13);
  CHECK_EQ(b.words[at + 20], 0x00020000u);

  // H.264 encode params: 4 dwords of payload on VCN 1/2, 18 on VCN 3/4, 13 + 2 x 32 on VCN 5.
  VcnEncEncodeParamsH264 h;
  h.is_reference = 1;
  at = w.position();
  CHECK(emit(w, h, ctx_of(2)));
  CHECK_EQ(b.words[at], 24);
  at = w.position();
  CHECK(emit(w, h, ctx_of(3)));
  CHECK_EQ(b.words[at], 80);
  CHECK_EQ(b.words[at + 19], 1);
  at = w.position();
  CHECK(emit(w, h, ctx_of(5)));
  CHECK_EQ(b.words[at], 4 * (2 + 5 + 32 + 1 + 32 + 1 + 4));
  CHECK_EQ(b.words[at + 4], 1);

  // Preset: the identifier is the encoding-mode operation itself.
  VcnEncOpPreset preset;
  preset.preset_mode = kRencodeIbOpSetQualityEncodingMode;
  at = w.position();
  CHECK(emit(w, preset, ctx_of(1)));
  CHECK_EQ(b.words[at], 8);
  CHECK_EQ(b.words[at + 1], 0x01000008);
  preset.preset_mode = kRencodeIbOpEncode;
  CHECK(!emit(w, preset, ctx_of(1)));

  // AV1 instructions: the header and the caller's stream.
  const uint32_t stream[] = {kRencodeAv1BitstreamInstructionObuStart, kRencodeObuStartTypeFrame, kRencodeAv1BitstreamInstructionEnd};
  VcnEncObuInstruction obu;
  obu.instructions = ArrayView<const uint32_t>(stream, 3);
  at = w.position();
  CHECK(emit(w, obu, ctx_of(5, kRencodeEncodeStandardAv1)));
  CHECK_EQ(b.words[at], 20);
  CHECK_EQ(b.words[at + 1], 0x00300003);
  CHECK_EQ(b.words[at + 2], 2);
  CHECK_EQ(b.words[at + 4], 0);

  // Packets a generation does not have are refused.
  CHECK(!emit(w, VcnEncInputFormat{}, ctx_of(1)));
  CHECK(!emit(w, VcnEncMetadata{}, ctx_of(4)));
  CHECK(!emit(w, VcnEncSliceInfoH264{}, ctx_of(3)));
  CHECK(!emit(w, VcnEncRcPerPicEx{}, ctx_of(5)));
  CHECK(!emit(w, VcnEncSessionInfo{}, ctx_of(0)));
  CHECK(!emit(w, VcnEncSessionInfo{}, ctx_of(6)));
}

void test_short_views() {
  VcnEncCtx c;
  for (int gen = 1; gen <= 5; ++gen) {
    Buffer full;
    DwordWriter wf(full.view());
    CHECK(emit(wf, c, ctx_of(gen)));
    const uint64_t need = wf.position();
    for (uint64_t n = 0; n < need; n += (n < 8 ? 1 : 97)) {
      Buffer b(n + 4);
      DwordWriter w(ArrayView<uint32_t>(b.words.data(), n));
      CHECK(!emit(w, c, ctx_of(gen)));
      for (uint64_t i = n; i < n + 4; ++i) CHECK_EQ(b.words[i], 0xCCCCCCCCu);   // never past the view
    }
  }
}

// --- tasks

constexpr uint64_t kSession = 0x0000'0040'0000'0000ull;

VcnEncTaskHeader header_of(uint32_t version) {
  VcnEncTaskHeader h;
  h.session.interface_version = version;
  h.session.session_address = kSession;
  h.task.task_id = 7;
  h.task.allowed_max_num_feedbacks = 1;
  return h;
}

void test_destroy_matches_test_ib() {
  const VcnModel models[] = {VcnModel::Vcn10, VcnModel::Vcn20, VcnModel::Vcn25, VcnModel::Vcn30, VcnModel::Vcn40,
                             VcnModel::Vcn403, VcnModel::Vcn405, VcnModel::Vcn50, VcnModel::Vcn501, VcnModel::Vcn502};
  for (VcnModel model : models) {
    for (bool signature : {false, true}) {
      VcnEncStream stream;
      CHECK(vcn_encode_generation(model, &stream.context.generation));
      stream.signature = signature;
      Buffer a, b;
      DwordWriter wa(a.view());
      CHECK(vcn_encode_destroy_task(wa, stream, header_of(0x0001000Fu)) == EncodeStatus::Ok);
      EncodeTestIb ib;
      ib.interface_version = 0x0001000Fu, ib.session_buffer = kSession, ib.task_id = 7, ib.allowed_max_num_feedbacks = 1;
      DwordWriter wb(b.view());
      CHECK(vcn_encode_test_ib(wb, model, TestMessage::Destroy, ib, signature));
      CHECK_EQ(wa.position(), wb.position());
      for (uint64_t i = 0; i < wb.position(); ++i) CHECK_EQ(a.words[i], b.words[i]);
    }
  }
  VcnEncStream bad;
  bad.context.generation = static_cast<VcnEncodeGeneration>(0);
  Buffer b;
  DwordWriter w(b.view());
  CHECK(vcn_encode_destroy_task(w, bad, header_of(1)) == EncodeStatus::BadValue);
  VcnEncStream ok;
  VcnEncTaskHeader h = header_of(1);
  h.session.session_address = 0;
  CHECK(vcn_encode_destroy_task(w, ok, h) == EncodeStatus::BadValue);
  h.session.session_address = uint64_t{1} << 48;
  CHECK(vcn_encode_destroy_task(w, ok, h) == EncodeStatus::BadValue);
  DwordWriter tiny(ArrayView<uint32_t>(b.words.data(), 10));
  CHECK(vcn_encode_destroy_task(tiny, ok, header_of(1)) == EncodeStatus::NoSpace);
}

VcnEncBegin begin_of(uint32_t standard, const VcnEncLayer* layers, uint32_t count) {
  VcnEncBegin b;
  b.header = header_of(0x00010009u);
  b.session_init.encode_standard = standard;
  b.session_init.aligned_picture_width = 1280;
  b.session_init.aligned_picture_height = 720;
  b.layer_control.max_num_temporal_layers = count;
  b.layer_control.num_temporal_layers = count;
  b.layers = ArrayView<const VcnEncLayer>(layers, count);
  return b;
}

void test_begin() {
  VcnEncLayer layers[2];
  layers[0].rc_layer_init.target_bit_rate = 1000000;
  layers[1].rc_layer_init.target_bit_rate = 2000000;
  // VCN 1, H.264, two layers, legacy per-picture rate control.
  {
    VcnEncStream s;
    Buffer b;
    DwordWriter w(b.view());
    CHECK(vcn_encode_begin_task(w, s, begin_of(kRencodeEncodeStandardH264, layers, 2)) == EncodeStatus::Ok);
    const auto packets = walk(b, 0, w.position());
    const std::vector<uint32_t> expected = {1, 2, 0x01000001, 3, 4, 6, 0x22, 5, 7, 5, 8, 5, 7, 5, 8, 0x01000004, 0x01000005};
    CHECK(ids(packets) == expected);
    CHECK_EQ(b.words[8], 4 * (w.position() - 6));   // task size: task info to the end
    CHECK_EQ(b.words[6 + 5 + 2 + 10 + 4 + 4 + 3 + 3 + 2], 1000000);   // first layer's target bit rate
  }
  // VCN 3 extended rate control; VCN 5 sends RATE_CONTROL_PER_PICTURE with the 5.0 layout.
  {
    VcnEncStream s;
    s.context = ctx_of(3);
    s.rc_form = VcnRcPerPicForm::Extended;
    Buffer b;
    DwordWriter w(b.view());
    CHECK(vcn_encode_begin_task(w, s, begin_of(kRencodeEncodeStandardH264, layers, 1)) == EncodeStatus::Ok);
    const auto packets = walk(b, 0, w.position());
    CHECK_EQ(packets[10].first, 0x1d);
    CHECK_EQ(packets[10].second, 72);
    s.context = ctx_of(5);
    Buffer b5;
    DwordWriter w5(b5.view());
    CHECK(vcn_encode_begin_task(w5, s, begin_of(kRencodeEncodeStandardH264, layers, 1)) == EncodeStatus::Ok);
    // Unified: engine info first (4 dwords).
    CHECK_EQ(b5.words[1], kVcnEngineInfo);
    CHECK_EQ(b5.words[2], 2);
    CHECK_EQ(b5.words[3], 4 * w5.position());
    const auto p5 = walk(b5, 4, w5.position());
    CHECK_EQ(p5[3].first, 3);
    CHECK_EQ(p5[3].second, 48);
    CHECK_EQ(p5[10].first, 8);
    CHECK_EQ(p5[10].second, 72);
  }
  // Refusals.
  VcnEncStream s;
  Buffer b;
  DwordWriter w(b.view());
  VcnEncBegin bad = begin_of(kRencodeEncodeStandardHevc, layers, 2);
  CHECK(vcn_encode_begin_task(w, s, bad) == EncodeStatus::BadValue);          // standard differs from the stream's
  bad = begin_of(kRencodeEncodeStandardH264, layers, 2);
  bad.layer_control.max_num_temporal_layers = 1;
  CHECK(vcn_encode_begin_task(w, s, bad) == EncodeStatus::BadValue);
  bad = begin_of(kRencodeEncodeStandardH264, layers, 2);
  bad.layers = ArrayView<const VcnEncLayer>(layers, 1);
  CHECK(vcn_encode_begin_task(w, s, bad) == EncodeStatus::BadValue);
  bad = begin_of(kRencodeEncodeStandardH264, layers, 0);
  CHECK(vcn_encode_begin_task(w, s, bad) == EncodeStatus::BadValue);
  VcnEncStream av1;
  av1.context = ctx_of(3, kRencodeEncodeStandardAv1);
  CHECK(vcn_encode_begin_task(w, av1, begin_of(kRencodeEncodeStandardAv1, layers, 1)) == EncodeStatus::BadValue);
  av1.context = ctx_of(4, 7);
  CHECK(vcn_encode_begin_task(w, av1, begin_of(7, layers, 1)) == EncodeStatus::BadValue);
  CHECK_EQ(w.position(), 0);   // nothing written by a refused task
  for (uint64_t n = 0; n < 60; ++n) {
    DwordWriter tw(ArrayView<uint32_t>(b.words.data(), n));
    CHECK(vcn_encode_begin_task(tw, s, begin_of(kRencodeEncodeStandardH264, layers, 2)) == EncodeStatus::NoSpace);
  }
}

struct Picture {
  VcnEncH264 h264;
  VcnEncHevc hevc;
  VcnEncAv1 av1;
  VcnEncCtx ctx;
  VcnEncCtxTier2 tier2;
  VcnEncCtxOverride override_;
  VcnEncLayer layers[2];
  uint32_t instructions[2] = {kRencodeAv1BitstreamInstructionObuStart, kRencodeAv1BitstreamInstructionEnd};
  VcnEncPicture p;

  explicit Picture(uint32_t standard, int gen, bool tier2_form = false) {
    p.header = header_of(0x00010009u);
    p.h264 = standard == kRencodeEncodeStandardH264 ? &h264 : nullptr;
    p.hevc = standard == kRencodeEncodeStandardHevc ? &hevc : nullptr;
    p.av1 = standard == kRencodeEncodeStandardAv1 ? &av1 : nullptr;
    av1.instructions.instructions = ArrayView<const uint32_t>(instructions, 2);
    av1.cdf.cdf_address = 0x7000'0000ull;
    ctx.context_address = 0x5000'0000ull;
    ctx.metadata_address = 0x5800'0000ull;
    ctx.num_reconstructed_pictures = 2;
    if (tier2_form) {
      p.context_tier2 = &tier2;
    } else {
      p.context = &ctx;
      if (gen >= 5) p.context_override = &override_;
    }
    p.params.input_luma_address = 0x6000'0000ull;
    p.params.input_chroma_address = 0x6100'0000ull;
    p.params.reconstructed_picture_index = 1;
    p.bitstream.bitstream_address = 0x6200'0000ull;
    p.bitstream.video_bitstream_buffer_size = 0x10000;
    p.feedback.feedback_address = 0x6300'0000ull;
    p.metadata.metadata_address = 0x6400'0000ull;
    p.preset.preset_mode = kRencodeIbOpSetSpeedEncodingMode;
    p.layers = ArrayView<const VcnEncLayer>(layers, 2);
    p.num_temporal_layers = 2;
    p.temporal_layer_index = 1;
  }
};

std::vector<uint32_t> encode_ids(const VcnEncStream& s, const VcnEncPicture& p, Buffer& b, EncodeStatus* status, uint64_t* end) {
  DwordWriter w(b.view());
  *status = vcn_encode_picture_task(w, s, p);
  *end = w.position();
  const uint64_t from = vcn_encode_unified(s.context.generation) ? (s.signature ? 8 : 4) : 0;
  return ids(walk(b, from, w.position()));
}

void test_encode_orders() {
  // VCN 1, H.264, no rate-control change.
  {
    Picture pic(kRencodeEncodeStandardH264, 1);
    VcnEncStream s;
    Buffer b;
    EncodeStatus st;
    uint64_t end;
    const auto got = encode_ids(s, pic.p, b, &st, &end);
    CHECK(st == EncodeStatus::Ok);
    const std::vector<uint32_t> expected = {1, 2, 0x00200001, 5, 9, 0x00200001, 0x00200002, 0x00200004, 0x0a, 0x0b, 0x00200003, 0x0d,
                                            0x0e, 0x10, 0x0c, 0x21, 0x01000006, 0x01000003};
    CHECK(got == expected);
    CHECK_EQ(b.words[8], 4 * (end - 6));
    // The layer select names the picture's layer.
    CHECK_EQ(b.words[6 + 5 + 4 + 2], 1);
  }
  // VCN 3, HEVC, rate control and per-picture change on two layers, statistics on.
  {
    Picture pic(kRencodeEncodeStandardHevc, 3);
    pic.p.need_rate_control = pic.p.need_rc_per_pic = true;
    pic.p.statistics.statistics_address = 0x6500'0000ull;
    pic.p.statistics.encode_stats_type = kRencodeStatisticsType0;
    VcnEncStream s;
    s.context = ctx_of(3, kRencodeEncodeStandardHevc);
    Buffer b;
    EncodeStatus st;
    uint64_t end;
    const auto got = encode_ids(s, pic.p, b, &st, &end);
    CHECK(st == EncodeStatus::Ok);
    const std::vector<uint32_t> expected = {1, 2, 0x00100001, 4, 5, 7, 5, 8, 5, 7, 5, 8, 5, 9, 0x00100001, 0x00100002, 0x00100003, 0x0b,
                                            0x0f, 0x11, 0x12, 0x15, 0x19, 0x10, 0x14, 0x0c, 0x0d, 0x01000006, 0x01000003};
    CHECK(got == expected);
  }
  // VCN 4, AV1 (unified, signature): no slice control or deblocking, the AV1 headers without tile config or codec params.
  {
    Picture pic(kRencodeEncodeStandardAv1, 4);
    VcnEncStream s;
    s.context = ctx_of(4, kRencodeEncodeStandardAv1);
    s.signature = true;
    Buffer b;
    EncodeStatus st;
    uint64_t end;
    const auto got = encode_ids(s, pic.p, b, &st, &end);
    CHECK(st == EncodeStatus::Ok);
    const std::vector<uint32_t> expected = {1, 2, 5, 9, 0x00300001, 0x00300002, 0x0f, 0x19, 0x11, 0x12, 0x15, 0x10, 0x14, 0x0c, 0x0d,
                                            0x01000006, 0x01000003};
    CHECK(got == expected);
    CHECK_EQ(b.words[1], kVcnSignature);
    CHECK_EQ(b.words[3], end - 4);
    uint32_t sum = 0;
    for (uint64_t i = 4; i < end; ++i) sum += b.words[i];
    CHECK_EQ(b.words[2], sum);
    CHECK_EQ(b.words[7], 4 * (end - 4));
  }
  // VCN 5, AV1 with the tier-2 context: tile config and AV1 encode params, metadata, no override.
  {
    Picture pic(kRencodeEncodeStandardAv1, 5, true);
    VcnEncStream s;
    s.context = ctx_of(5, kRencodeEncodeStandardAv1);
    Buffer b;
    EncodeStatus st;
    uint64_t end;
    const auto got = encode_ids(s, pic.p, b, &st, &end);
    CHECK(st == EncodeStatus::Ok);
    const std::vector<uint32_t> expected = {1, 2, 5, 9, 0x00300001, 0x00300002, 0x00300003, 0x0f, 0x00300004, 0x19, 0x11, 0x12, 0x15,
                                            0x1c, 0x10, 0x14, 0x0c, 0x0d, 0x01000006, 0x01000003};
    CHECK(got == expected);
  }
  // VCN 5, HEVC, legacy context with override, variable slices (slice info with the V5 identifier).
  {
    Picture pic(kRencodeEncodeStandardHevc, 5);
    pic.hevc.slice_control.slice_control_mode = kRencodeHevcSliceControlModeVariableCtbs;
    VcnEncStream s;
    s.context = ctx_of(5, kRencodeEncodeStandardHevc);
    Buffer b;
    EncodeStatus st;
    uint64_t end;
    const auto got = encode_ids(s, pic.p, b, &st, &end);
    CHECK(st == EncodeStatus::Ok);
    const std::vector<uint32_t> expected = {1, 2, 0x00100001, 0x00100005, 5, 9, 0x00100001, 0x00100005, 0x00100002, 0x00100003, 0x0b,
                                            0x0f, 0x00100004, 0x11, 0x1d, 0x12, 0x15, 0x1c, 0x10, 0x14, 0x0c, 0x0d, 0x01000006,
                                            0x01000003};
    CHECK(got == expected);
  }
}

void test_encode_refusals() {
  Buffer b;
  auto refused = [&](const VcnEncStream& s, const VcnEncPicture& p) {
    DwordWriter w(b.view());
    const EncodeStatus st = vcn_encode_picture_task(w, s, p);
    return st == EncodeStatus::BadValue && w.position() == 0;
  };
  VcnEncStream h264;
  VcnEncStream av1_5;
  av1_5.context = ctx_of(5, kRencodeEncodeStandardAv1);
  {
    Picture pic(kRencodeEncodeStandardH264, 1);
    pic.p.hevc = &pic.hevc;                       // two codec parts
    CHECK(refused(h264, pic.p));
  }
  {
    Picture pic(kRencodeEncodeStandardHevc, 1);   // codec part of the wrong standard
    CHECK(refused(h264, pic.p));
  }
  {
    Picture pic(kRencodeEncodeStandardH264, 1);
    pic.h264.slice_control.slice_control_mode = kRencodeH264SliceControlModeVariableMbs;   // no slice info identifier before VCN 4
    CHECK(refused(h264, pic.p));
  }
  {
    Picture pic(kRencodeEncodeStandardH264, 1);
    pic.p.context_tier2 = &pic.tier2;             // both context forms
    CHECK(refused(h264, pic.p));
    pic.p.context = nullptr;                      // tier 2 before VCN 5
    CHECK(refused(h264, pic.p));
  }
  {
    Picture pic(kRencodeEncodeStandardAv1, 5);
    pic.p.context_override = nullptr;             // VCN 5 legacy context without its override
    CHECK(refused(av1_5, pic.p));
  }
  {
    Picture pic(kRencodeEncodeStandardAv1, 5);
    pic.av1.instructions.instructions = ArrayView<const uint32_t>();
    CHECK(refused(av1_5, pic.p));
  }
  {
    Picture pic(kRencodeEncodeStandardAv1, 5);
    pic.p.metadata.metadata_address = 0;
    CHECK(refused(av1_5, pic.p));
  }
  {
    Picture pic(kRencodeEncodeStandardAv1, 5);
    pic.ctx.reconstructed_pictures_frame_context_buffer_offset[3] = 0xFFFFFFFFu;
    pic.ctx.metadata_address = (uint64_t{1} << 48) - 0x1000;   // offset would pass 48 bits
    CHECK(refused(av1_5, pic.p));
  }
  auto each = [&](auto mutate) {
    Picture pic(kRencodeEncodeStandardH264, 1);
    mutate(pic);
    return refused(h264, pic.p);
  };
  CHECK(each([](Picture& p) { p.p.header.session.session_address = 0; }));
  CHECK(each([](Picture& p) { p.p.params.input_luma_address = 0; }));
  CHECK(each([](Picture& p) { p.p.params.input_chroma_address = uint64_t{1} << 48; }));
  CHECK(each([](Picture& p) { p.p.bitstream.bitstream_address = 0; }));
  CHECK(each([](Picture& p) { p.p.feedback.feedback_address = 0; }));
  CHECK(each([](Picture& p) { p.ctx.context_address = 0; }));
  CHECK(each([](Picture& p) { p.ctx.num_reconstructed_pictures = 0; }));
  CHECK(each([](Picture& p) { p.ctx.num_reconstructed_pictures = 35; }));
  CHECK(each([](Picture& p) { p.p.params.reconstructed_picture_index = 2; }));
  CHECK(each([](Picture& p) { p.p.temporal_layer_index = 2; }));
  CHECK(each([](Picture& p) { p.p.num_temporal_layers = 5, p.p.temporal_layer_index = 0; }));
  CHECK(each([](Picture& p) { p.p.need_rate_control = true, p.p.layers = ArrayView<const VcnEncLayer>(p.layers, 1); }));
  CHECK(each([](Picture& p) { p.p.qp_map.qp_map_type = kRencodeQpMapTypeDelta; }));
  CHECK(each([](Picture& p) { p.p.preset.preset_mode = kRencodeIbOpEncode; }));
  CHECK(each([](Picture& p) { p.p.bitstream.video_bitstream_data_offset = 0x10000; }));
  CHECK(each([](Picture& p) { p.p.bitstream.video_bitstream_buffer_size = 0; }));
  CHECK(each([](Picture& p) { p.p.statistics.statistics_address = uint64_t{1} << 50; }));
  CHECK(each([](Picture& p) { p.p.context_override = &p.override_; }));   // override before VCN 5
  CHECK(!each([](Picture&) {}));

  // Short views: NoSpace and nothing past the view.
  Picture pic(kRencodeEncodeStandardHevc, 5);
  VcnEncStream s;
  s.context = ctx_of(5, kRencodeEncodeStandardHevc);
  Buffer full;
  DwordWriter wf(full.view());
  CHECK(vcn_encode_picture_task(wf, s, pic.p) == EncodeStatus::Ok);
  for (uint64_t n = 0; n < wf.position(); n += 37) {
    Buffer t(n + 2);
    DwordWriter w(ArrayView<uint32_t>(t.words.data(), n));
    CHECK(vcn_encode_picture_task(w, s, pic.p) == EncodeStatus::NoSpace);
    CHECK_EQ(t.words[n], 0xCCCCCCCCu);
  }
}

// --- feedback

void put32(std::vector<uint8_t>& b, uint32_t at, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) b[at * 4 + i] = uint8_t(v >> (8 * i));
}

void test_feedback() {
  std::vector<uint8_t> fb(kVcnEncodeFeedbackBytes, 0);
  EncodeFeedback out;
  CHECK(read_vcn_encode_feedback(ConstByteView(fb.data(), fb.size()), 0, &out) == FeedbackStatus::Pending);
  put32(fb, 1, 1);
  put32(fb, 6, 5000);
  put32(fb, 8, 40);
  CHECK(read_vcn_encode_feedback(ConstByteView(fb.data(), fb.size()), 0, &out) == FeedbackStatus::Ready);
  CHECK_EQ(out.bitstream_bytes, 4960);
  CHECK(read_vcn_encode_feedback(ConstByteView(fb.data(), fb.size()), 4960, &out) == FeedbackStatus::Ready);
  CHECK(read_vcn_encode_feedback(ConstByteView(fb.data(), fb.size()), 4959, &out) == FeedbackStatus::Malformed);
  put32(fb, 8, 5001);
  CHECK(read_vcn_encode_feedback(ConstByteView(fb.data(), fb.size()), 0, &out) == FeedbackStatus::Malformed);
  put32(fb, 8, 40);
  // Truncation at every length.
  for (size_t n = 0; n < fb.size(); ++n) {
    CHECK(read_vcn_encode_feedback(ConstByteView(fb.data(), n), 0, &out) == FeedbackStatus::Truncated);
  }
  // Bit flips: every result is one of the defined outcomes and a Ready size never passes the buffer.
  for (size_t bit = 0; bit < fb.size() * 8; ++bit) {
    std::vector<uint8_t> f = fb;
    f[bit / 8] ^= uint8_t(1u << (bit % 8));
    EncodeFeedback o;
    const FeedbackStatus st = read_vcn_encode_feedback(ConstByteView(f.data(), f.size()), 8192, &o);
    CHECK(st == FeedbackStatus::Ready || st == FeedbackStatus::Pending || st == FeedbackStatus::Malformed);
    if (st == FeedbackStatus::Ready) CHECK(o.bitstream_bytes <= 8192);
  }
}

}  // namespace

int main() {
  test_identifiers();
  test_session_packets();
  test_ctx_packet_sizes();
  test_ctx_tier2();
  test_codec_packets();
  test_short_views();
  test_destroy_matches_test_ib();
  test_begin();
  test_encode_orders();
  test_encode_refusals();
  test_feedback();
  if (g_failed != 0) {
    printf("AmdVideoVcnEncodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoVcnEncodeTest: all passed\n");
  return 0;
}
