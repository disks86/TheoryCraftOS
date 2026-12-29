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

// AVC encode on the MFX engine: the PAK (docs/Hardware/Intel/Gen8Broadwell.md 13.4; fields from Gen8Broadwell.VideoCommands.md and
// Gen8Broadwell.MediaCommands.md). The motion search (VME) runs as media kernels on the render engine; their records are this
// side's input.
//
//  - MFX_FQM_STATE: the 16-bit reciprocals of the scaling lists, always sent.
//  - MFX_PAK_INSERT_OBJECT: header bits (SPS, PPS, slice header, tail) with the emulation and last-dword fields.
//  - MFC_AVC_PAK_OBJECT per macroblock (13.4's table), and the expansion of the VME motion vectors into the eight slots the PAK reads.
//  - The picture batch (13.4 steps 1 to 6, then the closing flush and the frame's status registers) and the slice batch it calls
//    (MFX_AVC_SLICE_STATE, the headers, the macroblocks, the tail, MI_BATCH_BUFFER_END).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxAvc.hpp"

namespace hardware::intel_gen8 {

// The four reciprocal tables of `lists`: 4x4 intra (Y, Cb, Cr) and inter, 8x8 intra and inter, each value 2^16 / the list entry at
// the transposed position (saturated to 0xffff for an entry of 1). False for an entry of 0 (H.264 scaling lists hold 1 to 255).
struct Gen8AvcFqm {
  uint16_t table4x4[2][48];
  uint16_t table8x8[2][64];
};
[[nodiscard]] bool gen8_avc_fqm(const Gen8AvcScalingLists& lists, Gen8AvcFqm* out);
// MFX_FQM_STATE for all four tables (4 x 34 dwords; the 4x4 tables fill 24 of the 32 data dwords, the rest 0).
[[nodiscard]] MemStatus gen8_mfx_avc_fqm(IntelMemCommandWriter& w, const Gen8AvcFqm& fqm);

// MFX_PAK_INSERT_OBJECT: `bits` bits of `data` (bytes in stream order, packed little-endian into dwords, the last dword padded with 0).
struct Gen8PakInsert {
  ConstByteView data;
  uint32_t bits = 0;                 // 1 to 4095 x 32
  uint8_t data_byte_offset = 0;      // 2 bits: bytes of the first dword to skip
  bool header_length_excluded = false;
  bool slice_header = false;
  uint8_t skip_emulation_bytes = 0;  // 4 bits: leading bytes the emulation insertion skips (the start code)
  bool emulation = false;            // insert emulation-prevention bytes
  bool last_header = false;
  bool end_of_slice = false;
  bool bitstream_start_reset = false;
};
[[nodiscard]] uint32_t gen8_pak_insert_dwords(const Gen8PakInsert& insert);   // the command's length, 0 when it is refused
[[nodiscard]] MemStatus gen8_mfx_pak_insert_object(IntelMemCommandWriter& w, const Gen8PakInsert& insert);

// The VME record's macroblock partition (inter macroblocks).
enum class Gen8AvcInterShape : uint8_t { P16x16, P16x8, P8x16, P8x8, P8x8Sub };
// The VME output gives one L0 and one L1 vector per 4x4 block in H.264 block order (luma4x4BlkIdx): 32 dwords. The PAK reads the
// first 8 dwords (L0 and L1 of the four 8x8 blocks), or all 32 for an 8x8 partition with sub-partitions. Rewrites `mvs` in place
// for the shape (the vector of each 8x8 block taken from its first 4x4 block, 16x8 and 8x16 halves replicated) and returns the
// vector count the PAK object announces (8 or 32); 0 when `mvs` holds fewer than 32 dwords.
[[nodiscard]] uint32_t gen8_avc_pak_expand_mvs(Gen8AvcInterShape shape, ArrayView<uint32_t> mvs);

struct Gen8AvcPakMacroblock {
  bool intra = false;
  uint32_t mv_count = 0;             // inter: 8 or 32 (from gen8_avc_pak_expand_mvs); intra: 0
  uint32_t mv_offset = 0;            // of the macroblock's vectors in the MV object (29 bits)
  uint32_t vme_type = 0;             // the macroblock type and flags of the VME record (DW3 without bits 13 and 17 to 22)
  bool force_dc_y = true, force_dc_cb = true, force_dc_cr = true;   // DW3 bits 19:17
  uint32_t column = 0, row = 0;
  uint8_t qp = 26;                   // 0 to 51
  uint32_t modes[3] = {};            // DW7 to DW9 from the VME record
  uint8_t max_size = 0, target_size = 0;   // in 16-bit words (per-macroblock rate control)
};
// MFC_AVC_PAK_OBJECT; `last` the slice's last macroblock.
[[nodiscard]] MemStatus gen8_mfc_avc_pak_object(IntelMemCommandWriter& w, const Gen8AvcPakMacroblock& mb, bool last);

// MI_BATCH_BUFFER_START of a second-level batch (bit 22), in the PPGTT (bit 8) or the GGTT. The address is dword aligned.
[[nodiscard]] MemStatus gen8_mi_batch_buffer_start_second_level(IntelMemCommandWriter& w, uint64_t address, bool ppgtt);

struct Gen8AvcEncode {
  Gen8AvcPicture picture;            // a frame picture (field and MBAFF encode are not part of 13.4's sequence)
  Gen8AvcImgEncode img;
  Gen8MfxSurface input;              // the source picture (surface ID 4)
  uint64_t input_address = 0;
  uint64_t reconstructed_address = 0;
  bool deblocking = true;            // post-deblocking output (the filter on), else pre-deblocking
  uint64_t references[16] = {};      // 0: slot unused (gets the first slot in use, or the reconstructed picture)
  uint8_t references_mocs = 0;
  Gen8MfxAddress vme_output;         // the motion vector object
  uint64_t vme_output_end = 0;
  Gen8MfxAddress coded;              // the PAK-BSE object
  uint64_t coded_end = 0;            // its end, the upper bound
  uint64_t intra_row = 0, deblocking_row = 0, bsd_mpc_row = 0, mpr_row = 0;
  uint64_t mb_status = 0;            // W x H x 16 bytes
  const Gen8AvcScalingLists* scaling = nullptr;   // null: flat
  Gen8AvcDirectMode direct;
  uint32_t lists = 0;                // reference lists used by the picture's slices: 0 (I), 1 (P), 2 (B)
  uint8_t ref_list[2][32] = {};
  uint64_t slice_batch = 0;          // the slice batch's address
  bool slice_batch_ppgtt = true;
  Gen8Engine engine = Gen8Engine::Vcs0;   // for the status registers
  uint64_t status_address = 0;       // 0: no status store; else the AvcEncode status set (13.5) stored here after the flush
  bool status_ggtt = false;
};
// The bytes the macroblock status buffer needs: W x H x 16.
[[nodiscard]] constexpr uint64_t gen8_avc_mb_status_bytes(uint32_t width_mbs, uint32_t height_mbs) {
  return uint64_t{width_mbs} * height_mbs * 16;
}
[[nodiscard]] uint64_t gen8_mfc_avc_picture_dwords(const Gen8AvcEncode& encode);
// The picture batch: flush with invalidate, pipe mode (encode), surface, indirect base, buffers, BSP, IMG (with the encode fields),
// QM, FQM, direct mode, the reference lists, the second-level start of the slice batch, flush, and the status registers.
[[nodiscard]] MemStatus gen8_mfc_avc_picture(IntelMemCommandWriter& w, const Gen8AvcEncode& encode);

struct Gen8AvcPakSlice {
  Gen8AvcSlice slice;                // the coding parameters (its bitstream fields are not used)
  Gen8AvcSliceEncode encode;
  ArrayView<const Gen8PakInsert> headers;   // the parameter sets and the slice header, in order
  ArrayView<const Gen8AvcPakMacroblock> macroblocks;   // consecutive from first_mb_in_slice
  Gen8PakInsert tail;                // the closing insert (tail.bits 0: none)
};
[[nodiscard]] uint64_t gen8_mfc_avc_slices_dwords(const Gen8AvcPicture& picture, ArrayView<const Gen8AvcPakSlice> slices);
// The slice batch: per slice its state (the next slice's start, the picture end for the last), headers, macroblocks (the last one
// flagged) and tail; then MI_BATCH_BUFFER_END. The slices must cover the picture in order without gaps.
[[nodiscard]] MemStatus gen8_mfc_avc_slices(IntelMemCommandWriter& w, const Gen8AvcPicture& picture, ArrayView<const Gen8AvcPakSlice> slices);

}  // namespace hardware::intel_gen8
