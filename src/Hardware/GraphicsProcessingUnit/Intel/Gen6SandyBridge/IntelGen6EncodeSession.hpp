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

// The AVC encoding session on the Sandy Bridge video ring (docs/Hardware/Intel/Gen6SandyBridge.Video.md sections 1 and 5): the
// hardware::IVideoEncoder of IntelGen6VideoCodec for H.264.
//
// Per picture:
//  1. the picture is converted to I420 and written, padded to whole macroblocks by repeating its last column and row, into the source
//     surface: NV12 in Y-major tiles (the layout of the decode surfaces, IntelGen6Mfx.hpp), with the CPU-side swizzle of 9.6;
//  2. the macroblock records of 5.1 are made on the CPU by the Intra16x16 mode decision of IntelGen6Encode.hpp (the VME message is not
//     public, section 6) and written into the VME output buffer;
//  3. the second-level slice batch (5.3) is built: per slice its state, the parameter sets in front of the first slice of an IDR
//     picture, the slice header, one PAK object per macroblock and the tail; then the reads of the status registers (5.5) into the
//     status block in the coded buffer's header;
//  4. the first-level batch (5.2) runs on the video ring through IIntelGen6VideoEngine and is waited for;
//  5. the status block gives the frame's size; the rate control of 5.6 accepts the picture or has it encoded again at another QP;
//  6. the coded bytes (an Annex B access unit: the inserted headers carry their start codes) are copied out as the picture's packet.
//
// The stream: Constrained Baseline (CAVLC) or Main (CABAC) by the options, every picture intra (IDR every `keyframe_interval` pictures,
// I pictures with nal_ref_idc 3 between them), slices of whole macroblock rows, pic_order_cnt_type 2. P and B pictures are not made:
// the inter record's motion-vector half (the 128 bytes of 5.1's 160-byte inter record) is not described anywhere public, so the PAK
// cannot be given vectors from the CPU (status file, open gaps).
//
// Failures: a picture the engine did not encode (a hang that the engine path recovered, a failed request, a status block that makes no
// sense, a coded size beyond the buffer) is refused (Invalid) and counted in statistics().errors; the next picture is an IDR picture,
// so the stream stays decodable. Once the engine is gone (the instance stopped, the GPU wedged) every picture is refused.
//
// Threading: a session is used by one thread at a time (IVideoEncoder); several sessions may run at once.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Encode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6EncodeSyntax.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoEncoder.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_gen6 {

struct Gen6AvcEncoderOptions {
  bool cabac = false;                         // Main profile with CABAC; else Constrained Baseline with CAVLC
  AvcRateConfig rate;                         // CQP, CBR or VBR (5.6); fps are taken from the encoder configuration
  uint32_t rows_per_slice = 0;                // macroblock rows per slice (0: one slice per picture)
  uint32_t keyframe_interval = 1;             // an IDR picture every this many pictures (0: 1)
  uint32_t disable_deblocking_filter_idc = 0; // 0 to 2, every slice
  int32_t slice_alpha_c0_offset_div2 = 0, slice_beta_offset_div2 = 0;   // -6 to 6
};
// What an EncoderConfig asks for: CQP with the QP the CPU encoder takes for the same quality (51 - quality * 0.45, at least 6), one
// slice, the configuration's keyframe interval.
Gen6AvcEncoderOptions avc_encoder_options(const EncoderConfig& config);
[[nodiscard]] bool avc_encoder_options_valid(const Gen6AvcEncoderOptions& options);

// The sizes the session allocates for a picture of `w` x `h` macroblocks: the coded buffer (the 4 KiB header, then 400 bytes per
// macroblock, the most a conforming macroblock may take (A.3.1, MaxMbBits 3200 for 8-bit 4:2:0), plus 64 KiB for the headers and
// the tails, in whole pages).
uint64_t avc_coded_buffer_bytes(uint32_t width_mbs, uint32_t height_mbs);

// Where the last refused picture failed (for the boot log and the tests).
enum class Gen6AvcEncodeFailure : uint8_t {
  None,
  NotPrepared,     // prepare() did not succeed
  BadFrame,        // a frame of another size, or planes the conversion refused
  EngineGone,      // the engine cannot take work, or was attached to a GT anew
  Upload,          // the source surface or the records could not be written
  Slices,          // the slice headers did not build (no memory)
  SliceBatch,      // the second-level batch did not build (no memory for it, an argument the document refuses)
  PakBatch,        // the first-level batch did not build
  Run,             // the engine did not run the batch (hang, failed request)
  Status,          // the status block reports no frame, or more than the buffer holds
  Bitstream,       // the coded bytes do not start with a start code, or no memory for the packet
};

