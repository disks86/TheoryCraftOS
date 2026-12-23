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

// The Gen11 video engines: docs/Hardware/Intel/Gen11IceLake.md section 13 and the Video companion (Gen11IceLake.Video.md).
//
//  - the engine list a codec layer sees (VDBOXes in physical order, which of them reach the SFC, the VEBOX and its slices, whether a
//    two-VDBOX scalable decode is possible) and the SFC ownership rule and lock status (13, 5.2);
//  - the relative-MMIO convention of companion section 2: a VCS0 register address (0x1C0000-0x1FFFFF) is written as `address & 0x3FFF`
//    with the command's "add CS MMIO start offset" bit, so one batch runs on either VDBOX; the absolute alternative per engine;
//  - the status registers read after each frame (companion section 2), the sets each operation stores, and their decoders;
//  - the frame prolog and epilog of companion section 3 (started tag, VD_PIPELINE_FLUSH, MI_FLUSH_DW with the video pipeline cache
//    invalidate, the status registers, the done tag, MI_BATCH_BUFFER_END) and MFX_WAIT;
//  - a checker for the per-codec command order of companion sections 3.1 to 3.4 and the HuC short-to-long sequence;
//  - the size of every HCP scratch buffer (5.1, 5.2), the row-store cache placement (5.3) and the scalable-decode rules (6).
//
// Encoders write nothing on failure (NoSpace for a full writer, BadArgument against the document, Unsupported for what Gen11 lacks).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_icl {

// --- engines (13, companion 1)

struct IclVideoEngines {
  uint8_t vdbox_count = 0;
  IclEngine vdbox[2] = {IclEngine::Vcs0, IclEngine::Vcs2};   // the present VDBOXes in physical order (the first vdbox_count are valid)
  uint32_t sfc_engines = 0;      // IclEngine bits of the engines that may issue SFC_LOCK (the VDBOX with SFC access, the VEBOX)
  bool vebox = false;
  uint8_t vebox_slices = 0;      // companion 1: 2 on Ice Lake with at least 4 subslices, else 1 (0 without a VEBOX)
  bool scalable_decode = false;  // two VDBOXes: the two-pipe HEVC/VP9 decode of companion 6 is possible
  bool hevc_vdbox[2] = {};       // every VDBOX has the HCP pipeline (13)
};
IclVideoEngines video_engines(IclPlatform platform, const IclTopology& topology);

// 13: only the VDBOX with SFC access and the VEBOX may use the scaler. Ok, or Unsupported (the engine has no SFC path or is absent).
[[nodiscard]] intel_mem::MemStatus check_sfc_user(const IclTopology& topology, IclEngine engine);

// 5.2: the SFC lock status of each engine (VCS base + 0x890 bit 0, VECS base + 0x2014 bit 0). `*owner` is the engine that uses the SFC
// now, `*in_use` false when none does. Invalid when two engines claim it, NoWake/Dead as for any read.
inline constexpr uint32_t kVcsSfcLockStatus = 0x890, kVcsSfcInUse = 1u << 0, kVcsSfcLockAck = 1u << 1;
inline constexpr uint32_t kVecsSfcUsage = 0x2014, kVecsSfcInUse = 1u << 0;
[[nodiscard]] intel_mem::MemStatus read_sfc_owner(intel_mem::IntelMemUncore& uncore, const IclTopology& topology, bool* in_use,
                                                  IclEngine* owner);

// --- relative MMIO (companion 2)

inline constexpr uint32_t kVideoMmioFirst = 0x1C0000;
inline constexpr uint32_t kVideoMmioEnd = 0x200000;   // exclusive
inline constexpr uint32_t kVideoRelativeMask = 0x3FFF;

struct VideoMmio {
  uint32_t offset;
  bool relative;
};
// The form a register takes in a video batch: VCS0-range addresses become engine-relative, others stay as they are.
constexpr VideoMmio video_mmio(uint32_t offset) {
  const bool inside = offset - kVideoMmioFirst < kVideoMmioEnd - kVideoMmioFirst;
  return VideoMmio{inside ? (offset & kVideoRelativeMask) : offset, inside};
}
// The absolute address of the VCS0-named register `vcs0_offset` on `engine` (VCS0, VCS2 or VECS0): its base + (offset & 0x3FFF).
// BadArgument outside the VCS0 range or for a non-video engine.
[[nodiscard]] intel_mem::MemStatus video_absolute(IclEngine engine, uint32_t vcs0_offset, uint32_t* out);

