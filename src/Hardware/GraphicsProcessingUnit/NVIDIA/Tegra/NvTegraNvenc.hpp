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

// H.264 encoding on NVENC through host1x (docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1, 2.5, 3 "NVENC class C5B7"; docs/Hardware/Nvidia/
// Tegra.Nvenc.md), behind IVideoCodecDevice.
//
//  - The host writes the sequence and picture parameter sets (High profile, CABAC, the 8x8 transform, pic_order_cnt_type 2, one reference frame,
//    frame cropping to the visible size, a VUI with the frame rate and the colour signal); the engine writes the slices behind them
//    (bitstream_start_pos) with four-byte start codes, and the reconstructed picture that the next picture refers to.
//  - Every picture is one job: SET_APPLICATION_ID NVENC_H264, SET_CONTROL_PARAMS (CODEC_TYPE H264, RCMODE CONSTQP), SET_IN_DRV_PIC_SETUP (the
//    nvenc_h264_drv_pic_setup_s, with the slice, motion-search, mode-decision and quantiser controls behind it in the same buffer), SET_IN_CUR_PIC and
//    SET_IN_CUR_PIC_CHROMA_U (pitch-linear NV12, padded to whole macroblocks by repeating the last column and row), SET_IN_REF_PIC0_LUMA/CHROMA (a P
//    picture's reference), SET_OUT_REF_PIC_LUMA/CHROMA (the reconstruction), SET_OUT_BITSTREAM, SET_IOHISTORY, SET_IO_RC_PROCESS
//    (nvenc_persistent_state_s, kept for the session), SET_PICTURE_INDEX, SET_OUT_ENC_STATUS (nvenc_pic_stat_s), EXECUTE with AWAKEN.
//  - Pictures: an IDR picture every keyframe_interval pictures (and after a picture neither the engine nor the CPU could encode), P pictures referring to the picture before
//    in between; a constant QP from the quality (P two above I). b_frames is ignored.
//  - The interface revision: which magic value a Tegra firmware expects is not published (Tegra.md section 19). The first encoder of a device asks
//    the engine: it submits its first picture with each magic of Tegra.Nvenc.md in turn and keeps the first that the status does not refuse with
//    E_MAGIC_NUMBER_MISMATCH (or ENC_ERROR_H264_BAD_MAGIC); every later encoder uses it. When all are refused the device encodes nothing.
//  - A picture the engine does not encode (no job, a timeout, an error status, a status that does not describe slices inside the buffer) is encoded on
//    the CPU (H264PictureEncoder) with the same parameters into the same stream, and its reconstruction goes where the engine's would have.
// Every convention the documents leave open (the pic_type and QP orders, the offsets of the controls, buffer sizes, where the slices are reported)
// is a gap in the status file ("NVENC H.264 details").
//
// Concurrency: as the NVDEC decoders (NvTegraVideo.hpp): an encoder is used by one thread at a time, the link serializes the engine, and the device
// may be shut down under live encoders, which then refuse every picture. The interface revision is settled under its own mutex, outside the link's.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvencTables.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/IVideoEncoder.hpp"
#include "Hardware/VideoCodec/Software/H264PictureEncoder.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::nv_tegra {

// --- the setup buffer: nvenc_h264_drv_pic_setup_s, then one slice control, one motion-search, one mode-decision and one quantiser control, each
// named by its offset from the start of the buffer in pic_control (status file, "NVENC H.264 details").
inline constexpr uint32_t kNvencSliceControlOffset = 512;
inline constexpr uint32_t kNvencMeControlOffset = kNvencSliceControlOffset + nvenc_layout::nvenc_h264_slice_control_s::kSize;
inline constexpr uint32_t kNvencMdControlOffset = kNvencMeControlOffset + nvenc_layout::nvenc_h264_me_control_s::kSize;
inline constexpr uint32_t kNvencQuantControlOffset = kNvencMdControlOffset + nvenc_layout::nvenc_h264_md_control_s::kSize;
inline constexpr uint32_t kNvencSetupBytes = kNvencQuantControlOffset + nvenc_layout::nvenc_h264_quant_control_s::kSize;
static_assert(nvenc_layout::nvenc_h264_drv_pic_setup_s::kSize == kNvencSliceControlOffset && kNvencSetupBytes == 1152);