class IntelGen6AvcEncoder final : public IVideoEncoder {
 public:
  IntelGen6AvcEncoder(allocators::IAllocator& allocator, IIntelGen6VideoEngine& engine, const EncoderConfig& config,
                      const Gen6AvcEncoderOptions& options);
  ~IntelGen6AvcEncoder();
  IntelGen6AvcEncoder(const IntelGen6AvcEncoder&) = delete;
  IntelGen6AvcEncoder& operator=(const IntelGen6AvcEncoder&) = delete;

  // Checks the configuration (H.264, even sizes of 2 to 2048, a frame rate, a level that holds the stream, valid options), writes the
  // parameter sets and allocates every buffer of the stream. False when one of them fails.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  // Full while the last packet has not been received; Invalid for a picture of another size, before prepare(), or one the engine did
  // not encode (see the header comment).
  SubmitResult submit(const VideoFrame& frame) override;
  bool receive(VideoPacket* packet) override;
  void flush() override {}   // nothing is held back: every picture is intra and coded at submit()
  VideoCodecStatistics statistics() const override { return stats_; }

  // For the tests and the boot log.
  uint64_t encodes() const { return encodes_; }        // batches run (a re-encode counts again)
  uint64_t reencodes() const { return reencodes_; }
  uint32_t last_qp() const { return last_qp_; }
  uint32_t slice_count() const { return slice_count_; }
  Gen6AvcEncodeFailure last_failure() const { return failure_; }
  const AvcRateState& rate() const { return rate_; }
  ConstByteView parameter_sets() const { return parameter_sets_.view(); }   // SPS and PPS, Annex B, escaped (for a container)

 private:
  [[nodiscard]] bool allocate_buffers();
  uint64_t direct_field_bytes() const;
  void release_buffers();
  [[nodiscard]] bool upload(const VideoFrame& i420);
  [[nodiscard]] bool build_slices(bool idr, uint32_t qp);
  [[nodiscard]] bool run_once(bool idr, uint32_t qp, AvcEncodeStatus* status);
  [[nodiscard]] bool encode_picture(const VideoFrame& i420, int64_t pts_us);

  allocators::IAllocator& allocator_;
  IIntelGen6VideoEngine& engine_;
  EncoderConfig config_;
  Gen6AvcEncoderOptions options_;
  AvcStreamConfig stream_;
  AvcEncodePicture picture_;
  MfxEncodeSizes sizes_;
  MfxSurfaceLayout layout_;
  AvcCodedLayout coded_;
  uint32_t generation_ = 0;
  bool prepared_ = false;

  Gen6VideoBuffer source_, reconstructed_, intra_row_, deblocking_row_, bsd_row_, mb_status_, stream_out_, direct_mv_, vme_output_,
      coded_buffer_, pak_batch_, slice_batch_;

  AvcHeaderNal sps_, pps_, scratch_;
  ByteBuffer parameter_sets_;
  ByteBuffer slice_headers_;           // every slice header of the picture, one after the other
  List<uint64_t> header_offsets_;      // where each starts in slice_headers_
  List<uint32_t> header_bits_;
  List<AvcInsert> inserts_;
  List<AvcPakSlice> slices_;
  ByteBuffer luma_;                    // the padded luma plane the mode decision reads
  ByteBuffer chroma_row_;              // one interleaved chroma row
  VideoFrameBuffer i420_;

  AvcRateState rate_;
  uint32_t frame_num_ = 0, idr_pic_id_ = 0, since_idr_ = 0;
  bool force_idr_ = true;
  ByteBuffer packet_;
  bool packet_ready_ = false;
  int64_t packet_pts_ = 0;
  bool packet_key_ = false;
  VideoCodecStatistics stats_;
  uint64_t encodes_ = 0, reencodes_ = 0;
  uint32_t last_qp_ = 0, slice_count_ = 0;
  Gen6AvcEncodeFailure failure_ = Gen6AvcEncodeFailure::None;
};

}  // namespace hardware::intel_gen6