// MI_LOAD_REGISTER_IMM / MI_STORE_REGISTER_MEM / MI_LOAD_REGISTER_MEM / MI_LOAD_REGISTER_REG for a video batch, each address converted
// with video_mmio(). An LRI whose writes mix relative and absolute registers is split into one command per run (the bit applies to the
// whole command); the room for all of them is checked first.
class IntelIclVideoMmio {
 public:
  IntelIclVideoMmio() : commands_(1100) {}
  [[nodiscard]] intel_mem::MemStatus load_register_imm(intel_mem::IntelMemCommandWriter& w, ArrayView<const intel_mem::RegisterWrite> writes) const;
  [[nodiscard]] intel_mem::MemStatus load_register_imm(intel_mem::IntelMemCommandWriter& w, uint32_t offset, uint32_t value) const {
    const intel_mem::RegisterWrite one[1] = {{offset, value}};
    return load_register_imm(w, ArrayView<const intel_mem::RegisterWrite>(one));
  }
  [[nodiscard]] intel_mem::MemStatus store_register_mem(intel_mem::IntelMemCommandWriter& w, uint32_t offset, uint64_t address, bool ggtt = true) const;
  [[nodiscard]] intel_mem::MemStatus load_register_mem(intel_mem::IntelMemCommandWriter& w, uint32_t offset, uint64_t address, bool ggtt = true) const;
  [[nodiscard]] intel_mem::MemStatus load_register_reg(intel_mem::IntelMemCommandWriter& w, uint32_t source, uint32_t destination) const;

 private:
  intel_mem::IntelMemCommands commands_;
};

// --- status registers (companion 2), named by their VCS0 address

enum class VideoStatus : uint8_t {
  CsEngineId,                // 0x1C008C
  MfxErrorFlags,             // 0x1C0800
  MfxFrameCrc,               // 0x1C0850
  MfxMbCount,                // 0x1C0868
  MfcBitstreamBytes,         // 0x1C08A0
  MfcSyntaxBits,             // 0x1C08A4
  MfcImageStatusMask,        // 0x1C08B4
  MfcImageStatusControl,     // 0x1C08B8
  MfcQpStatusCount,          // 0x1C08BC
  MfcBitstreamBytesSlice,    // 0x1C08D0
  MfcAvcSlices,              // 0x1C0954
  Vp8Brc0,                   // 0x1C0900 .. 0x1C0928: eleven MFX_VP8_BRC_* registers
  Vp8Brc10 = Vp8Brc0 + 10,
  HucStatus,                 // 0x1C2000
  HucKernelHeader,           // 0x1C2014
  HucStatus2,                // 0x1C23B0
  HcpDecodeStatus,           // 0x1C2800
  HcpCabacStatus,            // 0x1C2804
  HcpFrontEndStreamOutSize,  // 0x1C2828
  HcpBitstreamBytes,         // 0x1C28A0
  HcpBitstreamBytesNoHeader, // 0x1C28A4
  HcpSyntaxBits,             // 0x1C28A8
  HcpImageStatusMask,        // 0x1C28B8
  HcpImageStatusControl,     // 0x1C28BC
  HcpQpStatusCount,          // 0x1C28C0
  HcpSliceCount,             // 0x1C28C8
  VdencModeTimer,            // 0x1C28DC
  HcpVp9BitstreamBytes,      // 0x1C28E0
  HcpVp9BitstreamBytesNoHeader,   // 0x1C28E4
  HcpVp9ImageStatusMask,     // 0x1C28F0
  HcpVp9ImageStatusControl,  // 0x1C28F4
  Count,
};
inline constexpr uint32_t kVideoStatusCount = static_cast<uint32_t>(VideoStatus::Count);
uint32_t video_status_register(VideoStatus status);

// What a frame ran; status_set() is the registers its epilog stores, in the order of the status record.
enum class VideoOperation : uint8_t {
  MfxDecode,          // AVC, MPEG-2, VC-1, JPEG, VP8 decode: error flags, MB count, frame CRC
  MfxEncode,          // AVC, MPEG-2, JPEG PAK: byte and bit counts, image status mask/control, QP status, per-slice bytes, slices
  Vp8Encode,          // the MFX encode set plus the eleven VP8 BRC statistics
  HevcDecode,         // HCP decode and CABAC status
  Vp9Decode,          // the same pair
  ScalableFrontEnd,   // HCP status and the CABAC front-end stream-out size (companion 6)
  HevcEncode,         // HCP byte and bit counts, image status mask/control, QP status, slices, VDEnc mode timer
  Vp9Encode,          // the VP9 byte counts and image status mask/control
  Huc,                // HUC_STATUS, HUC_STATUS2
};
ArrayView<const VideoStatus> status_set(VideoOperation operation);

