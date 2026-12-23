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

// DSC over DisplayPort (DisplayMdpDpu.md 12.7.7, Algorithms 4.3): the per-line numbers worked by hand for an SST 4K stream at 3:1 and
// a 30-bpp stream with end-of-line padding and extra pixel clocks, the DTO table with the pixel clock factor, BE in lane in MST, the
// overhead factor, the rejected inputs; the PPS packing and its word parity against an independent bit-serial evaluation of the
// document's nibble code (with the 2/8 nibble rule); the registers of steps 1, 3, 4, 5 and 8 for both streams; AUX failures; and the
// TU calculation with the DSC adjustment.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpDsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpTu.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// The document's nibble code (12.7.8 step 2) written out bit by bit, independent of the unit's helpers.
static uint8_t reference_parity(uint32_t word, uint32_t nibbles) {
  uint32_t x0 = 0, x1 = 0;
  for (uint32_t i = 0; i < nibbles; ++i) {
    const uint32_t c = ((word >> (4 * i)) & 0xf) ^ x1;
    const uint32_t c0 = c & 1, c1 = c >> 1 & 1, c2 = c >> 2 & 1, c3 = c >> 3 & 1;
    const uint32_t g0 = c2 << 3 | c1 << 2 | (c0 ^ c3) << 1 | c3;
    const uint32_t g1 = (c2 ^ c3) << 3 | (c1 ^ c2) << 2 | (c0 ^ c1 ^ c3) << 1 | (c0 ^ c3);
    x1 = x0 ^ g1;
    x0 = g0;
  }
  return static_cast<uint8_t>(x1 | x0 << 4);
}

class FakeAux final : public hardware::IDpcdAux {
 public:
  bool dpcd_read(uint32_t, ByteView) override { return false; }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (fail) return false;
    for (uint64_t i = 0; i < data.size(); ++i) writes.push_back({address + static_cast<uint32_t>(i), data[i]});
    return true;
  }
  struct W { uint32_t address; uint8_t value; };
  std::vector<W> writes;
  bool fail = false;
};

static void test_params_sst_4k() {
  DpDscInput in{};
  in.h_active = 3840; in.bpc = 8; in.compressed_bpp = 8; in.slice_width = 1920; in.slices_per_pkt = 2; in.lanes = 4;
  DpDscParams p{};
  CHECK(compute_dp_dsc(in, &p));
  CHECK(p.slices_per_intf == 2 && p.slices_per_pkt == 2 && p.bytes_in_slice == 1920 && p.bytes_per_pkt == 3840 && p.pkt_per_line == 1);
  CHECK(p.dsc_byte_count == 1920 && p.eol_byte_num == 0 && p.be_in_lane == 10);
  CHECK(p.pclk_per_line == 640 && p.dto_count() == 639);
  CHECK(p.dto && p.dto_n == 1 && p.dto_d == 3 && p.extra_width == 0);
  CHECK(p.overhead_den == 3840 && p.overhead_num == 3848);
  CHECK(p.compression_mode_ctrl() == (1u | 1u << 5 | 10u << 10 | 1920u << 16));
  CHECK(p.overhead() > fixed::kOne && p.overhead() < fixed::fp_frac(1003, 1000));
  // A packet with more slices than the line has becomes one slice.
  in.slices_per_pkt = 4;
  CHECK(compute_dp_dsc(in, &p) && p.slices_per_pkt == 1 && p.pkt_per_line == 2 && p.dsc_byte_count == 3840 && p.bytes_per_pkt == 1920);
  CHECK(p.compression_mode_ctrl() == (1u | 0u << 5 | 10u << 10 | 1920u << 16));
}

