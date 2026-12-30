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

// HEVC (H.265 Main) encoding on NVENC through host1x (docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1, 2.5, 3 "NVENC class C5B7"; docs/Hardware/
// Nvidia/Tegra.Nvenc.md: nvenc_h265_drv_pic_setup_s and the H.265 controls), behind IVideoCodecDevice, beside the H.264 encoder (NvTegraNvenc.hpp)
// on the same device, sessions and interface revision.
//
//  - The host writes the VPS, SPS and PPS (H265PictureEncoder::write_parameter_sets: Main, 8-bit 4:2:0, 32x32 coding tree blocks, coding blocks
//    from 8x8, transform blocks 4x4 to 32x32 with one level of hierarchy, no AMP, no SAO, no temporal motion vector prediction, no short-term
//    sets in the SPS, a conformance window down to the visible size, CU QP deltas with lists modification present, as that encoder's header lists);
//    the engine writes the slice segment behind them (bitstream_start_pos) with a four-byte start code, and the reconstruction the next picture
//    refers to.
//  - Every picture is one job: SET_APPLICATION_ID NVENC_H265, SET_CONTROL_PARAMS (CODEC_TYPE HEVC, RCMODE CONSTQP), SET_IN_DRV_PIC_SETUP (the
//    nvenc_h265_drv_pic_setup_s with one slice control, one motion-search control, one mode-decision and one quantiser control behind it),
//    SET_IN_CUR_PIC / SET_IN_CUR_PIC_CHROMA_U (pitch-linear NV12, padded to whole coding tree blocks by repeating the last column and row),
//    SET_IN_REF_PIC0_LUMA/CHROMA (a P picture's reference), SET_OUT_REF_PIC_LUMA/CHROMA, SET_OUT_BITSTREAM, SET_IOHISTORY, SET_IO_RC_PROCESS,
//    SET_PICTURE_INDEX, SET_OUT_ENC_STATUS (nvenc_h265_pic_stat_s), EXECUTE with AWAKEN.
//  - Pictures: an IDR_W_RADL picture every keyframe_interval pictures, TRAIL_R P pictures referring to the picture before in between (the short-term
//    reference picture set of the slice header: one negative picture at delta 1, used); picture order counts from 0 at each IDR picture, the LSB
//    modulo 256; a constant QP from the quality (P two above I). b_frames is ignored.
//  - A picture the engine does not encode is encoded on the CPU (H265PictureEncoder) with the same sequence, picture order count, reference and QP,
//    and its reconstruction goes where the engine's would have, so the stream stays whole.
// The conventions the documents leave open (CODEC_TYPE for HEVC, the pic_type and slice_type orders, the CU and TU size codes of sps_data, the motion
// control's structure, the offsets of the controls, buffer sizes) are gaps in the status file ("NVENC HEVC details").
//
// Concurrency: as the H.264 encoder: one thread at a time per encoder, the link serializes the engine, the device may be shut down under it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvenc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvencTables.hpp"
#include "Hardware/VideoCodec/IVideoEncoder.hpp"
#include "Hardware/VideoCodec/Software/H265PictureEncoder.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::nv_tegra {

// --- the setup buffer: nvenc_h265_drv_pic_setup_s, then one slice control, one motion-search control (nvenc_h264_me_control_s: the structure the
// H.265 picture control's me_control_offset names, status file "NVENC HEVC details"), one mode-decision and one quantiser control.
inline constexpr uint32_t kNvencHevcSliceControlOffset = nvenc_layout::nvenc_h265_drv_pic_setup_s::kSize;
inline constexpr uint32_t kNvencHevcMeControlOffset = kNvencHevcSliceControlOffset + nvenc_layout::nvenc_h265_slice_control_s::kSize;
inline constexpr uint32_t kNvencHevcMdControlOffset = kNvencHevcMeControlOffset + nvenc_layout::nvenc_h264_me_control_s::kSize;
inline constexpr uint32_t kNvencHevcQuantControlOffset = kNvencHevcMdControlOffset + nvenc_layout::nvenc_h265_md_control_s::kSize;
inline constexpr uint32_t kNvencHevcSetupBytes = kNvencHevcQuantControlOffset + nvenc_layout::nvenc_h265_quant_control_s::kSize;
static_assert(kNvencHevcSliceControlOffset == 1024 && kNvencHevcSetupBytes == 1424);

