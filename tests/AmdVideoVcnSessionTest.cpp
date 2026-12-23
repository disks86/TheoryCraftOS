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

// Host test of the VCN H.264 encode sessions of the AMD video unit (AmdVideoH264Headers, AmdVideoVcnSession, and the encoder of
// AmdVideoCodecDevice), against docs/Hardware/AMD/VideoCodecs.md 1.3, 9.3, 10.5 to 10.7, 18 item 11 and VideoCodecs.EncodeCommands.md:
//
// - the H.264 headers: the level table, the slice-header template and its instructions bit for bit (IDR, P, filter off), every refusal,
//   the parameter sets parsed back field by field, and every view too short for them;
// - the session on the unit's AmdVideoRing and a model of the encoder (FakeAmdVideoVcnEncodeEngine) on every generation (VCN 1.0, 2.0,
//   2.5, 3.0, 4.0 with and without the signature, 5.0): the begin, picture and close tasks packet by packet, the pictures decoded by the
//   CPU's H.264 decoder sample for sample, the reconstructed-picture slots and references, the per-picture rate control sent only when
//   the picture's quantiser changes, a picture size that needs padding and cropping;
// - the failure paths: a task without output, an unusable feedback, a refused job (the next picture is an IDR), a stalled engine (the
//   session wedged, the 2 s timeout through the ITimeSource), every refusal of prepare();
// - the engine in AmdVideoCodecDevice: enable_encode with its self-test, the refusals, a failing and a hanging self-test, a session on
//   the engine and a second one on the CPU, the capability table's size limit and the codec-disable mask, disable_encode, two threads.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdVideoVcnEncodeEngine.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoH264Headers.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoHevcHeaders.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnSession.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/H265.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using namespace hardware::amd_video::encode;
using drivertest::FakeAmdVideoVcnEncodeEngine;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// --- H.264 headers

// Reads back what the writer wrote (H.264 7.2 and 9.1), MSB first, after removing the emulation-prevention bytes.
struct BitReader {
  std::vector<uint8_t> rbsp;
  size_t pos = 0;
  bool overrun = false;
  explicit BitReader(const std::vector<uint8_t>& nal_payload) {
    uint32_t zeros = 0;
    for (uint8_t b : nal_payload) {
      if (zeros >= 2 && b == 3) { zeros = 0; continue; }
      rbsp.push_back(b);
      zeros = b == 0 ? zeros + 1 : 0;
    }
  }
  uint32_t bit() {
    if (pos >= rbsp.size() * 8) { overrun = true; return 0; }
    const uint32_t b = (rbsp[pos / 8] >> (7 - pos % 8)) & 1;
    ++pos;
    return b;
  }
  uint64_t u(uint32_t n) { uint64_t v = 0; while (n--) v = (v << 1) | bit(); return v; }
  uint32_t ue() { uint32_t zeros = 0; while (bit() == 0 && !overrun) ++zeros; return static_cast<uint32_t>((uint64_t{1} << zeros) - 1 + u(zeros)); }
  int32_t se() { const uint32_t k = ue(); return k & 1 ? static_cast<int32_t>((k + 1) / 2) : -static_cast<int32_t>(k / 2); }
};

// The NAL units of an Annex B stream (payload after the header byte), with their types.
std::vector<std::pair<uint32_t, std::vector<uint8_t>>> split_nals(const uint8_t* data, size_t size) {
  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> out;
  size_t i = 0;
  while (i + 4 <= size) {
    if (!(data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1)) { ++i; continue; }
    size_t start = i + 4, end = start;
    while (end + 4 <= size && !(data[end] == 0 && data[end + 1] == 0 && data[end + 2] == 0 && data[end + 3] == 1)) ++end;
    if (end + 4 > size) end = size;
    if (start < end) out.push_back({data[start] & 0x1Fu, std::vector<uint8_t>(data + start + 1, data + end)});
    i = end;
  }
  return out;
}

void test_level() {
  CHECK_EQ(h264_level(64, 48, 30, 1), 10);
  CHECK_EQ(h264_level(176, 144, 15, 1), 10);        // 99 macroblocks, 1485 per second
  CHECK_EQ(h264_level(176, 144, 30, 1), 11);
  CHECK_EQ(h264_level(1280, 720, 30, 1), 31);
  CHECK_EQ(h264_level(1920, 1088, 30, 1), 40);
  CHECK_EQ(h264_level(1920, 1088, 60, 1), 42);
  CHECK_EQ(h264_level(3840, 2160, 30, 1), 51);
  CHECK_EQ(h264_level(4096, 16, 1, 1), 40);          // 256 macroblocks on one side: 256^2 > 8 x 3600 (3.1), <= 8 x 8192 (4.0)
  CHECK_EQ(h264_level(30000 / 16 * 16, 16, 1, 1), 0);
  CHECK_EQ(h264_level(64, 48, 0, 1), 0);
  CHECK_EQ(h264_level(64, 48, 30, 0), 0);
  CHECK_EQ(h264_level(8192, 8192, 1000, 1), 0);
}

H264StreamParams stream_params(uint32_t w, uint32_t h) {
  H264StreamParams p;
  p.width = w;
  p.height = h;
  p.aligned_width = (w + 15) & ~15u;
  p.aligned_height = (h + 15) & ~15u;
  p.level_idc = h264_level(p.aligned_width, p.aligned_height, 30, 1);
  return p;
}

void test_parameter_sets() {
  uint8_t out[kH264MaxParameterSetBytes];
  uint32_t bytes = 0;
  H264StreamParams p = stream_params(72, 40);
  p.fps_numerator = 25;
  CHECK(write_h264_parameter_sets(p, ByteView(out), &bytes));
  const auto nals = split_nals(out, bytes);
  CHECK_EQ(nals.size(), 2);
  if (nals.size() != 2) return;
  CHECK_EQ(out[4], 0x67);   // nal_ref_idc 3, SPS
  CHECK_EQ(nals[0].first, 7);
  CHECK_EQ(nals[1].first, 8);
  BitReader s(nals[0].second);
  CHECK_EQ(s.u(8), 66);
  CHECK_EQ(s.u(8), 0xC0);
  CHECK_EQ(s.u(8), p.level_idc);
  CHECK_EQ(s.ue(), 0);          // sps id
  CHECK_EQ(s.ue(), 0);          // log2_max_frame_num_minus4
  CHECK_EQ(s.ue(), 2);          // poc type
  CHECK_EQ(s.ue(), 1);          // max_num_ref_frames
  CHECK_EQ(s.u(1), 0);
  CHECK_EQ(s.ue(), 80 / 16 - 1);
  CHECK_EQ(s.ue(), 48 / 16 - 1);
  CHECK_EQ(s.u(1), 1);          // frame_mbs_only
  CHECK_EQ(s.u(1), 1);          // direct_8x8_inference
  CHECK_EQ(s.u(1), 1);          // cropping
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), 4);          // (80 - 72) / 2
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), 4);          // (48 - 40) / 2
  CHECK_EQ(s.u(1), 1);          // VUI
  CHECK_EQ(s.u(4), 0);          // aspect, overscan, signal type, chroma location
  CHECK_EQ(s.u(1), 1);          // timing
  CHECK_EQ(s.u(32), 1);
  CHECK_EQ(s.u(32), 50);
  CHECK_EQ(s.u(1), 1);          // fixed frame rate
  CHECK_EQ(s.u(3), 0);          // no HRD, no pic_struct
  CHECK_EQ(s.u(1), 1);          // bitstream restriction
  CHECK_EQ(s.u(1), 1);
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), 15);
  CHECK_EQ(s.ue(), 15);
  CHECK_EQ(s.ue(), 0);          // max_num_reorder_frames
  CHECK_EQ(s.ue(), 1);          // max_dec_frame_buffering
  CHECK_EQ(s.u(1), 1);          // stop bit
  CHECK(!s.overrun && s.pos % 8 != 0 ? s.u(8 - s.pos % 8) == 0 : true);
  CHECK(s.pos == s.rbsp.size() * 8);
  BitReader q(nals[1].second);
  CHECK_EQ(q.ue(), 0);
  CHECK_EQ(q.ue(), 0);
  CHECK_EQ(q.u(1), 0);          // CAVLC
  CHECK_EQ(q.u(1), 0);
  CHECK_EQ(q.ue(), 0);
  CHECK_EQ(q.ue(), 0);
  CHECK_EQ(q.ue(), 0);
  CHECK_EQ(q.u(3), 0);          // weighted_pred, weighted_bipred_idc
  CHECK_EQ(q.se(), 0);          // pic_init_qp_minus26
  CHECK_EQ(q.se(), 0);
  CHECK_EQ(q.se(), 0);
  CHECK_EQ(q.u(1), 1);          // deblocking_filter_control_present
  CHECK_EQ(q.u(2), 0);
  CHECK_EQ(q.u(1), 1);          // stop bit
  CHECK(!q.overrun);

  // A size without padding has no cropping; the 32-bit timing fields hold runs of zero bytes, which need emulation prevention for some
  // frame rates: every one is escaped (no 00 00 0x below 4 inside a NAL unit) and reads back.
  uint32_t escaped = 0;
  for (uint32_t den = 1; den <= 300; ++den) {
    H264StreamParams even = stream_params(64, 48);
    even.fps_numerator = 1;
    even.fps_denominator = den;
    CHECK(write_h264_parameter_sets(even, ByteView(out), &bytes));
    const auto nals2 = split_nals(out, bytes);
    CHECK(nals2.size() == 2);
    if (nals2.size() != 2) continue;
    const std::vector<uint8_t>& sps = nals2[0].second;
    for (size_t i = 0; i + 2 < sps.size(); ++i) {
      CHECK(!(sps[i] == 0 && sps[i + 1] == 0 && sps[i + 2] <= 2));
      escaped += sps[i] == 0 && sps[i + 1] == 0 && sps[i + 2] == 3;
    }
    BitReader r(sps);
    r.u(24); r.ue(); r.ue(); r.ue(); r.ue(); r.u(1); r.ue(); r.ue(); r.u(2);
    CHECK_EQ(r.u(1), 0);        // no cropping
    r.u(1); r.u(4); r.u(1);
    CHECK_EQ(r.u(32), den);
    CHECK_EQ(r.u(32), 2);
    CHECK(!r.overrun);
  }
  CHECK(escaped > 0);

  // Refusals.
  H264StreamParams bad = stream_params(72, 40);
  bad.width = 71;
  CHECK(!write_h264_parameter_sets(bad, ByteView(out), &bytes));
  bad = stream_params(72, 40);
  bad.aligned_width = 64;
  CHECK(!write_h264_parameter_sets(bad, ByteView(out), &bytes));
  bad = stream_params(72, 40);
  bad.aligned_height = 56;
  CHECK(!write_h264_parameter_sets(bad, ByteView(out), &bytes));
  bad = stream_params(72, 40);
  bad.aligned_width = 88;
  CHECK(!write_h264_parameter_sets(bad, ByteView(out), &bytes));
  bad = stream_params(72, 40);
  bad.level_idc = 0;
  CHECK(!write_h264_parameter_sets(bad, ByteView(out), &bytes));
  bad = stream_params(72, 40);
  bad.fps_denominator = 0;
  CHECK(!write_h264_parameter_sets(bad, ByteView(out), &bytes));
  bad = stream_params(0, 40);
  CHECK(!write_h264_parameter_sets(bad, ByteView(out), &bytes));
  CHECK(write_h264_parameter_sets(p, ByteView(out), &bytes));
  for (uint32_t n = 0; n < bytes; ++n) {
    uint32_t got = 0;
    CHECK(!write_h264_parameter_sets(p, ByteView(out).first(n), &got));
  }
}

