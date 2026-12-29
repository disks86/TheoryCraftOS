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

// The video engine of a Sandy Bridge graphics function as a hardware::IVideoCodecDevice (docs/Hardware/Intel/Gen6SandyBridge.Video.md
// section 1; contract section 4.5): decoding sessions for H.264, MPEG-2 (IntelGen6VideoDecode.hpp) and VC-1 (IntelGen6Vc1Decode.hpp) and
// the H.264 encoding session (IntelGen6EncodeSession.hpp, intra pictures) on the MFX engine, pictures up to 2048 x 2048. Offered by
// IntelGen6Instance::video_codec() once the GT and the request path run.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6EncodeSession.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"

namespace hardware::intel_gen6 {

class IntelGen6VideoCodec final : public IVideoCodecDevice {
 public:
  IntelGen6VideoCodec(allocators::IAllocator& allocator, IIntelGen6VideoEngine& engine, PciAddress location,
                      const char* name = "Intel Sandy Bridge video engine");
  IntelGen6VideoCodec(const IntelGen6VideoCodec&) = delete;
  IntelGen6VideoCodec& operator=(const IntelGen6VideoCodec&) = delete;

  // IHardware.
  const char* name() const override { return name_; }
  bool initialize() override { return engine_.usable(); }
  void shutdown() override {}

  // IVideoCodecDevice.
  const VideoCodecInfo& info() const override { return info_; }
  // An H.264, MPEG-2 or VC-1 session for any size up to 2048 x 2048 (0 = the stream says) and any output format; empty for another
  // codec, a larger size, an engine that cannot take work, a bad avcC record (H.264), a configuration record (MPEG-2), a sequence
  // header the CPU decoder does not take (VC-1) or no memory. (A VC-1 or MPEG-2 sequence the engine does not take is decoded by the
  // CPU decoder inside the session.)
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  // An H.264 encoding session (avc_encoder_options(): CQP from the quality, one slice per picture); empty for another codec, a size or
  // frame rate the session does not take, an engine that cannot take work or no memory.
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  // The same with the session's own options (rate control, slices, entropy coding, deblocking).
  UniquePointer<IVideoEncoder> create_avc_encoder(const EncoderConfig& config, const Gen6AvcEncoderOptions& options);
  const char* engine_summary() const override {
    return "Sandy Bridge MFX: H.264, MPEG-2 and VC-1 decode (VLD), H.264 intra encode (PAK), up to 2048x2048";
  }
  bool gpu_location(PciAddress* out) const override;

  static constexpr uint32_t kDecodeCodecs = codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::Vc1);
  static constexpr uint32_t kEncodeCodecs = codec_mask(VideoCodec::H264);

 private:
  allocators::IAllocator& allocator_;
  IIntelGen6VideoEngine& engine_;
  PciAddress location_;
  const char* name_;
  VideoCodecInfo info_;
};

}  // namespace hardware::intel_gen6
