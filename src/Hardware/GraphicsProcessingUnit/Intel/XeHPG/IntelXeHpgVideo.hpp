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

// The decode frame layer of the video decode engines (docs/Hardware/Intel/XeHPG.md 13.1, XeHPG.VideoProgramming.md sections 1 to 7):
//
//  - the VDBOX registers of section 1 at the absolute offsets a command uses on VCS n (and the CPU's, +0x380000 on the media GT);
//  - the plan of each decode codec (section 2 to 7): the MI_FORCE_WAKEUP power well, the pipe (MFX, HCP, AVP), whether VD_CONTROL_STATE
//    (or AVP_VD_CONTROL_STATE) frames the picture, the VD_PIPELINE_FLUSH bits and the status registers stored at the end;
//  - XeHpgVideoFrame, the common frame wrapper of section 2: MI_FORCE_WAKEUP, the aux-table base on Meteor Lake / Arrow Lake, the status
//    start tag, every *_PIPE_MODE_SELECT between two MFX_WAIT, the scalable-mode pipe lock and unlock, and the end (memory implicit
//    flush, VD_PIPELINE_FLUSH, MI_FLUSH_DW with an optional fence, the status registers by MI_STORE_REGISTER_MEM, MI_FLUSH_DW, the end
//    tag, MI_BATCH_BUFFER_END), with the 64-byte status slot it fills and its decoding;
//  - the HuC stream-to-long conversion of short-format HEVC (section 4), every command and field;
//  - the internal buffer sizes of AVC (3), HEVC (4.1), VP9 (5.1) and AV1 (6.1, the generated AVP table).
//
// The picture and slice commands themselves (MFX_*, HCP_*, AVP_*: IntelXeHpgVideoCommandTables.hpp) go through XeHpgVideoFrame::command.
// Every encoder checks its arguments and the room first: on failure nothing of the step is written (BadArgument for a request against
// the document, NoSpace for a full writer, NotReady for a step out of order, Unsupported for what the platform does not have).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::intel_xehpg {

// --- Section 1: register addressing.
inline constexpr uint32_t kVdboxRegisterSpan = 0x4000;    // each VDBOX's registers lie in its 16 KiB (VCS0 0x1c0000, VCS1 0x1c4000)
inline constexpr uint32_t kMediaGtCpuOffset = 0x380000;   // the CPU's view of the Meteor Lake media GT (3.3); commands do not add it
inline constexpr uint32_t kHucDmemOffset = 0x2000;        // HUC_DMEM_STATE destination of the S2L parameter block (4)
inline constexpr uint32_t kMfxErrorMask = 0xfbff;         // MFX_ERROR_FLAG bits that mean an error
inline constexpr uint32_t kHcpCabacErrorMask = 0x0879;    // HCP_CABAC_STATUS bits that mean an error
inline constexpr uint32_t kHucS2lFailed = 1u << 15;       // HUC_STATUS
inline constexpr uint32_t kHucFirmwareLoaded = 1u << 6;   // HUC_STATUS2

// The offset a command uses for VDBOX register `offset` of VCS `instance` (0 to 7): false for another instance or an offset outside the
// VDBOX's span.
[[nodiscard]] bool vdbox_register(uint32_t instance, uint32_t offset, uint32_t* out);
// The same register as the CPU reaches it: + 0x380000 on the Meteor Lake / Arrow Lake media GT.
[[nodiscard]] bool vdbox_register_mmio(const XeHpgIdentity& identity, uint32_t instance, uint32_t offset, uint32_t* out);

// --- Sections 2 to 7: the decode codecs.
enum class VideoCodec : uint8_t { Avc, Mpeg2, Jpeg, Vp8, Hevc, Vp9, Av1 };
enum class VideoPipe : uint8_t { Mfx, Hcp, Avp };

// VD_PIPELINE_FLUSH dword 1 bits (XeHPG.CommandsVideo.md).
inline constexpr uint32_t kVdFlushHevcDone = 1u << 0, kVdFlushVdencDone = 1u << 1, kVdFlushMfxDone = 1u << 3,
                          kVdFlushParserDone = 1u << 4, kVdFlushAvpDone = 1u << 5, kVdFlushHevc = 1u << 16,
                          kVdFlushVdenc = 1u << 17, kVdFlushMfx = 1u << 19, kVdFlushAvp = 1u << 20;
