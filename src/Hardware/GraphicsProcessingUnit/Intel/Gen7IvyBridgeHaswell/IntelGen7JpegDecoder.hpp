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

// A Motion JPEG decoding session on the video (BSD) engine of Ivy Bridge, Bay Trail and Haswell (status file I2; Video companion
// sections 1 and 6). Every packet is one JPEG file and one picture.
//
// gen7_parse_jpeg() reads the file. A file the engine is given goes into the bitstream buffer as it is (64 zero bytes behind it); the
// batch of section 6 comes from build_jpeg_decode(): the one-macroblock AVC workaround picture first (step 2, on all three chips: the
// Haswell code carries it too), then the JPEG picture into a planar Y-tiled surface (gen7_jpeg_layout), the quantiser table of each
// component as QM type 0 to 2, the luma and chroma Huffman pairs, one MFD_JPEG_BSD_OBJECT for the scan with its MCU count and
// restart interval. The batch runs on the video ring and is waited for; the planes are read back and given out cropped to the
// picture, converted to the session's format: the chroma of each 2x2 luma pixels is the rounded mean of the chroma samples covering
// them (exact for 4:2:0, the vertical pair for 4:2:2, the pair under a 4:1:1 sample), edge pixels repeated; 4:0:0 has neutral
// chroma. JPEG samples are full range.
//
// A file the engine is not given (progressive, 4:4:4, several scans, 16-bit tables, ...; Gen7JpegRefusal) is decoded by the CPU
// decoder (JpegDecoder), and so is a picture whose batch failed (a hung engine, a suspended or stopped engine, no memory): each
// picture stands alone, so the CPU's picture is the same picture. Those are counted (cpu_pictures(), pictures_failed()); a file
// neither can decode is Invalid.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7JpegParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7VideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/Jpeg.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_gen7 {

class IntelGen7JpegDecoder final : public IVideoDecoder {
 public:
  static constexpr uint64_t kBitstreamPadding = 64;   // zeros behind the file (the engine reads ahead)

  IntelGen7JpegDecoder(const SharedPointer<IntelGen7VideoEngine>& engine, const DecoderConfig& config);
  ~IntelGen7JpegDecoder();
  IntelGen7JpegDecoder(const IntelGen7JpegDecoder&) = delete;
  IntelGen7JpegDecoder& operator=(const IntelGen7JpegDecoder&) = delete;

  // False when a codec configuration was given (Motion JPEG has none) or the engine is not usable.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Mjpeg; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override {}   // nothing is held back
  void reset() override { pending_ = false; }
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override { return stats_; }

  // For tests and the log.
  uint64_t pictures_decoded() const { return decoded_; }      // by the engine
  uint64_t pictures_failed() const { return failed_; }        // given to the engine, then decoded on the CPU
  uint64_t cpu_pictures() const { return cpu_; }              // decoded on the CPU (refused, or failed on the engine)
  Gen7VideoFailure last_failure() const { return last_failure_; }
  Gen7JpegParse last_parse() const { return last_parse_; }
  Gen7JpegRefusal last_refusal() const { return picture_.refusal; }

 private:
  [[nodiscard]] Gen7VideoFailure decode_on_engine(ConstByteView file);
  [[nodiscard]] Gen7VideoFailure prepare_workaround();
  [[nodiscard]] bool read_back(const Gen7JpegLayout& layout);
  [[nodiscard]] bool decode_on_cpu(ConstByteView file);
  void release_buffers();

  SharedPointer<IntelGen7VideoEngine> owner_;
  IntelGen7VideoEngine& engine_;
  DecoderConfig config_;
  bool prepared_ = false;
  Gen7JpegPicture picture_;
  Gen7VideoBuffer surface_, bitstream_, batch_;
  // The workaround picture's buffers (step 2), made at the first picture and kept.
  Gen7VideoBuffer wa_surface_, wa_slice_, wa_intra_, wa_bsd_mpc_, wa_mpr_;
  Gen7Nv12Layout wa_layout_;
  Gen7ContextHangState hang_;
  JpegDecoder cpu_decoder_;
  VideoFrameBuffer i420_, out_;
  bool pending_ = false;
  int64_t pts_ = 0;
  Gen7VideoFailure last_failure_ = Gen7VideoFailure::None;
  Gen7JpegParse last_parse_ = Gen7JpegParse::Ok;
  uint64_t decoded_ = 0, failed_ = 0, cpu_ = 0;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen7