// Image status control (companion 2, second table).
struct MfxImageStatus {
  bool max_mb_size_exceeded;     // bit 0
  bool frame_bit_count_exceeded; // bit 1
  bool panic;                    // bit 2
  bool missing_huffman_code;     // bit 3 (JPEG encode)
  uint8_t passes;                // bits 11:8
  bool slice_overflow;           // bit 12 (VDEnc)
  uint8_t passes_polarity_change;   // bits 14:13
  bool slice_qp_polarity_change;    // bit 15
  int8_t suggested_slice_qp_delta;  // bits 23:16, an 8-bit two's complement value (bits 22:16 the low part, 23 the top bit)
  int8_t cumulative_slice_delta_qp; // bits 31:24
};
MfxImageStatus decode_mfx_image_status(uint32_t control);

struct HcpImageStatus {
  bool lcu_max_size_violated;    // bit 0
  bool frame_bit_count_overrun;  // bit 1
  bool frame_bit_count_underrun; // bit 2
  uint8_t passes;                // bits 11:8
  uint8_t cumulative_loop_filter_delta;   // bits 22:16 (7 bits, as stored)
  int8_t cumulative_frame_delta_qp;       // bits 31:24
};
HcpImageStatus decode_hcp_image_status(uint32_t control);

struct HucStatus {
  bool kernel_ok;          // HUC_STATUS bit 15: the kernel ran without a critical error
  bool avc_brc_error;      // bit 29
  bool hevc_vp9_brc_error; // bit 30
  bool reencode;           // bit 31: the PAK integration kernel asks for another pass
};
HucStatus decode_huc_status(uint32_t value);
inline constexpr uint32_t kHucStatusKernelOk = 1u << 15;
struct HucStatus2 {
  bool image_loaded;       // bit 6: a valid kernel image is in IMEM
  uint16_t errors;         // bits 15:1 without bit 6, in place
};
HucStatus2 decode_huc_status2(uint32_t value);

// MFX decode: no error flags, and the macroblock count the expected one (anything else wants error concealment).
constexpr bool mfx_decode_clean(uint32_t error_flags, uint32_t mb_count, uint32_t expected_mbs) {
  return (error_flags == 0) & (mb_count == expected_mbs);
}

// --- frame prolog, epilog (companion 3)

// VD_PIPELINE_FLUSH dword 1 (VideoCommands companion): "pipeline done" waits for the pipeline, "command flush" flushes it.
inline constexpr uint32_t kVdFlushHevcDone = 1u << 0, kVdFlushVdencDone = 1u << 1, kVdFlushMfxDone = 1u << 3;
inline constexpr uint32_t kVdFlushParserDone = 1u << 4;
inline constexpr uint32_t kVdFlushHevcFlush = 1u << 16, kVdFlushVdencFlush = 1u << 17, kVdFlushMfxFlush = 1u << 19;
inline constexpr uint32_t kVdFlushDefined = kVdFlushHevcDone | kVdFlushVdencDone | kVdFlushMfxDone | kVdFlushParserDone | kVdFlushHevcFlush |
                                            kVdFlushVdencFlush | kVdFlushMfxFlush;
// The flush an HCP (HEVC or VP9) frame ends with: HEVC pipeline done and flushed.
inline constexpr uint32_t kVdFlushHcpFrame = kVdFlushHevcDone | kVdFlushHevcFlush;
inline constexpr uint32_t kVdFlushVdencFrame = kVdFlushHcpFrame | kVdFlushVdencDone | kVdFlushVdencFlush;

// Where a frame reports itself: the started and done tags (MI_STORE_DATA_IMM, GGTT, dword aligned) and the status record
// (status_set() registers, one dword each, from `registers`, dword aligned).
struct VideoFrameStatus {
  uint64_t tag_address = 0;
  uint32_t started_tag = 0;
  uint32_t done_tag = 0;
  uint64_t registers = 0;
  bool ggtt = true;
};

