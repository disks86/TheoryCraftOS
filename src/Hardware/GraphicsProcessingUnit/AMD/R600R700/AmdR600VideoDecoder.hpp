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

// The decoding sessions of an R600/R700's UVD (docs/Hardware/AMD/R600R700.md 13.2): what Mesa's r600 decoder sends the engine, sent by
// the kernel itself over AmdR600VideoEngine.
//
// AmdR600UvdStream is the part both codecs share: the buffers of the 13.2 table (four sets of message + feedback and bitstream in the
// GTT, the DPB in VRAM, and a decoding target per set, NV12 in VRAM where BAR 0 reaches it, with the linear layout of 13.2 "Decoding
// target layout"), cleared at creation; the create message sent and waited for (a failed submission is a failed create); per picture
// the slices copied into the set's bitstream buffer (grown when a picture needs more) and padded to 128 bytes, the decode message and
// the feedback size word written, the decode IB (message, DPB, bitstream, target, feedback, UVD_ENGINE_CNTL) submitted with a fence,
// and the rotation advanced so that the CPU fills set n + 1 while the engine still reads set n; a set is reused only after its fence;
// the destroy message at the end. The feedback area is never read back (as Mesa).
//
// AmdR600H264Decoder: the packets are access units (Annex B, or length-prefixed after an avcC record); H264StreamParser reads their
// syntax and h264::Dpb decides the order counts, the reference marking and the output order (the rules the CPU decoder uses), so the
// pictures come out in display order. The message carries the parameter sets and the references' frame numbers and order counts
// (13.2 "H.264 block"). A picture is read back from its target when it is output (or its set is reused), so the next one is parsed
// and sent while the engine decodes.
//
// AmdR600Vc1Decoder: the CPU decoder (Vc1Decoder) reads the sequence and picture headers, orders the pictures and keeps the output
// queue; through its offload interface it hands this class each picture's data, which the engine decodes (13.2 "VC-1 block") and
// the CPU reads back into the CPU decoder's picture at once (a skipped picture copies the one before it). A sequence the engine does
// not take (larger than 2048 x 1152, interlaced) is decoded on the CPU, whole sequences at a time.
//
// On these chips the engine takes H.264 baseline, constrained baseline, main and high and VC-1 simple, main and advanced, at most
// 2048 x 1152, into NV12. H.264 streams with field or MBAFF pictures are refused (the parser and DPB rules take progressive frames
// only); interlaced VC-1 sequences stay on the CPU (status file, open gaps).
//
// A job that does not finish within kVideoJobTimeoutUs wedges the session: its buffers go to the engine's quarantine, every later
// packet is Invalid (H.264) or decoded grey (VC-1); nothing falls back to the CPU in the middle of a stream, since the CPU decoder would
// not have the reference pictures. Each session is used by one thread at a time (IVideoDecoder's rule); sessions are independent.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600VideoEngine.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r600 {

class AmdR600UvdStream {
 public:
  AmdR600UvdStream(allocators::IAllocator& allocator, AmdR600VideoEngine& engine);
  ~AmdR600UvdStream();
  AmdR600UvdStream(const AmdR600UvdStream&) = delete;
  AmdR600UvdStream& operator=(const AmdR600UvdStream&) = delete;

  // Closes a stream that is open, then: the buffers for `width` x `height` pictures with `max_references` references, cleared, and
  // the create message. False when the size is outside 1 .. 2048 x 1152, memory ran out, or the engine refused or did not answer.
  [[nodiscard]] bool open(uvd_decode::Codec codec, uint32_t width, uint32_t height, uint32_t max_references);
  // The destroy message (when the engine still answers), then the buffers go.
  void close();
  bool is_open() const { return open_; }
  bool wedged() const { return wedged_; }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  const uvd_decode::Target& target() const { return target_; }
  uint32_t handle() const { return handle_; }

