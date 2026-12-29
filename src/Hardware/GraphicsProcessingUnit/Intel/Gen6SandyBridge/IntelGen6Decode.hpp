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

// The decode batch of one picture on the Sandy Bridge video ring (docs/Hardware/Intel/Gen6SandyBridge.Video.md 3.1), for AVC, MPEG-2
// and progressive VC-1: the video-cache flush, the pipe mode with the output the codec's rule picks, the surface, the buffer
// addresses, the codec's picture state, then for every slice-data buffer its indirect base and the slice commands, the AVC phantom
// slices, and MI_BATCH_BUFFER_END. The engine has no hardware context (2.2): every batch programs the whole state.
//
// A builder writes a whole batch into `space` and returns the number of dwords through `*dwords`; on any failure (an argument against
// the document, a full buffer) `*dwords` is 0 and the batch must not run. The kernel side (ring tail, breadcrumb) is the request path's.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Mfx.hpp"

namespace hardware::intel_gen6 {

// What every decode batch points at: the decoded picture and the stream's scratch buffers (sized by mfx_decode_scratch_sizes), and
// the reference pictures in their frame-store slots (MfxFrameStores; 0 for an empty slot). Graphics addresses below 4 GiB.
struct MfxDecodeTarget {
  MfxSurface surface;
  uint64_t intra_row_store = 0;
  uint64_t deblocking_row_store = 0;
  uint64_t bsd_mpc_row_store = 0;
  uint64_t mpr_row_store = 0;
  uint64_t references[mfx::kFrameStores] = {};
  bool any_reference() const;
};

// ---------------------------------------------------------------- AVC

struct AvcSliceBuffer {
  uint64_t address = 0;                  // graphics address of the slice data, 4 KiB aligned
  ArrayView<const AvcSlice> slices;      // in decoding order; offsets are into this buffer
};
struct AvcDecodeJob {
  AvcPicture picture;
  const AvcScalingLists* scaling = nullptr;   // needed when picture.scaling_matrices
  MfxDecodeTarget target;                     // intra, deblocking, BSD/MPC and MPR row stores all needed
  AvcDirectMode direct;
  ArrayView<const AvcSliceBuffer> buffers;    // at least one slice in all
};
// The output rule of 3.2: post-deblocking when any slice has disable_deblocking_filter_idc other than 1.
bool avc_post_deblocking(const AvcDecodeJob& job);
// 3.1 for AVC: flush, pipe mode, surface, buffers, BSP buffers, MFX_AVC_IMG_STATE, MFX_AVC_QM_STATE (only with scaling matrices),
// MFX_AVC_DIRECTMODE_STATE; per buffer its MFX_IND_OBJ_BASE_ADDR_STATE and per slice MFX_AVC_REF_IDX_STATE (P: list 0, B: both),
// MFX_AVC_WEIGHTOFFSET_STATE (explicit weights), MFX_AVC_SLICE_STATE and MFD_AVC_BSD_OBJECT, with the first phantom slice before a
// first slice that does not start at macroblock 0; the last phantom slice; the batch end. Reference entries beyond a list's active
// count are written unused; an entry whose slot is empty is written with bit 7 (3.3); with no reference surface bound, the counts of P
// and B slices are written 0 and no reference list or weight table is sent.
[[nodiscard]] intel_mem::MemStatus build_avc_decode_batch(const AvcDecodeJob& job, ArrayView<uint32_t> space, uint32_t* dwords);

// ---------------------------------------------------------------- MPEG-2

struct Mpeg2SliceBuffer {
  uint64_t address = 0;
  ArrayView<const Mpeg2Slice> slices;
};
struct Mpeg2DecodeJob {
  Mpeg2Picture picture;
  const uint8_t (*intra_matrix)[64] = nullptr;       // loaded matrices, zig-zag order (nullptr: not loaded)
  const uint8_t (*non_intra_matrix)[64] = nullptr;
  MfxDecodeTarget target;                            // the BSD/MPC row store; references: forward and backward pictures
  ArrayView<const Mpeg2SliceBuffer> buffers;
};
// 3.1 for MPEG-2: flush, pipe mode (pre-deblocking only), surface, buffers, BSP buffers, MFX_MPEG2_PIC_STATE, MFX_MPEG2_QM_STATE per
// loaded matrix, then per buffer its base and the MFD_MPEG2_BSD_OBJECTs (with the field-position fix of 3.5); the batch end.
[[nodiscard]] intel_mem::MemStatus build_mpeg2_decode_batch(const Mpeg2DecodeJob& job, ArrayView<uint32_t> space, uint32_t* dwords);

// ---------------------------------------------------------------- VC-1

struct Vc1SliceBuffer {
  uint64_t address = 0;
  ArrayView<const Vc1Slice> slices;
};
struct Vc1DecodeJob {
  Vc1Picture picture;
  MfxDecodeTarget target;                  // deblocking and BSD/MPC row stores
  uint64_t bitplane = 0;                   // the packed bit-plane buffer (needed for a skipped picture or a present bit plane)
  uint64_t direct_mv_write = 0;            // this picture's direct-MV buffer (P and skipped pictures)
  uint64_t direct_mv_read = 0;             // the backward reference's (B pictures whose backward reference was a P picture)
  ArrayView<const Vc1SliceBuffer> buffers;
};
// The output rule: post-deblocking when the loop filter is on, else pre-deblocking.
// 3.1 for VC-1: flush, pipe mode, surface, buffers, BSP buffers (with the bit plane), MFX_VC1_PIC_STATE, MFX_VC1_PRED_PIPE_STATE,
// MFX_VC1_DIRECTMODE_STATE, then per buffer its base and the MFD_VC1_BSD_OBJECTs; the batch end. Interlaced pictures: Unsupported.
[[nodiscard]] intel_mem::MemStatus build_vc1_decode_batch(const Vc1DecodeJob& job, ArrayView<uint32_t> space, uint32_t* dwords);

}  // namespace hardware::intel_gen6
