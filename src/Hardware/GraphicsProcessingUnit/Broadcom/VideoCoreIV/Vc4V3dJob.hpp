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

// Job validation (docs/Hardware/Broadcom/VideoCoreIV.md section 10.6) and the job memory layout of 10.7. The GPU has no MMU and reaches every byte
// of memory, so a job from an untrusted client never runs as the client wrote it: its binning list is copied packet by packet through a whitelist,
// with the binning configuration rewritten onto a binner slot and every index-buffer address replaced by a checked bus address; its shader records
// are copied and given the addresses of validated shaders and of copied uniform streams; every texture configuration word a shader will read is
// checked against its buffer and relocated; every attribute is checked against its buffer for the largest index any draw uses; and the six render
// surfaces are checked and turned into the frame description the rendering list is built from (Vc4V3dRenderList).
//
// The submission (Vc4V3dSubmit) has the shape of the Linux `drm_vc4_submit_cl` (section 17), with the client's buffer handles already resolved to
// Vc4V3dJobBuffer entries. validate_job() writes the validated job into memory the caller provides: the binning list at offset 0, the shader records
// at align(bcl, 16), the uniform streams after them (10.7). The caller has allocated that memory (job_memory_bound() bytes) and, for a job with a
// binning list, taken a binner slot; it cleans both for the device afterwards.
//
// Decisions of the unit where 10.6 leaves a point open, or where following the text literally would let a job reach memory it does not own (listed
// under Open gaps in the status file):
//  - the tile range must lie inside the binned area (max < bin tiles; the kernel accepts one tile past it) and inside the frame
//    (max < ceil(size / tile size)): a branch to a tile list that was never binned would run whatever the slot holds;
//  - a full-resolution surface must hold the last tile's whole 16 KiB image: 16384 * (ceil(width / 32) * max_y + max_x + 1);
//  - load/store surfaces must name their own buffer (colour for the colour read, Z/stencil for the Z/stencil surfaces);
//  - a draw with a primitive mode the description does not have (7..15) is rejected; a zero-length array draw raises no maximum index;
//  - a buffer that holds a texture must start on a 4 KiB boundary (P0 carries address bits 31:12 only).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRenderList.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dShaderValidator.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc4_v3d {

// One entry of a job's buffer list.
struct Vc4V3dJobBuffer {
  uint32_t bus = 0;      // bus address of byte 0
  uint32_t bytes = 0;
  const Vc4V3dValidatedShader* shader = nullptr;   // set only for a validated shader buffer
  uint32_t shader_offset = 0;                      // where its code was placed (11.9)
};

inline constexpr uint32_t kNoSurface = 0xffffffff;
inline constexpr uint16_t kSurfaceReadIsFullRes = 1u << 0;
struct Vc4V3dSubmitSurface {
  uint32_t hindex = kNoSurface;   // into the buffer list, or kNoSurface
  uint32_t offset = 0;
  uint16_t bits = 0;    // colour write: the rendering-mode flag word; reads and the Z/stencil write: the low 16 bits of a general load/store
  uint16_t flags = 0;   // kSurfaceReadIsFullRes on a read
};

inline constexpr uint32_t kSubmitUseClearColor = 1u << 0, kSubmitFixedRclOrder = 1u << 1, kSubmitRclIncreasingX = 1u << 2,
                          kSubmitRclIncreasingY = 1u << 3;
inline constexpr uint32_t kMaxRenderExtent = 4096;
inline constexpr uint32_t kBinSlotBytes = 512u << 10;

