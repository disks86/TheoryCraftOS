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

// Host test of AV1 encoding on VCN 4 and 5 (AmdVideoAv1Headers, the AV1 path of AmdVideoVcnEncoder and AmdVideoVcnEncodeEngine), against
// docs/Hardware/AMD/VideoCodecs.md 1.3, 9.3, 10.6, 11.1, VideoCodecs.EncodeCommands.md parts 1 and 3, and the AV1 specification:
//
// - the level table of Annex A.3 and the tile layout of 5.9.15;
// - the temporal delimiter and the sequence header OBU read back field by field, every refusal and every view too short for them;
// - the bitstream instruction streams of key and inter frames (VCN 4 and VCN 5 forms, one OBU_FRAME or a frame header OBU and a tile
//   group OBU, a render size, several tiles, quantiser deltas) compared instruction by instruction and bit by bit with streams written out
//   here from the specification's syntax, every refusal and every view too short;
// - the session on a model of the encoder (FakeAmdVideoVcnEncodeEngine, which plays the instructions and codes the tiles with the CPU's
//   Av1PictureEncoder) on VCN 4.0.0, 4.0.2 and 4.0.5 (WA_flags), and 5.0: the packets of every task, the CDF default table packet and
//   buffer, the slots, references, order hints and refresh flags, the OBUs of each temporal unit, every picture decoded by the CPU's AV1
//   decoder sample for sample against the model's reconstruction, and the refusals of prepare();
// - the engine in AmdVideoCodecDevice: AV1 offered after its self-test when the default CDF table is handed over, not offered without
//   it, with a table of the wrong size, on VCN 3, on instance 1 of VCN 4.0 or with the codec-disable bit; the engine's copy of the table;
//   an AV1 session on the engine and the capability table's size limit.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdVideoVcnEncodeEngine.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoAv1Headers.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnSession.hpp"
#include "Hardware/VideoCodec/Software/Av1.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using namespace hardware::amd_video::encode;
using drivertest::FakeAmdVideoVcnEncodeEngine;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// --- levels and tiles

void test_level() {
  CHECK_EQ(av1_level(64, 48, 30, 1), 0);
  CHECK_EQ(av1_level(176, 144, 30, 1), 0);
  CHECK_EQ(av1_level(640, 360, 30, 1), 1);            // 230400 samples > 147456 of 2.0: 2.1
  CHECK_EQ(av1_level(1280, 720, 30, 1), 5);           // 921600 samples: 3.1
  CHECK_EQ(av1_level(1920, 1080, 30, 1), 8);          // 4.0
  CHECK_EQ(av1_level(1920, 1080, 60, 1), 9);          // 124416000 > 70778880: 4.1
  CHECK_EQ(av1_level(3840, 2160, 30, 1), 12);
  CHECK_EQ(av1_level(3840, 2160, 60, 1), 13);
  CHECK_EQ(av1_level(3840, 2160, 120, 1), 14);
  CHECK_EQ(av1_level(7680, 4320, 30, 1), 16);
  CHECK_EQ(av1_level(7680, 4320, 60, 1), 17);
  CHECK_EQ(av1_level(7680, 4320, 120, 1), 18);
  CHECK_EQ(av1_level(16384, 8704, 30, 1), kAv1MaxLevelIdx);   // larger than MaxPicSize of every level
  CHECK_EQ(av1_level(8192, 64, 30, 1), 12);                    // MaxHSize 6144 of 4.x is too small
  CHECK_EQ(av1_level(1920, 1080, 30000, 1001), 8);             // 29.97 frames a second
  CHECK_EQ(av1_level(0, 48, 30, 1), 0);
  CHECK_EQ(av1_level(64, 48, 0, 1), 0);
  CHECK_EQ(av1_level(64, 48, 30, 0), 0);
}

void test_tile_layout() {
  Av1TileLayout t;
  CHECK(av1_tile_layout(64, 48, &t));
  CHECK_EQ(t.sb_cols, 1);
  CHECK_EQ(t.sb_rows, 1);
  CHECK_EQ(t.count(), 1);
  CHECK_EQ(t.max_log2_cols, 0);
  CHECK_EQ(t.max_log2_rows, 0);
  CHECK(av1_tile_layout(4096, 2304, &t));
  CHECK_EQ(t.count(), 1);
  CHECK_EQ(t.max_log2_cols, 6);
  CHECK_EQ(t.max_log2_rows, 6);   // 36 superblock rows
  CHECK(av1_tile_layout(4160, 64, &t));   // 65 superblocks: wider than MAX_TILE_WIDTH
  CHECK_EQ(t.min_log2_cols, 1);
  CHECK_EQ(t.cols_log2, 1);
  CHECK_EQ(t.cols, 2);
  CHECK_EQ(t.col_width_sb, 33);
  CHECK_EQ(t.rows, 1);
  CHECK_EQ(t.rows_log2, 0);
  CHECK(av1_tile_layout(8192, 4352, &t));   // 128 x 68 superblocks: 8704 > MAX_TILE_AREA x 2
  CHECK_EQ(t.cols_log2, 1);
  CHECK_EQ(t.rows_log2, 1);
  CHECK_EQ(t.cols, 2);
  CHECK_EQ(t.rows, 2);
  CHECK_EQ(t.col_width_sb, 64);
  CHECK_EQ(t.row_height_sb, 34);
  CHECK(av1_tile_layout(16384, 16, &t));
  CHECK_EQ(t.cols, 4);
  CHECK_EQ(t.cols_log2, 2);
  CHECK(av1_tile_layout(4100, 8, &t));   // 4104 -> 65 superblocks wide (MiCols rounds to 8 samples)
  CHECK_EQ(t.sb_cols, 65);
  CHECK(!av1_tile_layout(0, 64, &t));
  CHECK(!av1_tile_layout(64, 0, &t));
  CHECK(!av1_tile_layout(65537, 64, &t));
  CHECK(!av1_tile_layout(64, 65537, &t));
}

// --- the stream headers

struct Reader {
  const uint8_t* data;
  size_t size, pos = 0;
  bool overrun = false;
  uint32_t bit() {
    if (pos >= size * 8) { overrun = true; return 0; }
    const uint32_t b = (data[pos / 8] >> (7 - pos % 8)) & 1;
    ++pos;
    return b;
  }
  uint32_t u(uint32_t n) { uint32_t v = 0; while (n--) v = (v << 1) | bit(); return v; }
};

