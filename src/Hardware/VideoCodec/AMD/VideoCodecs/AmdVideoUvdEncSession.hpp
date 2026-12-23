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

// H.265 encode sessions on the UVD-ENC encoder of UVD 6.3 (Polaris 10/11/12, VegaM, firmware 1.130.16 or newer) and UVD 7 (Vega 10/12/20)
// (docs/Hardware/AMD/VideoCodecs.md 1.3, 8.3, 9.3, 10.5, 10.6; VideoCodecs.EncodeCommands.md parts 2 and 3, `radeon_uvd_enc.c`), written
// over the UVD-ENC task builder of AmdVideoEncodeTasks (U2), for AmdVideoUvdCodecDevice.
//
// A session (AmdVideoUvdEncEncoder) owns the engine's encode work memory while it is open: the session buffer (128 KiB), the
// reconstructed-picture buffer (two pictures), the input picture (limited-range NV12, the pitch aligned to 256 bytes, the session's aligned
// height), the bitstream buffer, the feedback buffer and the IB. Each task is written into the IB and run on the instance's first UVD-ENC
// ring through AmdVideoRing (`IB_VM, vmid 0, lo, hi, len`, FENCE + TRAP), its fence waited on through the ITimeSource.
//
// - The first picture opens the firmware session (the begin task of 10.6): session info (the interface version 1.1), task info,
//   OP_INITIALIZE, session init (the size aligned to 64 x 16 and its padding, no pre-encode), slice control (one slice of every coding tree
//   block), spec misc (minimum coding block 8, no AMP, no strong intra smoothing, no constrained intra, cabac_init_flag 0, half and quarter
//   sample motion), deblocking (on, offsets 0, not across slices), one temporal layer, rate control NONE, quality (no VBAQ, no scene-change
//   detection), the layer's RC layer init (the frame rate) and per-picture rate control, OP_INIT_RC, OP_INIT_RC_VBV_BUFFER_LEVEL. Closing
//   the session sends OP_CLOSE_SESSION.
// - Every picture is one encode task: [the layer's per-picture rate control when the quantiser changes], the layer select, the slice header
//   template of AmdVideoHevcHeaders (its VCN instruction ids written as the RENC_UVD_HEADER_INSTRUCTION_* of part 1), the encode params
//   (I or P, the input planes, linear, the reference and the reconstructed slot), the context (linear, the slots' offsets), the bitstream
//   and feedback buffers, intra refresh off, the balanced preset and OP_ENCODE. Pictures are IDR (every `keyframe_interval` pictures, the
//   first, and the one after a task that failed) or P pictures referring to the picture before, whose reconstruction is in the other slot.
// - The quantiser comes from the quality (1 .. 100 -> 51 .. 15), P pictures two steps coarser; the per-picture packet is sent again with
//   its layer select whenever the picture's quantiser differs from the one the firmware has.
// - Output: on an IDR picture the VPS, SPS and PPS the session writes (AmdVideoHevcHeaders: the stream the template describes), then the
//   slice NAL unit the engine wrote, at the offset and of the size the feedback gives (radeon_uvd_enc_feedback_t: status 0, has_bitstream,
//   bitstream_size - extra_bytes, read by read_uvd_enc_feedback). A feedback without data fails the picture.
// - The reconstructed pictures are laid out as 9.3 gives them for the VCN encoder (the document has no UVD-ENC rule of its own: status
//   file, open gaps): pitch = the aligned width rounded up to 256, luma = pitch x max(256, the height aligned to 64) rounded to 256, the
//   interleaved chroma half of that, chroma pitch = pitch, one picture after the other.
//
// A task whose job the ring refused, or whose feedback is unusable, fails that picture (Invalid; the next picture is an IDR); a job that
// never finished marks the session wedged: every later picture is Invalid, and the engine takes no new session until it is enabled again.
//
// AmdVideoUvdEncEngine runs the sessions of one UVD instance: enable() checks the chip (UVD-ENC with this firmware, 8.3) and its capability
// table (H.265 encoding and its size limit, 1.3), takes the ring and the work memory, and runs the self-test: three pictures (an IDR and
// two P pictures of a moving square) through the engine and back through the CPU's H.265 decoder, each within kMaxSelfTestError of its
// source (mean squared luma error).
//
// Thread safety: enable(), disable() and create_encoder() take the engine's kernel::Mutex; a session is used by one thread at a time
// (IVideoEncoder's rule) and only one session holds the work memory (AmdVcnWorkMemory's lease).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnWorkMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodeSelfTest.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodeTasks.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoHevcHeaders.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoSurfaces.hpp"
#include "Hardware/VideoCodec/IVideoEncoder.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_video {