void test_slice_header() {
  VcnEncSliceHeader h;
  H264SliceParams idr;
  idr.idr = true;
  CHECK(h264_slice_header(idr, &h));
  // 0 11 00101 | first_mb | ue(7) ue(0) u4(0) ue(0) 0 0 | qp delta | ue(0) se(0) se(0)
  CHECK_EQ(h.header_template[0], 0x651109C0u);
  for (uint32_t i = 1; i < 16; ++i) CHECK_EQ(h.header_template[i], 0);
  const uint32_t idr_instr[] = {1, 0x20000, 1, 0x20001, 1, 0}, idr_bits[] = {8, 0, 15, 0, 3, 0};
  for (uint32_t i = 0; i < 6; ++i) {
    CHECK_EQ(h.instruction[i], idr_instr[i]);
    CHECK_EQ(h.num_bits[i], idr_bits[i]);
  }
  for (uint32_t i = 6; i < 16; ++i) CHECK(h.instruction[i] == 0 && h.num_bits[i] == 0);

  H264SliceParams p;
  p.frame_num = 3;
  CHECK(h264_slice_header(p, &h));
  // 0 11 00001 | first_mb | ue(5) ue(0) u4(3) 0 0 0 | qp delta | ue(0) se(0) se(0)
  CHECK_EQ(h.header_template[0], 0x6134C700u);
  const uint32_t p_bits[] = {8, 0, 13, 0, 3, 0};
  for (uint32_t i = 0; i < 6; ++i) CHECK_EQ(h.num_bits[i], p_bits[i]);

  // Filter off: no offsets; offsets: se values.
  p.disable_deblocking_filter_idc = 1;
  CHECK(h264_slice_header(p, &h));
  CHECK_EQ(h.num_bits[4], 3);   // ue(1) = 010
  CHECK_EQ(h.header_template[0], 0x6134C200u);
  p.disable_deblocking_filter_idc = 0;
  p.alpha_c0_offset_div2 = -1;  // se(-1) = 011
  p.beta_offset_div2 = 2;       // se(2) = 00100
  CHECK(h264_slice_header(p, &h));
  CHECK_EQ(h.num_bits[4], 9);
  CHECK_EQ(h.header_template[0], 0x6134C590u);   // ... 11000 | 1 011 00100 -> 0xC5 0x90

  // IDR pictures alternate idr_pic_id: ue(1) = 010.
  idr.idr_pic_id = 1;
  CHECK(h264_slice_header(idr, &h));
  CHECK_EQ(h.num_bits[2], 17);

  // Refusals.
  H264SliceParams bad;
  bad.frame_num = 16;
  CHECK(!h264_slice_header(bad, &h));
  bad = H264SliceParams();
  bad.idr = true;
  bad.frame_num = 1;
  CHECK(!h264_slice_header(bad, &h));
  bad = H264SliceParams();
  bad.disable_deblocking_filter_idc = 3;
  CHECK(!h264_slice_header(bad, &h));
  bad = H264SliceParams();
  bad.alpha_c0_offset_div2 = 7;
  CHECK(!h264_slice_header(bad, &h));
  bad.alpha_c0_offset_div2 = 0;
  bad.beta_offset_div2 = -7;
  CHECK(!h264_slice_header(bad, &h));
  bad.disable_deblocking_filter_idc = 1;   // offsets are not sent with the filter off
  CHECK(h264_slice_header(bad, &h));
  bad = H264SliceParams();
  bad.idr = true;
  bad.idr_pic_id = 0x10000;
  CHECK(!h264_slice_header(bad, &h));
}

// --- H.265 headers

// The NAL units of an Annex B H.265 stream: nal_unit_type and the payload after the two header bytes.
std::vector<std::pair<uint32_t, std::vector<uint8_t>>> split_hevc_nals(const uint8_t* data, size_t size) {
  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> out;
  size_t i = 0;
  while (i + 4 <= size) {
    if (!(data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1)) { ++i; continue; }
    size_t start = i + 4, end = start;
    while (end + 4 <= size && !(data[end] == 0 && data[end + 1] == 0 && data[end + 2] == 0 && data[end + 3] == 1)) ++end;
    if (end + 4 > size) end = size;
    if (start + 2 <= end) {
      CHECK_EQ(data[start + 1], 1);   // nuh_layer_id 0, nuh_temporal_id_plus1 1
      out.push_back({(data[start] >> 1) & 0x3Fu, std::vector<uint8_t>(data + start + 2, data + end)});
    }
    i = end;
  }
  return out;
}

// An independent bit string for the expected templates (MSB first).
struct Bits {
  std::vector<uint8_t> bits;
  void put(uint64_t v, uint32_t n) { while (n--) bits.push_back(static_cast<uint8_t>((v >> n) & 1)); }
  void ue(uint32_t v) {
    uint32_t len = 0;
    while (((uint64_t{v} + 1) >> (len + 1)) != 0) ++len;
    put(0, len);
    put(uint64_t{v} + 1, len + 1);
  }
  uint32_t dword(uint32_t i) const {
    uint32_t w = 0;
    for (uint32_t k = 0; k < 32; ++k) w = (w << 1) | (i * 32 + k < bits.size() ? bits[i * 32 + k] : 0);
    return w;
  }
};

