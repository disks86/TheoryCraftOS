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

// Motion JPEG decoding on a Gen9 VDBox (docs/Hardware/Intel/Gen9Skylake.md 13; the Media companion 1, 2.1, 2.2 and 5; MFX_JPEG_PIC_STATE,
// MFX_QM_STATE, MFX_JPEG_HUFF_TABLE_STATE, MFD_JPEG_BSD_OBJECT and MFX_SURFACE_STATE of the Commands companion).
//
// The engine parses no JPEG markers: it is given the frame's size and chroma type, the quantization table of each component and two
// Huffman table pairs, and decodes the entropy-coded data of each scan. So this unit has its own marker parser (jpeg_parse, ITU-T T.81
// Annex B) that decides per file:
//  - Engine: sequential Huffman coding (SOF0, SOF1) with 8-bit samples, one component or three in one of the eight chroma types the
//    engine has (SklJpegChroma), up to 8192 x 8192 (Media 1), every component coded in exactly one scan, the luma's Huffman tables in
//    slot 0 and the two chroma components sharing slot 1 (MFX_JPEG_HUFF_TABLE_STATE has a one-bit table ID), DC tables with codes of at
//    most 12 bits and at most 12 symbols, AC tables of at most 162 symbols, quantizers of at most 255.
//  - Cpu: a correct file the engine cannot take (progressive, lossless, arithmetic or 12-bit coding, four components, other sampling
//    factors, DNL, larger tables or quantizers, larger pictures): decoded by the CPU decoder (JpegDecoder). Every JPEG file stands alone,
//    so the choice is made again for each packet.
//  - Invalid: a file that breaks T.81's syntax (no SOI, a segment past the end, a table or component that is not defined, ...).
//
// A picture is one job (Media 2 and 2.2): MI_FLUSH_DW (video bit); the JPEG workaround of 2.2 (a complete H.264 decode of the built-in
// 16 x 16 intra slice kJpegWorkaroundSlice into a scratch NV12 surface, steps 1-10 of 2.1); MI_FLUSH_DW; MFX_PIPE_MODE_SELECT (JPEG, VLD,
// pre-deblocking output), MFX_SURFACE_STATE (planar, Y-tiled: the luma, then the Cb and the Cr plane at their row offsets),
// MFX_PIPE_BUF_ADDR_STATE (the picture), MFX_IND_OBJ_BASE_ADDR_STATE (the file), MFX_BSP_BUF_BASE_ADDR_STATE (no row stores: JPEG has
// none), MFX_JPEG_PIC_STATE, MFX_QM_STATE per component, MFX_JPEG_HUFF_TABLE_STATE per slot, MFD_JPEG_BSD_OBJECT per scan; then the
// session's closing flush and the Media 5 status stores. The picture is read back from its planes and handed out as the configured
// format (I420 and NV12: the chroma brought to 4:2:0 by averaging each 2 x 2 pixel area, jpeg_to_i420; Bgra8888: from that picture).
// A file whose picture fails on the engine (refused while suspended or after stop, an earlier picture still on a hung engine, lost to a
// reset, memory) is decoded by the CPU decoder instead and counted; MFX_ERROR_FLAG set after a picture is counted, the picture (concealed
// by the engine) is kept.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelMfxCommands.hpp"
#include "Hardware/VideoCodec/Software/Jpeg.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

// MFX_JPEG_PIC_STATE dword 1 bits 2:0 when decoding (the companion lists only the encoder's values; these are the reference driver's,
// status file): the sampling of the three components, luma first, as H x V.
enum class SklJpegChroma : uint8_t {
  Yuv400 = 0,     // one component
  Yuv420 = 1,     // 2x2, 1x1, 1x1
  Yuv422H2Y = 2,  // 2x1, 1x1, 1x1
  Yuv444 = 3,     // 1x1, 1x1, 1x1
  Yuv411 = 4,     // 4x1, 1x1, 1x1
  Yuv422V2Y = 5,  // 1x2, 1x1, 1x1
  Yuv422H4Y = 6,  // 2x2, 1x2, 1x2
  Yuv422V4Y = 7,  // 2x2, 2x1, 2x1
};