static void test_params_padding_and_extra() {
  // 1000 pixels of 30 bpp at 8 bpp: 1000 bytes per slice chunk, 2000 per line (padding 1), 334 pixel clocks per line.
  DpDscInput in{};
  in.h_active = 1000; in.bpc = 10; in.compressed_bpp = 8; in.slice_width = 500; in.slices_per_pkt = 1; in.lanes = 2;
  DpDscParams p{};
  CHECK(compute_dp_dsc(in, &p));
  CHECK(p.dsc_byte_count == 1000 && p.slices_per_intf == 2 && p.eol_byte_num == 1 && p.pclk_per_line == 334);
  CHECK(p.bytes_in_slice == 500 && p.pkt_per_line == 2);
  CHECK(p.dto && p.dto_n == 1 && p.dto_d == 3);
  // Step 6 by hand: line width 500, 500 mod 3 = 2 clocks after the last set, 166 acknowledges in complete sets, 168 owed. With n/d
  // = 1/3 the walk acknowledges on clocks 1, 4, 7, ...: the 168th on clock 502, so 500 extra pixels.
  CHECK(p.extra_width == 500);
  CHECK(p.overhead_den == 1000 && p.overhead_num == 1002);
  CHECK(p.compression_mode_ctrl() == (1u | 1u << 3 | 10u << 10 | 500u << 16));
  // Lanes 4: 1000 mod 4 = 0; three lanes' worth when the byte count leaves a remainder.
  in.lanes = 4;
  in.h_active = 1002; in.slice_width = 501;
  CHECK(compute_dp_dsc(in, &p) && p.dsc_byte_count == 1002 && p.overhead_den == 1002 && p.overhead_num == 1002 + 4 + 2);
}

static void test_dto_and_mst() {
  uint32_t n = 0, d = 0;
  CHECK(dp_dsc_dto_ratio(12, 24, &n, &d) && n == 1 && d == 2);
  CHECK(dp_dsc_dto_ratio(15, 30, &n, &d) && n == 5 && d == 8);
  CHECK(dp_dsc_dto_ratio(8, 24, &n, &d) && n == 1 && d == 3);
  CHECK(dp_dsc_dto_ratio(8, 30, &n, &d) && n == 1 && d == 3);
  CHECK(dp_dsc_dto_ratio(10, 30, &n, &d) && n == 5 && d == 12);
  CHECK(!dp_dsc_dto_ratio(10, 24, &n, &d) && !dp_dsc_dto_ratio(12, 30, &n, &d));
  const uint32_t expected[12] = {8, 1, 1, 1, 2, 2, 2, 4, 4, 4, 8, 8};
  for (uint32_t i = 0; i < 24; ++i) CHECK(dp_dsc_mst_be_in_lane(i) == expected[i % 12]);

  DpDscInput in{};
  in.h_active = 1920; in.bpc = 8; in.compressed_bpp = 12; in.slice_width = 960; in.slices_per_pkt = 2; in.lanes = 4;
  DpDscParams p{};
  CHECK(compute_dp_dsc(in, &p) && p.dto_n == 1 && p.dto_d == 2 && p.be_in_lane == 10);
  in.pclk_factor = 4;
  CHECK(compute_dp_dsc(in, &p) && p.dto_n == 2 && p.dto_d == 2);
  in.mst = true;   // bytes_per_pkt 2880 * 1 packet: 2880 mod 12 = 0 -> 8
  CHECK(compute_dp_dsc(in, &p) && p.bytes_per_pkt == 2880 && p.be_in_lane == 8);
  // A pair without a DTO ratio: no DTO, no extra width.
  in.compressed_bpp = 10; in.pclk_factor = 1;
  CHECK(compute_dp_dsc(in, &p) && !p.dto && p.dto_n == 0 && p.extra_width == 0);
  // 15 bpp of 30 with factor 4: 10/8 is rejected.
  in.bpc = 10; in.compressed_bpp = 15; in.pclk_factor = 4;
  CHECK(!compute_dp_dsc(in, &p));
  in.compressed_bpp = 10;   // 5/12 doubled to 10/12 is fine
  CHECK(compute_dp_dsc(in, &p) && p.dto_n == 10 && p.dto_d == 12);
}

static void test_rejected() {
  DpDscInput good{};
  good.h_active = 1920; good.bpc = 8; good.compressed_bpp = 8; good.slice_width = 960; good.slices_per_pkt = 2; good.lanes = 4;
  DpDscParams p{};
  CHECK(compute_dp_dsc(good, &p) && !compute_dp_dsc(good, nullptr));
  DpDscInput bad = good; bad.h_active = 0; CHECK(!compute_dp_dsc(bad, &p));
  bad = good; bad.bpc = 12; CHECK(!compute_dp_dsc(bad, &p));
  bad = good; bad.compressed_bpp = 0; CHECK(!compute_dp_dsc(bad, &p));
  bad = good; bad.compressed_bpp = 25; CHECK(!compute_dp_dsc(bad, &p));
  bad = good; bad.slice_width = 0; CHECK(!compute_dp_dsc(bad, &p));
  bad = good; bad.slice_width = 1921; CHECK(!compute_dp_dsc(bad, &p));
  bad = good; bad.slices_per_pkt = 0; CHECK(!compute_dp_dsc(bad, &p));
  bad = good; bad.lanes = 3; CHECK(!compute_dp_dsc(bad, &p));
  bad = good; bad.pclk_factor = 3; CHECK(!compute_dp_dsc(bad, &p));
  bad = good; bad.slice_width = 640; bad.slices_per_pkt = 2; CHECK(!compute_dp_dsc(bad, &p));   // 3 slices: no whole packets
  bad = good; bad.h_active = 16'385; bad.slice_width = 16'385; CHECK(!compute_dp_dsc(bad, &p));
}