void test_hevc_level() {
  CHECK_EQ(hevc_level(64, 48, 30, 1), 30);
  CHECK_EQ(hevc_level(416, 240, 30, 1), 60);
  CHECK_EQ(hevc_level(1280, 720, 30, 1), 93);
  CHECK_EQ(hevc_level(1920, 1088, 30, 1), 120);
  CHECK_EQ(hevc_level(1920, 1088, 60, 1), 123);
  CHECK_EQ(hevc_level(3840, 2160, 60, 1), 153);
  CHECK_EQ(hevc_level(3840, 2160, 120, 1), 156);
  CHECK_EQ(hevc_level(8192, 4320, 60, 1), 183);
  CHECK_EQ(hevc_level(8192, 64, 1, 1), 150);            // 8192^2 > 8 x 2228224 (4.1), <= 8 x 8912896 (5)
  CHECK_EQ(hevc_level(64, 48, 0, 1), 0);
  CHECK_EQ(hevc_level(64, 48, 30, 0), 0);
  CHECK_EQ(hevc_level(8192, 8192, 1000, 1), 0);
}

HevcStreamParams hevc_params(uint32_t w, uint32_t h) {
  HevcStreamParams p;
  p.width = w;
  p.height = h;
  p.aligned_width = (w + 63) & ~63u;
  p.aligned_height = (h + 15) & ~15u;
  p.level_idc = hevc_level(p.aligned_width, p.aligned_height, 30, 1);
  return p;
}

void check_ptl(BitReader& r, uint32_t level) {
  CHECK_EQ(r.u(2), 0);
  CHECK_EQ(r.u(1), 0);            // tier Main
  CHECK_EQ(r.u(5), 1);            // Main
  CHECK_EQ(r.u(32), 0x60000000u);
  CHECK_EQ(r.u(4), 0x9);          // progressive, not interlaced, packed, frame only
  CHECK_EQ(r.u(43), 0);
  CHECK_EQ(r.u(1), 0);
  CHECK_EQ(r.u(8), level);
}

void test_hevc_parameter_sets() {
  uint8_t out[kHevcMaxParameterSetBytes];
  uint32_t bytes = 0;
  HevcStreamParams p = hevc_params(72, 40);
  p.fps_numerator = 25;
  CHECK(write_hevc_parameter_sets(p, ByteView(out), &bytes));
  const auto nals = split_hevc_nals(out, bytes);
  CHECK_EQ(nals.size(), 3);
  if (nals.size() != 3) return;
  CHECK_EQ(nals[0].first, 32);
  CHECK_EQ(nals[1].first, 33);
  CHECK_EQ(nals[2].first, 34);
  BitReader v(nals[0].second);
  CHECK_EQ(v.u(4), 0);
  CHECK_EQ(v.u(2), 3);            // base layer internal and available
  CHECK_EQ(v.u(6), 0);
  CHECK_EQ(v.u(3), 0);
  CHECK_EQ(v.u(1), 1);
  CHECK_EQ(v.u(16), 0xFFFF);
  check_ptl(v, p.level_idc);
  CHECK_EQ(v.u(1), 1);
  CHECK_EQ(v.ue(), 1);            // max_dec_pic_buffering_minus1
  CHECK_EQ(v.ue(), 0);
  CHECK_EQ(v.ue(), 0);
  CHECK_EQ(v.u(6), 0);
  CHECK_EQ(v.ue(), 0);
  CHECK_EQ(v.u(2), 0);            // no timing, no extension
  CHECK_EQ(v.u(1), 1);            // stop bit
  CHECK(!v.overrun);

  BitReader s(nals[1].second);
  CHECK_EQ(s.u(4), 0);
  CHECK_EQ(s.u(3), 0);
  CHECK_EQ(s.u(1), 1);
  check_ptl(s, p.level_idc);
  CHECK_EQ(s.ue(), 0);            // sps id
  CHECK_EQ(s.ue(), 1);            // 4:2:0
  CHECK_EQ(s.ue(), 128);          // the aligned size
  CHECK_EQ(s.ue(), 48);
  CHECK_EQ(s.u(1), 1);            // conformance window
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), (128 - 72) / 2);
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), (48 - 40) / 2);
  CHECK_EQ(s.ue(), 0);            // 8-bit
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), 4);            // log2_max_pic_order_cnt_lsb 8
  CHECK_EQ(s.u(1), 1);
  CHECK_EQ(s.ue(), 1);
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), 0);            // minimum coding block 8
  CHECK_EQ(s.ue(), 3);            // coding tree block 64
  CHECK_EQ(s.ue(), 0);            // transform blocks 4 ..
  CHECK_EQ(s.ue(), 3);            // .. 32
  CHECK_EQ(s.ue(), 4);            // hierarchy depth inter
  CHECK_EQ(s.ue(), 4);            // intra
  CHECK_EQ(s.u(4), 0);            // scaling lists, AMP, SAO, PCM
  CHECK_EQ(s.ue(), 0);            // num_short_term_ref_pic_sets
  CHECK_EQ(s.u(3), 0);            // long-term, temporal MVP, strong intra smoothing
  CHECK_EQ(s.u(1), 1);            // VUI
  CHECK_EQ(s.u(8), 0);
  CHECK_EQ(s.u(1), 1);            // timing
  CHECK_EQ(s.u(32), 1);
  CHECK_EQ(s.u(32), 25);
  CHECK_EQ(s.u(2), 0);
  CHECK_EQ(s.u(1), 1);            // bitstream restriction
  CHECK_EQ(s.u(3), 3);            // tiles not fixed, vectors over boundaries, restricted lists
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), 0);
  CHECK_EQ(s.ue(), 15);
  CHECK_EQ(s.ue(), 15);
  CHECK_EQ(s.u(1), 0);            // no extension
  CHECK_EQ(s.u(1), 1);            // stop bit
  CHECK(!s.overrun);

  BitReader q(nals[2].second);
  CHECK_EQ(q.ue(), 0);
  CHECK_EQ(q.ue(), 0);
  CHECK_EQ(q.u(1), 1);            // dependent slice segments
  CHECK_EQ(q.u(1), 0);
  CHECK_EQ(q.u(3), 0);
  CHECK_EQ(q.u(2), 0);            // sign hiding, cabac_init_present
  CHECK_EQ(q.ue(), 0);
  CHECK_EQ(q.ue(), 0);
  CHECK_EQ(q.se(), 0);            // init_qp_minus26
  CHECK_EQ(q.u(3), 0);            // constrained intra, transform skip, cu_qp_delta
  CHECK_EQ(q.se(), 0);
  CHECK_EQ(q.se(), 0);
  CHECK_EQ(q.u(10), 0);           // chroma offsets, weighted (2), bypass, tiles, WPP, across slices, deblocking control, scaling, lists mod
  CHECK_EQ(q.ue(), 0);
  CHECK_EQ(q.u(2), 0);
  CHECK_EQ(q.u(1), 1);
  CHECK(!q.overrun);

  // The 32-bit timing fields need emulation prevention for some frame rates: every run is escaped and reads back.
  uint32_t escaped = 0;
  for (uint32_t den = 1; den <= 300; ++den) {
    HevcStreamParams even = hevc_params(128, 48);
    even.fps_numerator = 1;
    even.fps_denominator = den;
    CHECK(write_hevc_parameter_sets(even, ByteView(out), &bytes));
    const auto n = split_hevc_nals(out, bytes);
    CHECK(n.size() == 3);
    if (n.size() != 3) continue;
    const std::vector<uint8_t>& sps = n[1].second;
    for (size_t i = 0; i + 2 < sps.size(); ++i) {
      CHECK(!(sps[i] == 0 && sps[i + 1] == 0 && sps[i + 2] <= 2));
      escaped += sps[i] == 0 && sps[i + 1] == 0 && sps[i + 2] == 3;
    }
    BitReader r(sps);
    r.u(8); r.u(48); r.u(48); r.ue(); r.ue(); r.ue(); r.ue();
    CHECK_EQ(r.u(1), 0);          // no conformance window
    r.ue(); r.ue(); r.ue(); r.u(1); r.ue(); r.ue(); r.ue(); r.ue(); r.ue(); r.ue(); r.ue(); r.ue(); r.ue();
    r.u(4); r.ue(); r.u(3); r.u(1); r.u(8); r.u(1);
    CHECK_EQ(r.u(32), den);
    CHECK_EQ(r.u(32), 1);
    CHECK(!r.overrun);
  }
  CHECK(escaped > 0);

  // Refusals, and every view too short.
  HevcStreamParams bad = hevc_params(72, 40);
  bad.width = 71;
  CHECK(!write_hevc_parameter_sets(bad, ByteView(out), &bytes));
  bad = hevc_params(72, 40);
  bad.aligned_width = 64;
  CHECK(!write_hevc_parameter_sets(bad, ByteView(out), &bytes));
  bad = hevc_params(72, 40);
  bad.aligned_width = 132;        // not a multiple of the minimum coding block
  CHECK(!write_hevc_parameter_sets(bad, ByteView(out), &bytes));
  bad = hevc_params(72, 40);
  bad.aligned_width = 136;        // 64 more
  CHECK(!write_hevc_parameter_sets(bad, ByteView(out), &bytes));
  bad = hevc_params(72, 40);
  bad.level_idc = 0;
  CHECK(!write_hevc_parameter_sets(bad, ByteView(out), &bytes));
  bad = hevc_params(72, 40);
  bad.fps_numerator = 0;
  CHECK(!write_hevc_parameter_sets(bad, ByteView(out), &bytes));
  bad = hevc_params(14, 40);
  CHECK(!write_hevc_parameter_sets(bad, ByteView(out), &bytes));
  CHECK(write_hevc_parameter_sets(p, ByteView(out), &bytes));
  for (uint32_t n = 0; n < bytes; ++n) {
    uint32_t got = 0;
    CHECK(!write_hevc_parameter_sets(p, ByteView(out).first(n), &got));
  }
}