inline constexpr uint32_t kNvencMaxMbWidth = 256, kNvencMaxMbHeight = 256;   // what this unit lets reach the engine (4096 x 4096)
inline constexpr uint32_t kNvencBitstreamBytesPerMb = 512;   // the output buffer: more than a PCM macroblock (384 bytes) and its syntax
inline constexpr uint32_t kNvencHeaderRoom = 4096;           // and the parameter sets in front
inline constexpr uint32_t kNvencHistoryBytesPerMb = 256;
inline constexpr uint8_t kNvencLog2MaxFrameNum = 8;

// pic_control.pic_type (status file, "NVENC H.264 details": slice_type's order, then IDR).
enum class NvTegraNvencPictureType : uint8_t { P = 0, B = 1, I = 2, Idr = 3 };

// The smallest level_idc of ITU-T H.264 Table A-1 whose frame size (MaxFS, and 8 x MaxFS for the square of each side) and macroblock rate
// (MaxMBPS) hold the sequence; 0 when none does.
uint8_t nvenc_h264_level(uint32_t mb_width, uint32_t mb_height, uint32_t fps_numerator, uint32_t fps_denominator);
// The vertical vector range of a level (Table A-1 MaxVmvR, whole samples: the vectors lie in [-range, range - 1/4]).
uint32_t nvenc_h264_vertical_range(uint8_t level_idc);

// What the parameter sets say.
struct NvTegraNvencSequence {
  uint32_t width = 0, height = 0;          // visible
  uint32_t mb_width = 0, mb_height = 0;
  uint8_t level_idc = 0;
  uint32_t fps_numerator = 30, fps_denominator = 1;
  bool full_range = true;                  // video_full_range_flag (the matrix is BT.601: matrix_coefficients 6)
};
// The SPS and the PPS as Annex B NAL units with four-byte start codes and emulation prevention, written to the start of `out`. The bytes written;
// 0 when `out` cannot hold them or the sequence is out of range.
[[nodiscard]] uint32_t nvenc_h264_headers(const NvTegraNvencSequence& sequence, ByteView out);

// One picture's set-up.
struct NvTegraNvencH264Picture {
  uint32_t magic = 0;
  NvTegraNvencSequence sequence;
  NvTegraNvdecSurface surface;              // the input, the reconstruction and the reference alike
  NvTegraNvencPictureType type = NvTegraNvencPictureType::Idr;
  uint32_t frame_num = 0, idr_pic_id = 0;
  uint8_t qp_i = 26, qp_p = 28;             // CONSTQP
  uint32_t gop_length = 1;
  uint32_t bitstream_bytes = 0;             // the output buffer
  uint32_t bitstream_start = 0;             // where the engine starts writing (the parameter sets lie before)
  uint32_t history_bytes = 0;
};
// The setup buffer (zeroed first): nvenc_h264_drv_pic_setup_s and the four controls behind it. False when `out` is smaller than
// kNvencSetupBytes or a value does not fit its field.
[[nodiscard]] bool nvenc_h264_picture_setup(const NvTegraNvencH264Picture& picture, ByteView out);
// SET_CONTROL_PARAMS: CODEC_TYPE H264, RCMODE CONSTQP.
uint32_t nvenc_control_params();