static void test_pps_packing() {
  // Bytes and words: the parity of a byte-sized word equals the header parity, larger words take all eight nibbles.
  for (uint32_t b = 0; b < 256; ++b) {
    CHECK(dp_sdp_word_parity(b) == dp_sdp_header_parity(static_cast<uint8_t>(b)));
    CHECK(dp_sdp_word_parity(b) == reference_parity(b, 2));
  }
  uint32_t seed = 0x12345678;
  for (uint32_t i = 0; i < 4096; ++i) {
    seed = seed * 1664525u + 1013904223u;
    const uint32_t w = seed | 0x100;
    CHECK(dp_sdp_word_parity(w) == reference_parity(w, 8));
  }
  CHECK(dp_sdp_word_parity(0x100) == reference_parity(0x100, 8) && dp_sdp_word_parity(0xff) == reference_parity(0xff, 2));

  uint8_t pps[88];
  for (uint32_t i = 0; i < 88; ++i) pps[i] = static_cast<uint8_t>(i * 7 + 3);
  DpPpsPacket packet{};
  CHECK(pack_dp_pps(ArrayView<const uint8_t>(pps, 88), &packet));
  for (uint32_t i = 0; i < 22; ++i) {
    const uint32_t w = pps[4 * i] | pps[4 * i + 1] << 8 | pps[4 * i + 2] << 16 | uint32_t{pps[4 * i + 3]} << 24;
    CHECK(packet.pps[i] == w);
    CHECK(((packet.parity[i / 4] >> (8 * (i % 4))) & 0xff) == reference_parity(w, w > 0xff ? 8 : 2));
  }
  CHECK((packet.parity[5] & 0xffff0000u) == 0);   // parity bytes 22 and 23 do not exist
  // A small word (an all-zero PPS start) uses the two-nibble rule.
  uint8_t zeros[88] = {};
  zeros[0] = 0x11;
  CHECK(pack_dp_pps(ArrayView<const uint8_t>(zeros, 88), &packet) && (packet.parity[0] & 0xff) == dp_sdp_header_parity(0x11));
  CHECK(packet.parity[0] >> 8 == 0 && packet.pps[1] == 0);
  // Wrong lengths.
  CHECK(!pack_dp_pps(ArrayView<const uint8_t>(pps, 87), &packet) && !pack_dp_pps(ArrayView<const uint8_t>(pps, 0), &packet));
  CHECK(!pack_dp_pps(ArrayView<const uint8_t>(pps, 88), nullptr));
}

static DpDscParams sample_params() {
  DpDscInput in{};
  in.h_active = 1000; in.bpc = 10; in.compressed_bpp = 8; in.slice_width = 500; in.slices_per_pkt = 1; in.lanes = 2;
  DpDscParams p{};
  (void)compute_dp_dsc(in, &p);
  return p;
}