inline constexpr uint32_t kNvencHevcLog2Ctb = 5;           // 32x32 coding tree blocks
inline constexpr uint32_t kNvencHevcLog2MaxPocLsb = 8;
inline constexpr uint32_t kNvencHevcMaxSize = 4096;        // what this unit lets reach the engine (as for H.264)
inline constexpr uint32_t kNvencHevcBitstreamBytesPerCtb = 2048;   // more than a 32x32 block of 8-bit samples (1536 bytes) and its syntax
inline constexpr uint32_t kNvencHevcHistoryBytesPerCtb = 1024;
inline constexpr uint8_t kNvencHevcNalIdrWRadl = 19, kNvencHevcNalTrailR = 1;

// H.265 slice_type (7.4.7.1).
enum class NvTegraNvencHevcSliceType : uint8_t { B = 0, P = 1, I = 2 };

// The smallest general_level_idc (30 x the level, Main tier) of ITU-T H.265 Table A.8 whose MaxLumaPs (and sqrt(8 x MaxLumaPs) for each side) and
// MaxLumaSr hold the coded size at the rate; 0 when none does.
uint8_t nvenc_h265_level(uint32_t coded_width, uint32_t coded_height, uint32_t fps_numerator, uint32_t fps_denominator);

// What the parameter sets say.
struct NvTegraNvencHevcSequence {
  uint32_t width = 0, height = 0;                // visible (even)
  uint32_t coded_width = 0, coded_height = 0;    // multiples of 8, at least 16 (pic_width/height_in_luma_samples)
  uint32_t ctb_width = 0, ctb_height = 0;        // in 32x32 coding tree blocks
  uint8_t level_idc = 0;
  uint32_t fps_numerator = 30, fps_denominator = 1;
  uint32_t ctbs() const { return ctb_width * ctb_height; }
};
// The sequence for a visible size and rate; empty when the size is odd, 0, beyond kNvencHevcMaxSize, or no level holds it.
[[nodiscard]] Optional<NvTegraNvencHevcSequence> nvenc_h265_sequence(uint32_t width, uint32_t height, uint32_t fps_numerator, uint32_t fps_denominator);
// The CPU encoder's view of it (the same parameter sets).
H265EncSequence nvenc_h265_encoder_sequence(const NvTegraNvencHevcSequence& sequence);
// The VPS, SPS and PPS (Annex B, four-byte start codes) appended to `out`. False when they cannot be written.
[[nodiscard]] bool nvenc_h265_headers(const NvTegraNvencHevcSequence& sequence, ByteBuffer* out);
// Ceil(Log2(PicSizeInCtbsY)): the length of slice_segment_address.
uint32_t nvenc_h265_ceil_log2(uint32_t value);

// One picture's set-up.
struct NvTegraNvencHevcPicture {
  uint32_t magic = 0;
  NvTegraNvencHevcSequence sequence;
  NvTegraNvdecSurface surface;                   // the input, the reconstruction and the reference alike
  NvTegraNvencPictureType type = NvTegraNvencPictureType::Idr;   // Idr or P
  uint32_t poc = 0;                              // since the IDR picture
  uint8_t qp_i = 26, qp_p = 28;
  uint32_t gop_length = 1;
  uint32_t bitstream_bytes = 0, bitstream_start = 0, history_bytes = 0;
};
// The setup buffer (zeroed first): nvenc_h265_drv_pic_setup_s and the four controls behind it. False when `out` is smaller than
// kNvencHevcSetupBytes, the type is not Idr or P, or a value does not fit its field.
[[nodiscard]] bool nvenc_h265_picture_setup(const NvTegraNvencHevcPicture& picture, ByteView out);
// SET_CONTROL_PARAMS: CODEC_TYPE HEVC, RCMODE CONSTQP.
uint32_t nvenc_h265_control_params();
inline constexpr uint32_t kNvencCodecTypeHevc = 7;   // (status file, "NVENC HEVC details": C5B7 names only H264 = 3; C5B0's HEVC value)

