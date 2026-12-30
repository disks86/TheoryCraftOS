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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7VideoDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7AvcDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7AvcEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7JpegDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mpeg2Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Vc1Decoder.hpp"

namespace hardware::intel_gen7 {

IntelGen7VideoDevice::IntelGen7VideoDevice(allocators::IAllocator& allocator, IntelGen7Device& device, bool swizzle)
    : allocator_(allocator), device_(device), swizzle_(swizzle) {}

const char* IntelGen7VideoDevice::name() const {
  const Gen7Variant& v = device_.variant();
  return v.hsw() ? "Intel Haswell video engine" : v.byt() ? "Intel Bay Trail video engine" : "Intel Ivy Bridge video engine";
}

const char* IntelGen7VideoDevice::engine_summary() const {
  return ready() ? "Gen7 MFX on the BSD ring: MPEG-2, H.264, VC-1 and Motion JPEG decode; H.264 encode with VME on the render ring" : "Gen7 MFX: not running";
}

bool IntelGen7VideoDevice::initialize() {
  failure_ = Gen7VideoFailure::None;
  if (ready()) return true;
  info_ = VideoCodecInfo{};
  engine_ = SharedPointer<IntelGen7VideoEngine>::make(allocator_, allocator_, device_, swizzle_);
  if (!engine_) [[unlikely]] {
    failure_ = Gen7VideoFailure::OutOfMemory;
    return false;
  }
  if (!engine_->initialize()) [[unlikely]] {
    failure_ = engine_->failure();
    engine_ = SharedPointer<IntelGen7VideoEngine>();
    return false;
  }
  info_.hardware_engine = true;
  info_.accelerated = true;
  info_.decode_codecs =
      codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Vc1) | codec_mask(VideoCodec::Mjpeg);
  info_.accelerated_decode_codecs = info_.decode_codecs;
  info_.encode_codecs = codec_mask(VideoCodec::H264);
  info_.accelerated_encode_codecs = info_.encode_codecs;
  info_.max_width = mfx::kMaxDimension;
  info_.max_height = mfx::kMaxDimension;
  return true;
}

void IntelGen7VideoDevice::shutdown() {
  if (engine_) engine_->shutdown();   // sessions still open keep the engine object, not its space
  engine_ = SharedPointer<IntelGen7VideoEngine>();
  info_ = VideoCodecInfo{};
}

void IntelGen7VideoDevice::suspend() {
  if (engine_) engine_->suspend();
}

void IntelGen7VideoDevice::resume() {
  if (engine_) engine_->resume();
}

UniquePointer<IVideoDecoder> IntelGen7VideoDevice::create_decoder(const DecoderConfig& config) {
  if (!ready() || !can_decode(config.codec)) return UniquePointer<IVideoDecoder>();
  if ((config.width != 0 && config.width > info_.max_width) || (config.height != 0 && config.height > info_.max_height)) [[unlikely]]
    return UniquePointer<IVideoDecoder>();
  if (config.codec == VideoCodec::Mpeg2) {
    UniquePointer<IntelGen7Mpeg2Decoder> session = UniquePointer<IntelGen7Mpeg2Decoder>::make(allocator_, engine_, config);
    if (session && session->prepare()) return UniquePointer<IVideoDecoder>(util::move(session));
  }
  if (config.codec == VideoCodec::H264) {
    UniquePointer<IntelGen7AvcDecoder> session = UniquePointer<IntelGen7AvcDecoder>::make(allocator_, engine_, config);
    if (session && session->prepare()) return UniquePointer<IVideoDecoder>(util::move(session));
  }
  if (config.codec == VideoCodec::Vc1) {
    UniquePointer<IntelGen7Vc1Decoder> session = UniquePointer<IntelGen7Vc1Decoder>::make(allocator_, engine_, config);
    if (session && session->prepare()) return UniquePointer<IVideoDecoder>(util::move(session));
  }
  if (config.codec == VideoCodec::Mjpeg) {
    UniquePointer<IntelGen7JpegDecoder> session = UniquePointer<IntelGen7JpegDecoder>::make(allocator_, engine_, config);
    if (session && session->prepare()) return UniquePointer<IVideoDecoder>(util::move(session));
  }
  return UniquePointer<IVideoDecoder>();
}

// H.264 on the session of status file I3 (VME on the render engine, PAK on the video engine); other codecs and configurations the
// session refuses give an empty pointer (the system's software encoder serves them).
UniquePointer<IVideoEncoder> IntelGen7VideoDevice::create_encoder(const EncoderConfig& config) {
  if (!ready() || config.codec != VideoCodec::H264) return UniquePointer<IVideoEncoder>();
  UniquePointer<IntelGen7AvcEncoder> session = UniquePointer<IntelGen7AvcEncoder>::make(allocator_, allocator_, engine_, config);
  if (session && session->prepare()) return UniquePointer<IVideoEncoder>(util::move(session));
  return UniquePointer<IVideoEncoder>();
}

}  // namespace hardware::intel_gen7
