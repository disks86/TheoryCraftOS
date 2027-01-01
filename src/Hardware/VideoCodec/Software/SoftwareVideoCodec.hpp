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

#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"

namespace hardware {

// The video codec that always exists: sessions that run on the CPU. It decodes and encodes
//   - Motion JPEG (every picture a baseline JPEG; see Jpeg.hpp), the format of many cameras and simple capture files,
//   - raw pictures (I420, NV12 or Bgra8888 frames one after the other), and
//   - H.264 / AVC: Baseline profile I and P pictures (see H264Encoder.hpp), and decodes
//   - H.264 / AVC of the progressive Baseline, Main and High profiles (see H264.hpp),
//   - H.265 / HEVC Main profile, 8-bit 4:2:0 (see H265.hpp),
//   - MPEG-2 video, Main and High profile 4:2:0 (see Mpeg2.hpp),
//   - VC-1 progressive Simple, Main and Advanced profile (see Vc1.hpp),
//   - MPEG-4 Part 2 Simple and Advanced Simple profile (DivX, Xvid) and H.263 version 1 and 2 (see Mpeg4.hpp),
//   - Theora (see Theora.hpp), the open video codec of Ogg,
//   - VP8 of all four versions (see Vp8.hpp),
//   - VP9 of all four profiles (see Vp9.hpp), and
//   - AV1 of all three profiles (see Av1.hpp),
// at any size up to VideoFormat::kMaxDimension. Codecs that need a real decode engine (H.265 encoding, and anything beyond 8-bit 4:2:0 HEVC) are not
// offered: the engines in GPUs and media chips are not driven by this OS yet, and they are the only way those
// are served. The vendor classes (NvidiaVideoEngine, AmdVcnVideoEngine, IntelMediaEngine) are this device plus the
// knowledge that such an engine is on the machine.
class SoftwareVideoCodec : public IVideoCodecDevice {
 public:
  explicit SoftwareVideoCodec(allocators::IAllocator& allocator, bool hardware_engine = false) : allocator_(allocator) {
    info_.hardware_engine = hardware_engine;
    info_.accelerated = false;
    info_.encode_codecs = codec_mask(VideoCodec::Raw) | codec_mask(VideoCodec::Mjpeg) | codec_mask(VideoCodec::H264);
    info_.decode_codecs = info_.encode_codecs | codec_mask(VideoCodec::Vp9) | codec_mask(VideoCodec::Av1) | codec_mask(VideoCodec::Vp8) | codec_mask(VideoCodec::Hevc) | codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::Vc1) |
                         codec_mask(VideoCodec::Mpeg4) | codec_mask(VideoCodec::H263) | codec_mask(VideoCodec::Theora);
    info_.max_width = info_.max_height = VideoFormat::kMaxDimension;
  }

  const char* name() const override { return "Software video codec"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  const VideoCodecInfo& info() const override { return info_; }
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;

 protected:
  VideoCodecInfo info_;  // vendor classes that really drive an engine update it

 private:
  allocators::IAllocator& allocator_;
};

}  // namespace hardware