  // The set the next picture goes into, once the engine is done with it (its read-back, if any, comes first: see take()). -1: wedged.
  [[nodiscard]] int next_set();
  // The set next_set() will return, without waiting for it (-1: not open or wedged).
  int peek_set() const { return open_ && !wedged_ ? static_cast<int>(next_) : -1; }
  // The message of the next picture, cleared, for the codec to fill (kMessageBytes).
  ByteView message() { return message_.writable_view(); }
  // The DecodeCommon fields this stream knows (handle, frame counter, sizes, DPB, target, tile config) for a picture of `bitstream_bytes`
  // (already padded); the frame counter advances.
  uvd_decode::DecodeCommon common(uint64_t bitstream_bytes);
  // Copies the picture's slices (already padded to 128 bytes) into set `set`, writes message() and the feedback size word, and submits
  // the decode IB. False: the picture was not sent (the session may now be wedged).
  [[nodiscard]] bool send(int set, ConstByteView bitstream);
  // Waits for set `set`'s picture. False when it failed (and the session is then wedged).
  [[nodiscard]] bool finish(int set);
  // Reads the decoded picture of a finished set into an NV12 frame: `width` x `height` from (`x`, `y`) of the target.
  [[nodiscard]] bool read_nv12(int set, uint32_t x, uint32_t y, uint32_t width, uint32_t height, VideoFrameBuffer& frame);
  // The same into three planes (VC-1: the CPU decoder's I420 picture).
  [[nodiscard]] bool read_i420(int set, ArrayView<const ByteView> planes, ArrayView<const int> strides);
  bool pending(int set) const { return set >= 0 && set < int(uvd_decode::kBufferSets) && sets_[set].pending; }

  uint64_t pictures_sent() const { return sent_; }
  uint64_t bitstream_bytes(int set) const { return set >= 0 && set < int(uvd_decode::kBufferSets) ? sets_[set].bitstream.bytes() : 0; }

 private:
  struct Set {
    AmdR600VideoBuffer message;     // message at 0, feedback at kFeedbackOffset
    AmdR600VideoBuffer bitstream;
    AmdR600VideoBuffer target;
    amd_radeon::RingFence fence;
    bool pending = false;           // a decode was sent and not yet waited for
  };
  [[nodiscard]] bool session_message(bool create);
  [[nodiscard]] bool run(ArrayView<uint32_t> ib, ArrayView<const AmdR600VideoBuffer* const> relocs, amd_radeon::RingFence* fence);
  void wedge();
  void free_buffers(bool quarantine);

  AmdR600VideoEngine& engine_;
  uint64_t client_ = 0;
  uint32_t handle_ = 0;
  uvd_decode::Codec codec_ = uvd_decode::Codec::H264;
  uint32_t width_ = 0, height_ = 0;
  uint32_t dpb_bytes_ = 0;
  uint32_t tile_config_ = 0;
  uvd_decode::Target target_;
  Set sets_[uvd_decode::kBufferSets];
  AmdR600VideoBuffer dpb_;
  ByteBuffer message_, row_;
  uint32_t next_ = 0;               // the next set of the rotation
  uint32_t frame_counter_ = 0;
  uint64_t sent_ = 0;
  bool open_ = false;
  bool wedged_ = false;
};

// --- H.264

class AmdR600H264Decoder final : public IVideoDecoder {
 public:
  AmdR600H264Decoder(allocators::IAllocator& allocator, AmdR600VideoEngine& engine, const DecoderConfig& config);
  ~AmdR600H264Decoder();
  AmdR600H264Decoder(const AmdR600H264Decoder&) = delete;
  AmdR600H264Decoder& operator=(const AmdR600H264Decoder&) = delete;

  // Reads the avcC record; when it carries a sequence parameter set the stream opens for it now, so a stream the engine cannot take
  // is refused here and the caller can use the CPU. False when refused. An Annex B stream opens at its first picture.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override;
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override { return stats_; }

