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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpDsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {
namespace {

namespace r = dp_reg::dp_controller;
static_assert(DpDsc::kCompressionModeCtrl == r::kRegDpCompressionModeCtrl && DpDsc::kDscDto == r::kMmssDpDscDto);
static_assert(DpPpsPacket::kParityWords == 6 && DpDsc::kPpsPps03 + 4 * (DpPpsPacket::kPpsWords - 1) == 0x1fc);
static_assert(DpDsc::kPpsPb47 + 4 * DpPpsPacket::kParityWords <= DpDsc::kPpsPps03);

struct DtoRow {
  uint8_t compressed, source, n, d;
};
// Step 5's downstream table.
constexpr DtoRow kDtoTable[] = {{12, 24, 1, 2}, {15, 30, 5, 8}, {8, 24, 1, 3}, {8, 30, 1, 3}, {10, 30, 5, 12}};

constexpr uint64_t ceil_div(uint64_t a, uint64_t b) { return (a + b - 1) / b; }

// The nibble code of the SDP header parity (the same g0/g1 maps as dp_sdp_header_parity).
constexpr uint32_t bit(uint32_t v, uint32_t i) { return (v >> i) & 1; }
constexpr uint32_t g0(uint32_t c) { return bit(c, 2) << 3 | bit(c, 1) << 2 | (bit(c, 0) ^ bit(c, 3)) << 1 | bit(c, 3); }
constexpr uint32_t g1(uint32_t c) {
  return (bit(c, 2) ^ bit(c, 3)) << 3 | (bit(c, 1) ^ bit(c, 2)) << 2 | (bit(c, 0) ^ bit(c, 1) ^ bit(c, 3)) << 1 | (bit(c, 0) ^ bit(c, 3));
}

// Step 6: the pixel clocks needed after the last complete DTO set to deliver the acknowledges still owed. The walk advances a
// remainder by `d` and takes `n` per clock; an acknowledge falls on each clock that leaves less than `n`. Bounded: at most
// d / n + 1 clocks pass between acknowledges, and `owed` is limited by the caller.
uint32_t extra_pixel_clocks(uint32_t line_width, uint32_t pclk_per_line, uint32_t n, uint32_t d) {
  const uint32_t last_few_pclk = line_width % d;
  const int64_t complete = static_cast<int64_t>(uint64_t{line_width} * n / d);
  const int64_t owed = static_cast<int64_t>(pclk_per_line) - complete;
  uint32_t remainder = n, acks = 0, needed = 0;
  while (static_cast<int64_t>(acks) < owed) {
    ++needed;
    const uint32_t start = remainder >= n ? remainder : remainder + d;
    remainder = start - n;
    acks += remainder < n;
  }
  return needed > last_few_pclk ? needed - last_few_pclk : 0;
}

}  // namespace

bool dp_dsc_dto_ratio(uint32_t compressed_bpp, uint32_t source_bpp, uint32_t* n, uint32_t* d) {
  for (const DtoRow& row : kDtoTable) {
    if (row.compressed == compressed_bpp && row.source == source_bpp) {
      *n = row.n;
      *d = row.d;
      return true;
    }
  }
  return false;
}

uint32_t dp_dsc_mst_be_in_lane(uint32_t line_bytes) {
  // 0 -> 8, 1..3 -> 1, 4..6 -> 2, 7..9 -> 4, 10..11 -> 8.
  constexpr uint8_t kTable[12] = {8, 1, 1, 1, 2, 2, 2, 4, 4, 4, 8, 8};
  return kTable[line_bytes % 12];
}

bool compute_dp_dsc(const DpDscInput& in, DpDscParams* out) {
  if (out == nullptr || in.h_active == 0 || in.h_active > 16'384 || (in.bpc != 8 && in.bpc != 10)) [[unlikely]] return false;
  const uint32_t source_bpp = 3 * in.bpc;
  if (in.compressed_bpp == 0 || in.compressed_bpp > source_bpp || in.slice_width == 0 || in.slice_width > in.h_active) [[unlikely]] return false;
  if (in.slices_per_pkt == 0 || (in.lanes != 1 && in.lanes != 2 && in.lanes != 4)) [[unlikely]] return false;
  if (in.pclk_factor != 1 && in.pclk_factor != 2 && in.pclk_factor != 4) [[unlikely]] return false;

  DpDscParams p{};
  p.slices_per_intf = static_cast<uint32_t>(ceil_div(in.h_active, in.slice_width));
  p.slices_per_pkt = in.slices_per_pkt > p.slices_per_intf ? 1 : in.slices_per_pkt;
  if (p.slices_per_pkt > 32 || p.slices_per_intf % p.slices_per_pkt != 0) [[unlikely]] return false;   // the 5-bit field; whole packets
  p.bytes_in_slice = static_cast<uint32_t>(ceil_div(uint64_t{in.slice_width} * in.compressed_bpp, 8));
  if (p.bytes_in_slice > 0xffff) [[unlikely]] return false;
  p.bytes_per_pkt = p.bytes_in_slice * p.slices_per_pkt;
  p.pkt_per_line = p.slices_per_intf / p.slices_per_pkt;

  // Step 4: h_active * bpc * 3 / ((source / compressed) * slices_per_pkt * 8), kept as an exact fraction.
  const uint64_t num = uint64_t{in.h_active} * in.bpc * 3 * in.compressed_bpp;
  const uint64_t den = uint64_t{source_bpp} * p.slices_per_pkt * 8;
  p.dsc_byte_count = static_cast<uint32_t>(ceil_div(num, den));
  const uint64_t line_total = uint64_t{p.dsc_byte_count} * p.slices_per_intf;
  p.eol_byte_num = static_cast<uint32_t>((3 - line_total % 3) % 3);
  p.be_in_lane = in.mst ? dp_dsc_mst_be_in_lane(p.bytes_per_pkt * p.pkt_per_line) : 10;

  // Step 5: from the unrounded byte count (downstream multiplies its fixed-point value before rounding).
  const uint64_t pclk = ceil_div(num * p.slices_per_intf, den * 6);
  if (pclk == 0 || pclk > 0xffff) [[unlikely]] return false;
  p.pclk_per_line = static_cast<uint32_t>(pclk);
  uint32_t n = 0, d = 0;
  if (dp_dsc_dto_ratio(in.compressed_bpp, source_bpp, &n, &d)) {
    if (in.pclk_factor == 4) n *= 2;
    if (n > d) [[unlikely]] return false;
    p.dto = true;
    p.dto_n = n;
    p.dto_d = d;
    // Step 6.
    p.extra_width = extra_pixel_clocks(in.h_active / 2, p.pclk_per_line, n, d);
  }

  // Step 7.
  const uint64_t slices = p.slices_per_pkt;
  const uint64_t eoc = p.dsc_byte_count % in.lanes;
  p.overhead_den = uint64_t{p.dsc_byte_count} * slices;
  p.overhead_num = p.overhead_den + in.lanes * slices + (eoc != 0 ? (in.lanes - eoc) * slices : 0);
  *out = p;
  return true;
}

uint8_t dp_sdp_word_parity(uint32_t word) {
  const uint32_t nibbles = word > 0xff ? 8 : 2;
  uint32_t x0 = 0, x1 = 0;
  for (uint32_t i = 0; i < nibbles; ++i) {
    const uint32_t c = ((word >> (4 * i)) & 0xfu) ^ x1;
    x1 = x0 ^ g1(c);
    x0 = g0(c);
  }
  return static_cast<uint8_t>(x1 | x0 << 4);
}

bool pack_dp_pps(ArrayView<const uint8_t> pps, DpPpsPacket* out) {
  if (out == nullptr || pps.size() != DpPpsPacket::kPpsBytes) [[unlikely]] return false;
  DpPpsPacket packet{};
  uint8_t parity[DpPpsPacket::kParityWords * 4] = {};
  for (uint32_t i = 0; i < DpPpsPacket::kPpsWords; ++i) {
    const uint32_t w = uint32_t{pps[4 * i]} | uint32_t{pps[4 * i + 1]} << 8 | uint32_t{pps[4 * i + 2]} << 16 | uint32_t{pps[4 * i + 3]} << 24;
    packet.pps[i] = w;
    parity[i] = dp_sdp_word_parity(w);
  }
  for (uint32_t i = 0; i < DpPpsPacket::kParityWords; ++i)
    packet.parity[i] = uint32_t{parity[4 * i]} | uint32_t{parity[4 * i + 1]} << 8 | uint32_t{parity[4 * i + 2]} << 16 | uint32_t{parity[4 * i + 3]} << 24;
  *out = packet;
  return true;
}

void DpDsc::rmw(driver::IRegisterSpace& space, uint32_t offset, uint32_t clear, uint32_t set) {
  space.write(offset, 4, (static_cast<uint32_t>(space.read(offset, 4)) & ~clear) | set);
}

DpDscError DpDsc::enable_fec() {
  rmw(link_, r::kRegDpMainlinkCtrl, 0, kFecOnBits);
  io_store_barrier();   // the main link runs the FEC sequence before the sink is told
  const uint8_t ready = kFecReady;
  if (!aux_.dpcd_write(kDpcdFecConfiguration, ConstByteView(&ready, 1))) [[unlikely]] {
    rmw(link_, r::kRegDpMainlinkCtrl, kFecOffBits, 0);
    fec_ = false;
    return DpDscError::Aux;
  }
  fec_ = true;
  return DpDscError::None;
}

DpDscError DpDsc::disable_fec() {
  rmw(link_, r::kRegDpMainlinkCtrl, kFecOffBits, 0);
  io_store_barrier();
  fec_ = false;
  const uint8_t off = 0;
  if (!aux_.dpcd_write(kDpcdFecConfiguration, ConstByteView(&off, 1))) [[unlikely]] return DpDscError::Aux;
  return DpDscError::None;
}

DpDscError DpDsc::set_sink_dsc(bool enable) {
  const uint8_t value = enable ? 1 : 0;
  if (!aux_.dpcd_write(kDpcdDscEnable, ConstByteView(&value, 1))) [[unlikely]] return DpDscError::Aux;
  return DpDscError::None;
}

DpDscError DpDsc::configure_stream(uint32_t stream, const DpDscParams& params, const DpPpsPacket& pps, bool continuous_pps) {
  if (stream >= streams_ || stream > 1 || params.slices_per_pkt == 0 || params.slices_per_pkt > 32 || params.pclk_per_line == 0) [[unlikely]]
    return DpDscError::BadArgument;
  if (params.eol_byte_num > 2 || params.be_in_lane > 15 || params.bytes_per_pkt / params.slices_per_pkt > 0xffff) [[unlikely]] return DpDscError::BadArgument;
  if (params.dto && (params.dto_n == 0 || params.dto_n > 0xff || params.dto_d > 0xff || params.dto_n > params.dto_d)) [[unlikely]] return DpDscError::BadArgument;
  // Step 5. The ratio fields are cleared before they are ORed in, so a previous ratio cannot remain.
  driver::IRegisterSpace& pix = *pixel(stream);
  pix.write(kDscDtoCount, 4, params.dto_count());
  if (params.dto) rmw(pix, kDscDto, kDtoFields, kDtoEnable | kDtoBit3 | params.dto_n << 8 | params.dto_d << 16);
  // Step 3.
  const uint32_t base = stream == 0 ? 0 : kStream1Offset;
  link_.write(base + kPpsHb03, 4, kPpsHeader);
  link_.write(base + kPpsPb03, 4, kPpsHeaderParity);
  for (uint32_t i = 0; i < DpPpsPacket::kParityWords; ++i) link_.write(base + kPpsPb47 + 4 * i, 4, pps.parity[i]);
  for (uint32_t i = 0; i < DpPpsPacket::kPpsWords; ++i) link_.write(base + kPpsPps03 + 4 * i, 4, pps.pps[i]);
  // Step 4.
  link_.write(base + kCompressionModeCtrl, 4, params.compression_mode_ctrl());
  io_store_barrier();
  // Step 8.
  return flush_pps(stream, continuous_pps);
}

DpDscError DpDsc::disable_stream(uint32_t stream) {
  if (stream >= streams_ || stream > 1) [[unlikely]] return DpDscError::BadArgument;
  link_.write((stream == 0 ? 0 : kStream1Offset) + kCompressionModeCtrl, 4, 0);
  rmw(*pixel(stream), kDscDto, kDtoFields, 0);
  return DpDscError::None;
}

DpDscError DpDsc::flush_pps(uint32_t stream, bool continuous_pps) {
  if (stream >= streams_ || stream > 1) [[unlikely]] return DpDscError::BadArgument;
  const uint32_t reg = stream == 0 ? kFlush0 : kFlush1;
  if (continuous_pps) rmw(link_, reg, kFlushContinuousPps, 0);
  rmw(link_, reg, 0, kFlushPps);
  return DpDscError::None;
}

DpDscError DpDsc::flush_hdr_metadata(uint32_t stream) {
  if (stream >= streams_ || stream > 1) [[unlikely]] return DpDscError::BadArgument;
  rmw(link_, stream == 0 ? kFlush0 : kFlush1, 0, kFlushHdrMetadata);
  return DpDscError::None;
}

DpDscError DpDsc::acknowledge_dto(uint32_t stream) {
  if (stream >= streams_ || stream > 1) [[unlikely]] return DpDscError::BadArgument;
  driver::IRegisterSpace& pix = *pixel(stream);
  rmw(pix, kDscDto, 0, kDtoAck);
  rmw(pix, kDscDto, kDtoAck, 0);
  return DpDscError::None;
}

}  // namespace hardware::qcom_display
