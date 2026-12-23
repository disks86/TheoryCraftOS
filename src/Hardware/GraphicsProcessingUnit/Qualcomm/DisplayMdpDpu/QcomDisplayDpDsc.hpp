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

// DSC over DisplayPort on the Qualcomm DP controller (docs/Hardware/Qualcomm/DisplayMdpDpu.md 12.7.7; the encoders are the DPU DSC
// blocks of 5.12, QcomDisplayDsc):
//  - compute_dp_dsc(): the per-line numbers of steps 4 to 7 (bytes per slice chunk, slices per interface, the end-of-line padding,
//    the packet fields, BE in lane, the DTO count and ratio, the extra pixel clocks per line, the bandwidth overhead factor);
//  - pack_dp_pps(): the 88-byte picture parameter set as 22 little-endian words with a parity byte per word, packed four per word;
//  - DpDsc: FEC on the source (MAINLINK_CTRL) and sink (FEC_CONFIGURATION), the sink's DSC_ENABLE, and per stream (0 or 1) the
//    DTO in the stream pixel block, the PPS SDP registers, COMPRESSION_MODE_CTRL and the MMSS_DP_FLUSH bits.
//
// Register spaces: `link` (MAINLINK_CTRL, PPS, COMPRESSION_MODE_CTRL, MMSS_DP_FLUSH) and the stream pixel blocks `p0`/`p1` (DSC_DTO,
// DSC_DTO_COUNT). The display path owns the object, with DpLink, and serializes its calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFixed.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

struct DpDscInput {
  uint32_t h_active = 0;        // the (uncompressed) active width of the stream, also the DSC picture width
  uint32_t bpc = 0;             // source bits per component (8 or 10); the source bpp is 3 * bpc
  uint32_t compressed_bpp = 0;  // the encoder's target bits per pixel (integer: 8, 10, 12, 15)
  uint32_t slice_width = 0;
  uint32_t slices_per_pkt = 0;  // from the sink's slice count; more than the slices of a line means 1
  uint32_t lanes = 0;           // 1, 2 or 4
  bool mst = false;
  uint32_t pclk_factor = 1;     // 1, 2 or 4 pixels per DPU clock (4 doubles the DTO numerator)
};

struct DpDscParams {
  uint32_t slices_per_intf = 0, slices_per_pkt = 0;
  uint32_t bytes_in_slice = 0;   // ceil(slice_width * compressed_bpp / 8)
  uint32_t bytes_per_pkt = 0;    // bytes_in_slice * slices_per_pkt
  uint32_t pkt_per_line = 0;
  uint32_t dsc_byte_count = 0;   // step 4, rounded up
  uint32_t eol_byte_num = 0;     // 0..2
  uint32_t be_in_lane = 0;       // 10 in SST; 1, 2, 4 or 8 in MST
  uint32_t pclk_per_line = 0;    // step 5, before the subtraction
  bool dto = false;              // the (compressed, source) pair has a DTO ratio
  uint32_t dto_n = 0, dto_d = 0;
  uint32_t extra_width = 0;      // step 6: pixels added to the horizontal timing
  uint64_t overhead_num = 0, overhead_den = 0;   // step 7: dwidth / (dsc_byte_count * slices)

  fixed::Fp overhead() const { return fixed::fp_frac(static_cast<int64_t>(overhead_num), static_cast<int64_t>(overhead_den)); }
  uint32_t dto_count() const { return pclk_per_line - 1; }
  // Step 4: enable | eol << 3 | (slices per packet - 1) << 5 | BE in lane << 10 | bytes per packet per slice << 16.
  uint32_t compression_mode_ctrl() const {
    return 1u | eol_byte_num << 3 | (slices_per_pkt - 1) << 5 | be_in_lane << 10 | (bytes_per_pkt / slices_per_pkt) << 16;
  }
};

// Steps 4 to 7. False for a zero or inconsistent input (no slices, a slice wider than the line, lanes other than 1, 2, 4, bpc
// other than 8 or 10, a compressed bpp of 0 or above the source bpp, a pixel clock factor other than 1, 2, 4, a doubled DTO numerator
// above its denominator, or field values the registers cannot hold).
[[nodiscard]] bool compute_dp_dsc(const DpDscInput& in, DpDscParams* out);
// The DTO ratio of step 5 for (compressed bpp, source bpp); false for pairs not in the table.
[[nodiscard]] bool dp_dsc_dto_ratio(uint32_t compressed_bpp, uint32_t source_bpp, uint32_t* n, uint32_t* d);
// Step 5 BE in lane for MST from bytes_per_pkt * pkt_per_line.
uint32_t dp_dsc_mst_be_in_lane(uint32_t line_bytes);

// The SDP parity of a 32-bit PPS word (step 2): the header parity function run over the word's nibbles from the lowest, eight of
// them when the word is above 0xff and two otherwise (the downstream function's rule; for a byte it equals dp_sdp_header_parity).
uint8_t dp_sdp_word_parity(uint32_t word);

