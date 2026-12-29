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

// MPEG-2 decode on a Gen8 video engine (docs/Hardware/Intel/Gen8Broadwell.md 13.1, 13.3, 13.5).
//
// The CPU decoder (Mpeg2Decoder) reads the sequence, group and picture headers, keeps the reference pictures in its pool, orders the
// output and hands each picture to this class through its offload interface (headers, slices, the pool slots of the picture and of
// its references). For each picture this class
//   1. keeps one Y-tiled NV12 surface in the GGTT per pool slot of the CPU decoder (13.1 rule 4), so the engine predicts from the
//      surfaces it decoded itself, and the BSD row store of 13.1's table;
//   2. copies the slices (with their start codes) one after another into the bitstream buffer and describes each with its macroblock
//      byte and bit offset, its first macroblock and its macroblock count up to the next slice (the picture end for the last);
//   3. builds the picture with gen8_mfx_mpeg2_picture (13.1's order, 13.3's commands; the quantiser matrices in raster order),
//      ends it with the decode status set of 13.5 and runs it on the session's VCS context (Gen8VideoEngineSession::run);
//   4. reads the decoded surface back into the CPU decoder's frame (a field picture: its own field's lines), from where it is cropped,
//      converted and output like any other picture.
// A picture the engine cannot take (MPEG-1, not 4:2:0, wider than 255 or taller than 256 macroblocks) makes the CPU decode the whole
// sequence; a picture that fails on the engine (memory, a reference never decoded here, a refused command, a hang) is left grey, and an
// engine error report (MFD_ERROR_STATUS not 0) is counted in statistics().errors while the picture (concealed by the engine) is kept.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Mfx.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelMfxCommands.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::intel_gen8 {

class IntelGen8Mpeg2Decoder final : public IVideoDecoder, private mpeg2::IOffload, private IGen8VideoSession {
 public:
  IntelGen8Mpeg2Decoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared, const DecoderConfig& config);
  ~IntelGen8Mpeg2Decoder();
  IntelGen8Mpeg2Decoder(const IntelGen8Mpeg2Decoder&) = delete;
  IntelGen8Mpeg2Decoder& operator=(const IntelGen8Mpeg2Decoder&) = delete;

  // Joins the device (an engine is picked). False for a codec configuration (MPEG-2 has none: its headers are in the stream), an
  // output format that does not exist, a device that is not open, or no memory.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Mpeg2; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override { cpu_.reset(); }
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  // For tests and the Properties window.
  uint64_t pictures_decoded() const { return decoded_; }        // by the engine
  uint64_t pictures_failed() const { return failed_; }          // handed to the engine and left grey
  uint64_t error_reports() const { return error_reports_; }     // decoded with MFD_ERROR_STATUS not 0
  uint32_t last_error_status() const { return last_error_status_; }
  Gen8Engine engine() const { return core_.engine(); }
  // The CPU decoder, for a test that watches the pictures it decodes itself.
  Mpeg2Decoder& cpu_decoder() { return cpu_; }

 private:
  // mpeg2::IOffload
  bool accepts(const mpeg2::SequenceHeader& seq) override;
  bool decode_picture(const mpeg2::OffloadPicture& picture) override;
  // IGen8VideoSession (engine lock held)
  void release_engine() override;

  [[nodiscard]] MemStatus decode_locked(IntelGen8Gt& gt, const mpeg2::OffloadPicture& picture);
  [[nodiscard]] MemStatus open_surfaces(IntelGen8Gt& gt, uint32_t mb_width, uint32_t mb_height);
  [[nodiscard]] MemStatus build_slices(const mpeg2::OffloadPicture& picture);
  void release_surfaces();

  allocators::IAllocator& allocator_;
  SharedPointer<Gen8VideoShared> shared_;
  DecoderConfig config_;
  Gen8VideoEngineSession core_;
  Mpeg2Decoder cpu_;
  VideoFrameBuffer out_;
  List<Gen8Mpeg2Slice> slices_;
  Gen8GgttBuffer surfaces_[mpeg2::kPoolSize];
  bool surface_decoded_[mpeg2::kPoolSize] = {};   // the slot holds a picture this engine decoded at the current size
  Gen8GgttBuffer row_store_;
  intel_mfx::Nv12TiledLayout layout_;
  uint32_t mb_width_ = 0, mb_height_ = 0;
  uint64_t decoded_ = 0, failed_ = 0, error_reports_ = 0;
  uint32_t last_error_status_ = 0;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen8