inline constexpr uint32_t kJpegMaxSide = 8192;          // Media companion 1
inline constexpr uint32_t kJpegDcBitsLengths = 12;      // MFX_JPEG_HUFF_TABLE_STATE: DC_BITS, 12 bytes (code lengths 1 to 12)
inline constexpr uint32_t kJpegDcValues = 12;           // DC_HUFFVAL, 12 bytes
inline constexpr uint32_t kJpegAcValues = 162;          // AC_HUFFVAL (160) and AC_HUFFVAL2 (2)
inline constexpr uint32_t kJpegHuffTableDwords = 53;    // the command's fields end in dword 52 (status file: the companion's 831)

// A Huffman table as the engine takes it: the code counts by length (1-16) and the symbols in code order.
struct SklJpegHuffman {
  uint8_t bits[16] = {};
  uint8_t values[256] = {};
  uint32_t count = 0;      // the number of symbols (the sum of bits)
};

struct SklJpegComponent {
  uint8_t id = 0, h = 1, v = 1, quant_table = 0;
  uint8_t dc_table = 0, ac_table = 0;   // the selectors of its scan
};

struct SklJpegScan {
  uint32_t offset = 0, length = 0;   // the entropy-coded data (restart markers included) in the file
  uint8_t components = 0;            // bit i: frame component i is in the scan (MFD_JPEG_BSD_OBJECT's Scan Components)
  uint8_t count = 0;                 // how many components (more than one: an interleaved scan)
  uint32_t mcus = 0;                 // MCUs of the scan (a non-interleaved scan's MCU is one block)
  uint16_t restart_interval = 0;     // DRI in force at the scan (0: none)
};

struct SklJpegFrame {
  uint32_t width = 0, height = 0;
  uint32_t component_count = 0;
  SklJpegComponent components[3];
  uint8_t max_h = 1, max_v = 1;
  SklJpegChroma chroma = SklJpegChroma::Yuv400;
  uint32_t width_blocks = 0, height_blocks = 0;   // the frame in 8 x 8 blocks as MFX_JPEG_PIC_STATE counts them
  uint8_t quant[3][64] = {};                      // each component's quantizers in raster order (MFX_QM_STATE)
  SklJpegHuffman dc[2], ac[2];                    // slot 0: the luma's tables; slot 1: the chroma components'
  uint32_t slots = 0;                             // 1 (grey) or 2
  SklJpegScan scans[3];
  uint32_t scan_count = 0;
};

enum class SklJpegVerdict : uint8_t { Engine, Cpu, Invalid };
// Parses a whole JPEG file. Engine: `out` describes it for the engine. Cpu and Invalid: see the file comment; `out` is then partial.
[[nodiscard]] SklJpegVerdict jpeg_parse(ConstByteView file, SklJpegFrame* out);

// The planar Y-tiled surface of a frame: the luma, then the Cb plane `cb_offset_rows` rows below its start and the Cr plane
// `cr_offset_rows` rows below, each with the luma's pitch (MFX_SURFACE_STATE's Y offsets); the planes are the frame padded to whole
// MCUs, every plane's rows a multiple of the 32-row tile.
struct SklJpegLayout {
  uint32_t pitch = 0;
  uint32_t plane_width[3] = {}, plane_rows[3] = {};   // samples and rows of each plane (padded to MCUs)
  uint32_t plane_offset_rows[3] = {};                 // 0, then cb_offset_rows, cr_offset_rows
  uint32_t planes = 0;
  uint64_t size = 0;
};
[[nodiscard]] bool jpeg_layout(const SklJpegFrame& frame, SklJpegLayout* out);

