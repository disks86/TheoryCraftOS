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

// Decoding sessions on the Sandy Bridge video engine (docs/Hardware/Intel/Gen6SandyBridge.Video.md sections 1 to 3): the
// hardware::IVideoDecoder sessions of IntelGen6VideoCodec.
//
// A session reads the stream's syntax with the CPU decoder's own parsers (the parts of a decoder that do not depend on how pixels are
// made), so the engine and the CPU decoder see a stream the same way:
//  - H.264 (IntelGen6AvcDecoder): H264StreamParser for the parameter sets and slice headers, h264::Dpb for order counts, reference
//    marking, frame-number gaps, the reference lists of every slice and the output order. Per picture the job of IntelGen6Decode.hpp
//    is filled from them: the 3.3 frame-store table, the direct-mode buffers and order counts, the reference lists as frame-store
//    entries, the explicit weights, the scaling lists, and every slice in its own page of the slice-data buffer;
//  - MPEG-2 (IntelGen6Mpeg2Decoder): the CPU decoder with the engine as its offload (mpeg2::IOffload): it keeps the headers, the
//    reference pictures and the output order, and hands each picture's slices to the engine, which decodes into the surface of the
//    picture's slot; the result is copied into the CPU decoder's frame.
//
// Memory (3.2): one surface per picture slot, NV12 in Y-major tiles (IntelGen6Mfx.hpp's layout), with its direct-mode motion vectors
// for AVC; the row stores of 3.2 per stream; the slice data and the batch grown as needed. A picture is read back from the tiled
// surface with the CPU-side swizzle of 9.6 (the Y mode: bit 6 ^= bit 9), cropped, and converted to the session's pixel format.
//
// Failures: a picture the engine could not decode (a batch the document refuses, a hang that the engine path recovered, a failed
// request) is shown mid-grey and counted in statistics().errors; the stream continues with the next picture, as the CPU decoder
// does with what it cannot decode. When the engine is gone (the GT stopped or wedged) every later packet is Invalid. Nothing
// switches to the CPU in the middle of an H.264 stream (the CPU decoder would not have the reference pictures); an MPEG-2 stream the
// engine does not take (MPEG-1, 4:2:2, wider than 2048) is decoded by the CPU decoder whole, from its sequence header on.
//
// Threading: a session is used by one thread at a time (IVideoDecoder); several sessions may run at once on different threads (the
// engine has no state between batches, 2.2).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Decode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen6 {

// ---------------------------------------------------------------- the Y-tiled NV12 surface (1, 3.2; main document 9.6, 9.7)

// The byte offset of byte `x` of row `y` in a Y-tiled surface of `pitch` bytes per row (a multiple of 128), with the CPU-side swizzle.
uint64_t y_tiled_offset(uint32_t pitch, intel_mem::Swizzle swizzle, uint32_t x, uint32_t y);
// Copies `out.size()` bytes of row `y` from byte `x` on out of / into a Y-tiled surface. False when the row or the bytes lie outside
// `surface` or beyond the pitch.
[[nodiscard]] bool read_y_tiled(ConstByteView surface, uint32_t pitch, intel_mem::Swizzle swizzle, uint32_t x, uint32_t y, ByteView out);
[[nodiscard]] bool write_y_tiled(ByteView surface, uint32_t pitch, intel_mem::Swizzle swizzle, uint32_t x, uint32_t y, ConstByteView in);

// Where the picture goes when it is read back: I420 planes (any strides), the visible rectangle of the decoded picture, and which
// rows (a field picture writes every second row of the frame).
struct Gen6PlanarTarget {
  ByteView plane[3];
  uint32_t stride[3] = {0, 0, 0};
  uint32_t width = 0, height = 0;      // luma samples to copy
  uint32_t crop_x = 0, crop_y = 0;     // where they start in the decoded picture (even numbers)
  uint32_t first_row = 0, row_step = 1;   // 0 / 1: every row; a field: 0 or 1, and 2
  bool grey_chroma = false;            // monochrome: the chroma planes are mid-grey
};

// ---------------------------------------------------------------- the buffers of one stream

class IntelGen6VideoBuffers {
 public:
  static constexpr uint32_t kSlots = 18;   // h264::kMaxPictures (MPEG-2 uses its pool of 10)

