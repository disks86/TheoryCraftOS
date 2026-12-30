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

// The video codec device of a Turing to Ada GPU (DriverArchitecture.md 4.5; docs/Hardware/Nvidia/TuringAndLater.md 13; status file
// item I6): the `IVideoCodecDevice` NvTuringInstance offers as video_codec() while GSP-RM runs and its NVDEC0 channel is up.
//
// Decoding: H.264 on NVDEC (NvTuringNvdecH264Decoder). The other codecs NVDEC runs (HEVC, VP9, AV1, VP8, MPEG-2, VC-1, MPEG-4) have
// their picture structures in the companion but no decode sequence in the document (13.3 gives H.264 only, the buffer sizes of HEVC and
// VP9 and nothing of how their pictures are set up), so create_decoder() refuses them and the system's software codecs serve them.
// Encoding: NVENC and NVJPG have no driver sequence in any open driver (13.4, 19): create_encoder() refuses every codec.
//
// The device does not own the engine: the instance keeps the NvTuringGspVideoEngine, which GSP-RM's start, stop, suspend and resume
// bring up and down (NvTuringGsp). Sessions made while the engine runs and used after it stopped answer Invalid. Sessions must be
// destroyed before the instance.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"

namespace hardware::nv_turing {

class NvTuringVideoCodec final : public IVideoCodecDevice {
 public:
  // `push_chip` is the channel class set the method groups are written for (the host's; 10.5).
  NvTuringVideoCodec(allocators::IAllocator& allocator, INvTuringVideoEngine& engine, const nv_memfifo::NvMemFifoChip& push_chip, PciAddress location,
                     uint64_t vram_bytes);
  ~NvTuringVideoCodec() = default;
  NvTuringVideoCodec(const NvTuringVideoCodec&) = delete;
  NvTuringVideoCodec& operator=(const NvTuringVideoCodec&) = delete;

  // IHardware.
  const char* name() const override { return "NVIDIA NVDEC (Turing and later, through GSP-RM)"; }
  bool initialize() override { return true; }
  void shutdown() override {}

  // What the engine serves now: H.264 decoding while the NVDEC channel runs, nothing otherwise.
  const VideoCodecInfo& info() const override;
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override { return "NVDEC0 through GSP-RM: H.264 decode"; }
  bool gpu_location(PciAddress* out) const override;
  uint64_t gpu_memory_bytes() const override { return vram_bytes_; }

 private:
  allocators::IAllocator& allocator_;
  INvTuringVideoEngine& engine_;
  nv_memfifo::NvMemFifoChip push_chip_;
  PciAddress location_;
  uint64_t vram_bytes_ = 0;
  mutable VideoCodecInfo info_;
};

}  // namespace hardware::nv_turing
