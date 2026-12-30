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

// The Tegra video engines behind IVideoCodecDevice (docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.4): NVDEC decoding sessions of host1x.
//
// MPEG-1 and MPEG-2 (NvTegraMpeg2Decoder): the CPU decoder (Mpeg2Decoder) reads every header, keeps the picture order and the output queue, and hands
// each picture through its offload interface; this class gives it to NVDEC as nvdec_mpeg2_pic_s with the slices behind it (each with its start code,
// then the termination sequence), the 32-bit slice offsets, and the surfaces: SET_PICTURE_LUMA/CHROMA_OFFSET0 the picture's own, 1 the forward
// reference (or, without one, the backward reference or the picture itself), 2 the backward reference (or the picture itself), as the Tegra
// programs do. The engine writes pitch linear NV12 into the picture's surface, which the CPU reads back into the CPU decoder's frame (a field picture:
// only its field's lines), so the pictures come out cropped and converted like any other. Every picture slot of the CPU decoder has its own surface,
// which is what the engine predicts from. A reference whose surface does not hold its picture (it was decoded on the CPU) is replaced as above and
// counted. A sequence the engine is not given (beyond 4096 x 4096 or not 4:2:0) is decoded on the CPU.
//
// VP9: NvTegraVp9Decoder (NvTegraVp9.hpp). VC-1: NvTegraVc1Decoder (NvTegraVc1.hpp). HEVC: NvTegraHevcDecoder (NvTegraHevc.hpp). The other codecs
// of the method tables (H.264, VP8, MPEG-4) and AV1 are not offered: create_decoder() refuses them (status file E10). Encoding goes to the NVENC
// device set with set_encoder() (NvTegraNvenc.hpp).
//
// Concurrency: a decoder is used by one thread at a time; several decoders may run on several threads (the link serializes the engine). The device
// may be shut down while decoders live: they then refuse every packet (Invalid) and give nothing back.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::nv_tegra {

struct NvTegraVideoStatistics {
  uint64_t pictures = 0;            // decoded by the engine
  uint64_t failed = 0;              // jobs that did not run or finish (the picture is left grey)
  uint64_t damaged = 0;             // finished with an error in the status (concealed by the engine, still given out)
  uint64_t missing_references = 0;  // a reference replaced because its surface did not hold it
  uint64_t cpu_sequences = 0;       // sequences decoded on the CPU
};

class NvTegraMpeg2Decoder final : public IVideoDecoder, private mpeg2::IOffload {
 public:
  NvTegraMpeg2Decoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, const DecoderConfig& config);
  ~NvTegraMpeg2Decoder() = default;
  NvTegraMpeg2Decoder(const NvTegraMpeg2Decoder&) = delete;
  NvTegraMpeg2Decoder& operator=(const NvTegraMpeg2Decoder&) = delete;

  // The session's hardware. False (and the decoder must not be used) when the configuration is not MPEG-1/2 or the engine, a channel, a syncpoint or
  // memory is not to be had; error() says which.
  [[nodiscard]] bool prepare();
  NvTegraNvdecSession::Error error() const { return error_; }

  VideoCodec codec() const override { return VideoCodec::Mpeg2; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  const NvTegraVideoStatistics& engine_statistics() const { return engine_stats_; }
  const NvTegraNvdecStatus& last_status() const { return last_status_; }
  const NvTegraNvdecSession& session() const { return session_; }

 private:
  // mpeg2::IOffload
  bool accepts(const mpeg2::SequenceHeader& seq) override;
  bool decode_picture(const mpeg2::OffloadPicture& picture) override;

  // (inside the session's Use)
  [[nodiscard]] bool gather_slices(const mpeg2::OffloadPicture& picture, uint32_t* stream_bytes);
  NvTegraBuffer* reference(int slot, NvTegraBuffer* fallback);
  void read_back(const mpeg2::OffloadPicture& picture, const NvTegraBuffer& surface);
  void forget_surfaces();

  DecoderConfig config_;
  Mpeg2Decoder cpu_;
  NvTegraNvdecSession session_;
  NvTegraNvdecSession::Error error_ = NvTegraNvdecSession::Error::Closed;
  bool prepared_ = false;
  bool holds_[NvTegraNvdecSession::kMaxSlots] = {};   // the slot's surface holds the slot's picture (the engine decoded it)
  uint32_t picture_index_ = 0;
  NvTegraNvdecStatus last_status_;
  NvTegraVideoStatistics engine_stats_;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};
static_assert(mpeg2::kPoolSize <= static_cast<int>(NvTegraNvdecSession::kMaxSlots));

// One NVDEC engine as a video codec device.
class NvTegraVideoDevice final : public IVideoCodecDevice {
 public:
  NvTegraVideoDevice() = default;
  ~NvTegraVideoDevice() { shutdown(); }
  NvTegraVideoDevice(const NvTegraVideoDevice&) = delete;
  NvTegraVideoDevice& operator=(const NvTegraVideoDevice&) = delete;

  // False (nothing kept) when the configuration lacks host1x, the allocator or an NVDEC class, or memory ran out.
  [[nodiscard]] bool start(const NvTegraNvdecLink::Config& config);
  bool running() const { return link_ && link_->alive(); }
  uint32_t sessions() const { return link_ ? link_->sessions() : 0; }

  // IHardware
  const char* name() const override { return "nv-tegra-nvdec"; }
  bool initialize() override { return running(); }
  void shutdown() override;

  // IVideoCodecDevice
  const VideoCodecInfo& info() const override { return info_; }
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override { return summary_.c_str(); }

  // Why the last create_decoder() or create_encoder() returned nothing ("" when it did not fail).
  const char* last_error() const { return last_error_; }

  // The device create_encoder() hands encoding sessions to (the instance's NVENC device, NvTegraNvenc.hpp), or null for none; info() lists its
  // encode codecs. It must stay alive until it is replaced here or this device is shut down.
  void set_encoder(IVideoCodecDevice* encoder);

 private:
  // A decoder made for create_decoder(): its session opened, or nothing (last_error_ says why).
  template <typename Decoder>
  UniquePointer<IVideoDecoder> made(UniquePointer<Decoder> decoder);

  SharedPointer<NvTegraNvdecLink> link_;
  allocators::IAllocator* allocator_ = nullptr;
  IVideoCodecDevice* encoder_ = nullptr;
  VideoCodecInfo info_;
  FixedString<96> summary_;
  const char* last_error_ = "";
};

}  // namespace hardware::nv_tegra
