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

// VC-1 decode on a Gen8 video engine (docs/Hardware/Intel/Gen8Broadwell.md 13.1, 13.3, 13.5).
//
// The CPU decoder (Vc1Decoder) reads the sequence, entry-point and picture headers, keeps the reference pictures in its pool, orders
// the output and hands each picture to this class through its offload interface (headers, bit planes, the frame and slice units, the
// pool slots of the picture and of its references, the intensity compensation in force). For each picture this class
//   1. keeps one Y-tiled NV12 surface in the GGTT per pool slot (13.1 rule 4) and, per slot, the direct-MV buffer a P picture writes
//      and a later B picture reads (13.3 rule 3: sized for 128 macroblocks of width), and the three row stores of 13.1's table;
//   2. copies the units (without their start codes) one after another into the bitstream buffer and describes each with the bit
//      offset of its first macroblock counted with the emulation-prevention bytes of its header (13.3 rule 4, Advanced profile) and
//      its first row; each unit runs to the next one's first row (the picture end for the last);
//   3. packs the bit planes the picture codes into the engine's layout (13.3 rule 2: a nibble per macroblock, each row on a byte;
//      bit 0 direct (B), bit 1 skip (P, B) or AC prediction (I, BI), bit 2 motion-vector type (P) or overlap flags (I, BI));
//   4. builds MFD_VC1_LONG_PIC_STATE from the headers, MFX_VC1_PRED_PIPE_STATE from the intensity compensation of the forward
//      reference, MFX_VC1_DIRECTMODE_STATE, and the picture with gen8_mfx_vc1_picture (13.1's order; the post-deblocking output when
//      the loop filter is on), ends it with the decode status set of 13.5 and runs it on the session's VCS context;
//   5. reads the decoded surface back into the CPU decoder's frame, from where it is output like any other picture.
// A skipped picture (it repeats its reference) is a copy of the reference's surface into its own; the engine is not used for it (the
// CPU decoder has filled the planes already).
//
// Sequences the engine is not given, decoded whole on the CPU instead: interlaced ones (INTERLACE set: the CPU decoder's offload
// interface describes an interlaced picture's header only up to UVSAMP and none of its bit planes, so the picture state cannot be
// built, and a sequence cannot change hands in the middle: status file), range-reduced ones (the CPU decoder keeps those itself), and
// pictures over 256 x 256 macroblocks. Range mapping (RANGE_MAPY/UV) lies outside the decoding loop: the engine decodes the
// reconstruction and the CPU decoder maps it for output. A picture that
// fails on the engine (memory, a reference never decoded here, a refused command, a hang, the device suspended or closed) is left grey;
// an engine error report (MFD_ERROR_STATUS not 0) is counted in statistics().errors while the picture (concealed by the engine) is kept.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxCodecs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelMfxCommands.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_gen8 {

// The picture state of a progressive VC-1 picture from the CPU decoder's headers (MFD_VC1_LONG_PIC_STATE and MFX_VC1_PRED_PIPE_STATE),
// without the per-session facts (sizes, whether the direct-MV buffer of the backward reference is valid, whether bit planes are sent),
// which the caller fills in. Public for the tests. False for a header the engine's fields cannot hold.
[[nodiscard]] bool gen8_vc1_picture_from_headers(const vc1::SequenceHeader& seq, const vc1::PictureHeader& pic, Gen8Vc1Picture* out);
[[nodiscard]] bool gen8_vc1_pred_from_offload(const vc1::OffloadPicture& picture, Gen8Vc1PredPipe* out);
// The bit planes of `picture` as VA-API lays them out (a nibble per macroblock in raster order, the even macroblock in the high
// nibble; see the header comment for the bits), into `out` (resized). False when no plane is coded as a plane (nothing to send) is not
// an error: `*present` says whether there is one. False for planes shorter than the picture or no memory.
[[nodiscard]] bool gen8_vc1_va_bitplane(const vc1::OffloadPicture& picture, uint32_t width_mbs, uint32_t height_mbs, ByteBuffer& out, bool* present);

class IntelGen8Vc1Decoder final : public IVideoDecoder, private vc1::IOffload, private IGen8VideoSession {
 public:
  IntelGen8Vc1Decoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared, const DecoderConfig& config);
  ~IntelGen8Vc1Decoder();
  IntelGen8Vc1Decoder(const IntelGen8Vc1Decoder&) = delete;
  IntelGen8Vc1Decoder& operator=(const IntelGen8Vc1Decoder&) = delete;

  // Joins the device (an engine is picked) and, for Simple and Main profile, reads the codec configuration (STRUCT_C and the size).
  // False for an output format that does not exist, a configuration the CPU decoder refuses, a device that is not open, or no memory.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Vc1; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  // For tests and the Properties window.
  uint64_t pictures_decoded() const { return decoded_; }        // by the engine
  uint64_t pictures_copied() const { return copied_; }          // skipped pictures, copied from their reference's surface
  uint64_t pictures_failed() const { return failed_; }          // handed to this class and left grey
  uint64_t error_reports() const { return error_reports_; }     // decoded with MFD_ERROR_STATUS not 0
  uint32_t last_error_status() const { return last_error_status_; }
  Gen8Engine engine() const { return core_.engine(); }

 private:
  static constexpr int kSkippedType = 4;   // picture_type_ of a slot holding a skipped picture

  // vc1::IOffload
  bool accepts(const vc1::SequenceHeader& seq) override;
  bool decode_picture(const vc1::OffloadPicture& picture) override;
  // IGen8VideoSession (engine lock held)
  void release_engine() override;

  [[nodiscard]] MemStatus decode_locked(IntelGen8Gt& gt, const vc1::OffloadPicture& picture);
  [[nodiscard]] MemStatus copy_skipped(IntelGen8Gt& gt, const vc1::OffloadPicture& picture);
  [[nodiscard]] MemStatus open_surfaces(IntelGen8Gt& gt, uint32_t mb_width, uint32_t mb_height);
  [[nodiscard]] MemStatus build_units(const vc1::OffloadPicture& picture, bool advanced);
  void release_surfaces();
  void forget_pictures();

  allocators::IAllocator& allocator_;
  SharedPointer<Gen8VideoShared> shared_;
  DecoderConfig config_;
  Gen8VideoEngineSession core_;
  Vc1Decoder cpu_;
  VideoFrameBuffer out_;
  List<Gen8Vc1Slice> slices_;
  List<ConstByteView> pieces_;
  ByteBuffer va_plane_;
  Gen8GgttBuffer surfaces_[vc1::kPoolSize];
  Gen8GgttBuffer direct_mv_[vc1::kPoolSize];
  int picture_type_[vc1::kPoolSize];          // what the slot holds when decoded here (vc1::PictureType, kSkippedType), -1: nothing
  Gen8GgttBuffer intra_row_, deblocking_row_, bsd_mpc_row_, bitplane_;
  intel_mfx::Nv12TiledLayout layout_;
  Gen8MfxScratch scratch_;
  uint32_t mb_width_ = 0, mb_height_ = 0;
  uint64_t decoded_ = 0, copied_ = 0, failed_ = 0, error_reports_ = 0;
  uint32_t last_error_status_ = 0;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen8