namespace encode {
// The UVD-ENC form of a slice-header packet the VCN header writers made (the same template, the instruction ids of part 1:
// RENCODE_HEADER_INSTRUCTION_* / RENCODE_HEVC_HEADER_INSTRUCTION_* -> RENC_UVD_HEADER_INSTRUCTION_*). False for an instruction UVD-ENC
// does not have.
[[nodiscard]] bool uvd_enc_slice_header(const VcnEncSliceHeader& vcn, UvdEncSliceHeader* out);
}  // namespace encode

// What a session runs on.
struct AmdVideoUvdEncTarget {
  AmdVideoRing* ring = nullptr;            // the instance's UVD-ENC ring 0: flavor UvdEncode, attached
  driver::ITimeSource* time = nullptr;
  AmdVcnWorkMemory* memory = nullptr;      // configured; GPU addresses below 2^40 (the UVD memory controller's reach)
  uint32_t interface_version = encode::kUvdEncFwInterfaceVersion;
  uint64_t job_timeout_us = AmdVideoRing::kJobTimeoutUs;
  bool* wedged = nullptr;                  // optional: set (atomically) when a job of the session never finished
};

class AmdVideoUvdEncEncoder final : public IVideoEncoder {
 public:
  static constexpr uint64_t kSessionBytes = 128 * 1024;
  static constexpr uint64_t kFeedbackBytes = 4096;
  static constexpr uint32_t kFeedbackBufferSize = 16;           // the feedback packet's buffer and data sizes (as for VCN)
  static constexpr uint32_t kFeedbackDataSize = 40;
  static constexpr uint32_t kIbDwords = 1024;                   // the largest task (the encode task, about 230 dwords) with room
  static constexpr uint32_t kReconstructedPictures = 2;
  static constexpr uint32_t kMinBitstreamBytes = 64 * 1024;
  static constexpr uint32_t kNoReference = 0xFFFFFFFFu;
  static constexpr uint32_t kPQuantiserStep = 2;
  static constexpr uint64_t kMaxGpuAddress = 1ull << 40;

  AmdVideoUvdEncEncoder(allocators::IAllocator& allocator, const AmdVideoUvdEncTarget& target, const EncoderConfig& config);
  ~AmdVideoUvdEncEncoder();
  AmdVideoUvdEncEncoder(const AmdVideoUvdEncEncoder&) = delete;
  AmdVideoUvdEncEncoder& operator=(const AmdVideoUvdEncEncoder&) = delete;

  // Checks the configuration (H.265; even sizes of at least 16 x 16 that the session can align; I420, NV12 or BGRA input; a frame rate),
  // takes the work memory's lease and lays out the buffers. False: refused, nothing held.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Hevc; }
  SubmitResult submit(const VideoFrame& frame) override;
  bool receive(VideoPacket* packet) override;
  void flush() override {}
  VideoCodecStatistics statistics() const override { return stats_; }

  bool session_open() const { return open_; }
  bool wedged() const { return wedged_; }
  uint64_t pictures_encoded() const { return encoded_; }
  uint32_t quantiser_i() const { return qp_i_; }
  uint32_t quantiser_p() const { return qp_p_; }
  uint64_t rate_control_updates() const { return rc_updates_; }
  // The reconstructed-picture layout (for tests): the pitch, one plane's bytes, slot i's luma offset in the DPB.
  uint32_t dpb_pitch() const { return pitch_; }
  uint64_t dpb_slot_luma(uint32_t slot) const { return slot < kReconstructedPictures ? uint64_t{slot} * slot_bytes_ : 0; }

 private:
  struct Scratch;
  [[nodiscard]] bool open_session();
  void close_session();
  [[nodiscard]] bool run_task(uint32_t dwords);
  // The frame in yuv_ written to the input surface; false when the staging buffer could not be allocated (nothing written).
  [[nodiscard]] bool pack_input();
  [[nodiscard]] bool fill_picture(bool idr, uint32_t slot, uint32_t qp, uint32_t since);
  void fill_layer(encode::UvdEncLayer& layer, uint32_t qp) const;
  encode::UvdEncTaskHeader task_header();

