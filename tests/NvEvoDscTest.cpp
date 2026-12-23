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

// DSC of the NvEvo unit (DisplayEvo.md 12.17): the DPCD and HDMI Forum capability parsers (with truncation and bit flips), the encoder
// capability words, the slice count rule with the dual-mode exclusions, the limits, the PPS for four configurations against values
// computed by the Linux DRM DSC helper (drm_dsc_compute_rc_parameters, run on the host for these inputs), the byte layout of the PPS,
// the DP and HDMI core channel sequences on c57d, c67d and ca7d (the c97d+ PPS_CONTROL layout), the HDMI compressed-line and HBLANK
// delay formulas, the disable, and the sink-side DSC_ENABLE write.
#include <stdio.h>
#include <vector>
#include "FakeNvEvoDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDsc.hpp"

using namespace hardware::nv_evo;
using nvevotest::FakeNvEvoDpSink;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }
constexpr uint32_t kTu102 = 0x162, kGa102 = 0x172, kAd102 = 0x192, kGb202 = 0x1a2, kGv100 = 0x140;

// A DP 1.4 sink: DSC 1.2, 1, 2 and 4 slices, 9-bit line buffer, block prediction, at most 16 bpp, RGB, 8 and 10 bpc, 340 Mpixel/s,
// slices up to 2560 pixels, 1/16 bpp steps.
std::vector<uint8_t> dpcd() {
  return {0x01, 0x21, 0x00, 0x00, 0x0b, 0x00, 0x01, 0x00, 0x01, 0x01, 0x06, 0x01, 0x08, 0x00, 0x00, 0x00};
}

NvEvoDscEncoderCaps encoder() {
  NvEvoDscEncoderCaps e = nv_evo_dsc_encoder_caps(1u << 22, 0);
  e.max_slices = 8;
  e.line_buf_bit_depth = 13;
  return e;
}

NvEvoDscSinkCaps sink() {
  NvEvoDscSinkCaps s;
  const auto d = dpcd();
  (void)nv_evo_dsc_parse_dpcd(ConstByteView(d.data(), d.size()), s);
  return s;
}

void parse_dpcd() {
  NvEvoDscSinkCaps s;
  const auto d = dpcd();
  CHECK(nv_evo_dsc_parse_dpcd(ConstByteView(d.data(), d.size()), s) == NvEvoStatus::Ok);
  CHECK(s.supported && s.version_major == 1 && s.version_minor == 2);
  CHECK(s.slice_mask == 0x7u);   // 1, 2, 4
  CHECK(s.line_buf_depth == 9 && s.block_prediction && s.max_bpp_x16 == 256 && s.bpp_increment_x16 == 1);
  CHECK(s.rgb && !s.ycbcr444 && !s.native420 && s.bpc_mask == (kNvEvoDscBpc8 | kNvEvoDscBpc10));
  CHECK(s.peak_throughput_mps == 340 && s.max_slice_width == 2560);
  // Every slice bit of 0x064 and 0x06d lands on its count; 0x064 bit 2 is reserved.
  auto e = dpcd();
  e[0x4] = 0xff;
  e[0xd] = 0x07;
  CHECK(nv_evo_dsc_parse_dpcd(ConstByteView(e.data(), e.size()), s) == NvEvoStatus::Ok && s.slice_mask == 0x3ffu);
  e[0x4] = 0x04;
  e[0xd] = 0;
  CHECK(nv_evo_dsc_parse_dpcd(ConstByteView(e.data(), e.size()), s) == NvEvoStatus::Ok && s.slice_mask == 0);
  // Codes: line buffer 8 is 8 bits, 9 and above unknown; throughput 15 is 170; increment 4 is whole bits.
  e = dpcd();
  e[0x5] = 8;
  e[0xb] = 0x0f;
  e[0xf] = 4;
  CHECK(nv_evo_dsc_parse_dpcd(ConstByteView(e.data(), e.size()), s) == NvEvoStatus::Ok && s.line_buf_depth == 8 &&
        s.peak_throughput_mps == 170 && s.bpp_increment_x16 == 16);
  e[0x5] = 9;
  CHECK(nv_evo_dsc_parse_dpcd(ConstByteView(e.data(), e.size()), s) == NvEvoStatus::Ok && s.line_buf_depth == 0);
  // Truncation: every length below 16 is refused.
  for (uint32_t n = 0; n < 16; ++n) CHECK(nv_evo_dsc_parse_dpcd(ConstByteView(d.data(), n), s) == NvEvoStatus::BadArgument);
  // Bit flips never fail the parse and only bit 0 of 0x060 decides support.
  for (uint32_t byte = 0; byte < 16; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      auto f = dpcd();
      f[byte] ^= static_cast<uint8_t>(1u << bit);
      CHECK(nv_evo_dsc_parse_dpcd(ConstByteView(f.data(), f.size()), s) == NvEvoStatus::Ok);
      CHECK(s.supported == !(byte == 0 && bit == 0));
    }
  }
}

