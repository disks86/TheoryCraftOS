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

// The VC-1 decoding session of the Sandy Bridge video engine (docs/Hardware/Intel/Gen6SandyBridge.Video.md sections 1, 3.1 to 3.3
// and 3.6), the third hardware::IVideoDecoder of IntelGen6VideoCodec.
//
// As for MPEG-2, the CPU decoder (Vc1Decoder) reads the stream with the engine as its offload (vc1::IOffload): it parses every
// sequence, entry point and picture header and the bit planes, keeps the pictures in its pool and the output order, and hands each
// picture to decode_picture() with the slots of its references. The session turns that description into the engine's (3.6:
// vc1_engine_picture), packs the bit planes into the 4-bit-per-macroblock buffer, puts the frame unit and its slice units into the
// slice-data buffer, runs the batch of IntelGen6Decode.hpp on the video ring and reads the picture back into the CPU decoder's frame.
//
// What the engine is given (section 1): progressive pictures of the Simple, Main and Advanced profiles up to 2048 x 2048. A sequence
// the engine does not take is decoded whole by the CPU decoder, from its sequence header on: interlaced sequences (the driver rejects
// interlaced frame and field pictures, and the document gives no programming for them), MULTIRES (pictures coded at a reduced size:
// the engine has no resampling state), the Complex profile and X8 intra pictures (not VC-1 syntax the engine knows); range reduction
// and range mapping stay on the CPU decoder by its own rule (Vc1Syntax.cpp).
//
// Per picture (3.6): an I, P, B or BI picture with its type, and a skipped picture as a P picture whose bit plane marks every
// macroblock skipped. References are the forward picture in the even frame-store slots and the backward picture in the odd ones
// (see the open gap in the status file); a P picture writes its direct-mode motion vectors into its slot's buffer, a B picture reads
// those of its backward reference when that was a P (or skipped) picture.
//
// Failures as for MPEG-2: a picture the engine could not decode is mid-grey (in the CPU decoder's frame and in the surface the next
// pictures read) and counted in statistics().errors; once a sequence went to the engine and the engine is gone, every packet is
// Invalid (the CPU decoder does not have the reference pictures).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Decode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoDecode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen6 {

// Whether the engine decodes a sequence (section 1 and the header comment): progressive, Simple/Main/Advanced, no MULTIRES or X8
// intra, 1 to 128 macroblocks each way.
bool vc1_engine_accepts(const vc1::SequenceHeader& seq);

// The engine's description of a picture (3.6) from the CPU decoder's headers. `backward_reference_is_p`: the backward reference of a
// B picture was a P or skipped picture (its direct-mode buffer holds motion vectors). False for a picture the engine does not take
// (an interlaced picture, a field out of range, a bit plane that should be there and is not).
[[nodiscard]] bool vc1_engine_picture(const vc1::OffloadPicture& picture, bool backward_reference_is_p, Vc1Picture* out);

// The 4-bit value of every macroblock (`values[y * w + x]`) that vc1_pack_bitplane() packs, from the bit planes the CPU decoder read:
// I and BI pictures bit 1 AC prediction and bit 2 overlap flags; P pictures bit 1 skipped and bit 2 motion-vector type; B pictures bit
// 0 direct, bit 1 skipped and bit 2 forward (bit 0 of I pictures, the field transform, is interlaced only). A skipped picture has the
// value 2 everywhere. False when `values` is short or a plane the picture codes is shorter than the picture.
[[nodiscard]] bool vc1_bitplane_values(const vc1::OffloadPicture& picture, uint32_t w, uint32_t h, ArrayView<uint8_t> values);

// The bit position in a unit as it is stored (with the emulation-prevention bytes 0x03 of the Advanced profile) of the bit
// `unescaped_bits` counts in the unit without them, by the CPU decoder's own rule (an 0x03 after two zero bytes and before a byte
// below 4, in a unit of at least 4 bytes). The engine counts the first macroblock's bit offset over the stored bytes (3.6). False
// when the position lies beyond the unit.
[[nodiscard]] bool vc1_escaped_bit_offset(ConstByteView unit, uint32_t unescaped_bits, uint32_t* out);

// The slice data of a picture (3.6): the stored bytes of the frame unit and of each slice unit after their start codes (Advanced
// profile), or the frame as stored (Simple and Main); a skipped picture's frame unit alone. False for a picture with no unit, more
// units than macroblock rows, units the CPU decoder gave no position for, or an Advanced profile unit without its start code.
[[nodiscard]] bool vc1_unit_payloads(const vc1::OffloadPicture& picture, List<ConstByteView>* pieces);
// The MFD_VC1_BSD_OBJECT of each piece placed at `offsets[i]` in the slice-data buffer: its size, its first row (the frame unit row 0,
// every slice below the one before) and the first macroblock's bit offset over the stored bytes (the CPU decoder counts it without
// the emulation-prevention bytes); a skipped picture is pointed at the end of its frame. False for rows out of order or an offset
// beyond its unit.
[[nodiscard]] bool vc1_unit_slices(const vc1::OffloadPicture& picture, ArrayView<const ConstByteView> pieces, ArrayView<const uint32_t> offsets,
                                   List<Vc1Slice>* slices);

class IntelGen6Vc1Decoder final : public IVideoDecoder, private vc1::IOffload {
 public:
  static constexpr uint32_t kMaxUnits = mfx::kMaxHeightMbs;   // the frame unit and its slices: at most one per macroblock row

  IntelGen6Vc1Decoder(allocators::IAllocator& allocator, IIntelGen6VideoEngine& engine, const DecoderConfig& config);
  ~IntelGen6Vc1Decoder() = default;
  IntelGen6Vc1Decoder(const IntelGen6Vc1Decoder&) = delete;
  IntelGen6Vc1Decoder& operator=(const IntelGen6Vc1Decoder&) = delete;

  // Simple and Main profile: the sequence header (STRUCT_C) with the container's size; Advanced profile: nothing, or the sequence
  // header and entry point units with their start codes. False for a configuration the CPU decoder does not take.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Vc1; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override { cpu_.reset(); }
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  uint64_t pictures_decoded() const { return decoded_; }   // by the engine
  bool engine_stream() const { return engine_stream_; }    // the current sequence goes to the engine

 private:
  bool accepts(const vc1::SequenceHeader& seq) override;
  bool decode_picture(const vc1::OffloadPicture& picture) override;
  [[nodiscard]] bool run_picture(const vc1::OffloadPicture& picture);
  [[nodiscard]] bool add_slices(const vc1::OffloadPicture& picture);

  IIntelGen6VideoEngine& engine_;
  DecoderConfig config_;
  IntelGen6VideoBuffers buffers_;
  Vc1Decoder cpu_;
  List<ConstByteView> pieces_;
  List<Vc1Slice> slices_;
  List<uint64_t> addresses_;
  List<uint32_t> offsets_;
  List<uint8_t> values_;
  bool p_picture_[vc1::kPoolSize] = {};   // the slot holds a P or skipped picture the engine decoded (its direct-mode buffer is valid)
  bool engine_stream_ = false;
  uint64_t decoded_ = 0, failed_ = 0;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen6
