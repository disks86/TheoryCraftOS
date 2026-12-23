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

// H.264, H.265 and AV1 encode sessions on a VCN encoder (docs/Hardware/AMD/VideoCodecs.md 1.3, 8.3, 9.3, 10.5 to 10.7, 18 item 11;
// VideoCodecs.EncodeCommands.md parts 2 and 3), written over the task builder of AmdVideoVcnEncode (U1), for AmdVideoCodecDevice.
//
// A session (AmdVideoVcnEncoder) owns the engine's encode work memory while it is open: the session buffer (128 KiB), the
// reconstructed-picture buffer laid out by encode_dpb_layout (two pictures; VCN 5 adds the metadata buffer), the input picture (limited-range
// NV12, the pitch aligned to 256 bytes), the bitstream buffer, the feedback buffer and the IB. Each task is written into the IB and run on
// the instance's encode ring (VCN 1.0 to 3.x) or unified ring (VCN 4+) through AmdVideoRing (`IB, vmid, lo, hi, len`; the unified ring's
// engine-info wrapper is the builder's), its fence waited on through the ITimeSource.
//
// - The first picture opens the firmware session: session info, task info, OP_INITIALIZE, session init (the standard, the aligned size
//   (H.264: 16 x 16, H.265: 64 x 16) and its padding), one temporal layer, rate control NONE (fixed quantisers), encode latency, the layer's RC layer init and per-picture rate
//   control, OP_INIT_RC, OP_INIT_RC_VBV_BUFFER_LEVEL. Closing the session sends OP_CLOSE_SESSION.
// - Every picture is one task with the per-picture packets of 10.6 and OP_ENCODE. Pictures are IDR (every `keyframe_interval` pictures, the
//   first, and the one after a task that did not finish) or P pictures referring to the picture before. The engine writes each picture's
//   reconstruction into a slot of the reconstructed-picture buffer: the picture goes into the slot that does not hold its reference, and
//   becomes the next picture's reference once its task finished. H.264: the picture order count is twice the picture's place since the
//   IDR, the frame number counts the same, modulo 16. H.265: the order count is the picture's place since the IDR (8 bits sent), the
//   reference picture set names the picture before.
// - Rate control: the quantiser comes from the quality (1 .. 100 -> 51 .. 15, as the VCE sessions), P pictures two steps coarser. VCN 1-4
//   carry one quantiser per picture (the per-picture packet's qp): the session sends the packet again, with the layer control and layer
//   select of 10.6, whenever the picture's quantiser differs from the one the firmware has; VCN 5 carries the I and P quantisers together,
//   sent once.
// - Codec packets: H.264 slice control (one slice), spec misc (Constrained Baseline, CAVLC), deblocking, encode params with the reference;
//   H.265 slice control (one slice of every coding tree block), spec misc (minimum coding block 8, no AMP, no cu_qp_delta, no transform
//   skip, no constrained intra), deblocking (on, offsets 0, not across slices, no SAO) and on VCN 5 the encode params with the reference.
// - Output: on an IDR picture the parameter sets the session writes (AmdVideoH264Headers: SPS and PPS; AmdVideoHevcHeaders: VPS, SPS and
//   PPS), then the slice NAL unit the engine wrote, whose size the feedback gives (dword 6 - dword 8, read by read_vcn_encode_feedback).
//   The slice header is the 10.6 template.
// - AV1 (VCN 4 and later only): the session init carries the AV1 standard (and on VCN 4.0.2 / 4.0.5 / 4.0.6 WA_flags 1, 11.1); each
//   picture task carries the AV1 spec misc (no palette, quarter-sample vectors, CDEF off, CDF updates on, the tile count on VCN 4), on
//   VCN 5 the tile configuration (the uniform layout with the fewest tiles, size bytes 4, the default context-update tile) and the AV1
//   encode params (ref_frames[] naming the reference's slot, the list-0 entry, the order hint), the bitstream instructions of
//   AmdVideoAv1Headers, and the CDF default table packet: use_cdf_default 1 (every frame is coded with primary_ref_frame
//   PRIMARY_REF_NONE) and the address of the session's 22 528-byte CDF buffer, which holds the firmware's default table (handed over in
//   AmdVideoVcnEncodeTarget::av1_default_cdf) and which the engine reads and writes. Each reconstructed-picture slot names its CDF frame
//   context and CDEF context (9.3, in the DPB before VCN 5, in the slot's metadata block on VCN 5) and the context the super-block
//   intermediate context. Key frames (every `keyframe_interval` pictures) refresh every reference slot; an inter frame refers to the frame
//   before it through all seven references (slot 0, the one inter frames refresh). The quantiser is an AV1 qindex (1 .. 255). Output:
//   a temporal delimiter, the sequence header on a key frame, then the frame OBU the engine wrote.
//
// A task whose job the ring refused, or whose feedback is unusable, fails that picture (Invalid; the next picture is an IDR); a job that
// never finished marks the session wedged: every later picture is Invalid, and the engine takes no new session until it is enabled again.
//
// AmdVideoVcnEncodeEngine runs the sessions of one VCN instance: enable() checks the capability table (H.264 and H.265 encoding, their
// size limits), takes the ring and the work memory, and runs a self-test per codec the table lists: three pictures (an IDR and two P
// pictures of a moving square) through the engine and back through the CPU's decoder of that codec, each within kMaxSelfTestError of its
// source (mean squared luma error). Each codec that passes goes to the engine; the others stay on the CPU.
//
// Thread safety: enable(), disable() and create_encoder() take the engine's kernel::Mutex; a session is used by one thread at a time
// (IVideoEncoder's rule) and only one session holds the work memory (AmdVcnWorkMemory's lease). The unified ring of VCN 4+ is shared with
// the decode bridge: AmdVideoRing serialises the submissions.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnWorkMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoAv1Headers.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodeSelfTest.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoH264Headers.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoHevcHeaders.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoSurfaces.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnEncode.hpp"
#include "Hardware/VideoCodec/IVideoEncoder.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_video {