  IntelGen6VideoBuffers(IIntelGen6VideoEngine& engine, allocators::IAllocator& allocator)
      : engine_(engine), allocator_(allocator), generation_(engine.generation()) {}
  ~IntelGen6VideoBuffers();
  IntelGen6VideoBuffers(const IntelGen6VideoBuffers&) = delete;
  IntelGen6VideoBuffers& operator=(const IntelGen6VideoBuffers&) = delete;

  // A stream of `w` x `h` macroblocks (1 to 128 each): the surface layout, the row stores and bit plane of 3.2 (allocated here), the
  // surfaces of the previous size freed. False (and nothing open) for a size the engine does not take or when memory ran out.
  [[nodiscard]] bool open(MfxCodec codec, uint32_t width_mbs, uint32_t height_mbs);
  // Every buffer of the stream freed (the slice data and the batch stay).
  void close();
  bool is_open() const { return open_; }
  // The engine was attached to a GT anew since this session started (the instance stopped and started): every address is void and
  // the session can no longer decode.
  bool stale() const { return engine_.generation() != generation_; }
  // The engine can take this session's work (attached, running, not wedged, same generation).
  bool usable() const { return !stale() && engine_.usable(); }
  uint32_t width_mbs() const { return width_mbs_; }
  uint32_t height_mbs() const { return height_mbs_; }
  const MfxScratchSizes& sizes() const { return sizes_; }

  // The surface of `slot` (allocated with its direct-mode buffer on first use). False when the slot is out of range, nothing is open
  // or memory ran out.
  [[nodiscard]] bool surface(uint32_t slot, MfxSurface* out);
  bool has_surface(uint32_t slot) const { return slot < kSlots && slots_[slot].surface.valid(); }
  uint64_t surface_address(uint32_t slot) const { return has_surface(slot) ? slots_[slot].surface.gpu : 0; }
  // The direct-mode motion-vector buffer of the slot's picture (AVC: the top field's half first, then the bottom's; VC-1: one), 0 when
  // the codec has none or the slot has no surface.
  uint64_t direct_mv(uint32_t slot) const { return has_surface(slot) && slots_[slot].direct_mv.valid() ? slots_[slot].direct_mv.gpu : 0; }
  // The decode target of 3.1 for the slot's surface: the scratch buffers of the codec, no references yet.
  [[nodiscard]] bool target(uint32_t slot, MfxDecodeTarget* out);
  uint64_t bitplane_address() const { return bitplane_.gpu; }
  ByteView bitplane_view() const { return bitplane_.view(); }

  // Copies the slice data into the engine's buffer: every piece at a 4 KiB boundary (`page_each`, its own indirect base), or one
  // after the other. `addresses[i]` is the graphics address of piece i (page_each) or of the buffer (otherwise), `offsets[i]` its
  // byte offset from that address. 64 zero bytes follow the last piece (the engine reads ahead). False when memory ran out or a
  // view is too short.
  [[nodiscard]] bool upload(ArrayView<const ConstByteView> pieces, bool page_each, ArrayView<uint64_t> addresses, ArrayView<uint32_t> offsets);
  // Room for a batch of `dwords` (grown as needed). Empty when memory ran out.
  ArrayView<uint32_t> batch(uint32_t dwords);
  [[nodiscard]] intel_mem::MemStatus run(uint32_t dwords);

  // Reads the slot's picture into `target`. False when the slot has no surface or the target does not fit.
  [[nodiscard]] bool read_back(uint32_t slot, const Gen6PlanarTarget& target) const;
  // Mid-grey (luma and chroma 128): a picture that could not be decoded.
  void grey(uint32_t slot);
  const MfxSurfaceLayout& layout() const { return layout_; }

 private:
  struct Slot {
    Gen6VideoBuffer surface, direct_mv;
  };

  IIntelGen6VideoEngine& engine_;
  allocators::IAllocator& allocator_;
  uint32_t generation_;
  bool open_ = false;
  MfxCodec codec_ = MfxCodec::Avc;
  uint32_t width_mbs_ = 0, height_mbs_ = 0;
  MfxScratchSizes sizes_;
  MfxSurfaceLayout layout_;
  Slot slots_[kSlots];
  Gen6VideoBuffer intra_row_, deblocking_row_, bsd_mpc_row_, mpr_row_, bitplane_;
  Gen6VideoBuffer data_, batch_;
};

