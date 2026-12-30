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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringNvdecH264.hpp"

namespace hardware::nv_turing {

NvTuringVideoCodec::NvTuringVideoCodec(allocators::IAllocator& allocator, INvTuringVideoEngine& engine, const nv_memfifo::NvMemFifoChip& push_chip,
                                       PciAddress location, uint64_t vram_bytes)
    : allocator_(allocator), engine_(engine), push_chip_(push_chip), location_(location), vram_bytes_(vram_bytes) {}

const VideoCodecInfo& NvTuringVideoCodec::info() const {
  const bool up = engine_.video_class() != 0;
  info_ = VideoCodecInfo{};
  info_.hardware_engine = true;
  info_.accelerated = up;
  info_.decode_codecs = up ? codec_mask(VideoCodec::H264) : 0;
  info_.accelerated_decode_codecs = info_.decode_codecs;
  info_.max_width = up ? kNvTuringNvdecMaxDimension : 0;
  info_.max_height = up ? kNvTuringNvdecMaxDimension : 0;
  return info_;
}

UniquePointer<IVideoDecoder> NvTuringVideoCodec::create_decoder(const DecoderConfig& config) {
  if (config.codec != VideoCodec::H264) return {};
  UniquePointer<NvTuringNvdecH264Decoder> decoder = UniquePointer<NvTuringNvdecH264Decoder>::make(allocator_, allocator_, engine_, push_chip_, config);
  if (!decoder || !decoder->prepare()) [[unlikely]] return {};
  return UniquePointer<IVideoDecoder>(static_cast<UniquePointer<NvTuringNvdecH264Decoder>&&>(decoder));
}

// 13.4 and 19: no open driver shows the order of the NVENC or NVJPG methods or the encode buffer sizes, so no encode session is
// offered (the system's software encoders serve them).
UniquePointer<IVideoEncoder> NvTuringVideoCodec::create_encoder(const EncoderConfig& config) {
  (void)config;
  return {};
}

bool NvTuringVideoCodec::gpu_location(PciAddress* out) const {
  if (out == nullptr) [[unlikely]] return false;
  *out = location_;
  return true;
}

}  // namespace hardware::nv_turing