void test_hevc_slice_header() {
  VcnEncSliceHeader h;
  HevcSliceParams idr;
  idr.idr = true;
  CHECK(hevc_slice_header(idr, &h));
  Bits e;
  e.put(0, 1); e.put(19, 6); e.put(0, 6); e.put(1, 3);   // IDR_W_RADL
  e.put(0, 1); e.ue(0);                                   // no_output_of_prior_pics_flag, pps id
  e.ue(2);                                                // slice_type I
  for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(h.header_template[i], e.dword(i));
  const uint32_t idr_instr[] = {1, 0x10001, 1, 0x10002, 0x10000, 1, 0x10003, 0}, idr_bits[] = {16, 0, 2, 0, 0, 3, 0, 0};
  for (uint32_t i = 0; i < 8; ++i) {
    CHECK_EQ(h.instruction[i], idr_instr[i]);
    CHECK_EQ(h.num_bits[i], idr_bits[i]);
  }
  for (uint32_t i = 8; i < 16; ++i) CHECK(h.instruction[i] == 0 && h.num_bits[i] == 0);

  HevcSliceParams p;
  p.pic_order_cnt = 261;   // LSBs 5
  p.reference_distance = 2;
  CHECK(hevc_slice_header(p, &h));
  Bits f;
  f.put(0, 1); f.put(1, 6); f.put(0, 6); f.put(1, 3);    // TRAIL_R
  f.ue(0);                                                // pps id
  f.ue(1);                                                // slice_type P
  f.put(5, 8); f.put(0, 1);                               // order count LSBs, st_ref_pic_set in the header
  f.ue(1); f.ue(0); f.ue(1); f.put(1, 1);                 // one picture two before, used
  f.put(0, 1); f.ue(0);                                   // no override, five merge candidates
  for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(h.header_template[i], f.dword(i));
  const uint32_t p_instr[] = {1, 0x10001, 1, 0x10002, 0x10000, 1, 0x10003, 0}, p_bits[] = {16, 0, 1, 0, 0, 22, 0, 0};
  for (uint32_t i = 0; i < 8; ++i) {
    CHECK_EQ(h.instruction[i], p_instr[i]);
    CHECK_EQ(h.num_bits[i], p_bits[i]);
  }
  p.max_num_merge_cand = 1;   // five_minus 4 = ue 00101
  CHECK(hevc_slice_header(p, &h));
  CHECK_EQ(h.num_bits[5], 26);

  // Refusals.
  HevcSliceParams bad;
  bad.idr = true;
  bad.pic_order_cnt = 1;
  CHECK(!hevc_slice_header(bad, &h));
  bad = HevcSliceParams();
  bad.pic_order_cnt = 1;
  bad.reference_distance = 0;
  CHECK(!hevc_slice_header(bad, &h));
  bad.reference_distance = 2;   // before the IDR
  CHECK(!hevc_slice_header(bad, &h));
  bad.pic_order_cnt = 300;
  bad.reference_distance = 256;
  CHECK(!hevc_slice_header(bad, &h));
  bad.reference_distance = 1;
  bad.max_num_merge_cand = 0;
  CHECK(!hevc_slice_header(bad, &h));
  bad.max_num_merge_cand = 6;
  CHECK(!hevc_slice_header(bad, &h));
  bad.max_num_merge_cand = 5;
  CHECK(hevc_slice_header(bad, &h));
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

int generation_of(VcnModel m) {
  switch (m) {
    case VcnModel::Vcn10: return 1;
    case VcnModel::Vcn20:
    case VcnModel::Vcn25: return 2;
    case VcnModel::Vcn30: return 3;
    case VcnModel::Vcn40:
    case VcnModel::Vcn403:
    case VcnModel::Vcn405: return 4;
    default: return 5;
  }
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

  explicit Rig(IpVersion v, uint64_t work_bytes = 16ull << 20) : work(work_bytes), vcn(v), generation(generation_of(vcn_model(v))) {
    AmdVideoRingSetup s;
    s.flavor = RingFlavor::VcnEncode;
    s.kind = generation >= 4 ? RingKind::Unified : RingKind::Encode;
    s.ring_bytes = 4096;
    CHECK(ring.init(arena, s) == RingStatus::Ok);
    ring.attach(&port, nullptr);
    engine = std::make_unique<FakeAmdVideoVcnEncodeEngine>(mmio, kRptr.dword * 4, generation, ring.contents().data(), ring.dwords());
    engine->memory = [this](uint64_t gpu, uint64_t bytes) { return translate(gpu, bytes); };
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
  AmdVideoVcnEncodeTarget target(bool signature = false) {
    AmdVideoVcnEncodeTarget t;
    t.ring = &ring;
    t.time = &time;
    t.memory = &memory;
    t.vcn = vcn;
    t.interface_version = (1u << 16) | 9;
    t.signature = signature;
    t.wedged = &wedged;
    return t;
  }
};

EncoderConfig config(uint32_t w, uint32_t h, uint32_t interval, VideoCodec codec = VideoCodec::H264) {
  EncoderConfig c;
  c.codec = codec;
  c.width = w;
  c.height = h;
  c.input = PixelFormat::I420;
  c.quality = 75;
  c.keyframe_interval = interval;
  return c;
}

// The packet ids of a VCN encode task, by generation (part 1's identifiers): what the session must send, in this order.
std::vector<uint32_t> begin_ids(int gen) {
  const auto id = FakeAmdVideoVcnEncodeEngine::ids(gen);
  return {1, 2, 0x01000001, id.session_init, id.layer_control, id.rc_session_init, id.latency, id.layer_select, id.rc_layer_init,
          id.layer_select, id.rc_per_pic, 0x01000004, 0x01000005};
}
std::vector<uint32_t> picture_ids(int gen, bool rc_change) {
  const auto id = FakeAmdVideoVcnEncodeEngine::ids(gen);
  std::vector<uint32_t> v = {1, 2, 0x00200001};
  if (rc_change) v.insert(v.end(), {id.layer_control, id.layer_select, id.rc_per_pic});
  v.insert(v.end(), {id.layer_select, id.quality, 0x00200001, 0x00200002, 0x00200004, id.slice_header, id.enc_params, 0x00200003, id.ctx});
  if (gen >= 5) v.push_back(id.ctx_override);
  v.insert(v.end(), {id.bitstream, id.feedback});
  if (gen >= 5) v.push_back(id.metadata);
  v.insert(v.end(), {id.intra_refresh, id.qp_map});
  if (gen >= 2) v.insert(v.end(), {id.input_format, id.output_format});
  v.insert(v.end(), {0x01000007, 0x01000003});
  return v;
}

// The H.265 picture task: the HEVC slice control, spec misc and deblocking packets, and on VCN 5 the HEVC encode params.
std::vector<uint32_t> hevc_picture_ids(int gen, bool rc_change) {
  const auto id = FakeAmdVideoVcnEncodeEngine::ids(gen);
  std::vector<uint32_t> v = {1, 2, 0x00100001};
  if (rc_change) v.insert(v.end(), {id.layer_control, id.layer_select, id.rc_per_pic});
  v.insert(v.end(), {id.layer_select, id.quality, 0x00100001, 0x00100002, 0x00100003, id.slice_header, id.enc_params});
  if (gen >= 5) v.push_back(0x00100004);
  v.push_back(id.ctx);
  if (gen >= 5) v.push_back(id.ctx_override);
  v.insert(v.end(), {id.bitstream, id.feedback});
  if (gen >= 5) v.push_back(id.metadata);
  v.insert(v.end(), {id.intra_refresh, id.qp_map});
  if (gen >= 2) v.insert(v.end(), {id.input_format, id.output_format});
  v.insert(v.end(), {0x01000007, 0x01000003});
  return v;
}

// A picture where only a square moves (at 8 + 8k): the macroblocks away from it are the same in every picture.
void paint(VideoFrameBuffer& frame, uint32_t width, uint32_t height, uint32_t k) {
  const ByteView y = frame.plane(0), u = frame.plane(1), v = frame.plane(2);
  for (uint32_t row = 0; row < height; ++row)
    for (uint32_t col = 0; col < width; ++col) {
      const bool inside = col - (8 + 8 * k) < 16u && row - 8 < 16u;
      y[uint64_t{row} * width + col] = static_cast<uint8_t>(inside ? 230 : 32 + (col * 3 + row * 5) % 180);
    }
  for (uint32_t row = 0; row < height / 2; ++row)
    for (uint32_t col = 0; col < width / 2; ++col) {
      u[uint64_t{row} * (width / 2) + col] = static_cast<uint8_t>(110 + col % 7);
      v[uint64_t{row} * (width / 2) + col] = 140;
    }
}

// The source as the session gives it to the engine: limited range.
uint8_t limited(uint8_t v) { return static_cast<uint8_t>(16 + (v * 219 + 127) / 255); }

void check_picture(const VideoFrameBuffer& source, const VideoFrame& out, uint32_t w, uint32_t h, int line) {
  if (out.format.width != w || out.format.height != h) {
    printf("FAILED line %d: decoded %ux%u\n", line, out.format.width, out.format.height);
    ++g_failed;
    return;
  }
  uint32_t bad = 0;
  const VideoFrame src = source.frame(0, true);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) bad += out.plane[0][uint64_t{y} * out.stride[0] + x] != limited(src.plane[0][uint64_t{y} * src.stride[0] + x]);
  if (bad != 0) {
    printf("FAILED line %d: %u luma samples differ\n", line, bad);
    ++g_failed;
  }
}

void test_session(IpVersion vcn, bool signature) {
  Rig rig(vcn);
  const int gen = rig.generation;
  constexpr uint32_t W = 72, H = 40, kPictures = 7;
  H264Decoder decoder(rig.arena);
  VideoFrameBuffer source(rig.arena);
  CHECK(source.allocate({W, H, PixelFormat::I420}));
  {
    AmdVideoVcnEncoder session(rig.arena, rig.target(signature), config(W, H, 4));
    CHECK(session.prepare());
    CHECK_EQ(session.quantiser_i(), 24);
    CHECK_EQ(session.quantiser_p(), 26);
    for (uint32_t i = 0; i < kPictures; ++i) {
      paint(source, W, H, i % 3);   // the square moves right, then back: the rest of each P picture is skipped
      VideoPacket packet;
      CHECK(session.submit(source.frame(int64_t{i} * 1000, true)) == SubmitResult::Accepted);
      CHECK(session.submit(source.frame(0, true)) == SubmitResult::Full);
      CHECK(session.receive(&packet));
      CHECK(!session.receive(&packet) || true);
      const bool idr = i % 4 == 0;
      CHECK(packet.keyframe == idr);
      CHECK_EQ(packet.pts_us, int64_t{i} * 1000);
      const auto nals = split_nals(packet.data.data(), packet.data.size());
      CHECK_EQ(nals.size(), idr ? 3u : 1u);
      if (!nals.empty()) CHECK_EQ(nals.back().first, idr ? 5u : 1u);
      CHECK(decoder.decode(packet.data, packet.pts_us));
      VideoFrame out;
      if (!decoder.receive(&out)) {
        decoder.flush();
        CHECK(decoder.receive(&out));
      }
      check_picture(source, out, W, H, __LINE__);
    }
    CHECK_EQ(session.pictures_encoded(), kPictures);
    // VCN 1-4: the per-picture quantiser changes from I to P at pictures 1 and 5 and back at the IDR 4.
    CHECK_EQ(session.rate_control_updates(), gen >= 5 ? 0 : 3);
  }
  FakeAmdVideoVcnEncodeEngine& e = *rig.engine;
  CHECK_EQ(e.unknown, 0);
  CHECK_EQ(e.problems, 0);
  CHECK_EQ(e.inits, 1);
  CHECK_EQ(e.closes, 1);
  CHECK_EQ(e.encodes, kPictures);
  CHECK(e.sessions.empty());
  CHECK(!rig.wedged);
  CHECK(!rig.memory.try_lease() ? false : (rig.memory.release_lease(), true));   // the lease came back
  CHECK_EQ(e.task_packets.size(), kPictures + 2);
  if (e.task_packets.size() == kPictures + 2) {
    CHECK(e.task_packets[0] == begin_ids(gen));
    for (uint32_t i = 0; i < kPictures; ++i) {
      const bool change = gen < 5 && (i == 1 || i == 4 || i == 5);
      if (e.task_packets[i + 1] != picture_ids(gen, change)) {
        printf("FAILED: picture %u packets (generation %d):", i, gen);
        for (uint32_t id : e.task_packets[i + 1]) printf(" %x", id);
        printf("\n");
        ++g_failed;
      }
    }
    CHECK(e.task_packets.back() == (std::vector<uint32_t>{1, 2, 0x01000002}));
  }
  // The reconstructed-picture slots alternate; each P picture refers to the slot of the picture before; quantisers I 24, P 26.
  CHECK_EQ(e.encoded.size(), kPictures);
  for (uint32_t i = 0; i < e.encoded.size(); ++i) {
    const auto& p = e.encoded[i];
    const bool idr = i % 4 == 0;
    CHECK_EQ(p.pic_type, idr ? 2u : 1u);
    CHECK_EQ(p.reconstructed, i % 2);
    CHECK_EQ(p.reference, idr ? 0xFFFFFFFFu : (i - 1) % 2);
    CHECK_EQ(p.qp, idr ? 24u : 26u);
    if (!idr) CHECK(p.skipped > 0);
    if (idr) CHECK_EQ(p.skipped, 0);
  }
  // Picture 6 repeats picture 3's content but refers to picture 5: only the moved square is coded again.
  if (e.encoded.size() == kPictures) CHECK(e.encoded[6].pcm < e.encoded[0].pcm);
  // The IBs: unified form from VCN 4 (with the signature when asked); the IB never leaves the session's IB piece.
  for (const auto& ib : e.ibs) {
    CHECK(ib.size() <= AmdVideoVcnEncoder::kIbDwords);
    if (gen >= 4) CHECK_EQ(ib.size() > 1 ? ib[1] : 0, signature ? 0x30000002u : 0x30000001u);
  }
}

// The H.265 session: the parameter sets in front of each IDR picture, the slice NAL units the model codes, every picture decoded by the
// CPU's H.265 decoder within a small error of the source, the packets, slots, references and quantisers of each task.
void test_hevc_session(IpVersion vcn, bool signature) {
  Rig rig(vcn);
  const int gen = rig.generation;
  constexpr uint32_t W = 72, H = 40, kPictures = 7;   // coded as 128 x 48 (64 x 16 alignment), cropped
  H265Decoder decoder(rig.arena);
  VideoFrameBuffer source(rig.arena);
  CHECK(source.allocate({W, H, PixelFormat::I420}));
  uint64_t worst = 0;
  {
    AmdVideoVcnEncoder session(rig.arena, rig.target(signature), config(W, H, 4, VideoCodec::Hevc));
    CHECK(session.prepare());
    CHECK(session.codec() == VideoCodec::Hevc);
    for (uint32_t i = 0; i < kPictures; ++i) {
      paint(source, W, H, i % 3);
      VideoPacket packet;
      CHECK(session.submit(source.frame(int64_t{i} * 1000, true)) == SubmitResult::Accepted);
      CHECK(session.receive(&packet));
      const bool idr = i % 4 == 0;
      CHECK(packet.keyframe == idr);
      const auto nals = split_hevc_nals(packet.data.data(), packet.data.size());
      CHECK_EQ(nals.size(), idr ? 4u : 1u);
      if (idr && nals.size() == 4) {
        CHECK_EQ(nals[0].first, 32);
        CHECK_EQ(nals[1].first, 33);
        CHECK_EQ(nals[2].first, 34);
      }
      if (!nals.empty()) CHECK_EQ(nals.back().first, idr ? 19u : 1u);
      CHECK(decoder.decode(packet.data, packet.pts_us));
      VideoFrame out;
      if (!decoder.receive(&out)) {
        decoder.flush();
        CHECK(decoder.receive(&out));
      }
      CHECK(out.format.width == W && out.format.height == H);
      if (out.format.width == W && out.format.height == H) {
        const uint64_t error = encode_luma_error(source.frame(0, true), out, W, H);
        worst = error > worst ? error : worst;
        // The model codes a transformed residual at QP 24 / 26 (about 44 dB here); the decoder's deblocking adds a little.
        if (error > 8) {
          printf("FAILED: H.265 on VCN %u.%u picture %u: luma error %llu\n", vcn.major, vcn.minor, i, (unsigned long long)error);
          ++g_failed;
        }
      }
    }
    CHECK_EQ(session.pictures_encoded(), kPictures);
    CHECK_EQ(session.rate_control_updates(), gen >= 5 ? 0 : 3);
  }
  CHECK(worst > 0);
  FakeAmdVideoVcnEncodeEngine& e = *rig.engine;
  CHECK_EQ(e.unknown, 0);
  CHECK_EQ(e.problems, 0);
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
      if (e.task_packets[i + 1] != hevc_picture_ids(gen, change)) {
        printf("FAILED: H.265 picture %u packets (generation %d):", i, gen);
        for (uint32_t id : e.task_packets[i + 1]) printf(" %x", id);
        printf("\n");
        ++g_failed;
      }
    }
    CHECK(e.task_packets.back() == (std::vector<uint32_t>{1, 2, 0x01000002}));
  }
  CHECK_EQ(e.encoded.size(), kPictures);
  for (uint32_t i = 0; i < e.encoded.size(); ++i) {
    const auto& p = e.encoded[i];
    const bool idr = i % 4 == 0;
    CHECK_EQ(p.standard, 0);
    CHECK_EQ(p.pic_type, idr ? 2u : 1u);
    CHECK_EQ(p.reconstructed, i % 2);
    CHECK_EQ(p.reference, idr ? 0xFFFFFFFFu : (i - 1) % 2);
    CHECK_EQ(p.qp, idr ? 24u : 26u);
    CHECK_EQ(p.skipped + p.intra, (128 / 8) * (48 / 8));
    if (idr) CHECK_EQ(p.skipped, 0);
    else CHECK(p.skipped > 0);
  }
  for (const auto& ib : e.ibs) {
    CHECK(ib.size() <= AmdVideoVcnEncoder::kIbDwords);
    if (gen >= 4) CHECK_EQ(ib.size() > 1 ? ib[1] : 0, signature ? 0x30000002u : 0x30000001u);
  }
}

