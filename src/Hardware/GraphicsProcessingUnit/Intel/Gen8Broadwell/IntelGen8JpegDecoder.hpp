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

// Motion JPEG decode on a Gen8 video engine (docs/Hardware/Intel/Gen8Broadwell.md 13.1, 13.3 "JPEG", 13.5).
//
//  - gen8_jpeg_parse: the marker structure of one JPEG file (ITU T.81 B.2): the frame header, the quantisation and Huffman tables in
//    force at each scan, the restart interval, and where each scan's entropy-coded data starts and ends. It decides whether the engine
//    can take the picture (baseline or extended sequential Huffman, 8-bit, one or three components in one of the engine's eight
//    sampling layouts, the Huffman tables expressible as the engine's two table IDs, at most 4096 x 4096) and fills the MFX picture
//    from it: MFX_JPEG_PIC_STATE (input format, size in blocks), MFX_JPEG_HUFF_TABLE_STATE per table ID, MFX_QM_STATE per component
//    (raster order), MFD_JPEG_BSD_OBJECT per scan (offset into the file, size, components, MCU count, restart interval). A file
//    without a DHT segment (Motion JPEG from cameras, as the AVI convention allows) uses the tables of T.81 K.3.
//  - IntelGen8JpegDecoder: the IVideoDecoder. Each packet is one picture: the file goes into the bitstream buffer as it is (the BSD
//    objects give offsets into it), the picture is decoded into a Y-tiled surface with three separate planes (13.1 rule 4; one plane
//    for a grey picture), read back, its chroma brought to 4:2:0 (the average over each 2 x 2 pixel square) and converted to the
//    configured output. A file the engine cannot take is decoded by the CPU decoder (JpegDecoder), and so is a picture that fails on
//    the engine (memory, a refused command, a hang): every packet that is a decodable JPEG gives its picture. An engine error report
//    (MFD_ERROR_STATUS not 0) is counted in statistics().errors and the picture (concealed by the engine) is kept.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxCodecs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/Jpeg.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::intel_gen8 {

// MFX_JPEG_PIC_STATE's input formats (the document leaves the codes open: status file).
enum class Gen8JpegInputFormat : uint8_t {
  Yuv400 = 0,
  Yuv420 = 1,      // Y 2x2, Cb and Cr 1x1
  Yuv422H2Y = 2,   // Y 2x1
  Yuv444 = 3,      // all 1x1
  Yuv411 = 4,      // Y 4x1
  Yuv422V2Y = 5,   // Y 1x2
  Yuv422H4Y = 6,   // Y 2x2, Cb and Cr 1x2
  Yuv422V4Y = 7,   // Y 2x2, Cb and Cr 2x1
};

// The chroma planes' subsampling of each input format: divisors of the luma plane's width and height.
struct Gen8JpegChromaDivisor {
  uint8_t x = 1, y = 1;
};
[[nodiscard]] Gen8JpegChromaDivisor gen8_jpeg_chroma_divisor(Gen8JpegInputFormat format);

enum class Gen8JpegVerdict : uint8_t {
  Engine,    // the engine can decode it: `stream` is filled
  Cpu,       // a JPEG the engine cannot decode (progressive, 12-bit, arithmetic, other sampling, too large, tables it cannot hold)
  Invalid,   // not a JPEG this parser can follow (truncated, a segment that contradicts itself, no frame or no scan)
};

struct Gen8JpegComponent {
  uint8_t id = 0, h = 1, v = 1, tq = 0;
};

struct Gen8JpegStream {
  static constexpr uint32_t kMaxScans = 3;          // a sequential frame codes each of its (at most three) components in one scan

  uint32_t width = 0, height = 0;                  // pixels
  uint32_t component_count = 0;                    // 1 or 3
  Gen8JpegComponent components[3];
  Gen8JpegInputFormat format = Gen8JpegInputFormat::Yuv420;
  Gen8JpegPicture picture;                          // MFX_JPEG_PIC_STATE
  uint32_t luma_width = 0, luma_height = 0;         // the decoded luma plane: the picture state's blocks x 8
  Gen8JpegHuffman huffman[2];                       // table ID 0 (component 0), 1 (components 1 and 2)
  uint32_t huffman_count = 0;
  Gen8JpegQuant quant[3];                           // per component (type 0 Y, 1 Cb, 2 Cr)
  uint32_t quant_count = 0;
  Gen8JpegScan scans[kMaxScans];                    // offsets from the start of the file
  uint32_t scan_count = 0;
};

