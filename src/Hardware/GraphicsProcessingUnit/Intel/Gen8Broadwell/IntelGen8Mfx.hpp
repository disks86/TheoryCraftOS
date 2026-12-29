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

// The MFX video codec engine's commands (docs/Hardware/Intel/Gen8Broadwell.md 13.1 and 13.3; fields from
// Gen8Broadwell.VideoCommands.md): the commands every picture starts with, the scratch-buffer sizes per codec, and MPEG-2 decode.
//
//  - Gen8MfxAddress: a 64-bit graphics address with its MOCS dword (rule 5: MOCS 0 on Gen8, the page-table cacheability applies).
//  - The common picture commands of 13.1 in their order: MI_FLUSH_DW with the video pipeline cache invalidate, MFX_PIPE_MODE_SELECT
//    (long format, VLD mode, exactly one output enabled), MFX_SURFACE_STATE (NV12 or monochrome, Y-tiled; JPEG's three planes),
//    MFX_PIPE_BUF_ADDR_STATE, MFX_IND_OBJ_BASE_ADDR_STATE, MFX_BSP_BUF_BASE_ADDR_STATE, MFX_QM_STATE, and the closing MI_FLUSH_DW.
//  - gen8_mfx_scratch: the row-store and per-picture buffers of 13.1's table for every codec, each rounded up to 4 KiB.
//  - MPEG-2 (13.3): MFX_MPEG2_PIC_STATE, the quantiser matrices in raster order (from the bitstream's zig-zag order), and
//    MFD_MPEG2_BSD_OBJECT per slice with the next slice's position; gen8_mfx_mpeg2_picture emits a whole picture.
//
// Every emitter checks its arguments against the fields' widths and alignments before it writes anything (BadArgument), and
// reports a full writer as NoSpace.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen8 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

enum class Gen8MfxStandard : uint8_t { Mpeg2 = 0, Vc1 = 1, Avc = 2, Jpeg = 3, Vp8 = 5 };

struct Gen8MfxAddress {
  uint64_t address = 0;   // 0: the buffer is not used
  uint8_t mocs = 0;       // MemoryObjectControlState, 7 bits
};

// ---------------------------------------------------------------- 13.1 scratch buffers
struct Gen8MfxScratch {
  uint64_t intra_row = 0;
  uint64_t deblocking_row = 0;
  uint64_t bsd_mpc_row = 0;
  uint64_t mpr_row = 0;
  uint64_t direct_mv = 0;        // per picture (VC-1: per field of an interlaced picture)
  uint32_t direct_mv_count = 0;  // VC-1 interlaced: 2
  uint64_t bitplane = 0;
  uint64_t segmentation = 0;
};
inline constexpr uint32_t kGen8MfxMaxMbs = 256;   // 4096 pixels: the widest field of the picture commands (8 bits of W - 1)
// W and H in macroblocks, 1 to 256. BadArgument otherwise or for a standard that does not exist.
[[nodiscard]] MemStatus gen8_mfx_scratch(Gen8MfxStandard standard, uint32_t width_mbs, uint32_t height_mbs, bool interlaced, Gen8MfxScratch* out);

// ---------------------------------------------------------------- 13.1 common commands
// MI_FLUSH_DW with the video pipeline cache invalidate (bit 7), the first command of a picture; and the plain MI_FLUSH_DW that ends it.
[[nodiscard]] MemStatus gen8_mfx_flush(IntelMemCommandWriter& w, bool invalidate_video_cache);

struct Gen8MfxPipeMode {
  Gen8MfxStandard standard = Gen8MfxStandard::Avc;
  bool encode = false;
  bool pre_deblocking_output = false;    // exactly one of the two outputs (13.1 step 4)
  bool post_deblocking_output = false;
  bool stream_out = false;
  bool error_status_report = false;      // DW1 bit 11, with the report ID of DW3
  uint32_t error_report_id = 0;
};
[[nodiscard]] MemStatus gen8_mfx_pipe_mode_select(IntelMemCommandWriter& w, const Gen8MfxPipeMode& mode);

enum class Gen8MfxSurfaceFormat : uint8_t { Planar420 = 4, Monochrome = 12 };
struct Gen8MfxSurface {
  uint32_t surface_id = 0;               // 0 decoded and reference pictures, 4 encoder source, ...
  uint32_t width = 0, height = 0;        // pixels, 1 to 16384
  uint32_t pitch = 0;                    // bytes, 1 to 2^17
  Gen8MfxSurfaceFormat format = Gen8MfxSurfaceFormat::Planar420;
  bool interleaved_chroma = true;        // NV12; false for JPEG's separate planes
  uint32_t cb_row_offset = 0;            // rows from the Y plane (15 bits)
  uint32_t cr_row_offset = 0;            // JPEG only (16 bits)
};
[[nodiscard]] MemStatus gen8_mfx_surface_state(IntelMemCommandWriter& w, const Gen8MfxSurface& surface);

struct Gen8MfxPipeBuffers {
  Gen8MfxAddress pre_deblocking, post_deblocking, original, stream_out, intra_row, deblocking_row;
  uint64_t references[16] = {};
  uint8_t references_mocs = 0;
  Gen8MfxAddress status, ildb_stream_out, ildb_stream_out2;
};
// Every address 64-byte aligned and below 2^48.
[[nodiscard]] MemStatus gen8_mfx_pipe_buf_addr_state(IntelMemCommandWriter& w, const Gen8MfxPipeBuffers& buffers);