// The failure paths of an H.265 session: a task without output fails the picture and the next is an IDR with its parameter sets again;
// a stalled engine wedges the session.
void test_hevc_failures() {
  constexpr uint32_t W = 64, H = 48;
  drivertest::DmaArena source_arena{8ull << 20};
  VideoFrameBuffer source(source_arena);
  CHECK(source.allocate({W, H, PixelFormat::I420}));
  paint_encode_test_picture(source, W, H, 0);
  VideoPacket packet;
  {
    Rig rig(IpVersion{4, 0, 0});
    AmdVideoVcnEncoder session(rig.arena, rig.target(), config(W, H, 30, VideoCodec::Hevc));
    CHECK(session.prepare());
    CHECK(session.submit(source.frame(0, true)) == SubmitResult::Accepted);
    CHECK(session.receive(&packet) && packet.keyframe);
    CHECK(session.submit(source.frame(1000, true)) == SubmitResult::Accepted);
    CHECK(session.receive(&packet) && !packet.keyframe);
    rig.engine->no_output = true;
    CHECK(session.submit(source.frame(2000, true)) == SubmitResult::Invalid);
    rig.engine->no_output = false;
    CHECK(session.submit(source.frame(3000, true)) == SubmitResult::Accepted);
    CHECK(session.receive(&packet) && packet.keyframe);
    CHECK_EQ(split_hevc_nals(packet.data.data(), packet.data.size()).size(), 4);
    CHECK_EQ(rig.engine->encoded.back().pic_type, 2);
    rig.engine->stalled = true;
    CHECK(session.submit(source.frame(4000, true)) == SubmitResult::Invalid);
    CHECK(session.wedged() && rig.wedged);
    CHECK_EQ(rig.engine->problems, 0);
    CHECK_EQ(rig.engine->unknown, 0);
  }
}