// MI_FORCE_WAKEUP dword 1 (section 2 step 1): both mask bits, and the codec's well.
inline constexpr uint32_t kForceWakeHevcWell = 1u << 8, kForceWakeMfxWell = 1u << 9, kForceWakeWellMasks = (1u << 24) | (1u << 25);

inline constexpr uint32_t kVideoMaxStatusRegisters = 3;
struct VideoFramePlan {
  VideoPipe pipe;
  uint32_t force_wakeup;             // MI_FORCE_WAKEUP dword 1
  bool vd_control;                   // VD_CONTROL_STATE (AVP_VD_CONTROL_STATE for AV1) initialization and memory implicit flush
  uint32_t pipeline_flush;           // VD_PIPELINE_FLUSH dword 1; 0 for the MFX codecs, which end with MI_FLUSH_DW alone
  uint32_t pipe_mode_header;         // the *_PIPE_MODE_SELECT header the frame takes, and its length
  uint16_t pipe_mode_dwords;
  uint8_t status_count;              // the status registers of the codec, in the order stored
  uint32_t status[kVideoMaxStatusRegisters];
};
VideoFramePlan video_frame_plan(VideoCodec codec);

// --- The status slot one frame writes (section 2 steps 3 and 7): 64 bytes, 64-byte aligned.
inline constexpr uint32_t kVideoStatusSlotBytes = static_cast<uint32_t>(kCacheLineBytes);
inline constexpr uint32_t kVideoStatusStartDword = 0;      // submission + 1, written first
inline constexpr uint32_t kVideoStatusRegisterDword = 1;   // the codec's registers, then HUC_STATUS and HUC_STATUS2 after an S2L run
inline constexpr uint32_t kVideoStatusMaxRegisters = 8;
inline constexpr uint32_t kVideoStatusEndDword = 15;       // submission + 1 again, written last
static_assert((kVideoStatusRegisterDword + kVideoStatusMaxRegisters) <= kVideoStatusEndDword, "status registers overlap the end tag");
static_assert(kVideoStatusEndDword * 4 + 4 == kVideoStatusSlotBytes, "the end tag is the last dword of the slot");

struct VideoFrameSetup {
  VideoCodec codec = VideoCodec::Avc;
  uint32_t instance = 0;           // VCS instance the batch runs on (0 to 7; HuC work only on VCS0)
  uint64_t status_slot = 0;        // GPU address of the frame's status slot: 64-byte aligned, below 2^48
  bool status_ggtt = false;        // the slot (and the fence) are GGTT addresses (a kernel batch) rather than PPGTT
  uint32_t submission = 0;         // the tags are submission + 1 (section 2 step 3)
  bool huc_s2l = false;            // short-format HEVC: the batch runs the HuC S2L first and stores its two status registers
  uint64_t aux_table_root = 0;     // Meteor Lake / Arrow Lake: the aux table to load for compressed surfaces (0: none; 9.9)
  uint64_t fence_address = 0;      // 0: none; else MI_FLUSH_DW stores fence_value there (8-byte aligned)
  uint32_t fence_value = 0;
};

// Dwords of the steps, for a caller that sizes its batch.
inline constexpr uint32_t kVideoBeginMaxDwords = 2 + 9 + 4;            // MI_FORCE_WAKEUP, the aux pairs, MI_STORE_DATA_IMM
uint32_t video_pipe_mode_dwords(VideoCodec codec);                      // VD_CONTROL_STATE (HCP, AVP), MFX_WAIT, the command, MFX_WAIT
uint32_t video_end_dwords(const VideoFrameSetup& setup);

class XeHpgVideoFrame {
 public:
  XeHpgVideoFrame(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& writer, const VideoFrameSetup& setup)
      : identity_(identity), w_(writer), setup_(setup), plan_(video_frame_plan(setup.codec)) {}