Av1StreamParams stream(uint32_t w, uint32_t h, uint32_t cw, uint32_t ch) {
  Av1StreamParams p;
  p.width = w;
  p.height = h;
  p.coded_width = cw;
  p.coded_height = ch;
  p.level_idx = av1_level(cw, ch, 30, 1);
  return p;
}

void check_sequence_header(const uint8_t* payload, size_t size, const Av1StreamParams& p, uint32_t width_bits, uint32_t height_bits) {
  Reader r{payload, size};
  CHECK_EQ(r.u(3), 0);          // seq_profile
  CHECK_EQ(r.u(1), 0);          // still_picture
  CHECK_EQ(r.u(1), 0);          // reduced_still_picture_header
  CHECK_EQ(r.u(1), 0);          // timing_info_present_flag
  CHECK_EQ(r.u(1), 0);          // initial_display_delay_present_flag
  CHECK_EQ(r.u(5), 0);          // operating_points_cnt_minus_1
  CHECK_EQ(r.u(12), 0);         // operating_point_idc[0]
  CHECK_EQ(r.u(5), p.level_idx);
  if (p.level_idx > 7) CHECK_EQ(r.u(1), 0);   // seq_tier
  CHECK_EQ(r.u(4), width_bits - 1);
  CHECK_EQ(r.u(4), height_bits - 1);
  CHECK_EQ(r.u(width_bits), p.coded_width - 1);
  CHECK_EQ(r.u(height_bits), p.coded_height - 1);
  CHECK_EQ(r.u(1), 0);          // frame_id_numbers_present_flag
  CHECK_EQ(r.u(1), 0);          // use_128x128_superblock
  CHECK_EQ(r.u(1), 0);          // enable_filter_intra
  CHECK_EQ(r.u(1), 0);          // enable_intra_edge_filter
  CHECK_EQ(r.u(1), 0);          // enable_interintra_compound
  CHECK_EQ(r.u(1), 0);          // enable_masked_compound
  CHECK_EQ(r.u(1), 0);          // enable_warped_motion
  CHECK_EQ(r.u(1), 0);          // enable_dual_filter
  CHECK_EQ(r.u(1), 1);          // enable_order_hint
  CHECK_EQ(r.u(1), 0);          // enable_jnt_comp
  CHECK_EQ(r.u(1), 0);          // enable_ref_frame_mvs
  CHECK_EQ(r.u(1), 0);          // seq_choose_screen_content_tools
  CHECK_EQ(r.u(1), 0);          // seq_force_screen_content_tools
  CHECK_EQ(r.u(3), 7);          // order_hint_bits_minus_1
  CHECK_EQ(r.u(1), 0);          // enable_superres
  CHECK_EQ(r.u(1), p.enable_cdef ? 1u : 0u);
  CHECK_EQ(r.u(1), 0);          // enable_restoration
  CHECK_EQ(r.u(1), 0);          // high_bitdepth
  CHECK_EQ(r.u(1), 0);          // mono_chrome
  CHECK_EQ(r.u(1), 0);          // color_description_present_flag
  CHECK_EQ(r.u(1), 0);          // color_range
  CHECK_EQ(r.u(2), 0);          // chroma_sample_position
  CHECK_EQ(r.u(1), 0);          // separate_uv_delta_q
  CHECK_EQ(r.u(1), 0);          // film_grain_params_present
  CHECK_EQ(r.u(1), 1);          // trailing_one_bit
  while (r.pos % 8 != 0) CHECK_EQ(r.bit(), 0);
  CHECK(!r.overrun);
  CHECK_EQ(r.pos, size * 8);
}

void test_stream_headers() {
  uint8_t out[kAv1MaxStreamHeaderBytes];
  uint32_t bytes = 0;
  // A temporal delimiter alone: obu_type 2, obu_has_size_field 1, obu_size 0.
  Av1StreamParams p = stream(64, 48, 64, 48);
  CHECK(write_av1_stream_headers(p, false, ByteView(out), &bytes));
  CHECK_EQ(bytes, 2);
  CHECK_EQ(out[0], 0x12);
  CHECK_EQ(out[1], 0x00);
  // With the sequence header OBU (type 1: 0x0A).
  const struct {
    Av1StreamParams p;
    uint32_t width_bits, height_bits;
  } cases[] = {
      {stream(64, 48, 64, 48), 6, 6},
      {stream(72, 40, 128, 42), 7, 6},
      {stream(1920, 1080, 1920, 1088), 11, 11},   // level 8: the tier bit
      {stream(8192, 4352, 8192, 4352), 13, 13},
      {stream(16, 16, 16, 16), 4, 4},
      {stream(1, 1, 1, 1), 1, 1},                  // max_frame_width_minus_1 0: one bit
  };
  for (const auto& c : cases) {
    Av1StreamParams q = c.p;
    for (int cdef = 0; cdef < 2; ++cdef) {
      q.enable_cdef = cdef != 0;
      CHECK(write_av1_stream_headers(q, true, ByteView(out), &bytes));
      CHECK(bytes > 4);
      CHECK_EQ(out[0], 0x12);
      CHECK_EQ(out[1], 0);
      CHECK_EQ(out[2], 0x0A);
      CHECK_EQ(out[3], bytes - 4);
      check_sequence_header(out + 4, bytes - 4, q, c.width_bits, c.height_bits);
      // Every view too short is refused.
      for (uint32_t n = 0; n < bytes; ++n) {
        uint32_t ignored = 0;
        CHECK(!write_av1_stream_headers(q, true, ByteView(out).first(n), &ignored));
      }
    }
  }
  CHECK_EQ(stream(1920, 1080, 1920, 1088).level_idx, 8);
  // Refusals.
  Av1StreamParams bad = stream(64, 48, 64, 48);
  bad.width = 0;
  CHECK(!write_av1_stream_headers(bad, true, ByteView(out), &bytes));
  bad = stream(64, 48, 64, 48);
  bad.coded_width = 32;   // smaller than the picture
  CHECK(!write_av1_stream_headers(bad, true, ByteView(out), &bytes));
  bad = stream(64, 48, 64, 48);
  bad.coded_height = 40;
  CHECK(!write_av1_stream_headers(bad, true, ByteView(out), &bytes));
  bad = stream(64, 48, 65537, 48);
  CHECK(!write_av1_stream_headers(bad, true, ByteView(out), &bytes));
  bad = stream(64, 48, 64, 48);
  bad.level_idx = 32;
  CHECK(!write_av1_stream_headers(bad, true, ByteView(out), &bytes));
  CHECK(!write_av1_stream_headers(stream(64, 48, 64, 48), false, ByteView(out).first(1), &bytes));
}