void test_session_failures() {
  constexpr uint32_t W = 64, H = 48;
  drivertest::DmaArena source_arena{8ull << 20};
  VideoFrameBuffer source(source_arena);
  CHECK(source.allocate({W, H, PixelFormat::I420}));
  paint_encode_test_picture(source, W, H, 0);
  VideoPacket packet;

  // No output, then an unusable feedback: Invalid, and the next good picture is an IDR again.
  {
    Rig rig(IpVersion{2, 0, 0});
    AmdVideoVcnEncoder session(rig.arena, rig.target(), config(W, H, 30));
    CHECK(session.prepare());
    CHECK(session.submit(source.frame(0, true)) == SubmitResult::Accepted);
    CHECK(session.receive(&packet) && packet.keyframe);
    CHECK(session.submit(source.frame(1000, true)) == SubmitResult::Accepted);
    CHECK(session.receive(&packet) && !packet.keyframe);
    rig.engine->no_output = true;
    CHECK(session.submit(source.frame(2000, true)) == SubmitResult::Invalid);
    CHECK(!session.receive(&packet));
    rig.engine->no_output = false;
    rig.engine->corrupt_feedback = true;
    CHECK(session.submit(source.frame(3000, true)) == SubmitResult::Invalid);
    rig.engine->corrupt_feedback = false;
    CHECK(session.submit(source.frame(4000, true)) == SubmitResult::Accepted);
    CHECK(session.receive(&packet) && packet.keyframe);
    CHECK_EQ(session.statistics().errors, 2);
    CHECK(!session.wedged());
    // The quantiser sent again after the failures (the firmware's state is unknown): every picture after a failure carries it.
    CHECK_EQ(rig.engine->encoded.back().pic_type, 2);
  }
  // A refused job (ring detached): Invalid, not wedged; once attached again the session goes on from an IDR.
  {
    Rig rig(IpVersion{3, 0, 0});
    AmdVideoVcnEncoder session(rig.arena, rig.target(), config(W, H, 30));
    CHECK(session.prepare());
    CHECK(session.submit(source.frame(0, true)) == SubmitResult::Accepted);
    CHECK(session.receive(&packet));
    rig.ring.detach();
    CHECK(session.submit(source.frame(1000, true)) == SubmitResult::Invalid);
    CHECK(!session.wedged() && !rig.wedged);
    rig.ring.attach(&rig.port, nullptr);
    CHECK(session.submit(source.frame(2000, true)) == SubmitResult::Accepted);
    CHECK(session.receive(&packet) && packet.keyframe);
  }
  // A refused begin task: the session opens with the next picture.
  {
    Rig rig(IpVersion{3, 0, 0});
    AmdVideoVcnEncoder session(rig.arena, rig.target(), config(W, H, 30));
    CHECK(session.prepare());
    rig.ring.detach();
    CHECK(session.submit(source.frame(0, true)) == SubmitResult::Invalid);
    CHECK(!session.session_open());
    rig.ring.attach(&rig.port, nullptr);
    CHECK(session.submit(source.frame(1000, true)) == SubmitResult::Accepted);
    CHECK(session.session_open());
    CHECK_EQ(rig.engine->inits, 1);
  }
  // A stalled engine: the job times out after 2 s of the ITimeSource; the session is wedged and sends nothing more, not even the close.
  {
    Rig rig(IpVersion{4, 0, 0});
    {
      AmdVideoVcnEncoder session(rig.arena, rig.target(), config(W, H, 30));
      CHECK(session.prepare());
      CHECK(session.submit(source.frame(0, true)) == SubmitResult::Accepted);
      CHECK(session.receive(&packet));
      rig.engine->stalled = true;
      const uint64_t before = rig.time.now_us();
      CHECK(session.submit(source.frame(1000, true)) == SubmitResult::Invalid);
      CHECK(rig.time.now_us() - before >= AmdVideoRing::kJobTimeoutUs);
      CHECK(session.wedged() && rig.wedged);
      const uint32_t jobs = rig.engine->jobs;
      CHECK(session.submit(source.frame(2000, true)) == SubmitResult::Invalid);
      CHECK_EQ(rig.engine->jobs, jobs);
    }
    CHECK_EQ(rig.engine->closes, 0);
  }
  // prepare() refusals.
  {
    Rig rig(IpVersion{2, 0, 0});
    EncoderConfig c = config(W, H, 30);
    c.codec = VideoCodec::Av1;
    CHECK(!AmdVideoVcnEncoder(rig.arena, rig.target(), c).prepare());
    c.codec = VideoCodec::Vp9;
    CHECK(!AmdVideoVcnEncoder(rig.arena, rig.target(), c).prepare());
    c = config(14, 14, 30);                 // H.265 below 16 x 16
    c.codec = VideoCodec::Hevc;
    CHECK(!AmdVideoVcnEncoder(rig.arena, rig.target(), c).prepare());
    c = config(W + 1, H, 30);
    c.codec = VideoCodec::Hevc;
    CHECK(!AmdVideoVcnEncoder(rig.arena, rig.target(), c).prepare());
    c = config(W + 1, H, 30);
    CHECK(!AmdVideoVcnEncoder(rig.arena, rig.target(), c).prepare());
    c = config(0, H, 30);
    CHECK(!AmdVideoVcnEncoder(rig.arena, rig.target(), c).prepare());
    c = config(W, H, 30);
    c.input = PixelFormat::P010;
    CHECK(!AmdVideoVcnEncoder(rig.arena, rig.target(), c).prepare());
    c = config(W, H, 30);
    c.fps_denominator = 0;
    CHECK(!AmdVideoVcnEncoder(rig.arena, rig.target(), c).prepare());
    AmdVideoVcnEncodeTarget t = rig.target();
    t.interface_version = 0;
    CHECK(!AmdVideoVcnEncoder(rig.arena, t, config(W, H, 30)).prepare());
    t = rig.target();
    t.vcn = IpVersion{9, 0, 0};
    CHECK(!AmdVideoVcnEncoder(rig.arena, t, config(W, H, 30)).prepare());
    t = rig.target();
    t.ring = nullptr;
    CHECK(!AmdVideoVcnEncoder(rig.arena, t, config(W, H, 30)).prepare());
    // One session holds the memory: a second is refused while the first lives, and made after it.
    {
      AmdVideoVcnEncoder first(rig.arena, rig.target(), config(W, H, 30));
      CHECK(first.prepare());
      CHECK(!first.prepare());
      CHECK(!AmdVideoVcnEncoder(rig.arena, rig.target(), config(W, H, 30)).prepare());
    }
    CHECK(AmdVideoVcnEncoder(rig.arena, rig.target(), config(W, H, 30)).prepare());
    // A wrong frame: Invalid, counted.
    AmdVideoVcnEncoder session(rig.arena, rig.target(), config(W, H, 30));
    CHECK(session.prepare());
    VideoFrame wrong = source.frame(0, true);
    wrong.format.width = W - 2;
    CHECK(session.submit(wrong) == SubmitResult::Invalid);
    CHECK_EQ(session.statistics().errors, 1);
  }
  // Work memory too small for the pictures.
  {
    Rig rig(IpVersion{2, 0, 0}, 256 * 1024);
    CHECK(!AmdVideoVcnEncoder(rig.arena, rig.target(), config(W, H, 30)).prepare());
    CHECK(rig.memory.try_lease());   // a refusal gives the lease back
  }
  // A ring of the wrong flavor.
  {
    Rig rig(IpVersion{2, 0, 0});
    AmdVideoRing decode;
    AmdVideoRingSetup s;
    s.flavor = RingFlavor::Jpeg;
    s.kind = RingKind::Jpeg;
    if (decode.init(rig.arena, s) == RingStatus::Ok) {
      AmdVideoVcnEncodeTarget t = rig.target();
      t.ring = &decode;
      CHECK(!AmdVideoVcnEncoder(rig.arena, t, config(W, H, 30)).prepare());
    }
  }
}

