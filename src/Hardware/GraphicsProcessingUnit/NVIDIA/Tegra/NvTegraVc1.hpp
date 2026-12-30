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

// VC-1 decoding on NVDEC (docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.4, the C5B0 method table, nvdec_vc1_pic_s and the vc1_* enumerations of 5).
//
// The CPU decoder (Vc1Decoder) reads the sequence, entry point and picture headers, keeps the anchors and the output order, and hands every
// progressive picture through its offload interface. This class gives it to the engine:
//
//   - nvdec_vc1_pic_s: the sequence layer (profile, the coding tool flags, the quantizer mode, the B frame count), the picture layer as SMPTE 421M
//     codes it (PTYPE, PQINDEX, HALFQP, PQUANTIZER, the DQUANT syntax, MVMODE/MVMODE2 in the engine's numbering, LUMSCALE/LUMSHIFT, the VLC table
//     selectors TRANSACFRM, TRANSACFRM2, TRANSDCTAB, MVTAB, CBPTAB, TTMBF/TTFRM, CONDOVER, BFRACTION), the sizes and the surface pitches;
//   - the picture's units in SET_IN_BUF_BASE_OFFSET as they are in the stream (an Advanced profile frame unit with its start code, its slice units
//     behind it, then the end-of-sequence code; a Simple or Main profile frame as it is stored), and one 32-bit offset per unit and one for the end
//     in SET_SLICE_OFFSETS_BUF_OFFSET (the engine reads the bit planes and the macroblocks itself);
//   - the history and scratch buffers (SET_HISTORY_OFFSET with HistBufferSize, SET_PIC_SCRATCH_BUF_OFFSET with scratch_pic_buffer_size), kept for
//     the whole session so the anchor's data survive until the B pictures that use it;
//   - the surfaces as for MPEG-2: SET_PICTURE_LUMA/CHROMA_OFFSET0 the picture's own, 1 the forward reference (else the backward, else the picture
//     itself), 2 the backward reference (else the picture itself), pitch linear NV12.
//
// A skipped P picture (PTYPE_SKIPPED) is no job: the engine's surface of the picture it repeats is copied into the slot's surface, as the CPU
// decoder copies its planes. Interlaced sequences are decoded on the CPU, the whole stream: the CPU decoder reads an offloaded interlaced picture's
// header only as far as UVSAMP (the rest is the engine's), so the fields nvdec_vc1_pic_s needs from it are not known, and the document does not say
// how field pictures are given to the engine (status file, "NVDEC VC-1 details"). Range reduced and range mapped streams the CPU decoder keeps itself.
//
// Concurrency: as NvTegraMpeg2Decoder (one thread per decoder; the link serializes the engine; a device shut down under a live decoder makes it
// refuse every packet).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideo.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"

