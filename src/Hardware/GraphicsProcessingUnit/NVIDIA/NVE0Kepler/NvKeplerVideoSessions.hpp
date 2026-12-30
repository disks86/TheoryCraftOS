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

// MPEG-1/2 and VC-1 decode on the Kepler VP5 engines (docs/Hardware/Nvidia/NVE0Kepler.Video.md; status file L3c), on the core of
// NvKeplerVideoDecode.hpp.
//
// The CPU decoders (Mpeg2Decoder, Vc1Decoder) read every header, keep the reference pictures and the display order; through their offload
// interface they hand each picture (an MPEG frame or field, a VC-1 frame with both of its fields) to NvKeplerVdAnchorPictures, which runs
// it on the engines and writes the decoded picture back into the CPU decoder's frame, which then comes out cropped and converted like any
// other. For each picture:
//   1. the buffers of Video.md 4 for the coded size with two references (the anchors): two bitstream and two intermediate buffers used
//      by frame sequence number & 1, the reference buffer of three picture slots, the null slot and (VC-1) the temporary area, the
//      0x400-byte bit-plane buffer MSVLD writes, and one pair of MSPPP output surfaces; all VRAM of kind 0xfe;
//   2. the engine slot: a second field goes into its first field's slot; any other picture takes a slot that none of the pictures the CPU
//      decoder still holds as anchors (or this picture predicts from) lives in, so a slot is reused only when its picture is no longer
//      referenced (Video.md 6.3); a VC-1 skipped picture shares the slot of the picture it repeats and nothing is sent;
//   3. the bitstream buffer: BSP picture parameters (5.2), stream parameters (5.1), VP picture parameters (6.2), a cleared status area, the
//      picture's units back to back as the stream has them (MPEG slices with their start codes; VC-1 Advanced profile units with theirs,
//      a frame given without one gets the frame start code 00 00 01 0D; VC-1 Main profile frames as stored) and the end sequence;
//   4. BSP (5.4, the real unit count in the command word) on MSVLD, VP (6.3: forward reference in entry 0, backward in entry 1; a missing
//      forward reference lets the backward one move up, a missing entry takes the one before it or the null slot) on MSPDEC behind BSP's
//      fence, PPP (8; VC-1 with PQUANT << 11 at 0x0400) on MSPPP behind VP's, all through host acquires (10.8), then waits for PPP;
//   5. reads the rows of the field(s) the picture decoded back from the output surfaces (a kinded BAR1 view) into the frame: luma as it
//      is, the interleaved chroma split into Cb and Cr; the firmware's status area (7): a parse status other than 2 or a VP status above 1
//      is counted (the picture, concealed by the firmware, is kept).
// A picture the engines cannot take (out of VRAM, a stream longer than the 24-bit length, the core closed or lost, a reference slot
// that holds nothing) is left grey by the CPU decoder and counted. A stream outside the engines' limits (Video.md 9: VC-1 wider or taller
// than 2048 or above 8190 macroblocks, MPEG beyond 4032 x 4048, VC-1 Simple profile which the firmware's VP command refuses, 4:2:2) is
// decoded by the CPU decoder itself, whole sequences at a time; the session's statistics() say so through cpu_sequences().
//
// Locking as for the H.264 session: every call takes the core's lease; the core closing (engine_closed) forgets the buffers and resets the
// CPU decoder, which starts again at the next sequence header and intra picture.
//
// Never run on hardware: only FakeNvKeplerVp, written from the document, has run these sequences. The order of the 64 quantiser matrix
// bytes the firmware wants is not documented; they go by position (row * 8 + column), see the status file.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideoDecode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVp.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::nv_kepler {

// The engine side of an MPEG-1/2 or VC-1 session (see the top of this file). Every call is made with the core's lease held.
class NvKeplerVdAnchorPictures {
 public:
  static constexpr uint32_t kPool = 16;          // pool entries of the CPU decoder a request may name (both decoders keep 10)
  static constexpr uint32_t kReferences = 2;     // the two anchors (Video.md 9)
  static constexpr uint32_t kSlots = kReferences + 1;

  struct Request {
    NvKeplerVpCodec codec = NvKeplerVpCodec::Mpeg2;
    const NvKeplerVpMpeg12Picture* mpeg = nullptr;   // MPEG-1/2
    const NvKeplerVpVc1Picture* vc1 = nullptr;       // VC-1
    uint32_t pquant = 0;                             // VC-1: PQUANT for MSPPP (8 step 2)
    ArrayView<const ConstByteView> units;            // the picture's stream, back to back
    int target = -1, forward = -1, backward = -1;    // pool entries of the CPU decoder (-1: none)
    int keep[2] = {-1, -1};                          // the anchors the CPU decoder still holds
    bool second_field = false;                       // the target's slot holds the first field
    bool skipped = false;                            // VC-1: a repeat of the forward reference (the CPU decoder copied it)
    uint8_t rows = 3;                                // which frame rows the picture decoded: 1 the top field's, 2 the bottom's, 3 all
    ByteView plane[3];                               // the CPU decoder's frame (8-bit I420, whole macroblocks)
    uint32_t stride[3] = {0, 0, 0};
  };

  NvKeplerVdAnchorPictures(allocators::IAllocator& allocator, NvKeplerVdCore& core);
  NvKeplerVdAnchorPictures(const NvKeplerVdAnchorPictures&) = delete;
  NvKeplerVdAnchorPictures& operator=(const NvKeplerVdAnchorPictures&) = delete;