// An HF-VSDB with DSC: 10 and 12 bpc, native 4:2:0, DSC_MaxSlices 6 (12 slices at 400 Mpixel/s), DSC max FRL code 5, 20 KB chunks.
std::vector<uint8_t> scds() {
  return {0x6d, 0xd8, 0x5d, 0xc4, 0x01, 0x78, 0x80, 0x60, 0x00, 0x00, 0x00, 0xc3, 0x56, 0x14};
}

void parse_hdmi() {
  NvEvoDscSinkCaps s;
  auto b = scds();
  CHECK(nv_evo_dsc_parse_hdmi_scds(ConstByteView(b.data(), b.size()), s) == NvEvoStatus::Ok);
  CHECK(s.supported && s.version_minor == 2 && s.rgb && s.native420 && s.block_prediction);
  CHECK(s.bpc_mask == (kNvEvoDscBpc8 | kNvEvoDscBpc10 | kNvEvoDscBpc12));
  CHECK(s.peak_throughput_mps == 400 && s.slice_mask == 0x57u);   // 1, 2, 4, 8, 12
  CHECK(s.hdmi_max_frl_rate == 5 && s.hdmi_total_chunk_kbytes == 0x14);
  // The extended tag form gives the same.
  auto x = scds();
  x[0] = static_cast<uint8_t>(7u << 5 | 13u);
  x[1] = 0x79;
  x[2] = x[3] = 0;
  NvEvoDscSinkCaps t;
  CHECK(nv_evo_dsc_parse_hdmi_scds(ConstByteView(x.data(), x.size()), t) == NvEvoStatus::Ok && t.supported && t.slice_mask == s.slice_mask);
  // No DSC_1p2: not supported; a short block (payload 10) neither.
  b[11] &= 0x7fu;
  CHECK(nv_evo_dsc_parse_hdmi_scds(ConstByteView(b.data(), b.size()), s) == NvEvoStatus::Ok && !s.supported);
  b = scds();
  b[0] = 0x6a;
  CHECK(nv_evo_dsc_parse_hdmi_scds(ConstByteView(b.data(), 11), s) == NvEvoStatus::Ok && !s.supported);
  // Another block, a wrong OUI, a length past the view: refused.
  b = scds();
  b[3] = 0xc5;
  CHECK(nv_evo_dsc_parse_hdmi_scds(ConstByteView(b.data(), b.size()), s) == NvEvoStatus::BadArgument);
  b = scds();
  for (uint32_t n = 0; n < b.size(); ++n) CHECK(nv_evo_dsc_parse_hdmi_scds(ConstByteView(b.data(), n), s) == NvEvoStatus::BadArgument);
  // Bit flips of the payload never fail.
  for (uint32_t byte = 4; byte < b.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      auto f = scds();
      f[byte] ^= static_cast<uint8_t>(1u << bit);
      CHECK(nv_evo_dsc_parse_hdmi_scds(ConstByteView(f.data(), f.size()), s) == NvEvoStatus::Ok);
    }
  }
}

void encoder_caps() {
  const NvEvoDscEncoderCaps e = nv_evo_dsc_encoder_caps(1u << 22, 0x3u << 16 | 0x2au << 8 | 0x5u);
  CHECK(e.present && e.native422 && e.native420 && e.line_buffer_size == 0x2a && e.rate_buffer_size == 5 && e.max_slices == 0);
  CHECK(!nv_evo_dsc_encoder_caps(~(1u << 22), 0).present);
  CHECK(!nv_evo_dsc_has_methods(chip(kGv100)) && nv_evo_dsc_has_methods(chip(kTu102)) && nv_evo_dsc_has_methods(chip(kGb202)));
  CHECK(!nv_evo_dsc_has_hdmi(chip(kTu102)) && nv_evo_dsc_has_hdmi(chip(kGa102)) && nv_evo_dsc_has_hdmi(chip(kAd102)));
}