// --- the instruction streams

// One instruction as text: "c:<bits>" for COPY, "s<start type>" for OBU_START, the instruction number in hex otherwise.
std::vector<std::string> decode_instructions(const uint32_t* d, uint32_t dwords) {
  std::vector<std::string> out;
  uint32_t i = 0;
  while (i < dwords) {
    const uint32_t size = d[i], type = i + 1 < dwords ? d[i + 1] : 0xFFFFFFFFu;
    if (size < 8 || size % 4 != 0 || i + size / 4 > dwords) {
      out.push_back("bad size");
      return out;
    }
    char text[16];
    if (type == 1) {
      const uint32_t n = d[i + 2];
      std::string bits = "c:";
      if (n == 0 || size != 12 + (n + 31) / 32 * 4) bits = "bad copy";
      for (uint32_t k = 0; k < n && bits[0] == 'c'; ++k) bits += static_cast<char>('0' + ((d[i + 3 + k / 32] >> (31 - k % 32)) & 1));
      // The bits after the last one in the final dword are 0.
      if (n % 32 != 0 && (d[i + 3 + n / 32] & ((1u << (32 - n % 32)) - 1)) != 0) bits = "bad padding";
      out.push_back(bits);
    } else if (type == 2) {
      snprintf(text, sizeof(text), "s%u", size == 12 ? d[i + 2] : 99u);
      out.push_back(text);
    } else {
      snprintf(text, sizeof(text), "%x", size == 8 ? type : 0xBADu);
      out.push_back(text);
    }
    i += size / 4;
  }
  return out;
}

std::string bits(uint32_t value, uint32_t n) {
  std::string s;
  for (uint32_t k = n; k-- > 0;) s += static_cast<char>('0' + ((value >> k) & 1));
  return s;
}

void compare(const std::vector<std::string>& got, const std::vector<std::string>& want, int line) {
  bool same = got == want;
  if (!same) {
    printf("FAILED line %d: instruction streams differ\n  got: ", line);
    for (const auto& s : got) printf(" %s", s.c_str());
    printf("\n want: ");
    for (const auto& s : want) printf(" %s", s.c_str());
    printf("\n");
    ++g_failed;
  }
}

