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

// HEVC decoding on NVDEC (docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.4, the C5B0 HEVC methods, nvdec_hevc_pic_s with its v1/v3 parts, 5).
//
// The CPU decoder (H265Decoder) reads every parameter set and slice header, derives the picture order counts and reference picture sets, keeps the
// decoded picture buffer and the output order, checks the decoded picture hashes, and hands every picture through its offload interface. This class
// gives the picture to the engine in "frame kick" mode (one job per picture, the engine reading the slice segment headers itself):
//
//   - nvdec_hevc_pic_s: the sequence and picture parameter sets field by field, the picture's engine index (curr_pic_idx), the pictures the decoded
//     picture buffer keeps as references by engine index (num_ref_frames, longtermflag, RefDiffPicOrderCnts), the initial reference picture lists
//     (initreflistidxl0/l1: RefPicListTemp0/1 of H.265 8.3.4, repeated to 16 entries; the engine applies each slice's list modification), the
//     IDR/IRAP flags, the size in bits of the slice header's own short-term reference picture set (num_bits_short_term_ref_pics_in_slice, which the
//     engine skips: it is not given the SPS's sets), the strides and the buffer partitions;
//   - the slice segment NAL units, each behind a start code (sw_start_code_e 1), in SET_IN_BUF_BASE_OFFSET, with one 32-bit offset per NAL unit and
//     one for the end in SET_SLICE_OFFSETS_BUF_OFFSET;
//   - the scaling factors (HEVC_SET_SCALING_LIST_OFFSET), the tile sizes (HEVC_SET_TILE_SIZES_OFFSET), the filter buffer with its SAO, BSD control,
//     filter-above, SAO-above and slice-edge partitions (HEVC_SET_FILTER_BUFFER_OFFSET, HEVC_SET_SAO_BUFFER_OFFSET), and one buffer of co-located
//     motion vectors with a region per engine index (SET_COLOC_DATA_OFFSET, colMvBuffersize);
//   - the surfaces by engine index: SET_PICTURE_LUMA/CHROMA_OFFSET<i> for every index (an index that holds no picture names the picture's own).
//
// The engine indices: 16 (the most an HEVC decoded picture buffer holds, the current picture included). A reference keeps the index of the picture the
// engine decoded into it; the current picture takes an index no reference holds. A reference whose picture the engine did not decode (the job failed,
// or the CPU decoder made it up for a missing reference) is given an index of its own with a mid-grey surface and no motion, and counted. The engine
// writes pitch linear NV12 into the picture's surface, which is read back into the CPU decoder's picture, so the pictures come out (cropped, hash
// checked, converted) like any other.
//
// 8-bit 4:2:0 Main and Main Still Picture sequences from 48 to 4096 luma samples wide and up to 4096 high, without the range extension tools, go to the
// engine; anything else (Main 10 and the range extension profiles: the document gives no 10-bit surface layout) is decoded by the CPU and counted. The
// conventions the document leaves open are listed in the status file ("NVDEC HEVC details").
//
// Concurrency: as NvTegraMpeg2Decoder (one thread per decoder; the link serializes the engine; a device shut down under a live decoder makes it refuse
// every packet).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideo.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/H265.hpp"
#include "Hardware/VideoCodec/Software/H265Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kHevcPictureIndices = 16;          // engine picture indices (initreflistidx entries are 0..15, longtermflag has 16 bits)
inline constexpr uint32_t kHevcMinWidth = 48;                // the smallest width nvdec_drv.h names for NVDEC
inline constexpr uint32_t kHevcMaxSize = kNvdecMaxMbWidth * 16;   // 4096
inline constexpr uint32_t kHevcMaxTileColumns = 20, kHevcMaxTileRows = 22;
inline constexpr uint8_t kHevcStartCode[3] = {0x00, 0x00, 0x01};

// --- the scaling factors (HEVC_SET_SCALING_LIST_OFFSET)
// Raster order, each matrix as H.265 7.4.5 defines ScalingFactor's base matrix: sizeId 0 (4x4) matrices 0-5 of 16 bytes, sizeId 1 (8x8) and 2
// (16x16, its 8x8 base) matrices 0-5 of 64 bytes, sizeId 3 (32x32) matrices 0 and 1 (H.265 matrixId 0 and 3) of 64 bytes, then the DC values of
// sizeId 2 (6 bytes) and sizeId 3 (2 bytes).
inline constexpr uint32_t kHevcScalingList4x4 = 0, kHevcScalingList8x8 = 96, kHevcScalingList16x16 = 480, kHevcScalingList32x32 = 864,
                          kHevcScalingListDc16 = 992, kHevcScalingListDc32 = 998, kHevcScalingListBytes = 1000;
// False when `out` is smaller than kHevcScalingListBytes.
[[nodiscard]] bool nvdec_hevc_scaling_list(const h265::ScalingList& list, ByteView out);

// --- the tile sizes (HEVC_SET_TILE_SIZES_OFFSET)
// A {column width, row height} pair of 16-bit values in coding tree blocks per tile, tiles in raster order (a picture without tiles: one tile, the
// whole picture).
inline constexpr uint32_t kHevcTileTableBytes = kHevcMaxTileColumns * kHevcMaxTileRows * 4;
// The column widths and row heights of H.265 6.5.1 (uniform spacing, or the PPS's sizes with the last column and row the rest). False when the PPS's
// tile grid does not fit the picture or the limits. `columns` and `rows` get the counts.
[[nodiscard]] bool nvdec_hevc_tile_grid(const h265::Sps& sps, const h265::Pps& pps, uint16_t* widths, uint16_t* heights, uint32_t* columns, uint32_t* rows);
// The table into `out` (zeroed first); false when the grid is refused or `out` is smaller than kHevcTileTableBytes.
[[nodiscard]] bool nvdec_hevc_tile_sizes(const h265::Sps& sps, const h265::Pps& pps, ByteView out);