void slices() {
  const NvEvoChip tu = chip(kTu102), ad = chip(kAd102);
  NvEvoDscSinkCaps s = sink();
  NvEvoDscEncoderCaps e = encoder();
  uint32_t n = 0;
  // 3840 wide at 533.25 MHz: 2 by width (2560 slices) and by clock (340).
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 3840, 533250, NvEvoDscMode::Single, n) == NvEvoStatus::Ok && n == 2);
  // 1920 wide at 148.5 MHz: one slice; dual mode needs at least 2.
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 1920, 148500, NvEvoDscMode::Single, n) == NvEvoStatus::Ok && n == 1);
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 1920, 148500, NvEvoDscMode::Dual, n) == NvEvoStatus::Ok && n == 2);
  // Three needed: raised to 4 (the next count the sink has).
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 3840, 1000000, NvEvoDscMode::Single, n) == NvEvoStatus::Ok && n == 4);
  // Beyond the sink's counts: none fits.
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 3840, 1400000, NvEvoDscMode::Single, n) == NvEvoStatus::Unsupported);
  // Beyond the GPU's maximum slice number.
  e.max_slices = 2;
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 3840, 1000000, NvEvoDscMode::Single, n) == NvEvoStatus::Unsupported);
  e = encoder();
  // Six slices in dual mode: refused before AD102, taken on AD102.
  s.slice_mask = 1u << 3 | 1u << 4;   // 6 and 8
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 3840, 1900000, NvEvoDscMode::Dual, n) == NvEvoStatus::Ok && n == 8);
  CHECK(nv_evo_dsc_slice_count(ad, e, s, 3840, 1900000, NvEvoDscMode::Dual, n) == NvEvoStatus::Ok && n == 6);
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 3840, 1900000, NvEvoDscMode::Single, n) == NvEvoStatus::Ok && n == 6);
  // The 5120 cap applies even when the encoder and the sink allow more; 340 Mpixel/s when the sink gives no throughput.
  s = sink();
  s.max_slice_width = 0;
  s.peak_throughput_mps = 0;
  e.max_slice_width = 8192;
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 5121, 100000, NvEvoDscMode::Single, n) == NvEvoStatus::Ok && n == 2);
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 1000, 340001, NvEvoDscMode::Single, n) == NvEvoStatus::Ok && n == 2);
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 0, 1000, NvEvoDscMode::Single, n) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 1000, 0, NvEvoDscMode::Single, n) == NvEvoStatus::BadArgument);
  e.max_slices = 0;
  CHECK(nv_evo_dsc_slice_count(tu, e, s, 1000, 1000, NvEvoDscMode::Single, n) == NvEvoStatus::BadArgument);
}

uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }

void compute_and_pps() {
  const NvEvoChip tu = chip(kTu102);
  NvEvoDscConfig c;
  NvEvoDscRequest r;
  r.width = 3840;
  r.height = 2160;
  r.pixel_khz = 533250;
  r.bpc = 8;
  r.bpp_x16 = 8 * 16;
  r.slice_height = 108;
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), r, c) == NvEvoStatus::Ok);
  // The DRM helper's values for slice 1920 x 108, 8 bpp, 8 bpc (xmit 512, first line 12, initial offset 6144).
  CHECK(c.slice_count == 2 && c.slice_width == 1920 && c.slice_chunk_size == 1920);
  CHECK(c.initial_scale_value == 32 && c.scale_decrement_interval == 26 && c.scale_increment_interval == 4257);
  CHECK(c.final_offset == 4336 && c.nfl_bpg_offset == 230 && c.slice_bpg_offset == 68 && c.initial_dec_delay == 1216);
  CHECK(c.line_buf_depth == 9 && c.block_pred_enable && c.flatness_min_qp == 3 && c.flatness_max_qp == 12);

  uint8_t pps[kNvEvoDscPpsBytes];
  CHECK(nv_evo_dsc_pps(c, ByteView(pps, sizeof(pps))) == NvEvoStatus::Ok);
  CHECK(pps[0] == 0x12 && pps[1] == 0 && pps[2] == 0 && pps[3] == 0x89 && pps[4] == 0x30 && pps[5] == 0x80);
  CHECK(be16(pps + 6) == 2160 && be16(pps + 8) == 3840 && be16(pps + 10) == 108 && be16(pps + 12) == 1920 && be16(pps + 14) == 1920);
  CHECK(be16(pps + 16) == 512 && be16(pps + 18) == 1216 && pps[20] == 0 && pps[21] == 32 && be16(pps + 22) == 4257 && be16(pps + 24) == 26);
  CHECK(pps[26] == 0 && pps[27] == 12 && be16(pps + 28) == 230 && be16(pps + 30) == 68 && be16(pps + 32) == 6144 && be16(pps + 34) == 4336);
  CHECK(pps[36] == 3 && pps[37] == 12 && be16(pps + 38) == 8192 && pps[40] == 6 && pps[41] == 11 && pps[42] == 11 && pps[43] == 0x33);
  const uint8_t thresh[14] = {14, 28, 42, 56, 70, 84, 98, 105, 112, 119, 121, 123, 125, 126};
  for (uint32_t i = 0; i < 14; ++i) CHECK(pps[44 + i] == thresh[i]);
  // Ranges 0, 1, 3 and 14 of the 8 bpp / 8 bpc set: 0/4/2, 0/4/0, 1/6/-2, 12/13/-12.
  CHECK(be16(pps + 58) == 0x0102 && be16(pps + 60) == 0x0100 && be16(pps + 64) == 0x09be && be16(pps + 86) == 0x6374);
  for (uint32_t i = 88; i < kNvEvoDscPpsBytes; ++i) CHECK(pps[i] == 0);
  CHECK(nv_evo_dsc_pps(c, ByteView(pps, 127)) == NvEvoStatus::BadArgument);
  NvEvoDscConfig bad = c;
  bad.rc_range[2].bpg_offset = -33;
  CHECK(nv_evo_dsc_pps(bad, ByteView(pps, sizeof(pps))) == NvEvoStatus::BadArgument);
  bad = c;
  bad.initial_xmit_delay = 1024;
  CHECK(nv_evo_dsc_pps(bad, ByteView(pps, sizeof(pps))) == NvEvoStatus::BadArgument);

  // 2560 x 1440, 10 bpc at 12 bpp, slice height 16, one slice (241.5 MHz): DRM gives chunk 3840, scale 10, dec 427, inc 369,
  // final 4340, nfl 2048, slice BPG 957, decode delay 1580.
  r.width = 2560;
  r.height = 1440;
  r.pixel_khz = 241500;
  r.bpc = 10;
  r.bpp_x16 = 12 * 16;
  r.slice_height = 16;
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), r, c) == NvEvoStatus::Ok);
  CHECK(c.slice_count == 1 && c.slice_width == 2560 && c.slice_chunk_size == 3840 && c.initial_scale_value == 10);
  CHECK(c.scale_decrement_interval == 427 && c.scale_increment_interval == 369 && c.final_offset == 4340 && c.nfl_bpg_offset == 2048);
  CHECK(c.slice_bpg_offset == 957 && c.initial_dec_delay == 1580 && c.line_buf_depth == 9);   // the sink's 9 bits, not bpc + 1
  CHECK(nv_evo_dsc_pps(c, ByteView(pps, sizeof(pps))) == NvEvoStatus::Ok && pps[3] == 0xa9 && pps[4] == 0x30 && pps[5] == 0xc0);

  // 12 bpc at 15 bpp on a sink that takes it, slices 1280 x 8: chunk 2400, scale 10, dec 213, inc 136, final 4417, nfl 4389, slice BPG
  // 3876, decode delay 837.
  NvEvoDscSinkCaps s12 = sink();
  s12.bpc_mask |= kNvEvoDscBpc12;
  s12.line_buf_depth = 0;
  s12.max_bpp_x16 = 0;
  s12.slice_mask = 0x3ffu;
  r.width = 2560;
  r.height = 1440;
  r.pixel_khz = 600000;   // 2 slices
  r.bpc = 12;
  r.bpp_x16 = 15 * 16;
  r.slice_height = 8;
  CHECK(nv_evo_dsc_compute(tu, encoder(), s12, r, c) == NvEvoStatus::Ok);
  CHECK(c.slice_count == 2 && c.slice_width == 1280 && c.slice_chunk_size == 2400 && c.initial_scale_value == 10);
  CHECK(c.scale_decrement_interval == 213 && c.scale_increment_interval == 136 && c.final_offset == 4417 && c.nfl_bpg_offset == 4389);
  CHECK(c.slice_bpg_offset == 3876 && c.initial_dec_delay == 837 && c.line_buf_depth == 13);   // bpc + 1, the encoder holds 13

  // 3840 x 2160 at 10 bpp / 8 bpc in 4 slices of 960 with whole-frame slices: DRM gives chunk 1200, scale 25, dec 18, inc 52809,
  // final 4332, nfl 15, slice BPG 9, decode delay 736.
  r.width = 3840;
  r.height = 2160;
  r.pixel_khz = 1000000;
  r.bpc = 8;
  r.bpp_x16 = 10 * 16;
  r.slice_height = 2160;
  CHECK(nv_evo_dsc_compute(tu, encoder(), s12, r, c) == NvEvoStatus::Ok);
  CHECK(c.slice_count == 4 && c.slice_width == 960 && c.slice_chunk_size == 1200 && c.initial_scale_value == 25);
  CHECK(c.scale_decrement_interval == 18 && c.scale_increment_interval == 52809 && c.final_offset == 4332 && c.nfl_bpg_offset == 15);
  CHECK(c.slice_bpg_offset == 9 && c.initial_dec_delay == 736);

  // Failures.
  NvEvoDscRequest q;
  q.width = 1920;
  q.height = 1080;
  q.pixel_khz = 148500;
  q.bpc = 8;
  q.bpp_x16 = 128;
  q.slice_height = 108;
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), q, c) == NvEvoStatus::Ok);
  CHECK(nv_evo_dsc_compute(chip(kGv100), encoder(), sink(), q, c) == NvEvoStatus::Unsupported);
  NvEvoDscEncoderCaps none = encoder();
  none.present = false;
  CHECK(nv_evo_dsc_compute(tu, none, sink(), q, c) == NvEvoStatus::Unsupported);
  NvEvoDscSinkCaps off = sink();
  off.supported = false;
  CHECK(nv_evo_dsc_compute(tu, encoder(), off, q, c) == NvEvoStatus::Unsupported);
  off = sink();
  off.rgb = false;
  CHECK(nv_evo_dsc_compute(tu, encoder(), off, q, c) == NvEvoStatus::Unsupported);
  NvEvoDscRequest w = q;
  w.bpc = 12;   // the sink takes 8 and 10
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), w, c) == NvEvoStatus::Unsupported);
  w = q;
  w.bpp_x16 = 136;   // 8.5 bpp: no recommended set
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), w, c) == NvEvoStatus::Unsupported);
  w.bpp_x16 = 9 * 16;   // whole but not in the table
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), w, c) == NvEvoStatus::Unsupported);
  w.bpp_x16 = 17 * 16;   // above the sink's 16
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), w, c) == NvEvoStatus::Unsupported);
  w.bpp_x16 = 7 * 16;    // below 8
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), w, c) == NvEvoStatus::BadArgument);
  w = q;
  w.slice_height = 100;   // does not divide 1080
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), w, c) == NvEvoStatus::BadArgument);
  w.slice_height = 4;
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), w, c) == NvEvoStatus::BadArgument);
  w = q;
  w.width = 31;
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), w, c) == NvEvoStatus::BadArgument);
  w.width = 5121;   // single mode stops at 5120
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), w, c) == NvEvoStatus::BadArgument);
  w.mode = NvEvoDscMode::Dual;
  w.width = 63;
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), w, c) == NvEvoStatus::BadArgument);
  w = q;
  w.height = 8193;
  CHECK(nv_evo_dsc_compute(tu, encoder(), sink(), w, c) == NvEvoStatus::BadArgument);
  // A DSC 1.1 sink gets a version 1.1 PPS.
  NvEvoDscSinkCaps v11 = sink();
  v11.version_minor = 1;
  CHECK(nv_evo_dsc_compute(tu, encoder(), v11, q, c) == NvEvoStatus::Ok && c.version_minor == 1);
  v11.version_minor = 0;
  CHECK(nv_evo_dsc_compute(tu, encoder(), v11, q, c) == NvEvoStatus::Unsupported);
}