void test_instructions() {
  uint32_t out[kAv1MaxInstructionDwords];
  uint32_t dwords = 0;
  // VCN 4 key frame, 64 x 48: OBU_FRAME (header 0x32), the uncompressed header up to the firmware's tile_info.
  {
    const Av1StreamParams s = stream(64, 48, 64, 48);
    Av1FrameParams f;
    f.generation = VcnEncodeGeneration::Vcn4;
    f.key = true;
    f.disable_frame_end_update_cdf = true;
    CHECK(av1_frame_instructions(s, f, ArrayView<uint32_t>(out), &dwords));
    // show_existing_frame 0, frame_type KEY 00, show_frame 1, disable_cdf_update 0, frame_size_override_flag 0, order_hint 0,
    // render_and_frame_size_different 0, disable_frame_end_update_cdf 1.
    const std::string header = "0" "00" "1" "0" "0" + bits(0, 8) + "0" "1";
    compare(decode_instructions(out, dwords),
            {"s1", "c:00110010", "3", "c:" + header, "9", "a", "c:0", "b", "6", "8", "c", "d", "c:0", "e", "4", "0"}, __LINE__);
    for (uint32_t n = 0; n < dwords; ++n) {
      uint32_t ignored = 0;
      CHECK(!av1_frame_instructions(s, f, ArrayView<uint32_t>(out).first(n), &ignored));
    }
    // disable_cdf_update 1: disable_frame_end_update_cdf is not sent.
    f.disable_cdf_update = true;
    CHECK(av1_frame_instructions(s, f, ArrayView<uint32_t>(out), &dwords));
    compare(decode_instructions(out, dwords),
            {"s1", "c:00110010", "3", "c:0" "00" "1" "1" "0" + bits(0, 8) + "0", "9", "a", "c:0", "b", "6", "8", "c", "d", "c:0", "e", "4", "0"},
            __LINE__);
  }
  // VCN 4 inter frame of 72 x 40 in a 128 x 42 frame: the references, the render size, the firmware's motion-vector syntax.
  {
    const Av1StreamParams s = stream(72, 40, 128, 42);
    Av1FrameParams f;
    f.generation = VcnEncodeGeneration::Vcn4;
    f.key = false;
    f.order_hint = 259;   // sent modulo 256
    f.refresh_frame_flags = 0x01;
    const uint8_t idx[7] = {0, 1, 2, 3, 4, 5, 7};
    memcpy(f.ref_frame_idx, idx, sizeof(idx));
    f.disable_frame_end_update_cdf = true;
    CHECK(av1_frame_instructions(s, f, ArrayView<uint32_t>(out), &dwords));
    std::string header = "0" "01" "1" "0" "0" "0" + bits(3, 8) + "111" + bits(1, 8) + "0";
    for (uint8_t i : idx) header += bits(i, 3);
    header += "1" + bits(71, 16) + bits(39, 16);
    compare(decode_instructions(out, dwords),
            {"s1", "c:00110010", "3", "c:" + header, "5", "7", "c:0" "1", "9", "a", "c:0", "b", "6", "8", "c", "d", "c:" + std::string(9, '0'),
             "e", "4", "0"},
            __LINE__);
    for (uint32_t n = 0; n < dwords; ++n) {
      uint32_t ignored = 0;
      CHECK(!av1_frame_instructions(s, f, ArrayView<uint32_t>(out).first(n), &ignored));
    }
    // A frame header OBU (0x1A) with trailing bits by the firmware, then a tile group OBU (0x22).
    f.frame_obu = false;
    CHECK(av1_frame_instructions(s, f, ArrayView<uint32_t>(out), &dwords));
    compare(decode_instructions(out, dwords),
            {"s2", "c:00011010", "3", "c:" + header, "5", "7", "c:0" "1", "9", "a", "c:0", "b", "6", "8", "c", "d", "c:" + std::string(9, '0'),
             "4", "s3", "c:00100010", "3", "e", "4", "0"},
            __LINE__);
    // Refusals: a reference slot out of range, VCN 3.
    f.frame_obu = true;
    f.ref_frame_idx[3] = 8;
    CHECK(!av1_frame_instructions(s, f, ArrayView<uint32_t>(out), &dwords));
    f.ref_frame_idx[3] = 3;
    f.generation = VcnEncodeGeneration::Vcn3;
    CHECK(!av1_frame_instructions(s, f, ArrayView<uint32_t>(out), &dwords));
    // A key frame does not look at ref_frame_idx.
    f.generation = VcnEncodeGeneration::Vcn4;
    f.key = true;
    f.ref_frame_idx[0] = 9;
    CHECK(av1_frame_instructions(s, f, ArrayView<uint32_t>(out), &dwords));
  }
  // VCN 5 key frame of one tile: the session writes tile_info and the quantiser deltas around the firmware's base_q_idx.
  {
    const Av1StreamParams s = stream(64, 48, 64, 48);
    Av1FrameParams f;
    f.generation = VcnEncodeGeneration::Vcn5;
    f.disable_frame_end_update_cdf = true;
    CHECK(av1_tile_layout(64, 48, &f.tiles));
    CHECK(av1_frame_instructions(s, f, ArrayView<uint32_t>(out), &dwords));
    // uniform_tile_spacing_flag 1; no increment bits (maxLog2TileCols and maxLog2TileRows are 0); no context_update_tile_id.
    const std::string header = "0" "00" "1" "0" "0" + bits(0, 8) + "0" "1" "1";
    compare(decode_instructions(out, dwords),
            {"s1", "c:00110010", "3", "c:" + header, "a", "c:0" "0" "0" "0" "0", "b", "6", "8", "c", "d", "c:0", "e", "4", "0"}, __LINE__);
  }
  // VCN 5 inter frame of two tile columns (4160 x 64), quantiser deltas.
  {
    const Av1StreamParams s = stream(4160, 64, 4160, 64);
    Av1FrameParams f;
    f.generation = VcnEncodeGeneration::Vcn5;
    f.key = false;
    f.order_hint = 1;
    f.refresh_frame_flags = 0x01;
    CHECK(av1_tile_layout(4160, 64, &f.tiles));
    f.delta_q_y_dc = -3;
    f.delta_q_u_ac = 63;
    CHECK(av1_frame_instructions(s, f, ArrayView<uint32_t>(out), &dwords));
    std::string header = "0" "01" "1" "0" "0" "0" + bits(1, 8) + "111" + bits(1, 8) + "0" + std::string(21, '0') + "0";
    // ... is_motion_mode_switchable 0, disable_frame_end_update_cdf 0, uniform 1, increment_tile_cols_log2 0 (1 < maxLog2TileCols 6;
    // maxLog2TileRows is 0: no row bit), then the firmware's context_update_tile_id and tile_size_bytes_minus_1 = 3.
    compare(decode_instructions(out, dwords),
            {"s1", "c:00110010", "3", "c:" + header, "5", "7", "c:0" "0" "1" "0", "9", "c:11", "a",
             "c:1" + bits(0x7D, 7) + "0" "1" + bits(63, 7) + "0" "0", "b", "6", "8", "c", "d", "c:" + std::string(9, '0'), "e", "4", "0"},
            __LINE__);
    for (uint32_t n = 0; n < dwords; ++n) {
      uint32_t ignored = 0;
      CHECK(!av1_frame_instructions(s, f, ArrayView<uint32_t>(out).first(n), &ignored));
    }
    // Refusals: a layout that is not the stream's, a delta out of range, tile size bytes above 4.
    Av1FrameParams bad = f;
    CHECK(av1_tile_layout(64, 64, &bad.tiles));
    CHECK(!av1_frame_instructions(s, bad, ArrayView<uint32_t>(out), &dwords));
    bad = f;
    bad.delta_q_u_dc = 64;
    CHECK(!av1_frame_instructions(s, bad, ArrayView<uint32_t>(out), &dwords));
    bad.delta_q_u_dc = -65;
    CHECK(!av1_frame_instructions(s, bad, ArrayView<uint32_t>(out), &dwords));
    bad.delta_q_u_dc = -64;
    CHECK(av1_frame_instructions(s, bad, ArrayView<uint32_t>(out), &dwords));
    bad = f;
    bad.tile_size_bytes_minus_1 = 4;
    CHECK(!av1_frame_instructions(s, bad, ArrayView<uint32_t>(out), &dwords));
    // (VCN 4 ignores the tile fields: the firmware writes tile_info.)
    bad.generation = VcnEncodeGeneration::Vcn4;
    CHECK(av1_frame_instructions(s, bad, ArrayView<uint32_t>(out), &dwords));
  }
  // A stream that is out of range.
  {
    Av1FrameParams f;
    Av1StreamParams s = stream(64, 48, 64, 48);
    s.coded_width = 0;
    CHECK(!av1_frame_instructions(s, f, ArrayView<uint32_t>(out), &dwords));
  }
  // The longest stream fits kAv1MaxInstructionDwords: VCN 5, several tiles, deltas, render size, frame header + tile group.
  {
    const Av1StreamParams s = stream(8000, 4300, 8192, 4352);
    Av1FrameParams f;
    f.generation = VcnEncodeGeneration::Vcn5;
    f.key = false;
    f.frame_obu = false;
    CHECK(av1_tile_layout(8192, 4352, &f.tiles));
    f.delta_q_y_dc = f.delta_q_u_dc = f.delta_q_u_ac = -1;
    CHECK(av1_frame_instructions(s, f, ArrayView<uint32_t>(out), &dwords));
    CHECK(dwords <= kAv1MaxInstructionDwords);
  }
}

// --- the session on a model of the engine

constexpr reg::Reg kRptr{0x100, 0, false}, kWptr{0x101, 0, false};

struct FakeMapper final : IRegisterMapper {
  uint8_t* host = nullptr;
  uint64_t physical_base = 0, size = 0;
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    if (physical < physical_base || length > size || physical - physical_base > size - length) return false;
    *region = MmioRegion(reinterpret_cast<uint64_t>(host + (physical - physical_base)), length);
    return true;
  }
};

// The default CDF table the tests hand over: a made-up pattern (the real one is the firmware's, status file, open gaps).
std::vector<uint8_t> cdf_table() {
  std::vector<uint8_t> t(kEncodeAv1CdfBytes);
  for (size_t i = 0; i < t.size(); ++i) t[i] = static_cast<uint8_t>(i * 7 + (i >> 8));
  return t;
}