  const AmdR600UvdStream& stream() const { return stream_; }
  uint64_t pictures_decoded() const { return decoded_; }

  // What the engine can take of a sequence (13.2 "Availability" and the parser's limits).
  static bool takes(const h264::Sps& sps);
  // The H.264 block of the picture `first` starts (13.2): the parameter sets' values and the references marked when it starts.
  static bool fill_picture(const h264::ParameterSets& sets, const h264::Sps& sps, const h264::Pps& pps, const h264::SliceHeader& first,
                           int32_t top_poc, int32_t bottom_poc, ArrayView<const h264::PictureInfo* const> references,
                           uvd_decode::H264Picture* out);

 private:
  struct Pending {
    int set = -1;
    int slot = -1;
  };
  [[nodiscard]] bool configure(const h264::Sps& sps);
  void decode_picture(ConstByteView packet, ArrayView<const H264Slice> slices, int64_t pts);
  [[nodiscard]] bool gather(ConstByteView packet, ArrayView<const H264Slice> slices);
  // Reads back every picture still in the engine (all of them, or only the one of `set`).
  void complete(int set);
  void complete_all();
  [[nodiscard]] bool ensure_frame(int slot);
  void paint_grey(int slot);

  allocators::IAllocator& allocator_;
  AmdR600VideoEngine& engine_;
  DecoderConfig config_;
  AmdR600UvdStream stream_;
  H264StreamParser parser_;
  List<H264Slice> slices_;
  h264::Dpb dpb_;
  h264::PictureInfo infos_[h264::kMaxPictures];
  UniquePointer<VideoFrameBuffer> frames_[h264::kMaxPictures];
  Pending pending_[uvd_decode::kBufferSets];
  const h264::Sps* sps_ = nullptr;
  int mb_w_ = 0, mb_h_ = 0;
  uint32_t crop_x_ = 0, crop_y_ = 0, shown_w_ = 0, shown_h_ = 0;
  bool configured_ = false;
  bool waiting_for_idr_ = true;
  bool full_range_ = false;
  ByteBuffer bits_;
  VideoFrameBuffer out_;
  uint64_t decoded_ = 0;
  VideoCodecStatistics stats_;
};

// --- VC-1

class AmdR600Vc1Decoder final : public IVideoDecoder, private vc1::IOffload {
 public:
  AmdR600Vc1Decoder(allocators::IAllocator& allocator, AmdR600VideoEngine& engine, const DecoderConfig& config);
  ~AmdR600Vc1Decoder();
  AmdR600Vc1Decoder(const AmdR600Vc1Decoder&) = delete;
  AmdR600Vc1Decoder& operator=(const AmdR600Vc1Decoder&) = delete;

  // Gives the CPU decoder the sequence header of a Simple or Main profile stream (the codec configuration). False when the header is
  // not one the decoder takes. The engine's stream opens at the first picture, once its size is known.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Vc1; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override { cpu_.reset(); }
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  const AmdR600UvdStream& stream() const { return stream_; }
  uint64_t pictures_decoded() const { return decoded_; }

  // The VC-1 block of a sequence (13.2 "VC-1 block").
  static void fill_picture(const vc1::SequenceHeader& seq, uvd_decode::Vc1Picture* out);
  // What the engine takes of a sequence.
  static bool takes(const vc1::SequenceHeader& seq);

 private:
  bool accepts(const vc1::SequenceHeader& seq) override;
  bool decode_picture(const vc1::OffloadPicture& picture) override;
  [[nodiscard]] bool gather(const vc1::OffloadPicture& picture);

  AmdR600VideoEngine& engine_;
  DecoderConfig config_;
  AmdR600UvdStream stream_;
  Vc1Decoder cpu_;
  ByteBuffer bits_;
  VideoFrameBuffer out_;
  uint64_t decoded_ = 0, failed_ = 0;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::amd_r600