std::vector<uint8_t> pps_bytes() {
  std::vector<uint8_t> p(kNvEvoDscPpsBytes);
  for (uint32_t i = 0; i < p.size(); ++i) p[i] = static_cast<uint8_t>(i * 7u + 1u);
  p[3] = 0x89;   // 8 bpc
  return p;
}

uint32_t get(const NvEvoMethodList& l, uint32_t offset) {
  uint32_t v = 0xdeadbeefu;
  (void)l.find(offset, v);
  return v;
}

void dp_methods() {
  const auto p = pps_bytes();
  const ConstByteView pps(p.data(), p.size());
  NvEvoMethodList l;
  CHECK(nv_evo_dsc_dp_methods(chip(kTu102), 1, pps, NvEvoDscMode::Single, l) == NvEvoStatus::Ok);
  CHECK(l.size() == 35);
  CHECK(l.offsets()[0] == 0x26d4u && l.data()[0] == 0xb1u);   // enable, full ICH precision, forced ICH reset, flatness 2
  CHECK(l.offsets()[1] == 0x26d8u && l.data()[1] == 0x7du);   // enable, vsync, every frame, size 0x1f
  for (uint32_t w = 0; w < 32; ++w) {
    const uint32_t want = uint32_t(p[w * 4]) | uint32_t(p[w * 4 + 1]) << 8 | uint32_t(p[w * 4 + 2]) << 16 | uint32_t(p[w * 4 + 3]) << 24;
    CHECK(l.offsets()[2 + w] == 0x26e0u + w * 4 && l.data()[2 + w] == want);
  }
  CHECK(l.offsets()[34] == 0x26dcu && l.data()[34] == 0x007f1000u);
  l.clear();
  CHECK(nv_evo_dsc_dp_methods(chip(kTu102), 0, pps, NvEvoDscMode::Dual, l) == NvEvoStatus::Ok && get(l, 0x22d4u) == 0xb3u);
  // 10 and 12 bpc: flatness 8 and 32.
  auto q = pps_bytes();
  q[3] = 0xa9;
  l.clear();
  CHECK(nv_evo_dsc_dp_methods(chip(kGa102), 0, ConstByteView(q.data(), q.size()), NvEvoDscMode::Single, l) == NvEvoStatus::Ok &&
        get(l, 0x22d4u) == (0x31u | 8u << 6));
  q[3] = 0xc9;
  l.clear();
  CHECK(nv_evo_dsc_dp_methods(chip(kGa102), 0, ConstByteView(q.data(), q.size()), NvEvoDscMode::Single, l) == NvEvoStatus::Ok &&
        get(l, 0x22d4u) == (0x31u | 32u << 6));
  // GB202 (ca7d): head stride 0x800, PPS_CONTROL with LOCATION 2:1 (vsync = 1), SIZE 10:3; no MODE, so no dual.
  l.clear();
  CHECK(nv_evo_dsc_dp_methods(chip(kGb202), 2, pps, NvEvoDscMode::Single, l) == NvEvoStatus::Ok);
  CHECK(get(l, 0x32d4u) == 0xb1u && get(l, 0x32d8u) == (1u | 1u << 1 | 0x1fu << 3) && get(l, 0x32dcu) == 0x007f1000u);
  CHECK(get(l, 0x32e0u) == (uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24));
  l.clear();
  CHECK(nv_evo_dsc_dp_methods(chip(kGb202), 0, pps, NvEvoDscMode::Dual, l) == NvEvoStatus::Unsupported && l.size() == 0);
  // Failures: GV100 has no DSC, head 8 does not exist, a short PPS, a full list.
  CHECK(nv_evo_dsc_dp_methods(chip(kGv100), 0, pps, NvEvoDscMode::Single, l) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_dsc_dp_methods(chip(kTu102), 8, pps, NvEvoDscMode::Single, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_dsc_dp_methods(chip(kTu102), 0, pps.first(127), NvEvoDscMode::Single, l) == NvEvoStatus::BadArgument);
  NvEvoMethodList full;
  for (uint32_t k = 0; k < NvEvoMethodList::kCapacity - 10; ++k) (void)full.add(0x100, k);
  CHECK(nv_evo_dsc_dp_methods(chip(kTu102), 0, pps, NvEvoDscMode::Single, full) == NvEvoStatus::NoSpace);
  // Disable.
  l.clear();
  CHECK(nv_evo_dsc_disable(chip(kTu102), 3, l) == NvEvoStatus::Ok && l.size() == 2 && get(l, 0x2ed4u) == 0 && get(l, 0x2ed8u) == 0);
  l.clear();
  CHECK(nv_evo_dsc_disable(chip(kGb202), 1, l) == NvEvoStatus::Ok && get(l, 0x2ad4u) == 0 && get(l, 0x2ad8u) == 0);
  CHECK(nv_evo_dsc_disable(chip(kGv100), 0, l) == NvEvoStatus::Unsupported);
}

void hdmi_methods() {
  const auto p = pps_bytes();
  const ConstByteView pps(p.data(), p.size());
  NvEvoHdmiDscLine line{5760, 1920, 280};
  NvEvoMethodList l;
  CHECK(nv_evo_dsc_hdmi_methods(chip(kGa102), 1, pps, NvEvoDscMode::Single, line, l) == NvEvoStatus::Ok);
  CHECK(l.size() == 37);
  CHECK(get(l, 0x26d4u) == 0x99u);                          // enable, auto reset, full ICH precision, flatness 2
  CHECK(get(l, 0x26d8u) == (1u | 1u << 1 | 0x21u << 2));   // vblank, every frame, size 0x21
  CHECK(get(l, 0x26dcu) == 0x7fu && get(l, 0x2768u) == (5760u | 1920u << 16) && get(l, 0x276cu) == 280u);
  l.clear();
  CHECK(nv_evo_dsc_hdmi_methods(chip(kAd102), 0, pps, NvEvoDscMode::Dual, line, l) == NvEvoStatus::Ok && get(l, 0x22d4u) == 0x9bu);
  l.clear();
  CHECK(nv_evo_dsc_hdmi_methods(chip(kGb202), 1, pps, NvEvoDscMode::Single, line, l) == NvEvoStatus::Ok);
  CHECK(get(l, 0x2ad8u) == (1u | 0u << 1 | 0x21u << 3) && get(l, 0x2b68u) == (5760u | 1920u << 16));   // vblank is 0 on ca7d
  CHECK(nv_evo_dsc_hdmi_methods(chip(kTu102), 0, pps, NvEvoDscMode::Single, line, l) == NvEvoStatus::Unsupported);
  line.hcblank_tri_bytes = 0x10000;
  CHECK(nv_evo_dsc_hdmi_methods(chip(kGa102), 0, pps, NvEvoDscMode::Single, line, l) == NvEvoStatus::BadArgument);

  // The compressed line: 4 slices of 960 at 12 bpp, 3840 active and 560 blank, audio minimum 100.
  NvEvoHdmiDscLineInput in;
  in.slice_count = 4;
  in.slice_width = 960;
  in.bpp_x16 = 12 * 16;
  in.hactive = 3840;
  in.hblank = 560;
  in.audio_min_tri_bytes = 100;
  in.frl_chars_per_line = 4000;
  NvEvoHdmiDscLine out;
  CHECK(nv_evo_hdmi_dsc_line(in, out) == NvEvoStatus::Ok && out.hcactive_bytes == 5760 && out.hcactive_tri_bytes == 1920 &&
        out.hcblank_tri_bytes == 280);
  in.audio_min_tri_bytes = 301;   // the audio minimum wins, rounded down to 300
  CHECK(nv_evo_hdmi_dsc_line(in, out) == NvEvoStatus::Ok && out.hcblank_tri_bytes == 300);
  in.audio_min_tri_bytes = 100;
  in.frl_chars_per_line = 3003;   // 123 left: 120
  CHECK(nv_evo_hdmi_dsc_line(in, out) == NvEvoStatus::Ok && out.hcblank_tri_bytes == 120);
  in.frl_chars_per_line = 2883;   // 3 left: 0
  CHECK(nv_evo_hdmi_dsc_line(in, out) == NvEvoStatus::BadArgument);
  in.frl_chars_per_line = 2880;
  CHECK(nv_evo_hdmi_dsc_line(in, out) == NvEvoStatus::BadArgument);
  in.frl_chars_per_line = 4000;
  in.hactive = 0;
  CHECK(nv_evo_hdmi_dsc_line(in, out) == NvEvoStatus::BadArgument);

  // HBLANK delay: htotal 4400, blank start 4120, blank end 280 (hblank 560), 594 MHz, hcBlank 200, 12 Gbit/s lanes, ratio 0.150.
  NvEvoHblankDelayInput d;
  d.htotal = 4400;
  d.blank_start_x = 4120;
  d.blank_end_x = 280;
  d.pixel_hz = 594000000;
  d.hcblank_tri_bytes = 200;
  d.frl_lane_rate_bps = 12000000000ull;
  d.ratio_x1000 = 150;
  uint32_t start = 0, end = 0;
  CHECK(nv_evo_dsc_hblank_delay(d, start, end) == NvEvoStatus::Ok && start == 278 && end == 378);   // target 660
  d.ratio_x1000 = 0;
  d.hcblank_tri_bytes = 6000;   // hblank_min 1782 wins
  CHECK(nv_evo_dsc_hblank_delay(d, start, end) == NvEvoStatus::Ok && end == 1782 - 560 + 278);
  d.mode = NvEvoDscMode::Dual;   // halved, 891, rounded up to even 892
  CHECK(nv_evo_dsc_hblank_delay(d, start, end) == NvEvoStatus::Ok && end == 892 - 560 + 278);
  d.mode = NvEvoDscMode::Single;
  d.hcblank_tri_bytes = 200;   // target 60: below what the line already blanks
  CHECK(nv_evo_dsc_hblank_delay(d, start, end) == NvEvoStatus::BadArgument);
  d.frl_lane_rate_bps = 0;
  CHECK(nv_evo_dsc_hblank_delay(d, start, end) == NvEvoStatus::BadArgument);
  d.frl_lane_rate_bps = 12000000000ull;
  d.blank_start_x = 4399;
  CHECK(nv_evo_dsc_hblank_delay(d, start, end) == NvEvoStatus::BadArgument);
  l.clear();
  CHECK(nv_evo_dsc_hblank_delay_method(chip(kGa102), 1, 278, 378, l) == NvEvoStatus::Ok && get(l, 0x2764u) == (278u | 378u << 16));
  CHECK(nv_evo_dsc_hblank_delay_method(chip(kGa102), 0, 0x10000, 0, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_dsc_hblank_delay_method(chip(kTu102), 0, 0, 0, l) == NvEvoStatus::Unsupported);
}

void sink_enable() {
  FakeNvEvoDpSink s;
  s.at(kNvEvoDpcdDscEnable) = 0x80;   // another bit set: kept
  CHECK(nv_evo_dsc_dp_sink_enable(s, true) == NvEvoStatus::Ok && s.at(kNvEvoDpcdDscEnable) == 0x81);
  CHECK(s.writes_to(kNvEvoDpcdDscEnable).size() == 1);
  CHECK(nv_evo_dsc_dp_sink_enable(s, true) == NvEvoStatus::Ok && s.writes_to(kNvEvoDpcdDscEnable).size() == 1);   // already set
  CHECK(nv_evo_dsc_dp_sink_enable(s, false) == NvEvoStatus::Ok && s.at(kNvEvoDpcdDscEnable) == 0x80);
  s.fail_write_at_ = kNvEvoDpcdDscEnable;
  CHECK(nv_evo_dsc_dp_sink_enable(s, true) == NvEvoStatus::NoDevice);
  s.fail_read_at_ = kNvEvoDpcdDscEnable;
  CHECK(nv_evo_dsc_dp_sink_enable(s, true) == NvEvoStatus::NoDevice);
}

}  // namespace

int main() {
  parse_dpcd();
  parse_hdmi();
  encoder_caps();
  slices();
  compute_and_pps();
  dp_methods();
  hdmi_methods();
  sink_enable();
  if (g_failed) {
    printf("NvEvoDscTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoDscTest: all passed\n");
  return 0;
}