struct Rig {
  static constexpr uint64_t kGpuBase = 0x4'0000'0000ull, kPhysicalBase = 0xE000'0000ull;
  drivertest::DmaArena arena{64ull << 20};
  RegisterModel mmio{"mmio", 0x1000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio};
  AmdVideoRing ring;
  AmdVideoRegisterPort port{regs, kRptr, kWptr};
  std::unique_ptr<FakeAmdVideoVcnEncodeEngine> engine;
  std::vector<uint8_t> work;
  FakeMapper mapper;
  AmdVcnWorkMemory memory;
  IpVersion vcn;
  int generation;
  bool wedged = false;
  std::vector<uint8_t> cdf = cdf_table();

  explicit Rig(IpVersion v) : work(24ull << 20), vcn(v), generation(v.major >= 5 ? 5 : (v.major == 4 ? 4 : (v.major == 3 ? 3 : 2))) {
    AmdVideoRingSetup s;
    s.flavor = RingFlavor::VcnEncode;
    s.kind = generation >= 4 ? RingKind::Unified : RingKind::Encode;
    s.ring_bytes = 4096;
    CHECK(ring.init(arena, s) == RingStatus::Ok);
    ring.attach(&port, nullptr);
    engine = std::make_unique<FakeAmdVideoVcnEncodeEngine>(mmio, kRptr.dword * 4, generation, ring.contents().data(), ring.dwords());
    engine->memory = [this](uint64_t gpu, uint64_t bytes) { return translate(gpu, bytes); };
    engine->allocator = &arena;
    engine->expected_cdf = cdf;
    mmio.define(kWptr.dword * 4).on_write([this](uint64_t value) { engine->kick(static_cast<uint32_t>(value)); });
    mapper.host = work.data();
    mapper.physical_base = kPhysicalBase;
    mapper.size = work.size();
    CHECK(memory.configure(&mapper, kGpuBase, kPhysicalBase, work.size()));
  }
  uint8_t* translate(uint64_t gpu, uint64_t bytes) {
    if (gpu < kGpuBase || bytes > work.size() || gpu - kGpuBase > work.size() - bytes) return nullptr;
    return work.data() + (gpu - kGpuBase);
  }
  AmdVideoVcnEncodeTarget target() {
    AmdVideoVcnEncodeTarget t;
    t.ring = &ring;
    t.time = &time;
    t.memory = &memory;
    t.vcn = vcn;
    t.interface_version = (1u << 16) | 9;
    t.wedged = &wedged;
    t.av1_default_cdf = ConstByteView(cdf.data(), cdf.size());
    return t;
  }
};

EncoderConfig config(uint32_t w, uint32_t h, uint32_t interval, VideoCodec codec = VideoCodec::Av1) {
  EncoderConfig c;
  c.codec = codec;
  c.width = w;
  c.height = h;
  c.input = PixelFormat::I420;
  c.quality = 75;
  c.keyframe_interval = interval;
  return c;
}

std::vector<uint32_t> begin_ids(int gen) {
  const auto id = FakeAmdVideoVcnEncodeEngine::ids(gen);
  return {1, 2, 0x01000001, id.session_init, id.layer_control, id.rc_session_init, id.latency, id.layer_select, id.rc_layer_init,
          id.layer_select, id.rc_per_pic, 0x01000004, 0x01000005};
}

// The AV1 picture task: spec misc, (VCN 5: tile config), the instructions, the encode params, (VCN 5: AV1 encode params), the CDF table.
std::vector<uint32_t> av1_picture_ids(int gen, bool rc_change) {
  const auto id = FakeAmdVideoVcnEncodeEngine::ids(gen);
  std::vector<uint32_t> v = {1, 2};
  if (rc_change) v.insert(v.end(), {id.layer_control, id.layer_select, id.rc_per_pic});
  v.insert(v.end(), {id.layer_select, id.quality, 0x00300001});
  if (gen >= 5) v.insert(v.end(), {0x00300002, 0x00300003, id.enc_params, 0x00300004});
  else v.insert(v.end(), {0x00300002, id.enc_params});
  v.insert(v.end(), {0x19, id.ctx});
  if (gen >= 5) v.push_back(id.ctx_override);
  v.insert(v.end(), {id.bitstream, id.feedback});
  if (gen >= 5) v.push_back(id.metadata);
  v.insert(v.end(), {id.intra_refresh, id.qp_map, id.input_format, id.output_format, 0x01000007, 0x01000003});
  return v;
}

// The OBUs of a temporal unit: (type, payload size), false on a malformed one.
bool split_obus(ConstByteView data, std::vector<std::pair<uint32_t, uint64_t>>* out) {
  size_t i = 0;
  while (i < data.size()) {
    const uint8_t header = data[i++];
    if ((header & 0x87) != 0x02) return false;   // forbidden bit 0, no extension, obu_has_size_field 1, reserved 0
    uint64_t size = 0;
    for (uint32_t shift = 0;; shift += 7) {
      if (i >= data.size() || shift > 56) return false;
      const uint8_t b = data[i++];
      size |= uint64_t{b & 0x7Fu} << shift;
      if ((b & 0x80) == 0) break;
    }
    if (size > data.size() - i) return false;
    out->push_back({(header >> 3) & 0xFu, size});
    i += size;
  }
  return true;
}

void paint(VideoFrameBuffer& frame, uint32_t width, uint32_t height, uint32_t k) {
  const ByteView y = frame.plane(0), u = frame.plane(1), v = frame.plane(2);
  for (uint32_t row = 0; row < height; ++row)
    for (uint32_t col = 0; col < width; ++col) {
      const bool inside = col - (8 + 4 * k) < 16u && row - 8 < 16u;
      y[uint64_t{row} * width + col] = static_cast<uint8_t>(inside ? 220 : 40 + (col * 3 + row * 2) % 150);
    }
  for (uint32_t row = 0; row < height / 2; ++row)
    for (uint32_t col = 0; col < width / 2; ++col) {
      u[uint64_t{row} * (width / 2) + col] = static_cast<uint8_t>(110 + col % 9);
      v[uint64_t{row} * (width / 2) + col] = static_cast<uint8_t>(140 - row % 5);
    }
}