namespace hardware::nv_tegra {

// What ends an Advanced profile picture's data (the end-of-sequence start code, twice, each padded to 8 bytes; also copied into `eos`).
inline constexpr uint8_t kVc1Termination[16] = {0x00, 0x00, 0x01, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0A, 0x00, 0x00, 0x00, 0x00};
// The frame start code an Advanced profile frame given without one gets.
inline constexpr uint8_t kVc1FrameStartCode[4] = {0x00, 0x00, 0x01, 0x0D};

// The engine's numbering of the syntax values (vc1_mvmode_e, syntax_vc1_ptype_e, vc1_fcm_e; section 5) from the CPU decoder's.
[[nodiscard]] uint32_t nvdec_vc1_mvmode(int mv_mode);
[[nodiscard]] uint32_t nvdec_vc1_ptype(const vc1::PictureHeader& pic);
// TTFRM as coded (2 bits) from the transform type the CPU decoder keeps.
[[nodiscard]] uint32_t nvdec_vc1_ttfrm_code(int transform_type);
// PQDIFF and ABSPQ of VOPDQUANT from the alternative quantizer: PQDIFF = ALTPQUANT - PQUANT - 1 when it is below 7, else 7 and ABSPQ = ALTPQUANT.
struct NvTegraVc1Pqdiff {
  uint32_t pqdiff = 0, abspq = 0;
};
[[nodiscard]] NvTegraVc1Pqdiff nvdec_vc1_pqdiff(int pq, int altpq);

// The sizes of the buffers whose layout is the unit's choice (status file, "NVDEC VC-1 details"), for a picture of `mb_width` x `mb_height`.
struct NvTegraVc1BufferSizes {
  uint32_t history = 0;   // 256 bytes per macroblock
  uint32_t scratch = 0;   // 64 bytes per macroblock (four vectors and their flags)
};
[[nodiscard]] NvTegraVc1BufferSizes nvdec_vc1_buffer_sizes(uint32_t mb_width, uint32_t mb_height);

// Everything nvdec_vc1_picture_setup() needs besides the offload picture.
struct NvTegraVc1Setup {
  NvTegraNvdecSurface surface;
  uint32_t stream_bytes = 0, slice_count = 0;
  bool terminated = false;   // the data ends with kVc1Termination (Advanced profile)
  NvTegraVc1BufferSizes buffers;
};

// nvdec_vc1_pic_s for a progressive picture (zeroed first). False when `out` is smaller than the structure, the picture is interlaced or skipped,
// or a value does not fit its field.
[[nodiscard]] bool nvdec_vc1_picture_setup(const vc1::OffloadPicture& picture, const NvTegraVc1Setup& setup, ByteView out);

class NvTegraVc1Decoder final : public IVideoDecoder, private vc1::IOffload {
 public:
  NvTegraVc1Decoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, const DecoderConfig& config);
  ~NvTegraVc1Decoder() = default;
  NvTegraVc1Decoder(const NvTegraVc1Decoder&) = delete;
  NvTegraVc1Decoder& operator=(const NvTegraVc1Decoder&) = delete;

  // The session's hardware, and for Simple and Main profile the sequence header of the configuration (STRUCT_C and the size of the container). False
  // (and the decoder must not be used) when the configuration is not VC-1 or not one the CPU decoder takes, or the engine, a channel, a syncpoint or
  // memory is not to be had; error() says which (Closed for a configuration that is refused).
  [[nodiscard]] bool prepare();
  NvTegraNvdecSession::Error error() const { return error_; }

  VideoCodec codec() const override { return VideoCodec::Vc1; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  const NvTegraVideoStatistics& engine_statistics() const { return engine_stats_; }
  const NvTegraNvdecStatus& last_status() const { return last_status_; }
  uint64_t skipped_pictures() const { return skipped_; }

 private:
  // vc1::IOffload
  bool accepts(const vc1::SequenceHeader& seq) override;
  bool decode_picture(const vc1::OffloadPicture& picture) override;

  // (inside the session's Use)
  [[nodiscard]] bool gather_units(const vc1::OffloadPicture& picture, uint32_t* stream_bytes, uint32_t* count, bool* terminated);
  [[nodiscard]] bool repeat_picture(const vc1::OffloadPicture& picture, NvTegraBuffer& target);
  NvTegraBuffer* reference(int slot);
  void read_back(const vc1::OffloadPicture& picture, const NvTegraBuffer& surface);
  void forget_surfaces();

  static constexpr uint32_t kBufferHistory = 0, kBufferScratch = 1;

  DecoderConfig config_;
  Vc1Decoder cpu_;
  NvTegraNvdecSession session_;
  NvTegraNvdecSession::Error error_ = NvTegraNvdecSession::Error::Closed;
  bool prepared_ = false;
  bool holds_[NvTegraNvdecSession::kMaxSlots] = {};   // the slot's surface holds the slot's picture (the engine decoded it, or it was copied)
  uint32_t picture_index_ = 0;
  uint64_t skipped_ = 0;
  NvTegraNvdecStatus last_status_;
  NvTegraVideoStatistics engine_stats_;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};
static_assert(vc1::kPoolSize <= static_cast<int>(NvTegraNvdecSession::kMaxSlots));

}  // namespace hardware::nv_tegra