// nvenc_h265_pic_stat_s as the engine leaves it (intra_mb_count / inter_mb_count: the coding units of every size).
[[nodiscard]] Optional<NvTegraNvencStatus> nvenc_h265_read_status(ConstByteView status);

class NvTegraNvencHevcEncoder final : public IVideoEncoder, private NvTegraNvencRevision::IProber {
 public:
  NvTegraNvencHevcEncoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, SharedPointer<NvTegraNvencRevision> revision,
                          const EncoderConfig& config);
  ~NvTegraNvencHevcEncoder();
  NvTegraNvencHevcEncoder(const NvTegraNvencHevcEncoder&) = delete;
  NvTegraNvencHevcEncoder& operator=(const NvTegraNvencHevcEncoder&) = delete;

  using Error = NvTegraNvencH264Encoder::Error;
  // As NvTegraNvencH264Encoder::prepare.
  [[nodiscard]] bool prepare();
  Error error() const { return error_; }
  NvTegraNvdecSession::Error session_error() const { return session_error_; }

  VideoCodec codec() const override { return VideoCodec::Hevc; }
  SubmitResult submit(const VideoFrame& frame) override;
  bool receive(VideoPacket* packet) override;
  void flush() override {}
  VideoCodecStatistics statistics() const override { return stats_; }

  const NvTegraNvencStatistics& engine_statistics() const { return engine_stats_; }
  const NvTegraNvencStatus& last_status() const { return last_status_; }
  const NvTegraNvdecSession& session() const { return session_; }
  uint32_t magic() const { return magic_; }
  uint8_t qp_i() const { return qp_i_; }
  uint8_t qp_p() const { return qp_p_; }
  const NvTegraNvencHevcSequence& sequence() const { return sequence_; }

 private:
  enum class EngineResult : uint8_t { Encoded, Refused, Failed };
  NvTegraNvencRevision::Probe probe(uint32_t magic) override;

  // (inside the session's Use)
  [[nodiscard]] bool buffers();
  void fill_grey();
  // The parameter sets at the start of the bitstream buffer; their size, 0 when they do not fit.
  uint32_t write_headers();
  EngineResult encode_on_engine(uint32_t magic, NvTegraNvencPictureType type, uint32_t header_bytes, NvTegraNvencStatus* status, NvTegraNvencOutput* output);
  [[nodiscard]] bool encode_on_cpu(NvTegraNvencPictureType type);
  [[nodiscard]] bool to_planes(const NvTegraBuffer& surface, const EncWritablePlanes16& planes) const;
  void from_planes(const EncPlanes16& planes, NvTegraBuffer& surface) const;
  EncWritablePlanes16 picture_planes(uint32_t which) const;

  allocators::IAllocator& allocator_;
  EncoderConfig config_;
  SharedPointer<NvTegraNvencRevision> revision_;
  NvTegraNvdecSession session_;
  Error error_ = Error::Config;
  NvTegraNvdecSession::Error session_error_ = NvTegraNvdecSession::Error::Closed;
  bool prepared_ = false;
  NvTegraNvencHevcSequence sequence_;
  NvTegraNvdecSurface layout_;
  uint32_t magic_ = 0;
  uint8_t qp_i_ = 26, qp_p_ = 28;
  uint32_t interval_ = 1;
  uint32_t poc_ = 0;
  bool force_idr_ = true;
  uint32_t recon_ = 0;            // which of the two reconstruction surfaces (slots 1 and 2) the next picture writes
  bool has_reference_ = false;
  uint32_t picture_index_ = 0;
  bool full_range_ = true;
  VideoFrameBuffer nv12_;
  ByteBuffer headers_;
  ByteBuffer packet_;
  H265PictureEncoder cpu_;
  ByteBuffer cpu_out_;
  List<H265EncSlice> cpu_slices_;
  ArrayView<uint16_t> samples_;   // the CPU encoder's source, reconstruction and reference pictures (coded size, 16 bits a sample)
  bool pending_ = false;
  bool pending_keyframe_ = false;
  int64_t pending_pts_ = 0;
  NvTegraNvencStatus last_status_;
  NvTegraNvencStatistics engine_stats_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::nv_tegra
