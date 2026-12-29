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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6EncodeSession.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Vc1Decode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoDecode.hpp"
#include "Utility/Move.hpp"

namespace hardware::intel_gen6 {

namespace {
constexpr uint32_t kMaxPixels = mfx::kMaxWidthMbs * 16u;   // 2048 (section 1)
}  // namespace

IntelGen6VideoCodec::IntelGen6VideoCodec(allocators::IAllocator& allocator, IIntelGen6VideoEngine& engine, PciAddress location, const char* name)
    : allocator_(allocator), engine_(engine), location_(location), name_(name) {
  info_.hardware_engine = true;
  info_.accelerated = true;
  info_.decode_codecs = kDecodeCodecs;
  info_.accelerated_decode_codecs = kDecodeCodecs;
  info_.encode_codecs = kEncodeCodecs;
  info_.accelerated_encode_codecs = kEncodeCodecs;
  info_.max_width = kMaxPixels;
  info_.max_height = kMaxPixels;
}

UniquePointer<IVideoDecoder> IntelGen6VideoCodec::create_decoder(const DecoderConfig& config) {
  if (config.width > kMaxPixels || config.height > kMaxPixels || !engine_.usable()) [[unlikely]] return UniquePointer<IVideoDecoder>();
  if (config.codec == VideoCodec::H264) {
    UniquePointer<IntelGen6AvcDecoder> session = UniquePointer<IntelGen6AvcDecoder>::make(allocator_, allocator_, engine_, config);
    if (session && session->prepare()) return UniquePointer<IVideoDecoder>(util::move(session));
    return UniquePointer<IVideoDecoder>();
  }
  if (config.codec == VideoCodec::Mpeg2) {
    UniquePointer<IntelGen6Mpeg2Decoder> session = UniquePointer<IntelGen6Mpeg2Decoder>::make(allocator_, allocator_, engine_, config);
    if (session && session->prepare()) return UniquePointer<IVideoDecoder>(util::move(session));
    return UniquePointer<IVideoDecoder>();
  }
  if (config.codec == VideoCodec::Vc1) {
    UniquePointer<IntelGen6Vc1Decoder> session = UniquePointer<IntelGen6Vc1Decoder>::make(allocator_, allocator_, engine_, config);
    if (session && session->prepare()) return UniquePointer<IVideoDecoder>(util::move(session));
    return UniquePointer<IVideoDecoder>();
  }
  return UniquePointer<IVideoDecoder>();
}

UniquePointer<IVideoEncoder> IntelGen6VideoCodec::create_encoder(const EncoderConfig& config) {
  return create_avc_encoder(config, avc_encoder_options(config));
}

UniquePointer<IVideoEncoder> IntelGen6VideoCodec::create_avc_encoder(const EncoderConfig& config, const Gen6AvcEncoderOptions& options) {
  if (config.codec != VideoCodec::H264 || !engine_.usable()) [[unlikely]] return UniquePointer<IVideoEncoder>();
  UniquePointer<IntelGen6AvcEncoder> session = UniquePointer<IntelGen6AvcEncoder>::make(allocator_, allocator_, engine_, config, options);
  if (session && session->prepare()) return UniquePointer<IVideoEncoder>(util::move(session));
  return UniquePointer<IVideoEncoder>();
}

bool IntelGen6VideoCodec::gpu_location(PciAddress* out) const {
  *out = location_;
  return true;
}

}  // namespace hardware::intel_gen6