// nvenc_pic_stat_s as the engine leaves it.
struct NvTegraNvencStatus {
  uint32_t picture_index = 0, error_status = 0, ucode_error_status = 0, total_bit_count = 0, cycle_count = 0;
  uint32_t pic_type = 0, num_slices = 0, avg_qp = 0, bitstream_start_pos = 0, last_valid_byte_offset = 0;
  uint32_t intra_mb_count = 0, inter_mb_count = 0;
  bool clean() const { return error_status == 0 && ucode_error_status == 0; }
  // The firmware refused the magic value: E_MAGIC_NUMBER_MISMATCH in ucode_error_status, or the class's ENC_ERROR_H264_BAD_MAGIC as the word.
  bool magic_mismatch() const;
};
[[nodiscard]] Optional<NvTegraNvencStatus> nvenc_read_status(ConstByteView status);
// The name of an ERROR_CODES value of nvenc_drv.h, else of a clc5b7.h code; null when it has none.
const char* nvenc_error_name(uint32_t value);
// The bytes the engine wrote, as the status reports them: [bitstream_start_pos, + total_bit_count / 8) inside a buffer of `buffer_bytes` that
// starts with a four-byte start code, at least one slice, a whole number of bytes, and last_valid_byte_offset its last byte. Empty otherwise.
struct NvTegraNvencOutput {
  uint32_t offset = 0, bytes = 0;
};
[[nodiscard]] Optional<NvTegraNvencOutput> nvenc_output(const NvTegraNvencStatus& status, uint32_t expected_start, ConstByteView buffer);

// --- the interface revision, settled once per device
class NvTegraNvencRevision {
 public:
  enum class Probe : uint8_t { Accepted, Mismatch, Failed };
  class IProber {
   public:
    // One picture with `magic`: Accepted (the firmware took it, whatever else the status says), Mismatch, or Failed (no job ran: nothing learnt).
    virtual Probe probe(uint32_t magic) = 0;

   protected:
    ~IProber() = default;
  };

  // The magic of the firmware, asking `prober` (with the mutex held) when it is not known yet. Empty when every value was refused (remembered) or
  // the probe could not run (asked again next time).
  [[nodiscard]] Optional<uint32_t> settle(IProber& prober);
  // (for the status and the tests)
  bool known();
  bool refused_all();
  const char* name();   // the interface name of the magic ("NVENC 6.0"), "" when not known

 private:
  kernel::Mutex mutex_;
  bool known_ = false, refused_ = false;
  uint32_t index_ = 0;
};

struct NvTegraNvencStatistics {
  uint64_t pictures = 0;      // encoded by the engine
  uint64_t failed = 0;        // jobs that did not run or finish (the CPU encoded the picture)
  uint64_t refused = 0;       // finished with an error or a status that does not describe the output (the CPU encoded the picture)
  uint64_t cpu_pictures = 0;  // encoded on the CPU (failed + refused)
  uint64_t probes = 0;        // pictures sent to settle the interface revision
};