  allocators::IAllocator& allocator_;
  AmdVideoUvdEncTarget target_;
  EncoderConfig config_;
  encode::HevcStreamParams headers_;
  EncodeSessionSize size_;
  uint32_t pitch_ = 0, rec_height_ = 0;
  uint64_t luma_bytes_ = 0, slot_bytes_ = 0;
  uint32_t input_pitch_ = 0;
  uint64_t input_chroma_ = 0;
  uint32_t bitstream_bytes_ = 0;
  AmdVcnWorkMemory::Piece session_, dpb_piece_, input_, bitstream_, feedback_, ib_;
  bool leased_ = false, open_ = false, wedged_ = false;
  VideoFrameBuffer yuv_;
  UniquePointer<Scratch> scratch_;
  ByteBuffer scratch_buffer_, out_;
  uint8_t parameter_sets_[encode::kHevcMaxParameterSetBytes] = {};
  uint32_t parameter_set_bytes_ = 0;

  uint32_t qp_i_ = 0, qp_p_ = 0;
  uint32_t sent_qp_ = 0;
  uint64_t rc_updates_ = 0;
  bool reference_valid_ = false;
  uint32_t reference_slot_ = 0;
  bool force_idr_ = true;
  uint32_t gop_position_ = 0, since_idr_ = 0, task_id_ = 0;
  bool pending_ = false, key_ = false;
  int64_t pts_ = 0;
  uint64_t encoded_ = 0;
  VideoCodecStatistics stats_;
};

struct AmdVideoUvdEncConfig {
  Chip chip = Chip::Count;                 // the chip (its UVD-ENC rule and capability table)
  UvdFirmwareVersion firmware;             // the UVD firmware's version word, decoded (8.3)
  AmdVideoRing* ring = nullptr;            // started and attached: UVD-ENC ring 0 of the instance, flavor UvdEncode
  // The sessions' memory: `work_bytes` at MC address `work_gpu` and CPU physical address `work_physical`, page aligned, mapped through
  // `mapper`. Separate from the decode and VCE work memory.
  IRegisterMapper* mapper = nullptr;
  uint64_t work_gpu = 0, work_physical = 0, work_bytes = 0;
  uint64_t job_timeout_us = AmdVideoRing::kJobTimeoutUs;
};

class AmdVideoUvdEncEngine {
 public:
  static constexpr uint32_t kSelfTestWidth = 64, kSelfTestHeight = 48, kSelfTestPictures = 3;
  static constexpr uint32_t kMaxSelfTestError = 160;   // mean squared luma error (about 26 dB)

  AmdVideoUvdEncEngine(allocators::IAllocator& allocator, driver::ITimeSource& time);
  ~AmdVideoUvdEncEngine();
  AmdVideoUvdEncEngine(const AmdVideoUvdEncEngine&) = delete;
  AmdVideoUvdEncEngine& operator=(const AmdVideoUvdEncEngine&) = delete;

  [[nodiscard]] EncodeEnable enable(const AmdVideoUvdEncConfig& config);
  // Every session made by create_encoder() must be closed first.
  void disable();
  bool ready() const { return __atomic_load_n(&ready_, __ATOMIC_ACQUIRE); }
  bool running() const { return __atomic_load_n(&set_up_, __ATOMIC_ACQUIRE) && !__atomic_load_n(&wedged_, __ATOMIC_ACQUIRE); }
  uint32_t open_sessions() const { return __atomic_load_n(&open_sessions_, __ATOMIC_ACQUIRE); }
  const char* status() const { return __atomic_load_n(&status_, __ATOMIC_ACQUIRE); }
  // Set up at least once (the device's summary names the engine then).
  bool configured() const { return __atomic_load_n(&configured_, __ATOMIC_ACQUIRE); }

  // An H.265 session on the engine, or none: not ready, wedged, the work memory taken by another session, another codec, a picture larger
  // than the capability table's maximum, or a configuration the session refuses.
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config);

 private:
  enum class TestOutcome : uint8_t { Passed, Failed, Wedged };
  class Session;
  TestOutcome self_test();
  AmdVideoUvdEncTarget target();
  void tear_down();
  void set_status(const char* text) { __atomic_store_n(&status_, text, __ATOMIC_RELEASE); }

  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  kernel::Mutex mutex_;
  AmdVcnWorkMemory work_;
  AmdVideoUvdEncConfig config_;
  CodecCap caps_;
  uint32_t open_sessions_ = 0;   // atomic
  bool ready_ = false;           // atomic
  bool set_up_ = false;          // atomic
  bool wedged_ = false;          // atomic: a job never finished
  bool configured_ = false;      // atomic
  const char* status_ = "encode engine not set up";   // atomic (a string literal)
};

}  // namespace hardware::amd_video