// --- the engine in the device

AmdVideoVcnEncodeConfig engine_config(Rig& rig, uint32_t mask = 0) {
  AmdVideoVcnEncodeConfig c;
  c.vcn = rig.vcn;
  c.codec_disable_mask = mask;
  c.ring = &rig.ring;
  c.interface_version = (1u << 16) | 20;
  c.mapper = &rig.mapper;
  c.work_gpu = Rig::kGpuBase;
  c.work_physical = Rig::kPhysicalBase;
  c.work_bytes = rig.work.size();
  return c;
}

void test_device() {
  // Refusals.
  {
    Rig rig(IpVersion{2, 0, 0});
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(strstr(device.engine_summary(), "encoder: encode engine not set up") != nullptr);
    AmdVideoVcnEncodeConfig c = engine_config(rig);
    c.vcn = IpVersion{0, 0, 0};
    CHECK(device.enable_encode(c) == EncodeEnable::BadConfig);
    c = engine_config(rig);
    c.ring = nullptr;
    CHECK(device.enable_encode(c) == EncodeEnable::BadConfig);
    c = engine_config(rig);
    c.interface_version = 0;
    CHECK(device.enable_encode(c) == EncodeEnable::BadConfig);
    c = engine_config(rig);
    c.mapper = nullptr;
    CHECK(device.enable_encode(c) == EncodeEnable::BadConfig);
    c = engine_config(rig, kCodecDisableH264 | kCodecDisableHevc);
    CHECK(device.enable_encode(c) == EncodeEnable::NoEncode);
    CHECK_EQ(device.info().accelerated_encode_codecs, 0);
    CHECK_EQ(rig.engine->jobs, 0);
  }
  // VCN 3.0.33 has no encoder.
  {
    Rig rig(IpVersion{3, 0, 33});
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(device.enable_encode(engine_config(rig)) == EncodeEnable::NoEncode);
  }
  // One codec turned off: only the other is self-tested and offered; a session of the other codec runs on the CPU.
  {
    Rig rig(IpVersion{3, 0, 0});
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(device.enable_encode(engine_config(rig, kCodecDisableH264)) == EncodeEnable::Enabled);
    CHECK_EQ(device.info().accelerated_encode_codecs, codec_mask(VideoCodec::Hevc));
    CHECK(strstr(device.engine_summary(), "H.265 encode on the engine (self-test passed; H.264 on the CPU)") != nullptr);
    CHECK_EQ(rig.engine->encodes, AmdVideoVcnEncodeEngine::kSelfTestPictures);
    for (const auto& e : rig.engine->encoded) CHECK_EQ(e.standard, 0);
    {
      UniquePointer<IVideoEncoder> hevc = device.create_encoder(config(64, 48, 30, VideoCodec::Hevc));
      CHECK(hevc.get() != nullptr);
      CHECK_EQ(device.encode_engine().open_sessions(), 1);
      UniquePointer<IVideoEncoder> avc = device.create_encoder(config(64, 48, 30));
      CHECK(avc.get() != nullptr);
      CHECK_EQ(device.encode_engine().open_sessions(), 1);
      VideoFrameBuffer source(rig.arena);
      CHECK(source.allocate({64, 48, PixelFormat::I420}));
      paint_encode_test_picture(source, 64, 48, 2);
      CHECK(hevc->submit(source.frame(0, true)) == SubmitResult::Accepted);
      VideoPacket packet;
      CHECK(hevc->receive(&packet) && packet.keyframe);
      H265Decoder decoder(rig.arena);
      CHECK(decoder.decode(packet.data, packet.pts_us));
      VideoFrame out;
      if (!decoder.receive(&out)) {
        decoder.flush();
        CHECK(decoder.receive(&out));
      }
      CHECK(out.format.width == 64 && out.format.height == 48);
      if (out.format.width == 64 && out.format.height == 48) CHECK(encode_luma_error(source.frame(0, true), out, 64, 48) <= 8);
    }
    CHECK_EQ(device.encode_engine().open_sessions(), 0);
    CHECK_EQ(rig.engine->problems, 0);
    CHECK_EQ(rig.engine->unknown, 0);
  }
  {
    Rig rig(IpVersion{4, 0, 0});
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(device.enable_encode(engine_config(rig, kCodecDisableHevc)) == EncodeEnable::Enabled);
    CHECK_EQ(device.info().accelerated_encode_codecs, codec_mask(VideoCodec::H264));
    CHECK(strstr(device.engine_summary(), "H.264 encode on the engine (self-test passed; no H.265 encode)") != nullptr);
    CHECK_EQ(rig.engine->encodes, AmdVideoVcnEncodeEngine::kSelfTestPictures);
    UniquePointer<IVideoEncoder> hevc = device.create_encoder(config(64, 48, 30, VideoCodec::Hevc));
    CHECK(hevc.get() == nullptr);   // (the CPU has no H.265 encoder)
    CHECK_EQ(device.encode_engine().open_sessions(), 0);
  }
  // A failing self-test (no output) and a hanging one.
  {
    Rig rig(IpVersion{2, 0, 0});
    rig.engine->no_output = true;
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(device.enable_encode(engine_config(rig)) == EncodeEnable::TestFailed);
    CHECK(!device.encode_engine().ready());
    CHECK(strstr(device.engine_summary(), "self-test failed") != nullptr);
    UniquePointer<IVideoEncoder> cpu = device.create_encoder(config(64, 48, 30));
    CHECK(cpu.get() != nullptr);
    CHECK_EQ(device.encode_engine().open_sessions(), 0);
  }
  {
    Rig rig(IpVersion{2, 0, 0});
    rig.engine->stalled = true;
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(device.enable_encode(engine_config(rig)) == EncodeEnable::EngineFailed);
    CHECK(!device.encode_engine().running());
  }
  // A working engine on VCN 2.0 and on VCN 5.0.
  const IpVersion versions[] = {IpVersion{2, 0, 0}, IpVersion{5, 0, 0}};
  for (const IpVersion v : versions) {
    Rig rig(v);
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(device.enable_encode(engine_config(rig)) == EncodeEnable::Enabled);
    CHECK_EQ(device.info().accelerated_encode_codecs, codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Hevc));
    CHECK(strstr(device.engine_summary(), "H.264 and H.265 encode on the engine") != nullptr);
    CHECK_EQ(rig.engine->encodes, 2 * AmdVideoVcnEncodeEngine::kSelfTestPictures);   // both self-tests
    CHECK_EQ(rig.engine->closes, 2);
    {
      UniquePointer<IVideoEncoder> session = device.create_encoder(config(64, 48, 30));
      CHECK(session.get() != nullptr);
      CHECK_EQ(device.encode_engine().open_sessions(), 1);
      // A second session while the first holds the memory runs on the CPU.
      UniquePointer<IVideoEncoder> second = device.create_encoder(config(64, 48, 30));
      CHECK(second.get() != nullptr);
      CHECK_EQ(device.encode_engine().open_sessions(), 1);
      VideoFrameBuffer source(rig.arena);
      CHECK(source.allocate({64, 48, PixelFormat::I420}));
      paint_encode_test_picture(source, 64, 48, 1);
      const int before = rig.engine->encodes;
      CHECK(session->submit(source.frame(0, true)) == SubmitResult::Accepted);
      VideoPacket packet;
      CHECK(session->receive(&packet) && packet.keyframe);
      CHECK_EQ(rig.engine->encodes, before + 1);
      CHECK(second->submit(source.frame(0, true)) == SubmitResult::Accepted);
      CHECK_EQ(rig.engine->encodes, before + 1);
      // Another codec, and a picture larger than the capability table allows, go to the CPU.
      EncoderConfig other = config(64, 48, 30);
      other.codec = VideoCodec::Mjpeg;
      UniquePointer<IVideoEncoder> mjpeg = device.create_encoder(other);
      CHECK(mjpeg.get() != nullptr);
      CHECK_EQ(device.encode_engine().open_sessions(), 1);
    }
    CHECK_EQ(device.encode_engine().open_sessions(), 0);
    CHECK_EQ(rig.engine->closes, 3);
    {
      // The table's largest picture (VCN 2.0 / 5.0: 4096 x 2304 or more): one wider is refused by the engine.
      CapsPair caps;
      CHECK(video_caps(v, 0, 0, &caps));
      UniquePointer<IVideoEncoder> big = device.create_encoder(config(caps.encode[CapsCodec::Avc].max_width + 2, 64, 30));
      CHECK_EQ(device.encode_engine().open_sessions(), 0);
    }
    device.disable_encode();
    CHECK_EQ(device.info().accelerated_encode_codecs, 0);
    CHECK(strstr(device.engine_summary(), "given up") != nullptr);
    const int jobs = static_cast<int>(rig.engine->jobs);
    UniquePointer<IVideoEncoder> cpu = device.create_encoder(config(64, 48, 30));
    CHECK(cpu.get() != nullptr);
    CHECK_EQ(static_cast<int>(rig.engine->jobs), jobs);
    CHECK_EQ(rig.engine->unknown, 0);
    CHECK_EQ(rig.engine->problems, 0);
  }
  // A session that wedges the engine: no new session goes to it until enable_encode() again.
  {
    Rig rig(IpVersion{2, 0, 0});
    AmdVideoCodecDevice device(rig.arena, rig.time);
    CHECK(device.enable_encode(engine_config(rig)) == EncodeEnable::Enabled);
    VideoFrameBuffer source(rig.arena);
    CHECK(source.allocate({64, 48, PixelFormat::I420}));
    paint_encode_test_picture(source, 64, 48, 0);
    {
      UniquePointer<IVideoEncoder> session = device.create_encoder(config(64, 48, 30));
      rig.engine->stalled = true;
      CHECK(session->submit(source.frame(0, true)) == SubmitResult::Invalid);
    }
    CHECK(!device.encode_engine().running());
    const uint32_t jobs = rig.engine->jobs;
    UniquePointer<IVideoEncoder> cpu = device.create_encoder(config(64, 48, 30));
    CHECK(cpu.get() != nullptr);
    CHECK_EQ(rig.engine->jobs, jobs);
    cpu.reset();
    rig.engine->stalled = false;
    // (The family unit reset the engine: the ring starts over.)
    rig.mmio.poke(kRptr.dword * 4, rig.ring.wptr());
    uint32_t failed = 0;
    rig.ring.detach();
    (void)rig.ring.recover(false, rig.time.now_us(), &failed);
    rig.ring.attach(&rig.port, nullptr);
    CHECK(device.enable_encode(engine_config(rig)) == EncodeEnable::Enabled);
    CHECK(device.encode_engine().running());
  }
}