class NvTegraNvencH264Encoder final : public IVideoEncoder, private NvTegraNvencRevision::IProber {
 public:
  NvTegraNvencH264Encoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, SharedPointer<NvTegraNvencRevision> revision,
                          const EncoderConfig& config);
  NvTegraNvencH264Encoder(const NvTegraNvencH264Encoder&) = delete;
  NvTegraNvencH264Encoder& operator=(const NvTegraNvencH264Encoder&) = delete;

  enum class Error : uint8_t { None, Config, Session, Memory, NoRevision, NoProbe };
  // The session's hardware, its buffers, and the interface revision. False (and the encoder must not be used) when the configuration is not one
  // this encoder takes, the engine, a channel, a syncpoint or memory is not to be had, or the revision cannot be settled; error() says which.
  [[nodiscard]] bool prepare();
  Error error() const { return error_; }
  NvTegraNvdecSession::Error session_error() const { return session_error_; }

  VideoCodec codec() const override { return VideoCodec::H264; }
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
  const NvTegraNvencSequence& sequence() const { return sequence_; }

 private:
  enum class EngineResult : uint8_t { Encoded, Refused, Failed };
  // NvTegraNvencRevision::IProber
  NvTegraNvencRevision::Probe probe(uint32_t magic) override;

  // (inside the session's Use)
  [[nodiscard]] bool buffers();
  [[nodiscard]] bool fill_input(const VideoFrame& frame);
  void fill_grey();
  EngineResult encode_on_engine(uint32_t magic, NvTegraNvencPictureType type, uint32_t header_bytes, NvTegraNvencStatus* status, NvTegraNvencOutput* output);
  [[nodiscard]] bool encode_on_cpu(NvTegraNvencPictureType type, ConstByteView headers);
  [[nodiscard]] bool deinterleave(const NvTegraBuffer& surface, ByteView y, ByteView u, ByteView v);
  void interleave(ConstByteView y, ConstByteView u, ConstByteView v, NvTegraBuffer& surface);

  EncoderConfig config_;
  SharedPointer<NvTegraNvencRevision> revision_;
  NvTegraNvdecSession session_;
  Error error_ = Error::Config;
  NvTegraNvdecSession::Error session_error_ = NvTegraNvdecSession::Error::Closed;
  bool prepared_ = false;
  NvTegraNvencSequence sequence_;
  NvTegraNvdecSurface layout_;
  uint32_t magic_ = 0;
  uint8_t qp_i_ = 26, qp_p_ = 28;
  uint32_t interval_ = 1;
  uint32_t since_idr_ = 0;
  uint32_t frame_num_ = 0, idr_pic_id_ = 0;
  bool force_idr_ = true;
  uint32_t recon_ = 0;            // which of the two reconstruction surfaces (slots 1 and 2) the next picture writes
  bool has_reference_ = false;    // the other one holds the picture before
  uint32_t picture_index_ = 0;
  VideoFrameBuffer nv12_;          // a Bgra8888 picture converted
  ByteBuffer packet_;
  H264PictureEncoder cpu_;
  ByteBuffer cpu_out_;
  List<H264EncSlice> cpu_slices_;
  ByteBuffer planes_;              // the CPU encoder's source, reconstruction and reference planes
  bool pending_ = false;
  bool pending_keyframe_ = false;
  int64_t pending_pts_ = 0;
  NvTegraNvencStatus last_status_;
  NvTegraNvencStatistics engine_stats_;
  VideoCodecStatistics stats_;
};

// One NVENC engine as a video codec device (H.264 and HEVC encode; the HEVC encoder is NvTegraNvencHevc.hpp's).
class NvTegraNvencDevice final : public IVideoCodecDevice {
 public:
  NvTegraNvencDevice() = default;
  ~NvTegraNvencDevice() { shutdown(); }
  NvTegraNvencDevice(const NvTegraNvencDevice&) = delete;
  NvTegraNvencDevice& operator=(const NvTegraNvencDevice&) = delete;

  // False (nothing kept) when the configuration lacks host1x, its SoC or the allocator, does not name an NVENC class, or memory ran out. The
  // configuration's setup size and status method are set here.
  [[nodiscard]] bool start(const NvTegraNvdecLink::Config& config);
  bool running() const { return link_ && link_->alive(); }
  uint32_t sessions() const { return link_ ? link_->sessions() : 0; }
  NvTegraNvencRevision* revision() const { return revision_.get(); }

  const char* name() const override { return "nv-tegra-nvenc"; }
  bool initialize() override { return running(); }
  void shutdown() override;

  const VideoCodecInfo& info() const override { return info_; }
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override { return summary_.c_str(); }
  const char* last_error() const { return last_error_; }

 private:
  template <typename Encoder>
  UniquePointer<IVideoEncoder> make_encoder(const EncoderConfig& config);

  SharedPointer<NvTegraNvdecLink> link_;
  SharedPointer<NvTegraNvencRevision> revision_;
  allocators::IAllocator* allocator_ = nullptr;
  VideoCodecInfo info_;
  FixedString<64> summary_;
  const char* last_error_ = "";
};

}  // namespace hardware::nv_tegra