class IntelIclVideoFrame {
 public:
  IntelIclVideoFrame() : commands_(1100) {}
  // MI_STORE_DATA_IMM of the started tag.
  [[nodiscard]] intel_mem::MemStatus prolog(intel_mem::IntelMemCommandWriter& w, const VideoFrameStatus& status) const;
  // VD_PIPELINE_FLUSH with `vd_flush` (0: none, as for an MFX frame; otherwise defined bits only), MI_FLUSH_DW with the video pipeline
  // cache invalidate, MI_STORE_REGISTER_MEM of every register of `operation` (relative MMIO), MI_STORE_DATA_IMM of the done tag,
  // MI_BATCH_BUFFER_END (with `end`).
  [[nodiscard]] intel_mem::MemStatus epilog(intel_mem::IntelMemCommandWriter& w, VideoOperation operation, uint32_t vd_flush,
                                            const VideoFrameStatus& status, bool end = true) const;
  [[nodiscard]] intel_mem::MemStatus vd_pipeline_flush(intel_mem::IntelMemCommandWriter& w, uint32_t flags) const;
  // MFX_WAIT, with the sync flag (the video pipeline stalls until the commands before it are done): between pipeline switches.
  [[nodiscard]] intel_mem::MemStatus mfx_wait(intel_mem::IntelMemCommandWriter& w, bool sync = true) const;
  static uint32_t epilog_dwords(VideoOperation operation, uint32_t vd_flush, bool end);

 private:
  intel_mem::IntelMemCommands commands_;
  IntelIclVideoMmio mmio_;
};

// --- command order (companion 3)

enum class VideoSequence : uint8_t {
  HevcDecode,       // 3.1 long format (with HCP_TILE_CODING for a scalable back end)
  Vp9Decode,        // 3.2
  AvcDecodeLong,    // 3.3 long format
  AvcDecodeShort,   // 3.3 short format
  Mpeg2Decode,      // 3.4
  JpegDecode,
  Vc1Decode,
  Vp8Decode,
  HucShortToLong,   // 3.1, the S2L batch
};

struct VideoOrderResult {
  intel_mem::MemStatus status = intel_mem::MemStatus::Ok;   // BadArgument: out of order or missing; Invalid: a command the walker
                                                            // does not know or one that runs past the batch
  uint32_t dword = 0;        // where the first problem is (the batch size when something is missing at the end)
  uint32_t slices = 0;       // slice groups seen (scans for JPEG, frames for VP8)
  bool flushed = false;      // the codec commands end with the flush of companion 3
};
// Walks `batch` (whole commands only), skipping MI_NOOP, MFX_WAIT and the MI framing commands, and checks the codec commands against
// the order of `sequence`. HCP and HuC batches must end with VD_PIPELINE_FLUSH then an MI_FLUSH_DW with the video pipeline cache
// invalidate; MFX batches with the MI_FLUSH_DW. The walk stops at MI_BATCH_BUFFER_END or the end of `batch`.
VideoOrderResult check_video_order(VideoSequence sequence, ArrayView<const uint32_t> batch);

// --- HuC kernels (companion 3.1, 4)

inline constexpr uint32_t kHucDmemOffset = 0x2000;   // HUC_DMEM_OFFSET_RTOS_GEMS
enum class HucKernel : uint8_t {
  ShortToLong = 1,
  AvcBrcInit = 4,
  AvcBrcUpdate = 5,
  HevcBrcInit = 8,
  HevcBrcUpdate = 9,
  HevcBrcLowDelay = 10,
  Vp9BrcInit = 11,
  Vp9BrcUpdate = 12,
  Vp9ProbabilityUpdate = 13,
  CommandInitializer = 14,
  PakIntegration = 15,
  HevcLookAhead = 16,
};

// --- scratch buffers (companion 5)

enum class VideoChroma : uint8_t { Monochrome, Yuv420, Yuv422, Yuv444 };