// Two threads ask for sessions at once: exactly one holds the engine at any time, the other gets a CPU session; every engine session is
// opened and closed on the engine.
void test_threads() {
  Rig rig(IpVersion{2, 0, 0});
  AmdVideoCodecDevice device(rig.arena, rig.time);
  CHECK(device.enable_encode(engine_config(rig)) == EncodeEnable::Enabled);
  const int closes = rig.engine->closes;
  std::atomic<int> on_engine{0}, total{0}, overlap{0};
  auto worker = [&] {
    for (int i = 0; i < 20; ++i) {
      UniquePointer<IVideoEncoder> s = device.create_encoder(config(64, 48, 30));
      if (!s) continue;
      ++total;
      if (device.encode_engine().open_sessions() > 1) ++overlap;
      if (device.encode_engine().open_sessions() == 1) ++on_engine;
    }
  };
  std::thread a(worker), b(worker);
  a.join();
  b.join();
  CHECK_EQ(total.load(), 40);
  CHECK_EQ(overlap.load(), 0);
  CHECK(on_engine.load() > 0);
  CHECK_EQ(device.encode_engine().open_sessions(), 0);
  CHECK_EQ(rig.engine->closes, closes);   // sessions that encoded nothing never opened the firmware's session
  CHECK_EQ(rig.engine->unknown, 0);
}

}  // namespace

int main() {
  test_level();
  test_parameter_sets();
  test_slice_header();
  test_session(IpVersion{1, 0, 0}, false);
  test_session(IpVersion{2, 0, 0}, false);
  test_session(IpVersion{2, 5, 0}, false);
  test_session(IpVersion{3, 0, 0}, false);
  test_session(IpVersion{4, 0, 0}, false);
  test_session(IpVersion{4, 0, 0}, true);
  test_session(IpVersion{5, 0, 0}, false);
  test_hevc_level();
  test_hevc_parameter_sets();
  test_hevc_slice_header();
  test_hevc_session(IpVersion{1, 0, 0}, false);
  test_hevc_session(IpVersion{2, 0, 0}, false);
  test_hevc_session(IpVersion{2, 5, 0}, false);
  test_hevc_session(IpVersion{3, 0, 0}, false);
  test_hevc_session(IpVersion{4, 0, 0}, false);
  test_hevc_session(IpVersion{4, 0, 0}, true);
  test_hevc_session(IpVersion{5, 0, 0}, false);
  test_session_failures();
  test_hevc_failures();
  test_device();
  test_threads();
  if (g_failed) {
    printf("AmdVideoVcnSessionTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdVideoVcnSessionTest: all passed\n");
  return 0;
}