struct DpPpsPacket {
  static constexpr uint32_t kPpsBytes = 88, kPpsWords = 22, kParityWords = kPpsWords / 4 + 1;
  uint32_t pps[kPpsWords] = {};
  uint32_t parity[kParityWords] = {};
};
// Step 2; false unless `pps` is exactly 88 bytes.
[[nodiscard]] bool pack_dp_pps(ArrayView<const uint8_t> pps, DpPpsPacket* out);

enum class DpDscError : uint8_t { None, BadArgument, Aux };

class DpDsc {
 public:
  // MAINLINK_CTRL bits of step 1.
  static constexpr uint32_t kFecEnable = 1u << 12, kFecSequenceMode = 1u << 22, kSdeFlush = (1u << 23) | (1u << 24), kFrameBoundarySel = 1u << 25;
  static constexpr uint32_t kFecOnBits = kFecEnable | kFecSequenceMode | kSdeFlush | kFrameBoundarySel, kFecOffBits = kFecEnable | kSdeFlush;
  // Link-region registers of stream 0 (stream 1 at + kStream1Offset, the flush register at kFlush1).
  static constexpr uint32_t kCompressionModeCtrl = 0x180, kPpsHb03 = 0x184, kPpsPb03 = 0x188, kPpsPb47 = 0x18c, kPpsPps03 = 0x1a8;
  static constexpr uint32_t kStream1Offset = 0x3e0;
  static constexpr uint32_t kFlush0 = 0x2f8, kFlush1 = 0x2fc;
  static constexpr uint32_t kFlushPps = 1u << 0, kFlushHdrMetadata = 1u << 1, kFlushContinuousPps = 1u << 2;
  static constexpr uint32_t kPpsHeader = 0x007f1000, kPpsHeaderParity = 0x00a22300;
  // Stream pixel block.
  static constexpr uint32_t kDscDto = 0x7c, kDscDtoCount = 0x84;
  static constexpr uint32_t kDtoEnable = 1u << 0, kDtoAck = 1u << 1, kDtoBit3 = 1u << 3;
  static constexpr uint32_t kDtoFields = kDtoEnable | kDtoBit3 | 0xffu << 8 | 0xffu << 16;
  // DPCD.
  static constexpr uint32_t kDpcdFecConfiguration = 0x120, kDpcdDscEnable = 0x160;
  static constexpr uint8_t kFecReady = 1u << 0;

  // `p1` may be the same space as `p0` on a controller with one stream; stream 1 calls are then refused (`streams` = 1).
  DpDsc(driver::IRegisterSpace& link, driver::IRegisterSpace& p0, driver::IRegisterSpace& p1, IDpcdAux& aux, uint32_t streams)
      : link_(link), p0_(p0), p1_(p1), aux_(aux), streams_(streams) {}

  // Step 1: source FEC bits (store barrier after), then the sink's FEC_READY. A failed AUX write turns the source bits off again.
  [[nodiscard]] DpDscError enable_fec();
  // The FEC bits 12, 23, 24 cleared and the sink's FEC_READY cleared (an AUX failure is reported; the source side is off anyway).
  [[nodiscard]] DpDscError disable_fec();
  bool fec_enabled() const { return fec_; }
  // DSC_ENABLE in the sink (with MST, once for all streams).
  [[nodiscard]] DpDscError set_sink_dsc(bool enable);

  // Steps 3 to 5 for `stream` (0 or 1): DTO, PPS SDP, COMPRESSION_MODE_CTRL; then the PPS flush (step 8).
  [[nodiscard]] DpDscError configure_stream(uint32_t stream, const DpDscParams& params, const DpPpsPacket& pps, bool continuous_pps);
  // COMPRESSION_MODE_CTRL = 0 and the DTO enable, bit 3 and ratio cleared.
  [[nodiscard]] DpDscError disable_stream(uint32_t stream);
  // Step 8 alone: a new PPS (bit 0, with bit 2 cleared first when `continuous_pps`) or new HDR metadata (bit 1).
  [[nodiscard]] DpDscError flush_pps(uint32_t stream, bool continuous_pps);
  [[nodiscard]] DpDscError flush_hdr_metadata(uint32_t stream);
  // The DTO update acknowledge (DSC_DTO bit 1 set, then cleared).
  [[nodiscard]] DpDscError acknowledge_dto(uint32_t stream);

 private:
  driver::IRegisterSpace* pixel(uint32_t stream) { return stream == 0 ? &p0_ : &p1_; }
  void rmw(driver::IRegisterSpace& space, uint32_t offset, uint32_t clear, uint32_t set);

  driver::IRegisterSpace& link_;
  driver::IRegisterSpace& p0_;
  driver::IRegisterSpace& p1_;
  IDpcdAux& aux_;
  uint32_t streams_;
  bool fec_ = false;
};

}  // namespace hardware::qcom_display