struct HevcScratchRequest {
  uint32_t width = 0, height = 0;    // pixels, 1 to 16384
  uint32_t log2_lcu = 6;             // 4, 5 or 6 (LCU 16, 32, 64)
  uint32_t bit_depth = 8;            // 8 to 12
  VideoChroma chroma = VideoChroma::Yuv420;
  uint64_t max_frame_bytes = 0;      // for the CABAC stream-out buffer (scalable decode); 0: not needed
};
struct HevcScratchSizes {
  uint64_t deblocking_line = 0, deblocking_tile_line = 0, deblocking_tile_column = 0;
  uint64_t mv_up_right_column = 0;
  uint64_t metadata_line = 0, metadata_tile_line = 0, metadata_tile_column = 0;
  uint64_t intra_up_right_column = 0, intra_left_recon_column = 0;
  uint64_t sao_line = 0, sao_tile_line = 0, sao_tile_column = 0;
  uint64_t mv_temporal = 0;          // per reference picture (collocated MV buffer)
  uint64_t cabac_stream_out = 0;     // 0 when max_frame_bytes is 0
};
// BadArgument for a size, LCU or bit depth out of range; Unsupported for monochrome (not an HEVC format of the platform, companion 1,
// and rejected by the SAO tile-column calculation).
[[nodiscard]] intel_mem::MemStatus hevc_scratch_sizes(const HevcScratchRequest& request, HevcScratchSizes* out);

struct Vp9ScratchRequest {
  uint32_t width = 0, height = 0;    // pixels, 1 to 16384 (converted to 64x64 superblocks)
  uint32_t bit_depth = 8;            // 8 to 12
  VideoChroma chroma = VideoChroma::Yuv420;
  uint64_t max_frame_bytes = 0;
};
struct Vp9ScratchSizes {
  uint64_t deblocking_line = 0, deblocking_tile_line = 0, deblocking_tile_column = 0;
  uint64_t intra_up_right_column = 0, intra_left_recon_column = 0;
  uint64_t hvd_line = 0, hvd_tile_line = 0;
  uint64_t metadata_line = 0, metadata_tile_line = 0, metadata_tile_column = 0;
  uint64_t mv_temporal = 0;          // current and collocated, each
  uint64_t segment_id = 0;
  uint64_t cabac_stream_out = 0;
};
// Unsupported for 4:2:2, 4:4:0 (no such value here) and monochrome: the size function rejects them.
[[nodiscard]] intel_mem::MemStatus vp9_scratch_sizes(const Vp9ScratchRequest& request, Vp9ScratchSizes* out);

// --- row-store cache (companion 5.3)

struct RowStoreSupport {
  bool dat = true, df = true, sao = true, hvd = true, vdenc = true;
};
struct RowStoreSlot {
  bool sram = false;       // in the VDBOX's row-store SRAM (HCP_PIPE_BUF_ADDR_STATE cache select); otherwise a memory buffer
  uint32_t address = 0;    // SRAM address in cache lines
};
struct RowStorePlacement {
  RowStoreSlot dat, df, sao, hvd;
};
RowStorePlacement hevc_row_store(uint32_t width, uint32_t bit_depth, VideoChroma chroma, const RowStoreSupport& support = {});
RowStorePlacement vp9_row_store(uint32_t width, uint32_t bit_depth, VideoChroma chroma, const RowStoreSupport& support = {});
// VDEnc VP9's row store: SRAM 180 at width <= 1920 (570 for 4:4:4 or 10-bit), memory otherwise.
RowStoreSlot vdenc_vp9_row_store(uint32_t width, uint32_t bit_depth, VideoChroma chroma, const RowStoreSupport& support = {});

// --- scalable decode (companion 6)

enum class HcpPipeRole : uint8_t { Legacy, FrontEnd, BackEndLeft, BackEndRight };
// HCP_PIPE_MODE_SELECT dword 1 bits for the role: pipe work mode (bits 16:15) and multi-engine mode (bits 14:13).
uint32_t hcp_pipe_mode_bits(HcpPipeRole role);

struct ScalableDecodeRequest {
  bool vp9 = false;                  // HEVC otherwise
  uint32_t width = 0, height = 0;
  uint32_t bit_depth = 8;
  VideoChroma chroma = VideoChroma::Yuv420;
  bool balanced_engine = false;      // the context is load-balanced across both VDBOXes (the kernel's virtual engine)
};
// Whether a frame is decoded on two pipes: two VDBOXes, a balanced context, and a picture of at least 3840 x 1440 (by area) for the
// range-extension formats (4:2:2, 4:4:4) or 5120 x 2160 for 8- and 10-bit 4:2:0, never at a width of 2048 or less.
bool use_scalable_decode(const IclVideoEngines& engines, const ScalableDecodeRequest& request);

}  // namespace hardware::intel_icl