  // Whether a stream of this codec and size fits the engines (Video.md 9; MPEG: the width as whole macroblocks).
  static bool fits(NvKeplerVpCodec codec, uint32_t width, uint32_t height);
  // The layout for a coded size: true when it is the one in place, or a new one was made (the old buffers and pictures go).
  [[nodiscard]] bool configure(NvKeplerVpCodec codec, uint32_t width, uint32_t height);
  // One picture (see the top of this file). Ok: the frame's rows were written.
  [[nodiscard]] NvKeplerStatus decode(const Request& request);
  void release();   // the buffers back to the core, once the engines are done with them
  void forget();    // the core closed: its buffers are gone with it
  void drop_pictures();   // no pool entry has an engine picture any more (the CPU decoder was reset)

  uint64_t decoded() const { return decoded_; }
  uint64_t error_reports() const { return error_reports_; }
  const NvKeplerVpLayout& layout() const { return layout_; }
  bool configured() const { return configured_; }

 private:
  [[nodiscard]] NvKeplerStatus ensure_buffers(uint64_t stream_bytes);
  [[nodiscard]] bool engine_slot(const Request& request, uint32_t* slot);
  [[nodiscard]] NvKeplerStatus run(const Request& request, uint32_t slot, uint32_t pair, uint64_t stream_bytes);
  [[nodiscard]] NvKeplerStatus read_back(const Request& request);
  int engine_of(int pool) const;
  void unmap_slot(uint32_t slot);

  NvKeplerVdCore& core_;
  NvKeplerVpLayout layout_;
  NvKeplerVpOutput output_;
  bool configured_ = false, buffers_ = false;
  uint32_t generation_ = 0;
  NvKeplerVdArea bitstream_[2], intermediate_[2], reference_, bitplane_, luma_, chroma_;
  int8_t engine_of_[kPool];        // the engine slot holding each pool entry's picture (-1: none)
  bool slot_ready_[kSlots] = {};   // the slot holds a picture the engines decoded
  uint32_t sequence_ = 0;          // frame sequence numbers
  List<uint8_t> row_;              // one interleaved chroma row
  uint64_t decoded_ = 0, error_reports_ = 0;
};

// An MPEG-1 or MPEG-2 decode session (IVideoDecoder) on Mpeg2Decoder with the engines as its offload.
class NvKeplerMpeg12Decoder final : public IVideoDecoder, private mpeg2::IOffload, private INvKeplerVdSession {
 public:
  NvKeplerMpeg12Decoder(allocators::IAllocator& allocator, const SharedPointer<NvKeplerVdCore>& core, const DecoderConfig& config);
  ~NvKeplerMpeg12Decoder();
  NvKeplerMpeg12Decoder(const NvKeplerMpeg12Decoder&) = delete;
  NvKeplerMpeg12Decoder& operator=(const NvKeplerMpeg12Decoder&) = delete;

  // Joins the core. False for a codec configuration (MPEG has none: the headers are in the stream), an output format that does not
  // exist, a closed core.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Mpeg2; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override;
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  uint64_t pictures_decoded() const { return engine_.decoded(); }   // run on the engines (a field is a picture)
  uint64_t pictures_failed() const { return failed_; }               // left grey
  uint64_t error_reports() const { return engine_.error_reports(); }
  uint64_t cpu_sequences() const { return cpu_sequences_; }          // sequences the engines could not take, decoded on the CPU

 private:
  bool accepts(const mpeg2::SequenceHeader& seq) override;
  bool decode_picture(const mpeg2::OffloadPicture& picture) override;
  void engine_closed() override;

  SharedPointer<NvKeplerVdCore> core_;
  DecoderConfig config_;
  Mpeg2Decoder cpu_;
  NvKeplerVdAnchorPictures engine_;
  bool attached_ = false;
  uint64_t failed_ = 0, cpu_sequences_ = 0;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

// A VC-1 (Main and Advanced profile) decode session (IVideoDecoder) on Vc1Decoder with the engines as its offload. Simple profile, range
// reduction and range mapping streams are decoded by the CPU decoder.
class NvKeplerVc1Decoder final : public IVideoDecoder, private vc1::IOffload, private INvKeplerVdSession {
 public:
  NvKeplerVc1Decoder(allocators::IAllocator& allocator, const SharedPointer<NvKeplerVdCore>& core, const DecoderConfig& config);
  ~NvKeplerVc1Decoder();
  NvKeplerVc1Decoder(const NvKeplerVc1Decoder&) = delete;
  NvKeplerVc1Decoder& operator=(const NvKeplerVc1Decoder&) = delete;

  // Joins the core; Simple and Main profile: reads the sequence header (STRUCT_C) of the codec configuration with the container's size.
  // False for a header the CPU decoder does not take, an output format that does not exist, a closed core.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Vc1; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override;
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  uint64_t pictures_decoded() const { return engine_.decoded(); }
  uint64_t pictures_failed() const { return failed_; }
  uint64_t error_reports() const { return engine_.error_reports(); }
  uint64_t cpu_sequences() const { return cpu_sequences_; }

 private:
  bool accepts(const vc1::SequenceHeader& seq) override;
  bool decode_picture(const vc1::OffloadPicture& picture) override;
  void engine_closed() override;

  SharedPointer<NvKeplerVdCore> core_;
  DecoderConfig config_;
  Vc1Decoder cpu_;
  NvKeplerVdAnchorPictures engine_;
  List<ConstByteView> units_;
  bool attached_ = false;
  uint64_t failed_ = 0, cpu_sequences_ = 0;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

// Whether an output format is one the sessions deliver (BGRA, I420, NV12).
bool nvk_vd_output_supported(PixelFormat format);

}  // namespace hardware::nv_kepler