void test_session(IpVersion vcn, uint32_t w, uint32_t h, uint32_t coded_w, uint32_t coded_h, uint32_t wa_flags) {
  Rig rig(vcn);
  const int gen = rig.generation;
  constexpr uint32_t kPictures = 7, kInterval = 4;
  Av1Decoder decoder(rig.arena);
  VideoFrameBuffer source(rig.arena);
  CHECK(source.allocate({w, h, PixelFormat::I420}));
  {
    AmdVideoVcnEncoder session(rig.arena, rig.target(), config(w, h, kInterval));
    CHECK(session.prepare());
    CHECK(session.codec() == VideoCodec::Av1);
    CHECK_EQ(session.quantiser_i(), 66);   // quality 75: qindex 4 + 25 x 246 / 99
    CHECK_EQ(session.quantiser_p(), 74);
    for (uint32_t i = 0; i < kPictures; ++i) {
      paint(source, w, h, i % 3);
      VideoPacket packet;
      CHECK(session.submit(source.frame(int64_t{i} * 1000, true)) == SubmitResult::Accepted);
      CHECK(session.receive(&packet));
      const bool key = i % kInterval == 0;
      CHECK(packet.keyframe == key);
      std::vector<std::pair<uint32_t, uint64_t>> obus;
      CHECK(split_obus(packet.data, &obus));
      CHECK_EQ(obus.size(), key ? 3u : 2u);
      if (obus.size() == (key ? 3u : 2u)) {
        CHECK_EQ(obus[0].first, kAv1ObuTemporalDelimiter);
        CHECK_EQ(obus[0].second, 0);
        if (key) CHECK_EQ(obus[1].first, kAv1ObuSequenceHeader);
        CHECK_EQ(obus.back().first, kAv1ObuFrame);
      }
      CHECK(decoder.decode(packet.data, packet.pts_us));
      VideoFrame out;
      CHECK(decoder.receive(&out));
      // The decoder shows the coded frame; it is the model's reconstruction sample for sample.
      CHECK(out.format.width == coded_w && out.format.height == coded_h);
      if (out.format.width == coded_w && out.format.height == coded_h && i < rig.engine->encoded.size()) {
        const auto& luma = rig.engine->encoded[i].luma;
        uint32_t bad = 0;
        for (uint32_t y = 0; y < coded_h && luma.size() == uint64_t{coded_w} * coded_h; ++y)
          for (uint32_t x = 0; x < coded_w; ++x) bad += out.plane[0][uint64_t{y} * out.stride[0] + x] != luma[uint64_t{y} * coded_w + x];
        CHECK_EQ(luma.size(), uint64_t{coded_w} * coded_h);
        CHECK_EQ(bad, 0);
        const uint64_t error = encode_luma_error(source.frame(0, true), out, w, h);
        if (error > 12) {
          printf("FAILED: AV1 on VCN %u.%u.%u picture %u: luma error %llu\n", vcn.major, vcn.minor, vcn.revision, i, (unsigned long long)error);
          ++g_failed;
        }
      }
    }
    CHECK_EQ(session.pictures_encoded(), kPictures);
    CHECK_EQ(session.rate_control_updates(), gen >= 5 ? 0 : 3);
  }
  FakeAmdVideoVcnEncodeEngine& e = *rig.engine;
  CHECK_EQ(e.unknown, 0);
  CHECK_EQ(e.problems, 0);
  for (int line : e.problem_lines) printf("  (the model's problem at FakeAmdVideoVcnEncodeEngine.hpp:%d)\n", line);
  CHECK_EQ(e.inits, 1);
  CHECK_EQ(e.closes, 1);
  CHECK_EQ(e.encodes, kPictures);
  CHECK(e.sessions.empty());
  CHECK(!rig.wedged);
  CHECK_EQ(e.task_packets.size(), kPictures + 2);
  if (e.task_packets.size() == kPictures + 2) {
    CHECK(e.task_packets[0] == begin_ids(gen));
    for (uint32_t i = 0; i < kPictures; ++i) {
      const bool change = gen < 5 && (i == 1 || i == 4 || i == 5);
      if (e.task_packets[i + 1] != av1_picture_ids(gen, change)) {
        printf("FAILED: AV1 picture %u packets (generation %d):", i, gen);
        for (uint32_t id : e.task_packets[i + 1]) printf(" %x", id);
        printf("\n");
        ++g_failed;
      }
    }
  }
  // The begin task's session init: the AV1 standard, the aligned size, WA_flags (VCN 4).
  if (!e.ibs.empty()) {
    const auto& ib = e.ibs[0];
    bool found = false;
    for (size_t i = gen >= 4 ? 4 : 0; i + 12 < ib.size() && ib[i] >= 8; i += ib[i] / 4)
      if (ib[i + 1] == FakeAmdVideoVcnEncodeEngine::ids(gen).session_init) {
        found = true;
        CHECK_EQ(ib[i + 2], 2);   // RENCODE_ENCODE_STANDARD_AV1
        CHECK_EQ(ib[i + 3], coded_w);
        CHECK_EQ(ib[i + 4], coded_h);
        if (gen == 4) CHECK_EQ(ib[i + 11], wa_flags);
        break;
      }
    CHECK(found);
  }
  CHECK_EQ(e.encoded.size(), kPictures);
  uint32_t cdf_offsets[2] = {0, 0}, cdef_offsets[2] = {0, 0};
  for (uint32_t i = 0; i < e.encoded.size(); ++i) {
    const auto& p = e.encoded[i];
    const bool key = i % kInterval == 0;
    CHECK_EQ(p.standard, 2);
    CHECK_EQ(p.pic_type, key ? 2u : 1u);
    CHECK_EQ(p.frame_type, key ? 0u : 1u);
    CHECK_EQ(p.reconstructed, i % 2);
    CHECK_EQ(p.reference, key ? 0xFFFFFFFFu : (i - 1) % 2);
    CHECK_EQ(p.qp, key ? 66u : 74u);
    CHECK_EQ(p.order_hint, i % kInterval);
    CHECK_EQ(p.refresh, key ? 0xFFu : 0x01u);
    for (uint32_t idx : p.ref_frame_idx) CHECK_EQ(idx, 0);
    CHECK(p.use_cdf_default);
    CHECK(p.cdf_matches);
    CHECK_EQ(p.mv_precision, 0x10);   // RENCODE_AV1_MV_PRECISION_DISALLOW_HIGH_PRECISION
    CHECK(p.obu_types == std::vector<uint32_t>{kAv1ObuFrame});
    CHECK_EQ(p.tiles, 1);
    if (!key) CHECK(p.intra + p.skipped > 0);
    cdf_offsets[p.reconstructed] = p.cdf_offset;
    cdef_offsets[p.reconstructed] = p.cdef_offset;
  }
  // Each slot has its own CDF and CDEF contexts: in the DPB before VCN 5 (different offsets), on VCN 5 at the same place of each slot's
  // own metadata block (the same offsets, after the block's 1024 bytes of encode metadata).
  if (gen >= 5) {
    CHECK_EQ(cdf_offsets[0], cdf_offsets[1]);
    CHECK_EQ(cdef_offsets[0], cdef_offsets[1]);
    CHECK(cdf_offsets[0] >= 1024);
  } else {
    CHECK(cdf_offsets[0] != cdf_offsets[1]);
    CHECK(cdef_offsets[0] != cdef_offsets[1]);
  }
  CHECK(cdf_offsets[0] != 0 && cdef_offsets[0] != 0);
  CHECK(cdf_offsets[0] != cdef_offsets[0]);
  for (const auto& ib : e.ibs) CHECK(ib.size() <= AmdVideoVcnEncoder::kIbDwords);
}