// What a session runs on.
struct AmdVideoVcnEncodeTarget {
  AmdVideoRing* ring = nullptr;            // the instance's encode ring (VCN 1-3) or unified ring (VCN 4+): flavor VcnEncode, attached
  driver::ITimeSource* time = nullptr;
  AmdVcnWorkMemory* memory = nullptr;      // configured; GPU addresses below 2^48
  IpVersion vcn;                           // the instance's VCN version
  uint32_t interface_version = 0;          // session info: encoder_interface_version() of the instance's firmware
  bool signature = false;                  // VCN 4+: the unified IB carries the signature packet
  uint64_t job_timeout_us = AmdVideoRing::kJobTimeoutUs;
  bool* wedged = nullptr;                  // optional: set (atomically) when a job of the session never finished
  // AV1: the firmware's default CDF table (kEncodeAv1CdfBytes), copied into the session's CDF buffer. The hardware document does not
  // transcribe it (status file, open gaps): without it no AV1 session is made.
  ConstByteView av1_default_cdf;
};

class AmdVideoVcnEncoder final : public IVideoEncoder {
 public:
  static constexpr uint64_t kSessionBytes = 128 * 1024;         // the session buffer (Mesa's si buffer)
  static constexpr uint64_t kFeedbackBytes = 4096;              // the feedback buffer (Mesa's fb buffer)
  static constexpr uint32_t kFeedbackBufferSize = 16;           // the feedback packet's buffer and data sizes (Mesa's values)
  static constexpr uint32_t kFeedbackDataSize = 40;
  static constexpr uint32_t kIbDwords = 4096;                   // the largest task (VCN 5, about 1700 dwords) with room to spare
  static constexpr uint32_t kReconstructedPictures = 2;         // the picture and its reference
  static constexpr uint32_t kMinBitstreamBytes = 64 * 1024;
  static constexpr uint32_t kNoReference = 0xFFFFFFFFu;         // a reference index that names no picture
  static constexpr uint32_t kPQuantiserStep = 2;                // P pictures are coded this much coarser than I pictures

  AmdVideoVcnEncoder(allocators::IAllocator& allocator, const AmdVideoVcnEncodeTarget& target, const EncoderConfig& config);
  ~AmdVideoVcnEncoder();
  AmdVideoVcnEncoder(const AmdVideoVcnEncoder&) = delete;
  AmdVideoVcnEncoder& operator=(const AmdVideoVcnEncoder&) = delete;