// Reads the markers of `data` (one JPEG file, from SOI up to EOI or the end). Fills `*out` for Engine; for Cpu and Invalid its contents
// are unspecified.
[[nodiscard]] Gen8JpegVerdict gen8_jpeg_parse(ConstByteView data, Gen8JpegStream* out);

// The surface the engine writes a stream's picture into: three Y-tiled planes on one pitch, each starting on a tile row (a grey picture
// has only the first).
struct Gen8JpegLayout {
  uint32_t pitch = 0;                    // bytes, a multiple of 128
  uint32_t luma_width = 0, luma_height = 0;
  uint32_t chroma_width = 0, chroma_height = 0;   // 0 for grey
  uint32_t cb_row = 0, cr_row = 0;       // rows from the Y plane
  uint64_t bytes = 0;
};
[[nodiscard]] bool gen8_jpeg_layout(const Gen8JpegStream& stream, Gen8JpegLayout* out);

// The decoded planes (Y-tiled per `layout`) into a full-range I420 picture of the stream's size (`out` allocated so): the luma as it
// is, the chroma averaged over each 2 x 2 pixel square of the picture from the plane's samples at their resolution (grey: 128).
// `scratch` holds four chroma rows (4 x layout.chroma_width bytes). False if a size does not fit.
[[nodiscard]] bool gen8_jpeg_planes_to_i420(ConstByteView tiled, const Gen8JpegLayout& layout, const Gen8JpegStream& stream, ByteView scratch,
                                            const VideoFrameBuffer& out);

class IntelGen8JpegDecoder final : public IVideoDecoder, private IGen8VideoSession {
 public:
  IntelGen8JpegDecoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared, const DecoderConfig& config);
  ~IntelGen8JpegDecoder();
  IntelGen8JpegDecoder(const IntelGen8JpegDecoder&) = delete;
  IntelGen8JpegDecoder& operator=(const IntelGen8JpegDecoder&) = delete;

  // Joins the device. False for a codec configuration (JPEG has none), an output format that does not exist, a device that is not
  // open, or no memory.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Mjpeg; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override {}   // nothing is held back
  void reset() override { pending_ = false; }
  VideoFormat output_format() const override { return out_.valid() ? out_.format() : VideoFormat{}; }
  VideoCodecStatistics statistics() const override;

  // For tests and the Properties window.
  uint64_t pictures_decoded() const { return decoded_; }      // by the engine
  uint64_t pictures_on_cpu() const { return on_cpu_; }        // files the engine cannot take
  uint64_t pictures_failed() const { return failed_; }        // handed to the engine, failed there, decoded by the CPU (not an error)
  uint64_t error_reports() const { return error_reports_; }
  uint32_t last_error_status() const { return last_error_status_; }
  Gen8Engine engine() const { return core_.engine(); }

 private:
  // IGen8VideoSession (engine lock held)
  void release_engine() override { surface_.release(); }

  [[nodiscard]] MemStatus decode_on_engine(IntelGen8Gt& gt, ConstByteView data, const Gen8JpegStream& stream);
  [[nodiscard]] bool decode_on_cpu(ConstByteView data);

  allocators::IAllocator& allocator_;
  SharedPointer<Gen8VideoShared> shared_;
  DecoderConfig config_;
  Gen8VideoEngineSession core_;
  JpegDecoder cpu_;
  VideoFrameBuffer i420_, out_;
  List<uint8_t> scratch_;
  Gen8GgttBuffer surface_;
  bool pending_ = false;
  int64_t pts_ = 0;
  uint64_t decoded_ = 0, on_cpu_ = 0, failed_ = 0, error_reports_ = 0;
  uint32_t last_error_status_ = 0;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen8