// ---------------------------------------------------------------- H.264

class IntelGen6AvcDecoder final : public IVideoDecoder {
 public:
  IntelGen6AvcDecoder(allocators::IAllocator& allocator, IIntelGen6VideoEngine& engine, const DecoderConfig& config);
  ~IntelGen6AvcDecoder() = default;
  IntelGen6AvcDecoder(const IntelGen6AvcDecoder&) = delete;
  IntelGen6AvcDecoder& operator=(const IntelGen6AvcDecoder&) = delete;

  // Reads the avcC record (if the configuration has one). False for a bad record.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { dpb_.bump_output(true); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override { return stats_; }

  uint64_t pictures_decoded() const { return decoded_; }   // by the engine (not greyed)

 private:
  static bool fill_gap_frame(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous);
  [[nodiscard]] bool configure_stream(const h264::Sps& sps);
  void decode_picture(ConstByteView packet, ArrayView<const H264Slice> group, int64_t pts);
  [[nodiscard]] bool build_and_run(ConstByteView packet, ArrayView<const H264Slice> group, const h264::Sps& sps, const h264::Pps& pps,
                                   h264::PictureInfo& cur);
  [[nodiscard]] bool fill_slice(const H264Slice& slice, const h264::Pps& pps, const AvcPicture& picture, AvcSlice* out);

  allocators::IAllocator& allocator_;
  IIntelGen6VideoEngine& engine_;
  DecoderConfig config_;
  IntelGen6VideoBuffers buffers_;
  H264StreamParser parser_;
  List<H264Slice> slices_;
  List<AvcSlice> avc_slices_;
  List<AvcSliceBuffer> slice_buffers_;
  List<ConstByteView> pieces_;
  List<uint64_t> addresses_;
  List<uint32_t> offsets_;
  h264::Dpb dpb_;
  h264::PictureInfo infos_[h264::kMaxPictures];
  MfxFrameStores stores_;
  bool configured_ = false, waiting_for_idr_ = true;
  uint32_t mb_w_ = 0, mb_h_ = 0;
  uint32_t width_ = 0, height_ = 0, crop_x_ = 0, crop_y_ = 0;   // the visible picture
  bool monochrome_ = false, full_range_ = false;
  VideoFrameBuffer i420_, out_;
  VideoCodecStatistics stats_;
  uint64_t decoded_ = 0;
};

// ---------------------------------------------------------------- MPEG-2

class IntelGen6Mpeg2Decoder final : public IVideoDecoder, private mpeg2::IOffload {
 public:
  static constexpr uint32_t kMaxSlices = 1024;

  IntelGen6Mpeg2Decoder(allocators::IAllocator& allocator, IIntelGen6VideoEngine& engine, const DecoderConfig& config);
  ~IntelGen6Mpeg2Decoder() = default;
  IntelGen6Mpeg2Decoder(const IntelGen6Mpeg2Decoder&) = delete;
  IntelGen6Mpeg2Decoder& operator=(const IntelGen6Mpeg2Decoder&) = delete;

  // False when a codec configuration was given (MPEG-2 has none: the sequence header is in the stream).
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Mpeg2; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override { cpu_.reset(); }
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  uint64_t pictures_decoded() const { return decoded_; }   // by the engine
  bool engine_stream() const { return engine_stream_; }    // the current sequence goes to the engine

 private:
  bool accepts(const mpeg2::SequenceHeader& seq) override;
  bool decode_picture(const mpeg2::OffloadPicture& picture) override;
  [[nodiscard]] bool run_picture(const mpeg2::OffloadPicture& picture);

  allocators::IAllocator& allocator_;
  IIntelGen6VideoEngine& engine_;
  DecoderConfig config_;
  IntelGen6VideoBuffers buffers_;
  Mpeg2Decoder cpu_;
  List<Mpeg2Slice> slices_;
  List<uint64_t> addresses_;
  List<uint32_t> offsets_;
  bool engine_stream_ = false;
  uint64_t decoded_ = 0, failed_ = 0;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen6