// The decoded picture as an I420 frame (full range, as JPEG): the luma as it is; each chroma sample the rounded mean of the native
// samples under the 2 x 2 pixels it covers (the last row and column repeated at an odd edge); grey: 128. `out` is allocated for the
// frame's size as I420. False when the surface is smaller than the layout or `out` does not match.
[[nodiscard]] bool jpeg_to_i420(ConstByteView tiled, const SklJpegLayout& layout, const SklJpegFrame& frame, const VideoFrameBuffer& out);

// Media 2.2's JPEG workaround: the slice NAL unit (an IDR I slice, CAVLC, one macroblock: I_16x16 DC prediction with no coefficients,
// so the picture is mid-grey) of a 16 x 16 picture whose parameter sets say: profile Baseline, log2_max_frame_num 4, picture order count
// type 0 with log2_max_pic_order_cnt_lsb 4, one reference frame, frame_mbs_only, CAVLC, pic_init_qp 26, the deblocking filter control
// present. Its first macroblock starts at bit kJpegWorkaroundMbBit (the NAL header included).
inline constexpr uint8_t kJpegWorkaroundSlice[] = {0x65, 0x88, 0x84, 0x0A, 0x27, 0x80};
inline constexpr uint32_t kJpegWorkaroundMbBit = 32;
inline constexpr int32_t kJpegWorkaroundQp = 26;

class IntelSklJpegDecoder final : public IVideoDecoder, private ISklVideoSessionOwner {
 public:
  IntelSklJpegDecoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared, const DecoderConfig& config);
  ~IntelSklJpegDecoder();
  IntelSklJpegDecoder(const IntelSklJpegDecoder&) = delete;
  IntelSklJpegDecoder& operator=(const IntelSklJpegDecoder&) = delete;

  // Registers with the device. False when the device is not open, memory runs out or a codec configuration was given (MJPEG has none).
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Mjpeg; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override {}   // nothing is held back
  void reset() override { pending_ = false; }
  VideoFormat output_format() const override { return out_.valid() ? out_.format() : VideoFormat{}; }
  VideoCodecStatistics statistics() const override;

  uint64_t pictures_decoded() const { return decoded_; }   // on the engine
  uint64_t pictures_on_cpu() const { return cpu_files_; }  // files the engine cannot take
  uint64_t pictures_failed() const { return failed_; }     // the engine failed; the CPU decoder decoded them
  uint64_t pictures_flagged() const { return flagged_; }   // MFX_ERROR_FLAG was set
  const SklDecodeStatus& last_status() const { return last_status_; }
  const SklJpegFrame& last_frame() const { return frame_; }
  Engine engine() const { return session_.engine(); }
  const SklVideoSession& session() const { return session_; }

 private:
  // ISklVideoSessionOwner
  void release_engine() override;

  // With the lease held.
  [[nodiscard]] bool engine_picture(IntelSklGt& gt, ConstByteView file);
  [[nodiscard]] bool prepare_workaround(IntelSklGt& gt);
  [[nodiscard]] bool cpu_picture(ConstByteView file);

  allocators::IAllocator& allocator_;
  SharedPointer<SklVideoShared> shared_;
  DecoderConfig config_;
  SklVideoSession session_;
  JpegDecoder cpu_;
  bool prepared_ = false;
  SklJpegFrame frame_;
  SklJpegLayout layout_;
  IntelSklClientBuffer surface_;          // the picture (grown on demand)
  IntelSklClientBuffer wa_surface_;       // the workaround's 16 x 16 NV12 picture
  IntelSklClientBuffer wa_bits_;          // its slice
  IntelSklClientBuffer wa_rows_;          // its row stores (intra, deblocking, BSD/MPC, MPR)
  intel_mfx::Nv12TiledLayout wa_layout_;
  VideoFrameBuffer i420_, out_;
  int64_t pts_ = 0;
  bool pending_ = false;
  uint64_t decoded_ = 0, cpu_files_ = 0, failed_ = 0, flagged_ = 0;
  SklDecodeStatus last_status_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_skl
