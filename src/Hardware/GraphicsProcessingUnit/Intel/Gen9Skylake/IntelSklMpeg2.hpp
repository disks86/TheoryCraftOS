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

// MPEG-2 decoding on a Gen9 VDBox (docs/Hardware/Intel/Gen9Skylake.md 13; the Media companion 2.2 and 5; the MFX commands of the
// Commands companion through the existing builders of VideoCodec/Intel/IntelMfxCommands).
//
// The CPU decoder (Mpeg2Decoder) reads the sequence and picture headers, orders the pictures and keeps the output queue; through its
// offload interface it hands this class each picture's headers and slices. A picture is one job: MI_FLUSH_DW (video bit),
// MFX_PIPE_MODE_SELECT (MPEG-2, VLD, decode, pre-deblocking output), MFX_SURFACE_STATE, MFX_PIPE_BUF_ADDR_STATE (the picture, its
// references), MFX_BSP_BUF_BASE_ADDR_STATE (the BSD/MPC row store), MFX_MPEG2_PIC_STATE, MFX_QM_STATE intra and non-intra,
// MFX_IND_OBJ_BASE_ADDR_STATE (the bitstream), one MFD_MPEG2_BSD_OBJECT per slice; then the session's closing flush and status stores.
// The engine decodes into a Y-tiled NV12 surface of its own per picture of the CPU decoder's pool (also what it predicts from), which is
// read back into the CPU decoder's picture; for a field picture only its field's lines.
//
// A sequence the engine cannot take (not 4:2:0, beyond kMaxWidthMbs x kMaxHeightMbs) is decoded on the CPU, whole sequences at a time; so
// is one that starts while the device is not open. A picture that fails on the engine (refused, timed out, lost to a reset, memory) is
// left grey, here and in the engine's surface, and counted; nothing falls back to the CPU in the middle of a stream (the CPU decoder
// would not have the reference pictures). MFX_ERROR_FLAG set after a picture is counted as an error; the picture (concealed by the
// engine) is kept.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelMfxCommands.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_skl {

class IntelSklMpeg2Decoder final : public IVideoDecoder, private mpeg2::IOffload, private ISklVideoSessionOwner {
 public:
  static constexpr uint32_t kMaxSlices = 1024;
  static constexpr uint32_t kSurfaces = mpeg2::kPoolSize;

  IntelSklMpeg2Decoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared, const DecoderConfig& config);
  ~IntelSklMpeg2Decoder();
  IntelSklMpeg2Decoder(const IntelSklMpeg2Decoder&) = delete;
  IntelSklMpeg2Decoder& operator=(const IntelSklMpeg2Decoder&) = delete;

  // Registers with the device. False when it is not open, memory runs out, or a codec configuration was given (MPEG-2 has none).
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Mpeg2; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override { cpu_.reset(); }
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  uint64_t pictures_decoded() const { return decoded_; }   // on the engine
  uint64_t pictures_failed() const { return failed_; }
  uint64_t pictures_flagged() const { return flagged_; }   // MFX_ERROR_FLAG was set
  const SklDecodeStatus& last_status() const { return last_status_; }
  Engine engine() const { return session_.engine(); }
  const SklVideoSession& session() const { return session_; }

 private:
  struct Surface {
    IntelSklClientBuffer buffer;
  };

  // mpeg2::IOffload
  bool accepts(const mpeg2::SequenceHeader& seq) override;
  bool decode_picture(const mpeg2::OffloadPicture& picture) override;
  // ISklVideoSessionOwner
  void release_engine() override;

  // With the lease held.
  [[nodiscard]] bool engine_picture(IntelSklGt& gt, const mpeg2::OffloadPicture& picture);
  [[nodiscard]] bool open_surfaces(uint32_t width, uint32_t height);
  [[nodiscard]] bool surface(IntelSklGt& gt, int slot, uint64_t* address);
  void grey(int slot);
  [[nodiscard]] bool build_slices(const mpeg2::OffloadPicture& picture, uint64_t* count);
  [[nodiscard]] bool read_back(int slot, const mpeg2::OffloadPicture& picture);

  allocators::IAllocator& allocator_;
  SharedPointer<SklVideoShared> shared_;
  DecoderConfig config_;
  SklVideoSession session_;
  Mpeg2Decoder cpu_;
  bool prepared_ = false;
  bool engine_stream_ = false;      // the current sequence runs on the engine
  uint32_t width_ = 0, height_ = 0;
  intel_mfx::Nv12TiledLayout layout_;
  Surface surfaces_[kSurfaces];
  IntelSklClientBuffer bsd_mpc_;
  List<intel_mfx::Mpeg2SliceJob> jobs_;
  uint64_t decoded_ = 0, failed_ = 0, flagged_ = 0;
  SklDecodeStatus last_status_;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_skl