// --- buffers whose layout is the unit's choice (status file, "NVDEC HEVC details")
struct NvTegraHevcBufferSizes {
  uint64_t col_mv_picture = 0;   // one engine index's region of co-located motion vectors: 16 bytes per 16x16 block, the picture rounded to 64x64
  uint64_t col_mv = 0;           // kHevcPictureIndices regions
  uint64_t filter_part = 0;      // one partition of the filter buffer: 16 KiB per 64-sample column
  uint64_t filter = 0;           // six partitions: deblocking, SAO, BSD control, filter above, SAO above, slice edge
  // The partitions' offsets inside the filter buffer, in 256-byte units (as nvdec_drv.h gives them).
  uint32_t sao = 0, bsd_control = 0, filter_above = 0, sao_above = 0, slice_edge = 0;
};
// Zero sizes for a size of 0 or beyond kHevcMaxSize.
[[nodiscard]] NvTegraHevcBufferSizes nvdec_hevc_buffer_sizes(uint32_t width, uint32_t height);
// The surface of a picture (NV12, pitch linear, rows rounded to 64); empty for a size of 0 or beyond kHevcMaxSize.
[[nodiscard]] Optional<NvTegraNvdecSurface> nvdec_hevc_surface(uint32_t width, uint32_t height);

// Whether a sequence goes to the engine (8-bit 4:2:0, no range extension tools, the size limits, a tile grid the engine takes).
[[nodiscard]] bool nvdec_hevc_supported(const h265::Sps& sps, const h265::Pps& pps);

// --- the picture setup
struct NvTegraHevcPicture {
  const h265::OffloadPicture* picture = nullptr;
  uint8_t ref_index[h265::kMaxRefs] = {};   // the engine index of each entry of picture->refs
  uint32_t current_index = 0;
  NvTegraNvdecSurface surface;
  uint32_t stream_bytes = 0;
  NvTegraHevcBufferSizes buffers;
};
// nvdec_hevc_pic_s for the picture (zeroed first). False when `out` is smaller than the structure, the picture has no parameter sets or slice header,
// an index is out of range or names the current picture, or a value does not fit its field (a reference's order count difference beyond 16 bits).
[[nodiscard]] bool nvdec_hevc_picture_setup(const NvTegraHevcPicture& picture, ByteView out);

class NvTegraHevcDecoder final : public IVideoDecoder, private h265::IOffload {
 public:
  NvTegraHevcDecoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, const DecoderConfig& config);
  ~NvTegraHevcDecoder() = default;
  NvTegraHevcDecoder(const NvTegraHevcDecoder&) = delete;
  NvTegraHevcDecoder& operator=(const NvTegraHevcDecoder&) = delete;

  // The session's hardware, and the hvcC record of the configuration when there is one. False (and the decoder must not be used) when the
  // configuration is not HEVC or its record is refused (Closed), or the engine, a channel, a syncpoint or memory is not to be had; error() says which.
  [[nodiscard]] bool prepare();
  NvTegraNvdecSession::Error error() const { return error_; }

  VideoCodec codec() const override { return VideoCodec::Hevc; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  const NvTegraVideoStatistics& engine_statistics() const { return engine_stats_; }
  const NvTegraNvdecStatus& last_status() const { return last_status_; }
  // The CPU decoder's count of decoded picture hashes and mismatches (the pictures the engine made are checked like the CPU's own).
  H265Decoder::HashStatistics hash_statistics() const { return cpu_.hash_statistics(); }
  void set_plane_hasher(IPlaneHasher* hasher) { cpu_.set_plane_hasher(hasher); }

 private:
  // h265::IOffload
  bool accepts(const h265::Sps& sps, const h265::Pps& pps) override;
  bool decode_picture(const h265::OffloadPicture& picture) override;

  // (inside the session's Use)
  [[nodiscard]] bool run_picture(const h265::OffloadPicture& picture);
  [[nodiscard]] bool assign_indices(const h265::OffloadPicture& picture, NvTegraHevcPicture* setup);
  [[nodiscard]] bool stand_in(uint32_t index);
  [[nodiscard]] bool gather_slices(const h265::OffloadPicture& picture, uint32_t* stream_bytes);
  void read_back(const h265::OffloadPicture& picture, const NvTegraBuffer& surface);
  void forget_indices();

  // The engine indices: the CPU decoder's buffer and order count of the picture each one's surface holds (slot -1: none).
  struct IndexState {
    int slot = -1;
    int poc = 0;
  };

  static constexpr uint32_t kBufferColMv = 0, kBufferFilter = 1, kBufferScaling = 2, kBufferTiles = 3;

  DecoderConfig config_;
  H265Decoder cpu_;
  NvTegraNvdecSession session_;
  NvTegraNvdecSession::Error error_ = NvTegraNvdecSession::Error::Closed;
  bool prepared_ = false;
  bool on_cpu_ = false;   // the last sequence asked about was refused (counted once until one is accepted again)
  IndexState indices_[kHevcPictureIndices];
  uint32_t buffer_width_ = 0, buffer_height_ = 0;   // the size the co-located motion and filter buffers are for
  uint32_t picture_index_ = 0;
  NvTegraNvdecStatus last_status_;
  NvTegraVideoStatistics engine_stats_;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};
static_assert(kHevcPictureIndices <= NvTegraNvdecSession::kMaxSlots);
static_assert(kHevcPictureIndices <= 17, "SET_PICTURE_LUMA_OFFSET0..16");

}  // namespace hardware::nv_tegra