static void test_registers() {
  RegisterModel link("link", 0x1000), p0("p0", 0x400), p1("p1", 0x400);
  FakeAux aux;
  DpDsc dsc(link, p0, p1, aux, 2);
  // Step 1: FEC.
  link.poke(0x0, 0x1);
  CHECK(dsc.enable_fec() == DpDscError::None && dsc.fec_enabled());
  CHECK(link.peek(0x0) == (0x1u | 1u << 12 | 1u << 22 | 1u << 23 | 1u << 24 | 1u << 25));
  CHECK(aux.writes.size() == 1 && aux.writes[0].address == 0x120 && aux.writes[0].value == 1);
  CHECK(dsc.set_sink_dsc(true) == DpDscError::None && aux.writes.back().address == 0x160 && aux.writes.back().value == 1);
  CHECK(dsc.disable_fec() == DpDscError::None && !dsc.fec_enabled());
  CHECK(link.peek(0x0) == (0x1u | 1u << 22 | 1u << 25) && aux.writes.back().address == 0x120 && aux.writes.back().value == 0);
  CHECK(dsc.set_sink_dsc(false) == DpDscError::None && aux.writes.back().value == 0);
  // An AUX failure leaves the source FEC off.
  aux.fail = true;
  link.poke(0x0, 0x1);
  CHECK(dsc.enable_fec() == DpDscError::Aux && !dsc.fec_enabled() && (link.peek(0x0) & (1u << 12 | 3u << 23)) == 0);
  CHECK(dsc.set_sink_dsc(true) == DpDscError::Aux && dsc.disable_fec() == DpDscError::Aux);
  aux.fail = false;

  // Steps 3 to 5 and 8 for stream 0, then stream 1.
  uint8_t pps[88];
  for (uint32_t i = 0; i < 88; ++i) pps[i] = static_cast<uint8_t>(0xa0 + i);
  DpPpsPacket packet{};
  CHECK(pack_dp_pps(ArrayView<const uint8_t>(pps, 88), &packet));
  const DpDscParams params = sample_params();
  p0.poke(0x7c, 0x00ee0000 | 1u << 1);   // a stale ratio and an unrelated bit
  link.poke(0x2f8, 1u << 2 | 1u << 1);
  CHECK(dsc.configure_stream(0, params, packet, true) == DpDscError::None);
  CHECK(p0.peek(0x84) == 333);
  CHECK(p0.peek(0x7c) == (1u << 0 | 1u << 1 | 1u << 3 | 1u << 8 | 3u << 16));
  CHECK(link.peek(0x184) == 0x007f1000 && link.peek(0x188) == 0x00a22300);
  for (uint32_t i = 0; i < 6; ++i) CHECK(link.peek(0x18c + 4 * i) == packet.parity[i]);
  for (uint32_t i = 0; i < 22; ++i) CHECK(link.peek(0x1a8 + 4 * i) == packet.pps[i]);
  CHECK(link.peek(0x180) == params.compression_mode_ctrl());
  CHECK(link.peek(0x2f8) == (1u << 0 | 1u << 1));   // bit 2 cleared, bit 0 set, bit 1 kept
  CHECK(link.peek(0x564) == 0 && link.peek(0x560) == 0 && p1.peek(0x7c) == 0);

  link.poke(0x2fc, 1u << 2);
  CHECK(dsc.configure_stream(1, params, packet, false) == DpDscError::None);
  CHECK(link.peek(0x564) == 0x007f1000 && link.peek(0x568) == 0x00a22300 && link.peek(0x56c) == packet.parity[0]);
  CHECK(link.peek(0x1a8 + 0x3e0) == packet.pps[0] && link.peek(0x1fc + 0x3e0) == packet.pps[21] && link.peek(0x560) == params.compression_mode_ctrl());
  CHECK(link.peek(0x2fc) == (1u << 2 | 1u << 0) && p1.peek(0x84) == 333);
  CHECK(dsc.flush_hdr_metadata(1) == DpDscError::None && (link.peek(0x2fc) & 2) == 2);

  // DTO acknowledge pulses bit 1.
  const size_t before = p0.writes().size();
  CHECK(dsc.acknowledge_dto(0) == DpDscError::None && p0.writes().size() == before + 2);
  CHECK((p0.writes()[before].value & 2) == 2 && (p0.peek(0x7c) & 2) == 0 && (p0.peek(0x7c) & 1) == 1);

  // Disable.
  CHECK(dsc.disable_stream(0) == DpDscError::None && link.peek(0x180) == 0 && (p0.peek(0x7c) & DpDsc::kDtoFields) == 0);
  CHECK(dsc.disable_stream(1) == DpDscError::None && link.peek(0x560) == 0);

  // A stream without a DTO ratio leaves DSC_DTO alone.
  DpDscParams no_dto = params;
  no_dto.dto = false; no_dto.dto_n = no_dto.dto_d = 0;
  p0.poke(0x7c, 0x5a5a0000);
  CHECK(dsc.configure_stream(0, no_dto, packet, false) == DpDscError::None && p0.peek(0x7c) == 0x5a5a0000);
}