void test_refusals() {
  // VCN 3 has no AV1 encoder; no table, or one of the wrong size; pictures below 16 x 16; odd sizes.
  {
    Rig rig(IpVersion{3, 0, 0});
    AmdVideoVcnEncoder session(rig.arena, rig.target(), config(64, 48, 30));
    CHECK(!session.prepare());
  }
  {
    Rig rig(IpVersion{4, 0, 0});
    AmdVideoVcnEncodeTarget t = rig.target();
    t.av1_default_cdf = ConstByteView();
    AmdVideoVcnEncoder none(rig.arena, t, config(64, 48, 30));
    CHECK(!none.prepare());
    t.av1_default_cdf = ConstByteView(rig.cdf.data(), rig.cdf.size() - 4);
    AmdVideoVcnEncoder short_table(rig.arena, t, config(64, 48, 30));
    CHECK(!short_table.prepare());
    AmdVideoVcnEncoder tiny(rig.arena, rig.target(), config(14, 48, 30));
    CHECK(!tiny.prepare());
    AmdVideoVcnEncoder flat(rig.arena, rig.target(), config(64, 14, 30));
    CHECK(!flat.prepare());
    AmdVideoVcnEncoder ok(rig.arena, rig.target(), config(16, 16, 30));
    CHECK(ok.prepare());
    CHECK_EQ(rig.engine->jobs, 0);
  }
  // VCN 5: a layout of more tile columns than the tile configuration packet holds (16384 wide: four).
  {
    Rig rig(IpVersion{5, 0, 0});
    AmdVideoVcnEncoder wide(rig.arena, rig.target(), config(16384, 64, 30));
    CHECK(!wide.prepare());
  }
}

// A damaged packet from the engine: the feedback names more bytes than the buffer holds; a task without output. The next picture is a key
// frame again (a temporal delimiter and a sequence header).
void test_failures() {
  Rig rig(IpVersion{4, 0, 0});
  VideoFrameBuffer source(rig.arena);
  CHECK(source.allocate({64, 48, PixelFormat::I420}));
  paint(source, 64, 48, 0);
  AmdVideoVcnEncoder session(rig.arena, rig.target(), config(64, 48, 30));
  CHECK(session.prepare());
  VideoPacket packet;
  CHECK(session.submit(source.frame(0, true)) == SubmitResult::Accepted);
  CHECK(session.receive(&packet) && packet.keyframe);
  rig.engine->no_output = true;
  CHECK(session.submit(source.frame(1000, true)) == SubmitResult::Invalid);
  rig.engine->no_output = false;
  rig.engine->corrupt_feedback = true;
  CHECK(session.submit(source.frame(2000, true)) == SubmitResult::Invalid);
  rig.engine->corrupt_feedback = false;
  CHECK(session.submit(source.frame(3000, true)) == SubmitResult::Accepted);
  CHECK(session.receive(&packet));
  CHECK(packet.keyframe);
  std::vector<std::pair<uint32_t, uint64_t>> obus;
  CHECK(split_obus(packet.data, &obus));
  CHECK_EQ(obus.size(), 3);
  Av1Decoder decoder(rig.arena);
  CHECK(decoder.decode(packet.data, packet.pts_us));
  VideoFrame out;
  CHECK(decoder.receive(&out));
  CHECK_EQ(rig.engine->unknown, 0);
}

// --- the engine in the device

AmdVideoVcnEncodeConfig engine_config(Rig& rig, uint32_t mask = 0, bool table = true) {
  AmdVideoVcnEncodeConfig c;
  c.vcn = rig.vcn;
  c.codec_disable_mask = mask;
  c.ring = &rig.ring;
  c.interface_version = (1u << 16) | 20;
  c.mapper = &rig.mapper;
  c.work_gpu = Rig::kGpuBase;
  c.work_physical = Rig::kPhysicalBase;
  c.work_bytes = rig.work.size();
  if (table) c.av1_default_cdf = ConstByteView(rig.cdf.data(), rig.cdf.size());
  return c;
}

