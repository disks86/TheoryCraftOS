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

// The UVD of an R600/R700 as a hardware::IVideoCodecDevice (docs/Hardware/AMD/R600R700.md 13.2; contract
// docs/Hardware/DriverArchitecture.md 4.5): H.264 (AmdR600H264Decoder) and VC-1 (AmdR600Vc1Decoder) decoding sessions on the engine,
// pictures up to 2048 x 1152, any output format (converted from the engine's NV12). No encoder: these chips have no VCE (13.2). Offered
// by the driver instance's video_codec() once the sequence driver runs and UVD started (13.2 "Availability": the UVD ring works).
//
// Order: the instance stops making sessions (shutdown()) and closes every session made here before it suspends, recovers or stops UVD;
// afterwards it calls AmdR600VideoEngine::release_quarantine().
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600VideoDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600VideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"

namespace hardware::amd_r600 {

class AmdR600VideoCodec final : public IVideoCodecDevice {
 public:
  static constexpr uint32_t kDecodeCodecs = codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Vc1);

  AmdR600VideoCodec(allocators::IAllocator& allocator, AmdR600VideoEngine& engine, PciAddress location, uint64_t vram_bytes);
  AmdR600VideoCodec(const AmdR600VideoCodec&) = delete;
  AmdR600VideoCodec& operator=(const AmdR600VideoCodec&) = delete;

  // IHardware.
  const char* name() const override { return "AMD R600/R700 UVD"; }
  bool initialize() override;
  // No new session after this (the open ones keep running until they are closed).
  void shutdown() override { __atomic_store_n(&shut_, true, __ATOMIC_RELEASE); }

  // IVideoCodecDevice.
  const VideoCodecInfo& info() const override { return info_; }
  // An H.264 or VC-1 session for a size up to 2048 x 1152 (0 = the stream says); empty for another codec, a larger size, an engine
  // that does not run, an avcC record whose sequence the engine does not take, a VC-1 sequence header the CPU decoder does not take,
  // or no memory.
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  // These chips have no encoder (13.2): always empty.
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override { return "R600/R700 UVD: H.264 and VC-1 decode, up to 2048x1152"; }
  bool gpu_location(PciAddress* out) const override;
  uint64_t gpu_memory_bytes() const override { return vram_bytes_; }

 private:
  allocators::IAllocator& allocator_;
  AmdR600VideoEngine& engine_;
  PciAddress location_;
  uint64_t vram_bytes_;
  VideoCodecInfo info_;
  bool shut_ = false;   // atomic
};

}  // namespace hardware::amd_r600
