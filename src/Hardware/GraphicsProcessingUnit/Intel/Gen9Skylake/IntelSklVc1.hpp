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

// VC-1 decoding on a Gen9 VDBox (docs/Hardware/Intel/Gen9Skylake.md 13; the Media companion 1, 2.2 and 5; MFD_VC1_LONG_PIC_STATE,
// MFX_VC1_PRED_PIPE_STATE, MFX_VC1_DIRECTMODE_STATE and MFD_VC1_BSD_OBJECT of the Commands companion, sent through the existing builders
// of VideoCodec/Intel/IntelMfxCommands).
//
// The CPU decoder (Vc1Decoder) reads the sequence, entry point and picture headers, orders the pictures and keeps the output queue;
// through its offload interface it hands this class each picture: its headers, its bit planes and its units (the frame, then each
// slice). A picture is one job: MI_FLUSH_DW (video bit), MFX_PIPE_MODE_SELECT (VC-1, VLD, decode; the post-deblocking output when the
// sequence has the loop filter on, the pre-deblocking one otherwise), MFX_SURFACE_STATE, MFX_PIPE_BUF_ADDR_STATE (the picture, the row
// stores, the references), MFX_BSP_BUF_BASE_ADDR_STATE (the BSD/MPC row store and the bit plane buffer), MFD_VC1_LONG_PIC_STATE (what
// the picture header says: the engine reads none), MFX_VC1_PRED_PIPE_STATE (intensity compensation of the forward reference),
// MFX_VC1_DIRECTMODE_STATE (a P picture's direct motion vectors written for the B pictures after it, read by those),
// MFX_IND_OBJ_BASE_ADDR_STATE (the bitstream), one MFD_VC1_BSD_OBJECT per unit; then the session's closing flush and status stores.
//
// The engine decodes into a Y-tiled NV12 surface of its own per picture of the CPU decoder's pool (also what it predicts from), read back
// into the CPU decoder's picture. A skipped picture (a P picture that repeats the one before it) is not sent to the engine: its surface is
// a copy of the newer anchor's, and the CPU decoder has made its planes.
//
// What goes to the CPU instead, whole sequences at a time: interlaced sequences (field and frame interlace pictures need the field
// forms of the picture state, which this session does not build yet: status file K2), sequences beyond kMaxWidthMbs x kMaxHeightMbs,
// and the ones the CPU decoder never offloads (range reduction; range mapping known at the sequence header). Range mapping of a later
// entry point is applied by the CPU decoder to its output pictures, the references staying unmapped, so the engine's pictures need none. A picture that fails on the engine (refused, timed out,
// lost to a reset, memory) is left grey here and in the engine's surface, and counted; nothing falls back to the CPU in the middle of a
// stream (the CPU decoder would not have the reference pictures). MFX_ERROR_FLAG set after a picture is counted as an error; the picture
// (concealed by the engine) is kept.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelMfxCommands.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_skl {

// The scratch sizes of one VC-1 picture, in bytes (wmb, hmb: the picture in macroblocks). The Media companion gives sizes for H.264
// only (2.1); VC-1 uses the larger of those and of the reference driver's VC-1 sizes (status file, open gap).
struct SklVc1BufferBytes {
  uint64_t intra_row_store = 0;        // wmb x 64
  uint64_t deblocking_row_store = 0;   // wmb x 64 x 7
  uint64_t bsd_mpc_row_store = 0;      // wmb x 64 x 2
  uint64_t direct_mv = 0;              // max(wmb, 64) x hmb x 128, one per surface of a P picture
  uint64_t bitplane = 0;               // ceil(wmb / 2) x hmb: a nibble per macroblock
  uint32_t bitplane_pitch = 0;         // ceil(wmb / 2)
};
SklVc1BufferBytes vc1_buffer_bytes(uint32_t width_mbs, uint32_t height_mbs);

// Where the first macroblock of an Advanced profile unit is in its stored bytes (with the emulation prevention bytes), given its bit
// position without them (vc1::UnitInfo). A prevention byte right where the header ends is turned into a plain zero, so the engine's
// start (a byte offset and 0-7 bits) lies behind it. False when the position is past the unit.
[[nodiscard]] bool vc1_stored_bit_offset(ByteView unit, uint32_t unescaped_bits, uint32_t* stored_bits);