  // Section 2 steps 1 to 3. BadArgument for an instance, slot or fence against the rules above, or huc_s2l on another codec than HEVC or
  // another engine than VCS0; Unsupported for an aux root on DG2 / ATS-M (flat CCS); BadArgument for an aux root not 32 KiB aligned.
  [[nodiscard]] XeHpgStatus begin();
  // The HuC stream-to-long conversion (section 4) between begin() and the HEVC pipe-mode select. See HucS2lJob.
  struct HucRegion {
    uint64_t address = 0;          // 0 with mocs 0: the region is not used
    uint8_t mocs = 0;              // the MOCS field of MEMORYADDRESSATTRIBUTES (7 bits, as the field takes it)
  };
  struct HucS2lSlice {
    uint32_t offset = 0;           // the slice data's offset from the bitstream base (below 2^29)
    uint32_t bytes = 0;            // its length (not 0)
  };
  struct HucS2lJob {
    uint8_t firmware_descriptor = 0;              // HUC_IMEM_STATE: the S2L kernel of the loaded and authenticated firmware
    uint64_t bitstream = 0;                       // stream-in base and its upper bound (exclusive), below 2^48
    uint64_t bitstream_end = 0;
    uint8_t bitstream_mocs = 0;
    ArrayView<const HucRegion> regions;           // HUC_VIRTUAL_ADDR_STATE: at most 16, the rest written as zero
    uint64_t dmem = 0;                            // the parameter block (64-byte aligned) and its size (a multiple of 64, 64 to 0x1ffc0)
    uint32_t dmem_bytes = 0;
    uint8_t dmem_mocs = 0;
    uint32_t media_soft_reset_counter = 0;        // HUC_PIPE_MODE_SELECT dword 2
    ArrayView<const HucS2lSlice> slices;          // at least one, each inside [bitstream, bitstream_end)
  };
  [[nodiscard]] XeHpgStatus huc_s2l(const HucS2lJob& job);
  static uint64_t huc_s2l_dwords(uint64_t slices);

  // Section 2 step 4: the codec's *_PIPE_MODE_SELECT (its header and length checked against the plan) between two MFX_WAIT (bit 8), for
  // HCP and AVP after VD_CONTROL_STATE initialization (the first time only, or again with `reinitialize`: AV1 re-runs the whole
  // picture state, initialization included, for every tile, section 6; video_pipe_mode_dwords counts it).
  [[nodiscard]] XeHpgStatus pipe_mode_select(ArrayView<const uint32_t> command, bool reinitialize = false);
  // VD_CONTROL_STATE with the scalable-mode pipe lock or unlock (HEVC, VP9, AV1 after the pipe-mode select; Unsupported for MFX).
  [[nodiscard]] XeHpgStatus scalable_pipe(bool lock);
  // Any other picture, slice or tile command, whole or not at all (after the pipe-mode select).
  [[nodiscard]] XeHpgStatus command(ArrayView<const uint32_t> dwords);
  // Section 2 steps 6 to 8 (after the pipe-mode select).
  [[nodiscard]] XeHpgStatus end();

  bool ended() const { return state_ == State::Ended; }

 private:
  enum class State : uint8_t { Created, Begun, HucDone, Picture, Ended };
  [[nodiscard]] XeHpgStatus vd_control(uint32_t dword1, uint32_t dword2);
  uint32_t status_register_count() const;

  const XeHpgIdentity& identity_;
  intel_mem::IntelMemCommandWriter& w_;
  VideoFrameSetup setup_;
  VideoFramePlan plan_;
  State state_ = State::Created;
};

