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

// H.264 (AVC) decode on a Gen8 video engine (docs/Hardware/Intel/Gen8Broadwell.md 13.1, 13.2, 13.5).
//
// The stream's syntax is read by H264StreamParser (parameter sets, slice headers, where each slice's data starts), and the decoded
// picture buffer (h264::Dpb, the same rules the CPU decoder uses) decides order counts, reference marking, each slice's reference
// lists and the output order. For each picture (a frame, a field, or an MBAFF frame) this class
//   1. keeps, per DPB slot, one Y-tiled NV12 surface (13.1 rule 4; monochrome streams use the monochrome surface format with the
//      chroma lines kept mid-grey) and one direct-motion-vector buffer (13.1's table: W x H x 128), and the four row stores;
//   2. uploads the access unit into the bitstream buffer and describes each slice by its NAL unit's offset and size and the bit
//      offset of its first macroblock with the emulation-prevention bytes taken out (13.2 step 5: the engine removes them);
//   3. gives the engine the reference frames in up to 16 frame-store slots (the current frame too, for a second field that refers to
//      its first), each with its direct-MV buffer, its two order counts and its picture ID (the DPB slot, which stays the same while
//      the picture is in the buffer), and translates every slice's RefPicList0/1 into the entries of 13.2 (long-term, frame, slot,
//      bottom field), with the explicit weight tables where the picture uses them;
//   4. builds the picture with gen8_mfx_avc_picture (13.1's order, 13.2's commands, the phantom slice when the first slice does not
//      start at macroblock 0), ends it with the decode status set of 13.5 and runs it on the session's VCS context.
// Pictures come out in display order, read back from their surfaces and converted to the configured format.
//
// A picture the engine cannot take (memory, a reference that holds no engine picture, a refused command, a hang, the device suspended
// or closed) comes out mid-grey, as the CPU decoder shows what it cannot decode, and later pictures that refer to it are grey too until
// the next IDR picture. An engine error report (MFD_ERROR_STATUS not 0) is counted in statistics().errors while the picture (concealed
// by the engine) is kept. A gap in frame_num (8.2.5.2) is filled with "non-existing" frames that copy the previous reference (or are
// grey when there is none), as the CPU decoder does.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxAvc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Intel/IntelMfxCommands.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::intel_gen8 {

class IntelGen8AvcDecoder final : public IVideoDecoder, private IGen8VideoSession {
 public:
  IntelGen8AvcDecoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared, const DecoderConfig& config);
  ~IntelGen8AvcDecoder();
  IntelGen8AvcDecoder(const IntelGen8AvcDecoder&) = delete;
  IntelGen8AvcDecoder& operator=(const IntelGen8AvcDecoder&) = delete;

  // Joins the device (an engine is picked) and reads the avcC record when there is one. False for a bad record, an output format that
  // does not exist, a device that is not open, or no memory.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { dpb_.bump_output(true); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  // For tests and the Properties window.
  uint64_t pictures_decoded() const { return decoded_; }        // by the engine (a field is a picture)
  uint64_t pictures_failed() const { return failed_; }          // left grey
  uint64_t error_reports() const { return error_reports_; }     // decoded with MFD_ERROR_STATUS not 0
  uint32_t last_error_status() const { return last_error_status_; }
  Gen8Engine engine() const { return core_.engine(); }

 private:
  struct Slot {
    Gen8GgttBuffer surface, direct_mv;
    bool holds_picture = false;   // the surface holds this slot's picture as the engine decoded it (or a filled gap frame)
  };
  // The stream's picture size, copied at configuration (a later parameter set with the same id may replace the parser's).
  struct Geometry {
    uint32_t mb_width = 0, mb_height = 0;   // frame macroblocks
    uint32_t width = 0, height = 0;         // after cropping
    uint32_t crop_left = 0, crop_top = 0;
    bool monochrome = false, full_range = false;
  };

  // IGen8VideoSession (engine lock held)
  void release_engine() override;
  void release_buffers();

  [[nodiscard]] bool configure(const h264::Sps& sps);
  [[nodiscard]] MemStatus open_buffers(IntelGen8Gt& gt);
  [[nodiscard]] MemStatus ensure_slot(IntelGen8Gt& gt, int slot);
  void decode_picture(ConstByteView access_unit, ArrayView<const H264Slice> group, int64_t pts);
  [[nodiscard]] MemStatus decode_locked(IntelGen8Gt& gt, ConstByteView access_unit, ArrayView<const H264Slice> group,
                                        const h264::Sps& sps, const h264::Pps& pps, h264::PictureInfo& cur);
  [[nodiscard]] MemStatus build_slices(ArrayView<const H264Slice> group, const h264::Pps& pps, const Gen8AvcPicture& picture,
                                       const int (&frame_store)[h264::kMaxPictures], uint64_t access_unit_bytes);
  void fill_grey(Slot& slot);
  static bool prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous);

  allocators::IAllocator& allocator_;
  SharedPointer<Gen8VideoShared> shared_;
  DecoderConfig config_;
  Gen8VideoEngineSession core_;
  H264StreamParser parser_;
  List<H264Slice> slices_;
  List<Gen8AvcSlice> engine_slices_;
  List<Gen8AvcWeightTable> weights_;      // two per slice (lists 0 and 1)
  h264::Dpb dpb_;
  h264::PictureInfo infos_[h264::kMaxPictures];
  Slot slots_[h264::kMaxPictures];
  Gen8GgttBuffer intra_row_, deblocking_row_, bsd_mpc_row_, mpr_row_;
  uint64_t direct_mv_bytes_ = 0;
  bool buffers_open_ = false;             // the row stores are there for the configured size
  Geometry geometry_;
  bool configured_ = false;
  bool waiting_for_idr_ = true;
  intel_mfx::Nv12TiledLayout layout_;
  IntelGen8Gt* gap_gt_ = nullptr;         // the GT while a gap in frame_num is filled (prepare_non_existing runs under the lease)
  bool gap_failed_ = false;
  VideoFrameBuffer i420_, out_;
  uint64_t decoded_ = 0, failed_ = 0, error_reports_ = 0;
  uint32_t last_error_status_ = 0;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen8