static void test_register_rejections() {
  RegisterModel link("link", 0x1000), p0("p0", 0x400);
  FakeAux aux;
  DpDsc one(link, p0, p0, aux, 1);
  DpPpsPacket packet{};
  const DpDscParams params = sample_params();
  CHECK(one.configure_stream(1, params, packet, false) == DpDscError::BadArgument);
  CHECK(one.configure_stream(2, params, packet, false) == DpDscError::BadArgument);
  CHECK(one.disable_stream(1) == DpDscError::BadArgument && one.flush_pps(1, false) == DpDscError::BadArgument);
  CHECK(one.flush_hdr_metadata(1) == DpDscError::BadArgument && one.acknowledge_dto(1) == DpDscError::BadArgument);
  DpDscParams bad = params; bad.slices_per_pkt = 0;
  CHECK(one.configure_stream(0, bad, packet, false) == DpDscError::BadArgument);
  bad = params; bad.pclk_per_line = 0;
  CHECK(one.configure_stream(0, bad, packet, false) == DpDscError::BadArgument);
  bad = params; bad.dto_n = 5; bad.dto_d = 4;
  CHECK(one.configure_stream(0, bad, packet, false) == DpDscError::BadArgument);
  bad = params; bad.eol_byte_num = 3;
  CHECK(one.configure_stream(0, bad, packet, false) == DpDscError::BadArgument);
  CHECK(link.writes().empty() && p0.writes().empty());
}

static void test_tu_dsc() {
  // 3840x2160 at 533.25 MHz on HBR3 x4, 24 bpp, 3:1, 2 slices. Algorithms 4.3: 3840 * 24 / 3 / 8 = 3840 bytes, 1920 per slice,
  // eoc 0, dwidth 3840 + 8 = 3848 bytes = 1282.67 pixels; the pixel clock scales by 1282.67 / 3840.
  DpTuInput in{};
  in.link_rate_khz = 810'000; in.pixel_khz = 533'250; in.hactive = 3840; in.htotal = 4000; in.lanes = 4; in.bpp = 24;
  DpTuParams plain{}, dsc{};
  CHECK(compute_dp_tu(in, &plain));
  in.dsc = true; in.dsc_ratio_x100 = 300; in.dsc_slices = 2;
  CHECK(compute_dp_tu(in, &dsc));
  // The ratio drops about threefold: fewer valid symbols per TU.
  CHECK(dsc.valid_boundary_link * 2 < plain.valid_boundary_link * dsc.tu_size / plain.tu_size + 2);
  CHECK(dsc.tu_size >= 32 && dsc.tu_size <= 64 && dsc.valid_boundary_link > 0);
  // Ratio check by hand: pclk' = 533.25 * 1282.67 / 3840 = 178.12 MHz; ratio = 178.12 * 24 / 8 / 4 / 810 = 0.1649; ceil(ratio * tu)
  // over 32..64 is at most 11.
  CHECK(dsc.valid_boundary_link <= 11 && dsc.valid_boundary_link >= 6);
  // An uncompressible 4K60 at 4:4:4 30 bpp on HBR3 x2 fails plain (ratio 1.23) and fits with DSC 3:1 (ratio 0.51).
  DpTuInput big{};
  big.link_rate_khz = 810'000; big.pixel_khz = 533'250; big.hactive = 3840; big.htotal = 4000; big.lanes = 2; big.bpp = 30;
  DpTuParams out{};
  CHECK(!compute_dp_tu(big, &out));
  big.dsc = true; big.dsc_ratio_x100 = 300; big.dsc_slices = 2;
  CHECK(compute_dp_tu(big, &out));
  // Rejected DSC inputs.
  DpTuInput bad = in;
  bad.dsc_ratio_x100 = 99; CHECK(!compute_dp_tu(bad, &out));
  bad = in; bad.dsc_slices = 0; CHECK(!compute_dp_tu(bad, &out));
  bad = in; bad.dsc_slices = 65; CHECK(!compute_dp_tu(bad, &out));
  // The hblank margin of 8 applies between 0.49 and 0.56: a ratio of about 0.5 with DSC (1.5:1 of a near-full link) and the same
  // ratio without DSC give different start delays only through the margin; both compute.
  DpTuInput mid{};
  mid.link_rate_khz = 270'000; mid.pixel_khz = 148'500; mid.hactive = 1920; mid.htotal = 2200; mid.lanes = 4; mid.bpp = 24;
  mid.dsc = true; mid.dsc_ratio_x100 = 100; mid.dsc_slices = 1;
  CHECK(compute_dp_tu(mid, &out));
}

int main() {
  test_params_sst_4k();
  test_params_padding_and_extra();
  test_dto_and_mst();
  test_rejected();
  test_pps_packing();
  test_registers();
  test_register_rejections();
  test_tu_dsc();
  if (g_failed) { printf("QcomDisplayDpDscTest: %d failed\n", g_failed); return 1; }
  printf("QcomDisplayDpDscTest: all passed\n");
  return 0;
}