// What a finished frame's status slot says.
struct VideoDecodeStatus {
  bool error = false;              // MFX_ERROR_FLAG & 0xfbff, HCP_CABAC_STATUS & 0x0879, error blocks, AVP_DEC_ERROR_STATUS != 0, S2L
  bool error_blocks_known = false; // VP8 and AV1: not known (see the status file)
  uint32_t error_blocks = 0;       // concealed macroblocks (MFX_MB_COUNT 15:0) or CTBs with errors (HCP_DEC_STATUS 31:18)
  bool crc_known = false;
  uint32_t crc = 0;                // MFX_FRAME_CRC or HCP_FRAME_CRC
  bool huc_ran = false;
  bool huc_s2l_failed = false;     // HUC_STATUS bit 15
  bool huc_loaded = false;         // HUC_STATUS2 bit 6: the firmware was loaded and authenticated
  uint32_t raw[kVideoStatusMaxRegisters] = {};
};
// Decodes `slot` (the 64 bytes the frame of `setup` wrote). NotReady while either tag is not submission + 1 (the frame has not finished);
// Dead when the codec's first status register reads all-ones; BadArgument for a slot that is not 64 bytes.
[[nodiscard]] XeHpgStatus read_video_status(const VideoFrameSetup& setup, ConstByteView slot, VideoDecodeStatus* out);

// --- Internal buffers (sections 3, 4.1, 5.1, 6.1). Pictures are 1 to kVideoMaxDimension pixels on each side (a bound of the arithmetic,
// not a hardware limit: the document gives none). The size is in bytes.
inline constexpr uint32_t kVideoMaxDimension = 16384;
enum class ChromaFormat : uint8_t { Yuv400, Yuv420, Yuv422, Yuv444 };

enum class AvcBuffer : uint8_t { DeblockingFilterRowStore, BsdMpcRowStore, IntraRowStore, MprRowStore, DirectMvPerPicture };
[[nodiscard]] XeHpgStatus avc_buffer_size(AvcBuffer buffer, uint32_t width, uint32_t height, uint64_t* bytes);

enum class HevcBuffer : uint8_t {
  DeblockingLine, DeblockingTileLine, DeblockingTileColumn, MvUpRightColumn, MetadataLine, MetadataTileLine, MetadataTileColumn,
  IntraUpRightColumn, IntraLeftReconColumn, SaoLine, SaoTileLine, SaoTileColumn, SaoRowStore, MvTemporal, CabacStreamOut,
};
struct HevcBufferParams {
  uint32_t width = 0, height = 0;
  uint8_t log2_ctb = 4;            // 4, 5 or 6
  uint8_t bit_depth = 8;           // the maximum of luma and chroma: 8 to 12
  ChromaFormat chroma = ChromaFormat::Yuv420;
  uint64_t max_frame_bytes = 0;    // CABAC stream-out only (scalable decode)
};
// BadArgument for a size, CTB, bit depth or chroma format against 4.1 (monochrome for the buffers whose tables have no row for it).
[[nodiscard]] XeHpgStatus hevc_buffer_size(HevcBuffer buffer, const HevcBufferParams& params, uint64_t* bytes);

enum class Vp9Buffer : uint8_t {
  DeblockingLine, DeblockingTileLine, DeblockingTileColumn, MetadataLine, MetadataTileLine, MetadataTileColumn, MvTemporal,
  SegmentId, HvdLine, HvdTile, IntraUpRightColumn, IntraLeftReconColumn, CabacStreamOut,
};
struct Vp9BufferParams {
  uint32_t width = 0, height = 0;
  uint8_t bit_depth = 8;           // 8, 10 or 12
  ChromaFormat chroma = ChromaFormat::Yuv420;   // 4:2:0 or 4:4:4 (others are rejected)
  uint64_t max_frame_bytes = 0;
};
[[nodiscard]] XeHpgStatus vp9_buffer_size(Vp9Buffer buffer, const Vp9BufferParams& params, uint64_t* bytes);

struct Av1BufferParams {
  uint32_t width = 0, height = 0;
  bool sb128 = false;              // 128x128 superblocks
  uint8_t bit_depth = 8;           // 8 or 10 (the table has no 12-bit columns)
  uint32_t tile_width_sb = 0;      // T: superblocks per tile width (1 to F)
  uint32_t tile_columns = 1;       // 1 to F
  uint32_t tiles = 1;              // at least tile_columns
};
// `buffer` is the AvpBufferType index of 6.1 (0 to 37, video_tables::kAvpBuffers).
[[nodiscard]] XeHpgStatus av1_buffer_size(uint32_t buffer, const Av1BufferParams& params, uint64_t* bytes);

}  // namespace hardware::intel_xehpg
