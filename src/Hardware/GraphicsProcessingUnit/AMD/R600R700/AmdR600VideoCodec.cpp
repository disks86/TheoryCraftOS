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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600VideoCodec.hpp"
#include "Utility/Move.hpp"

namespace hardware::amd_r600 {

AmdR600VideoCodec::AmdR600VideoCodec(allocators::IAllocator& allocator, AmdR600VideoEngine& engine, PciAddress location, uint64_t vram_bytes)
    : allocator_(allocator), engine_(engine), location_(location), vram_bytes_(vram_bytes) {
  info_.hardware_engine = true;
  info_.accelerated = true;
  info_.decode_codecs = kDecodeCodecs;
  info_.accelerated_decode_codecs = kDecodeCodecs;
  info_.encode_codecs = 0;
  info_.accelerated_encode_codecs = 0;
  info_.max_width = uvd_decode::kMaxWidth;
  info_.max_height = uvd_decode::kMaxHeight;
}

bool AmdR600VideoCodec::initialize() { return engine_.usable() && !__atomic_load_n(&shut_, __ATOMIC_ACQUIRE); }

UniquePointer<IVideoDecoder> AmdR600VideoCodec::create_decoder(const DecoderConfig& config) {
  if (config.width > uvd_decode::kMaxWidth || config.height > uvd_decode::kMaxHeight) [[unlikely]] return UniquePointer<IVideoDecoder>();
  if (__atomic_load_n(&shut_, __ATOMIC_ACQUIRE) || !engine_.usable()) [[unlikely]] return UniquePointer<IVideoDecoder>();
  if (config.codec == VideoCodec::H264) {
    UniquePointer<AmdR600H264Decoder> session = UniquePointer<AmdR600H264Decoder>::make(allocator_, allocator_, engine_, config);
    if (session && session->prepare()) return UniquePointer<IVideoDecoder>(util::move(session));
    return UniquePointer<IVideoDecoder>();
  }
  if (config.codec == VideoCodec::Vc1) {
    UniquePointer<AmdR600Vc1Decoder> session = UniquePointer<AmdR600Vc1Decoder>::make(allocator_, allocator_, engine_, config);
    if (session && session->prepare()) return UniquePointer<IVideoDecoder>(util::move(session));
    return UniquePointer<IVideoDecoder>();
  }
  return UniquePointer<IVideoDecoder>();
}

UniquePointer<IVideoEncoder> AmdR600VideoCodec::create_encoder(const EncoderConfig& config) {
  (void)config;
  return UniquePointer<IVideoEncoder>();
}

bool AmdR600VideoCodec::gpu_location(PciAddress* out) const {
  *out = location_;
  return true;
}

}  // namespace hardware::amd_r600