struct Vc4V3dSubmit {
  ConstByteView bin_cl;       // empty: no binning (a render-only job)
  ConstByteView shader_rec;   // per record: u32 buffer indices (FS, VS, CS, one per attribute), then the record
  ConstByteView uniforms;     // per shader of each record, FS, VS, CS: u32 texture buffer indices (one per sample), then its uniforms
  ArrayView<const Vc4V3dJobBuffer> buffers;
  uint32_t shader_rec_count = 0;
  uint16_t width = 0, height = 0;
  uint8_t min_x_tile = 0, min_y_tile = 0, max_x_tile = 0, max_y_tile = 0;
  Vc4V3dSubmitSurface color_read, color_write, zs_read, zs_write, msaa_color_write, msaa_zs_write;
  uint32_t clear_color[2] = {};
  uint32_t clear_z = 0;
  uint8_t clear_s = 0;
  uint32_t flags = 0;
};

enum class JobError : uint8_t {
  None,
  BadArguments,           // unknown submit flags, frame size outside 1..4096
  NoBinSlot,              // a binning list without a slot
  JobMemoryTooSmall,
  BadBufferIndex,
  BclTruncated,           // a packet runs past the end
  BclBadPacket,           // an opcode outside the whitelist
  BclDuplicateConfig,
  BclStartBeforeConfig,
  BclMissingConfig,       // no TILE_BINNING_MODE_CONFIG followed by START_TILE_BINNING
  BclBadConfig,           // zero tiles, double buffer, 64-bit colour
  BclTooManyTiles,        // the TSDA would not fit below 512 KiB
  BclBadShaderState,      // payload bits above the low four
  BclTooManyShaderStates,
  BclDrawBeforeBinning,
  BclDrawBeforeShaderState,
  BclBadPrimitive,        // primitive mode or index size outside the description
  BclNoIndexBuffer,       // an indexed draw without GEM_HANDLES
  BclBadIndexRange,       // offset or length past the index buffer
  BclArrayOverflow,       // first + length - 1 does not fit 32 bits
  BclBadEnd,              // not INCREMENT_SEMAPHORE then FLUSH at the end
  RecordTruncated,
  NotShaderBuffer,
  BadShaderOffset,        // the client's code offsets must be 0
  ThreadingMismatch,      // the record's FS single-threaded flag against the validated shader
  ThreadedVertexShader,
  UniformsTruncated,
  BadTexture,
  BadAttribute,
  BadSurface,
  BadTileRange,
  NoWriteSurface,
  AddressOverflow,        // a relocated address past 4 GiB
  OutOfMemory,
};
const char* job_error_name(JobError error);

// The binner slot of a job with a binning list (Vc4V3dBinnerPool::slot_bus / slot_view).
struct Vc4V3dBinSlot {
  uint32_t bus = 0;
  ByteView memory;   // kBinSlotBytes
};

struct Vc4V3dValidatedJob {
  uint32_t bcl_bytes = 0;                // 0: no binning list
  uint32_t bcl_start = 0, bcl_end = 0;   // bus addresses for CT0CA / CT0EA
  uint32_t used_bytes = 0;               // of the job memory
  uint32_t records = 0;                  // shader records used
  uint32_t draws = 0;
  uint8_t bin_tiles_x = 0, bin_tiles_y = 0;
  bool bin_msaa = false;
  RenderFrame frame;                     // everything build_render_list() needs
};

// The bytes of job memory validate_job() may write for this submission (0 if the submission is too large to describe in 32 bits).
[[nodiscard]] uint64_t job_memory_bound(const Vc4V3dSubmit& submit);

// Validates `submit` into `memory` (bus address `bus`), using `slot` when the job has a binning list. `allocator` holds the per-job bookkeeping.
[[nodiscard]] JobError validate_job(allocators::IAllocator& allocator, const Vc4V3dSubmit& submit, ByteView memory, uint32_t bus,
                                    const Vc4V3dBinSlot* slot, Vc4V3dValidatedJob* out);

// Bytes per pixel of a texture type (P0 TYPE + P1 bit 31 as bit 4), for the types the check accepts; 0 for a rejected or unknown type. ETC1 (8)
// counts 8 bytes per 4x4 block.
uint32_t texture_type_bytes(uint32_t type);
inline constexpr uint32_t kTextureEtc1 = 8, kTextureRgba32R = 16;

}  // namespace hardware::vc4_v3d