void test_device() {
  const uint32_t avc = codec_mask(VideoCodec::H264), hevc = codec_mask(VideoCodec::Hevc), av1 = codec_mask(VideoCodec::Av1);
  constexpr uint32_t kPictures = AmdVideoVcnEncodeEngine::kSelfTestPictures;
  // VCN 4.0 and 5.0 with the table: all three self-tests pass; an AV1 session runs on the engine with the engine's copy of the table.
  const IpVersion versions[] = {IpVersion{4, 0, 0}, IpVersion{5, 0, 0}};
  for (const IpVersion v : versions) {
    Rig rig(v);
    AmdVideoCodecDevice device(rig.arena, rig.time);
    std::vector<uint8_t> caller = rig.cdf;   // the family unit's table, changed after enable_encode
    AmdVideoVcnEncodeConfig c = engine_config(rig);
    c.av1_default_cdf = ConstByteView(caller.data(), caller.size());
    CHECK(device.enable_encode(c) == EncodeEnable::Enabled);
    for (uint8_t& b : caller) b = static_cast<uint8_t>(~b);
    CHECK_EQ(device.info().accelerated_encode_codecs, avc | hevc | av1);
    CHECK(strstr(device.engine_summary(), "H.264, H.265 and AV1 encode on the engine (self-tests passed)") != nullptr);
    CHECK_EQ(rig.engine->encodes, 3 * kPictures);
    uint32_t av1_tests = 0;
    for (const auto& e : rig.engine->encoded) av1_tests += e.standard == 2;
    CHECK_EQ(av1_tests, kPictures);
    {
      UniquePointer<IVideoEncoder> session = device.create_encoder(config(64, 48, 30));
      CHECK(session.get() != nullptr);
      CHECK_EQ(device.encode_engine().open_sessions(), 1);
      VideoFrameBuffer source(rig.arena);
      CHECK(source.allocate({64, 48, PixelFormat::I420}));
      paint(source, 64, 48, 1);
      CHECK(session->submit(source.frame(0, true)) == SubmitResult::Accepted);
      VideoPacket packet;
      CHECK(session->receive(&packet) && packet.keyframe);
      Av1Decoder decoder(rig.arena);
      CHECK(decoder.decode(packet.data, packet.pts_us));
      VideoFrame out;
      CHECK(decoder.receive(&out));
      CHECK(out.format.width == 64 && out.format.height == 48);
      if (out.format.width == 64 && out.format.height == 48) CHECK(encode_luma_error(source.frame(0, true), out, 64, 48) <= 12);
      CHECK(!rig.engine->encoded.empty() && rig.engine->encoded.back().cdf_matches);
    }
    CHECK_EQ(device.encode_engine().open_sessions(), 0);
    {
      // The table's largest AV1 picture is 8192 x 4352: one wider is not taken by the engine.
      UniquePointer<IVideoEncoder> big = device.create_encoder(config(8192 + 16, 64, 30));
      CHECK_EQ(device.encode_engine().open_sessions(), 0);
    }
    CHECK_EQ(rig.engine->unknown, 0);
    CHECK_EQ(rig.engine->problems, 0);
  }
  // Without the table, or with one of the wrong size: H.264 and H.265 only, and the status says why.
  for (int wrong = 0; wrong < 2; ++wrong) {
    Rig rig(IpVersion{4, 0, 0});
    AmdVideoCodecDevice device(rig.arena, rig.time);
    AmdVideoVcnEncodeConfig c = engine_config(rig, 0, wrong != 0);
    if (wrong) c.av1_default_cdf = ConstByteView(rig.cdf.data(), 4096);
    CHECK(device.enable_encode(c) == EncodeEnable::Enabled);
    CHECK_EQ(device.info().accelerated_encode_codecs, avc | hevc);
    CHECK(strstr(device.engine_summary(), "AV1 on the CPU: no default CDF table") != nullptr);
    CHECK_EQ(rig.engine->encodes, 2 * kPictures);
    UniquePointer<IVideoEncoder> session = device.create_encoder(config(64, 48, 30));
    CHECK_EQ(device.encode_engine().open_sessions(), 0);
  }
  // The codec-disable bit, instance 1 of VCN 4.0 (AV1 on instance 0 only), VCN 3.0: no AV1 even with the table.
  {
    Rig rig(IpVersion{4, 0, 0});
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(device.enable_encode(engine_config(rig, kCodecDisableAv1)) == EncodeEnable::Enabled);
    CHECK_EQ(device.info().accelerated_encode_codecs, avc | hevc);
    CHECK_EQ(rig.engine->encodes, 2 * kPictures);
  }
  {
    Rig rig(IpVersion{4, 0, 0});
    AmdVideoCodecDevice device(rig.arena, rig.time);
    AmdVideoVcnEncodeConfig c = engine_config(rig);
    c.instance = 1;
    CHECK(device.enable_encode(c) == EncodeEnable::Enabled);
    CHECK_EQ(device.info().accelerated_encode_codecs, avc | hevc);
  }
  {
    Rig rig(IpVersion{3, 0, 0});
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(device.enable_encode(engine_config(rig)) == EncodeEnable::Enabled);
    CHECK_EQ(device.info().accelerated_encode_codecs, avc | hevc);
    CHECK(strstr(device.engine_summary(), "H.264 and H.265 encode on the engine (self-tests passed)") != nullptr);
    CHECK(strstr(device.engine_summary(), "AV1") == nullptr);
  }
  // AV1 alone (H.264 and H.265 turned off).
  {
    Rig rig(IpVersion{5, 0, 0});
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(device.enable_encode(engine_config(rig, kCodecDisableH264 | kCodecDisableHevc)) == EncodeEnable::Enabled);
    CHECK_EQ(device.info().accelerated_encode_codecs, av1);
    CHECK(strstr(device.engine_summary(), "AV1 encode on the engine (self-test passed; H.264 and H.265 on the CPU)") != nullptr);
    CHECK_EQ(rig.engine->encodes, kPictures);
    // Without the table nothing is left to encode.
    Rig other(IpVersion{5, 0, 0});
    AmdVideoCodecDevice none(other.arena, other.time);
    CHECK(none.enable_encode(engine_config(other, kCodecDisableH264 | kCodecDisableHevc, false)) == EncodeEnable::NoEncode);
    CHECK_EQ(other.engine->jobs, 0);
  }
  // The AV1 self-test fails (the model's coder has no allocator: every AV1 picture is refused); H.264 and H.265 stay.
  {
    Rig rig(IpVersion{4, 0, 0});
    rig.engine->allocator = nullptr;
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(device.enable_encode(engine_config(rig)) == EncodeEnable::Enabled);
    CHECK_EQ(device.info().accelerated_encode_codecs, avc | hevc);
    CHECK(strstr(device.engine_summary(), "the AV1 self-test failed") != nullptr);
  }
}

}  // namespace

int main() {
  test_level();
  test_tile_layout();
  test_stream_headers();
  test_instructions();
  test_session(IpVersion{4, 0, 0}, 64, 48, 64, 48, 0);
  test_session(IpVersion{4, 0, 2}, 64, 48, 64, 48, 1);
  test_session(IpVersion{4, 0, 5}, 64, 48, 64, 48, 1);
  test_session(IpVersion{4, 0, 0}, 72, 40, 128, 42, 0);   // 64 x 16 alignment; a height of 8 x odd gets 2 more rows (9.3)
  test_session(IpVersion{5, 0, 0}, 64, 48, 64, 48, 0);
  test_session(IpVersion{5, 0, 0}, 72, 40, 72, 40, 0);    // 8 x 2 alignment
  test_refusals();
  test_failures();
  test_device();
  if (g_failed) {
    printf("AmdVideoAv1Test: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdVideoAv1Test: all passed\n");
  return 0;
}