struct Gen8MfxIndirect {
  Gen8MfxAddress bitstream;             // the compressed data; the BSD objects give offsets from it
  uint64_t bitstream_end = 0;           // upper bound (0: none)
  Gen8MfxAddress mv;                    // encode: the VME output
  uint64_t mv_end = 0;
  Gen8MfxAddress it_coefficients, it_deblocking;
  uint64_t it_coefficients_end = 0, it_deblocking_end = 0;
  Gen8MfxAddress pak_bse;               // encode: the coded buffer
  uint64_t pak_bse_end = 0;
};
// Every address 4 KiB aligned (bits 31:12) and below 2^48.
[[nodiscard]] MemStatus gen8_mfx_ind_obj_base_addr_state(IntelMemCommandWriter& w, const Gen8MfxIndirect& indirect);

struct Gen8MfxBspBuffers {
  Gen8MfxAddress bsd_mpc_row, mpr_row, bitplane;
};
[[nodiscard]] MemStatus gen8_mfx_bsp_buf_base_addr_state(IntelMemCommandWriter& w, const Gen8MfxBspBuffers& buffers);

// MFX_QM_STATE: `type` (2 bits) and up to 64 matrix bytes, packed little-endian into DW2-17 (the rest 0).
[[nodiscard]] MemStatus gen8_mfx_qm_state(IntelMemCommandWriter& w, uint32_t type, ConstByteView matrix);

// ---------------------------------------------------------------- 13.3 MPEG-2
struct Gen8Mpeg2Picture {
  uint8_t f_code[2][2] = {{15, 15}, {15, 15}};   // [forward / backward][horizontal / vertical], 4 bits each
  uint8_t intra_dc_precision = 0;                // 2 bits
  uint8_t picture_structure = 3;                 // 1 top field, 2 bottom field, 3 frame
  bool top_field_first = false;
  bool frame_pred_frame_dct = false;
  bool concealment_motion_vectors = false;
  bool q_scale_type = false;
  bool intra_vlc_format = false;
  bool alternate_scan = false;
  uint8_t picture_coding_type = 1;               // 1 I, 2 P, 3 B
  uint32_t width_mbs = 0, height_mbs = 0;        // 1 to 256
  bool slice_concealment_disable = false;
};
[[nodiscard]] MemStatus gen8_mfx_mpeg2_pic_state(IntelMemCommandWriter& w, const Gen8Mpeg2Picture& picture);

// The bitstream's zig-zag order (ISO/IEC 13818-2 7.3, scan 0) to the raster order MFX_QM_STATE takes.
void gen8_mpeg2_raster_from_zigzag(const uint8_t (&zigzag)[64], uint8_t (&raster)[64]);

struct Gen8Mpeg2Slice {
  uint32_t offset = 0;            // of the slice data from the indirect bitstream base
  uint32_t size = 0;              // bytes
  uint32_t macroblock_byte = 0;   // byte offset of the first macroblock in the slice data
  uint8_t macroblock_bit = 0;     // and its bit (0 to 7)
  uint32_t column = 0, row = 0;   // the first macroblock
  uint32_t macroblocks = 0;       // in the slice, 1 to 255
  uint8_t quantiser_scale_code = 0;   // 5 bits
};
// One slice; `next_column` / `next_row` the next slice's first macroblock (the picture end for the last one).
[[nodiscard]] MemStatus gen8_mfx_mpeg2_bsd_object(IntelMemCommandWriter& w, const Gen8Mpeg2Slice& slice, uint32_t next_column,
                                                  uint32_t next_row, bool last);

struct Gen8Mpeg2Decode {
  Gen8Mpeg2Picture picture;
  Gen8MfxSurface output;                 // NV12, surface ID 0
  uint64_t output_address = 0;
  // Reference slots 0 to 3 (0: none): a frame-predicted picture uses 0 and 1 (forward, backward), a picture that may predict by field
  // also 2 and 3 (the references of its bottom-field selects); every empty slot and slots 4 to 15 repeat the last one given before them.
  uint64_t references[4] = {};
  Gen8MfxAddress bitstream;
  uint64_t bitstream_end = 0;
  uint64_t bsd_row_store = 0;            // gen8_mfx_scratch(Mpeg2, ...).bsd_mpc_row bytes
  ConstByteView intra_matrix;            // 64 bytes in raster order (MFX_QM_STATE type 0), or empty: not sent
  ConstByteView non_intra_matrix;        // type 1
  ArrayView<const Gen8Mpeg2Slice> slices;
  bool positions_in_frame_rows = false;  // a field picture whose slices give frame rows: halved (13.3)
};
// One MPEG-2 picture in the order of 13.1 and 13.3: flush with invalidate, pipe mode (pre-deblocking output only), surface, buffers,
// indirect base, BSP (BSD row store only), picture state, matrices, each slice, flush. BadArgument for no slices, slices out of
// order or outside the picture, or any field the emitters refuse; nothing is written then.
[[nodiscard]] MemStatus gen8_mfx_mpeg2_picture(IntelMemCommandWriter& w, const Gen8Mpeg2Decode& decode);

}  // namespace hardware::intel_gen8