  // Checks the configuration (H.264, H.265, or AV1 on VCN 4+ with the default CDF table; even sizes the session can align, H.265 and
  // AV1 at least 16 x 16; I420, NV12 or BGRA input; a frame rate), takes the work memory's lease and lays out the buffers. False:
  // refused, nothing held.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return config_.codec; }
  SubmitResult submit(const VideoFrame& frame) override;
  bool receive(VideoPacket* packet) override;
  void flush() override {}
  VideoCodecStatistics statistics() const override { return stats_; }

  bool session_open() const { return open_; }
  bool wedged() const { return wedged_; }
  uint64_t pictures_encoded() const { return encoded_; }
  // Diagnostics: the quantisers, and how often the per-picture rate control was sent again.
  uint32_t quantiser_i() const { return qp_i_; }
  uint32_t quantiser_p() const { return qp_p_; }
  uint64_t rate_control_updates() const { return rc_updates_; }

 private:
  struct Scratch;
  struct Reference {
    bool valid = false;
    uint32_t slot = 0;
    uint32_t pic_type = 0;
    uint32_t pic_order_cnt = 0;
  };
  [[nodiscard]] bool open_session();
  void close_session();
  // Writes the task in scratch_->ib (its first `dwords`) to the IB and runs it. False: refused, or the job did not finish (then wedged_).
  [[nodiscard]] bool run_task(uint32_t dwords);
  // The frame in yuv_ written to the input surface; false when the staging buffer could not be allocated (nothing written).
  [[nodiscard]] bool pack_input();
  // The picture task's packets into scratch_ (False: a slice header value out of range). `since` is the picture's place since the IDR.
  [[nodiscard]] bool fill_picture(bool idr, uint32_t slot, uint32_t qp, uint32_t since);
  [[nodiscard]] bool fill_h264(bool idr, uint32_t since);
  [[nodiscard]] bool fill_hevc(bool idr, uint32_t since);
  [[nodiscard]] bool fill_av1(bool idr, uint32_t since);
  bool hevc() const { return config_.codec == VideoCodec::Hevc; }
  bool av1() const { return config_.codec == VideoCodec::Av1; }
  void fill_layer(encode::VcnEncLayer& layer, uint32_t qp) const;
  encode::VcnEncTaskHeader task_header();

  allocators::IAllocator& allocator_;
  AmdVideoVcnEncodeTarget target_;
  EncoderConfig config_;
  encode::VcnEncStream stream_;
  encode::H264StreamParams headers_;
  encode::HevcStreamParams hevc_headers_;
  encode::Av1StreamParams av1_headers_;
  encode::Av1TileLayout av1_tiles_;
  EncodeSessionSize size_;
  EncodeDpbLayout dpb_;
  uint32_t input_pitch_ = 0;
  uint64_t input_chroma_ = 0;
  uint32_t bitstream_bytes_ = 0;
  AmdVcnWorkMemory::Piece session_, dpb_piece_, metadata_, input_, bitstream_, feedback_, ib_, cdf_;
  bool leased_ = false, open_ = false, wedged_ = false;
  VideoFrameBuffer yuv_;
  UniquePointer<Scratch> scratch_;
  ByteBuffer scratch_buffer_, out_;
  static constexpr uint32_t kParameterSetBytes =
      encode::kH264MaxParameterSetBytes > encode::kHevcMaxParameterSetBytes ? encode::kH264MaxParameterSetBytes : encode::kHevcMaxParameterSetBytes;
  static_assert(encode::kAv1MaxStreamHeaderBytes <= kParameterSetBytes);
  uint8_t parameter_sets_[kParameterSetBytes] = {};
  uint32_t parameter_set_bytes_ = 0;

  uint32_t qp_i_ = 0, qp_p_ = 0;
  uint32_t sent_qp_ = 0;                  // the per-picture quantiser the firmware has (VCN 1-4)
  uint64_t rc_updates_ = 0;
  Reference reference_;
  bool force_idr_ = true;
  uint32_t gop_position_ = 0, since_idr_ = 0, idr_pic_id_ = 0, task_id_ = 0;
  bool pending_ = false, key_ = false;
  int64_t pts_ = 0;
  uint64_t encoded_ = 0;
  VideoCodecStatistics stats_;
};