// The bit planes as the engine reads them (MFX_BSP_BUF_BASE_ADDR_STATE's bit plane buffer): a nibble per macroblock, the even
// macroblock of a pair in the low half, `pitch` bytes a row. Bit 0 is the first plane of the picture's kind, bit 1 the second, bit 2 the
// third (P: -, skip, motion vector type; B: direct, skip; I and BI: -, AC prediction, overlap flags). False when a plane is shorter than
// the picture or `out` is too small.
[[nodiscard]] bool vc1_pack_bitplanes(const vc1::OffloadPicture& picture, uint32_t width_mbs, uint32_t height_mbs, uint32_t pitch, ByteView out);

class IntelSklVc1Decoder final : public IVideoDecoder, private vc1::IOffload, private ISklVideoSessionOwner {
 public:
  static constexpr uint32_t kMaxUnits = 257;   // the frame and at most one slice per macroblock row
  static constexpr uint32_t kSurfaces = vc1::kPoolSize;

  IntelSklVc1Decoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared, const DecoderConfig& config);
  ~IntelSklVc1Decoder();
  IntelSklVc1Decoder(const IntelSklVc1Decoder&) = delete;
  IntelSklVc1Decoder& operator=(const IntelSklVc1Decoder&) = delete;

  // Registers with the device and gives the CPU decoder the codec configuration (Simple and Main profile: STRUCT_C and the size; Advanced
  // profile: none, or the sequence header and entry point). False when the device is not open, memory runs out or the configuration is
  // one the CPU decoder refuses.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Vc1; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  uint64_t pictures_decoded() const { return decoded_; }   // on the engine (skipped pictures included)
  uint64_t pictures_failed() const { return failed_; }
  uint64_t pictures_flagged() const { return flagged_; }   // MFX_ERROR_FLAG was set
  uint64_t pictures_skipped() const { return skipped_; }
  const SklDecodeStatus& last_status() const { return last_status_; }
  Engine engine() const { return session_.engine(); }
  const SklVideoSession& session() const { return session_; }

 private:
  static constexpr int kTypeNone = -1, kTypeSkipped = 4;
  struct Surface {
    IntelSklClientBuffer buffer;
    IntelSklClientBuffer direct_mv;   // written when the picture in it was a P picture
    int type = kTypeNone;             // the vc1::PictureType of the picture in it, or kTypeSkipped
  };

  // vc1::IOffload
  bool accepts(const vc1::SequenceHeader& seq) override;
  bool decode_picture(const vc1::OffloadPicture& picture) override;
  // ISklVideoSessionOwner
  void release_engine() override;

  // With the lease held.
  [[nodiscard]] bool engine_picture(IntelSklGt& gt, const vc1::OffloadPicture& picture);
  [[nodiscard]] bool skipped_picture(IntelSklGt& gt, const vc1::OffloadPicture& picture);
  [[nodiscard]] bool open_surfaces(uint32_t width_mbs, uint32_t height_mbs);
  [[nodiscard]] bool surface(IntelSklGt& gt, int slot, uint64_t* address);
  void grey(int slot);
  [[nodiscard]] bool build_units(const vc1::OffloadPicture& picture, uint64_t* count);
  void fill_picture_state(const vc1::OffloadPicture& picture, bool direct_mv_valid, bool bitplanes, intel_mfx::Vc1Picture* p) const;
  [[nodiscard]] bool read_back(int slot, const vc1::OffloadPicture& picture);

  allocators::IAllocator& allocator_;
  SharedPointer<SklVideoShared> shared_;
  DecoderConfig config_;
  SklVideoSession session_;
  Vc1Decoder cpu_;
  bool prepared_ = false;
  bool engine_stream_ = false;      // the current sequence runs on the engine
  uint32_t width_mbs_ = 0, height_mbs_ = 0;
  intel_mfx::Nv12TiledLayout layout_;
  SklVc1BufferBytes sizes_;
  Surface surfaces_[kSurfaces];
  IntelSklClientBuffer intra_row_, deblocking_row_, bsd_mpc_, bitplane_;
  ByteBuffer bits_;                 // the picture's units, as the engine gets them
  List<intel_mfx::Vc1BsdJob> jobs_;
  uint64_t decoded_ = 0, failed_ = 0, flagged_ = 0, skipped_ = 0;
  SklDecodeStatus last_status_;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_skl
