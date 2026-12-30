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

// An MPEG-2 decoding session on the video (BSD) engine of Ivy Bridge, Bay Trail and Haswell (status file I2; Video companion sections
// 1, 2 and 4). The CPU decoder (Mpeg2Decoder, src/Hardware/VideoCodec/Software) reads the sequence and picture headers, keeps the
// reference pictures and the display order; it hands each picture to this class through its offload interface, which builds the
// picture's batch with build_mpeg2_decode() (IntelGen7Mfx), runs it on the engine and reads the decoded field or frame back into the
// CPU decoder's picture (whose pool slot is also the engine surface the later pictures predict from).
//
// The engine takes 4:2:0 MPEG-2 (not MPEG-1) up to 4096 x 4096 whose macroblock rows and columns fit the slice object's position and
// count fields (7 bits on Ivy Bridge and Bay Trail, 8 on Haswell): a sequence outside that is decoded on the CPU, whole sequences at a
// time. A picture whose batch fails (or whose reference the engine never decoded) is left grey and counted (statistics().errors).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7VideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_gen7 {

class IntelGen7Mpeg2Decoder final : public IVideoDecoder, private mpeg2::IOffload {
 public:
  static constexpr uint64_t kBitstreamPadding = 64;   // zeros behind the last slice (the engine reads ahead)

  // `engine` is shared with the device and the other sessions (a session may outlive the device: the engine is then not usable).
  IntelGen7Mpeg2Decoder(const SharedPointer<IntelGen7VideoEngine>& engine, const DecoderConfig& config);
  ~IntelGen7Mpeg2Decoder();
  IntelGen7Mpeg2Decoder(const IntelGen7Mpeg2Decoder&) = delete;
  IntelGen7Mpeg2Decoder& operator=(const IntelGen7Mpeg2Decoder&) = delete;

  // False when a codec configuration was given (MPEG-2 has none: the sequence header is in the stream) or the engine is not usable.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Mpeg2; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  // For tests and the log.
  uint64_t pictures_decoded() const { return decoded_; }
  uint64_t pictures_failed() const { return failed_; }
  Gen7VideoFailure last_failure() const { return last_failure_; }
  // Largest picture in macroblocks per side the engine takes on this chip.
  uint32_t max_mbs() const;

 private:
  // mpeg2::IOffload
  bool accepts(const mpeg2::SequenceHeader& seq) override;
  bool decode_picture(const mpeg2::OffloadPicture& picture) override;

  [[nodiscard]] bool open_stream(uint32_t width_mbs, uint32_t height_mbs);
  void release_buffers();
  [[nodiscard]] bool failed(Gen7VideoFailure failure, int slot);

  SharedPointer<IntelGen7VideoEngine> owner_;
  IntelGen7VideoEngine& engine_;
  DecoderConfig config_;
  Mpeg2Decoder cpu_;
  bool prepared_ = false;
  uint32_t width_mbs_ = 0, height_mbs_ = 0;
  Gen7Nv12Layout layout_;
  Gen7VideoBuffer surfaces_[mpeg2::kPoolSize];
  bool engine_picture_[mpeg2::kPoolSize] = {};   // the surface holds what the engine decoded for the slot's picture
  Gen7VideoBuffer bsd_mpc_, bitstream_, batch_;
  List<Mpeg2Slice> slices_;
  Gen7ContextHangState hang_;
  Gen7VideoFailure last_failure_ = Gen7VideoFailure::None;
  uint64_t decoded_ = 0, failed_ = 0;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen7