struct AmdVideoVcnEncodeConfig {
  IpVersion vcn;                       // the instance's VCN version
  uint32_t instance = 0;
  uint32_t codec_disable_mask = 0;     // the instance's VCN_INFO codec-disable mask
  AmdVideoRing* ring = nullptr;        // started and attached: the encode ring (VCN 1-3) or the unified ring (VCN 4+), flavor VcnEncode
  bool signature = false;
  uint32_t interface_version = 0;      // encoder_interface_version() of the instance's firmware (0: the firmware reports none)
  // The sessions' memory: `work_bytes` at MC address `work_gpu` and CPU physical address `work_physical`, page aligned, mapped through
  // `mapper`. Separate from the decode work memory.
  IRegisterMapper* mapper = nullptr;
  uint64_t work_gpu = 0, work_physical = 0, work_bytes = 0;
  uint64_t job_timeout_us = AmdVideoRing::kJobTimeoutUs;
  // AV1 (VCN 4+): the firmware's default CDF table, kEncodeAv1CdfBytes (see AmdVideoVcnEncodeTarget). Empty: AV1 stays on the CPU.
  // The engine keeps a copy.
  ConstByteView av1_default_cdf;
};

class AmdVideoVcnEncodeEngine {
 public:
  static constexpr uint32_t kSelfTestWidth = 64, kSelfTestHeight = 48, kSelfTestPictures = 3;
  static constexpr uint32_t kMaxSelfTestError = 160;   // mean squared luma error (about 26 dB)

  AmdVideoVcnEncodeEngine(allocators::IAllocator& allocator, driver::ITimeSource& time);
  ~AmdVideoVcnEncodeEngine();
  AmdVideoVcnEncodeEngine(const AmdVideoVcnEncodeEngine&) = delete;
  AmdVideoVcnEncodeEngine& operator=(const AmdVideoVcnEncodeEngine&) = delete;

  [[nodiscard]] EncodeEnable enable(const AmdVideoVcnEncodeConfig& config);
  // Every session made by create_encoder() must be closed first.
  void disable();
  bool ready() const { return __atomic_load_n(&ready_, __ATOMIC_ACQUIRE); }
  // Set up, and no job of a session or the self-test has failed to finish.
  bool running() const { return __atomic_load_n(&set_up_, __ATOMIC_ACQUIRE) && !__atomic_load_n(&wedged_, __ATOMIC_ACQUIRE); }
  uint32_t open_sessions() const { return __atomic_load_n(&open_sessions_, __ATOMIC_ACQUIRE); }
  const char* status() const { return __atomic_load_n(&status_, __ATOMIC_ACQUIRE); }

  // The codecs whose self-test passed (codec_mask bits: H.264, H.265, AV1); 0 when the engine is not ready.
  uint32_t codecs() const { return __atomic_load_n(&codecs_, __ATOMIC_ACQUIRE); }

  // A session on the engine, or none: not ready, wedged, the work memory taken by another session, a codec that is not ready, a picture
  // larger than the capability table's maximum for it, or a configuration the session refuses.
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config);

 private:
  enum class TestOutcome : uint8_t { Passed, Failed, Wedged };
  class Session;
  TestOutcome self_test(VideoCodec codec);
  void tear_down();
  void set_status(const char* text) { __atomic_store_n(&status_, text, __ATOMIC_RELEASE); }
  AmdVideoVcnEncodeTarget target();

  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  kernel::Mutex mutex_;
  AmdVideoVcnEncodeConfig config_;
  AmdVcnWorkMemory work_;
  CodecCap caps_h264_, caps_hevc_, caps_av1_;
  ByteBuffer av1_cdf_;           // the copy of AmdVideoVcnEncodeConfig::av1_default_cdf
  uint32_t codecs_ = 0;          // atomic
  uint32_t open_sessions_ = 0;   // atomic
  bool ready_ = false;           // atomic
  bool set_up_ = false;          // atomic
  bool wedged_ = false;          // atomic: written by sessions through AmdVideoVcnEncodeTarget::wedged
  const char* status_ = "encode engine not set up";   // atomic (a string literal)
};

}  // namespace hardware::amd_video
