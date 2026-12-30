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

// Method streams of the Fermi copy paths (docs/Hardware/Nvidia/NVC0Fermi.md sections 13.1 and 13.2):
//  - the copy engines running the built-in firmware (class 0x90b5 on CE0, 0x90b8 on CE1, one method set), whose layout differs from
//    NVIDIA's class header (NvFermiClasses.hpp fermi_dma_nvidia_firmware): surfaces, FORMAT remapping, queries and EXEC, every value
//    checked against the method's valid-bits mask so the firmware never raises INVALID_BITFIELD; and nouveau's buffer move;
//  - the M2MF inline upload (FERMI_MEMORY_TO_MEMORY_FORMAT_A) of data carried in the push buffer.
//
// The streams are (method, data) lists for one subchannel; NvMemFifo's push-buffer encoder packs them. Pure functions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMme.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

// The built-in copy-engine firmware's methods (13.1).
namespace ce {
inline constexpr uint32_t kObject = 0x0000;
inline constexpr uint32_t kNop = 0x0100;
inline constexpr uint32_t kPmTrigger = 0x0140;
inline constexpr uint32_t kSrcTileMode = 0x0200;   // then XSIZE, YSIZE, ZSIZE, ZOFF, XOFF, YOFF at +4 each
inline constexpr uint32_t kDstTileMode = 0x0220;
inline constexpr uint32_t kExec = 0x0300;
inline constexpr uint32_t kWrcacheFlush = 0x0304;
inline constexpr uint32_t kSrcAddressHigh = 0x030c;
inline constexpr uint32_t kSrcAddressLow = 0x0310;
inline constexpr uint32_t kDstAddressHigh = 0x0314;
inline constexpr uint32_t kDstAddressLow = 0x0318;
inline constexpr uint32_t kSrcPitch = 0x031c;
inline constexpr uint32_t kDstPitch = 0x0320;
inline constexpr uint32_t kXcnt = 0x0324;
inline constexpr uint32_t kYcnt = 0x0328;
inline constexpr uint32_t kFormat = 0x032c;
inline constexpr uint32_t kSwzConst0 = 0x0330;
inline constexpr uint32_t kSwzConst1 = 0x0334;
inline constexpr uint32_t kQueryAddressHigh = 0x0338;
inline constexpr uint32_t kQueryAddressLow = 0x033c;
inline constexpr uint32_t kQueryCounter = 0x0340;
// Valid bits.
inline constexpr uint32_t kTileModeMask = 0x00000fff;
inline constexpr uint32_t kXMask = 0x0007ffff;      // XSIZE, XOFF, PITCH
inline constexpr uint32_t kYMask = 0x00001fff;      // YSIZE, YOFF, YCNT
inline constexpr uint32_t kZSizeMask = 0x000007ff;
inline constexpr uint32_t kZOffMask = 0x00000fff;
inline constexpr uint32_t kXcntMask = 0x0000ffff;
inline constexpr uint32_t kFormatMask = 0x0333ffff;
inline constexpr uint32_t kAddressHighMask = 0x000000ff;
// EXEC flags.
inline constexpr uint32_t kExecFormat = 1u << 0;
inline constexpr uint32_t kExecSrcLinear = 1u << 4;
inline constexpr uint32_t kExecDstLinear = 1u << 8;
inline constexpr uint32_t kExecQuery = 1u << 12;
inline constexpr uint32_t kExecShortQuery = 1u << 13;
// FORMAT selectors.
inline constexpr uint8_t kSelectConst0 = 4;
inline constexpr uint8_t kSelectConst1 = 5;
inline constexpr uint8_t kSelectZero = 6;
inline constexpr uint32_t kTileModeNarrowGob = 0xe;   // bits 3:0: 16-byte GOB width
}  // namespace ce

struct NvFermiCeSurface {
  uint64_t address = 0;      // GPU VA, below 1 << 40
  bool linear = true;
  uint32_t pitch = 0;        // linear: bytes per line (0x0007ffff mask)
  // Tiled: the TILE_MODE word (bits 3:0 width 0 or 0xe, 7:4 log2 GOBs high, 11:8 log2 GOBs deep, each 0-5; section 9.4's word) and the
  // surface geometry: width in bytes, height in rows, depth, and the start (x in bytes, row, slice).
  uint32_t tile_mode = 0;
  uint32_t width = 0, height = 0, depth = 1;
  uint32_t x = 0, y = 0, z = 0;
};

enum class NvFermiCeQuery : uint8_t { None, Short, Long };

struct NvFermiCeCopy {
  NvFermiCeSurface src;
  NvFermiCeSurface dst;
  uint32_t line_length = 0;      // XCNT: bytes, or elements with FORMAT (1..0xffff)
  uint32_t lines = 1;            // YCNT (1..0x1fff)
  bool format = false;           // apply the remapping below
  uint8_t select[4] = {0, 1, 2, 3};   // per destination component: 0-3 source X-W, 4 const 0, 5 const 1, 6+ zero (up to 15)
  uint8_t component_bytes = 1;   // 1-4
  uint8_t src_components = 1;    // 1-4
  uint8_t dst_components = 1;    // 1-4
  uint32_t const0 = 0, const1 = 0;
  NvFermiCeQuery query = NvFermiCeQuery::None;
  uint64_t query_address = 0;
  uint32_t query_counter = 0;
};

// The methods of one copy, ending with EXEC. Each surface: linear -> ADDRESS_HIGH/LOW and PITCH; tiled -> the seven TILE_MODE..YOFF
// methods and ADDRESS_HIGH/LOW. Then XCNT, YCNT; FORMAT and both constants with `format`; the query address and counter with a query;
// EXEC. BadArgument for a value outside its method's valid bits, an address at or above 1 << 40, a zero line length or line count, a
// tile mode outside the 9.4 word, a FORMAT field out of range; NoSpace when `out` is too short. `out` holds at most 32 methods.
inline constexpr uint32_t kNvfCeCopyMaxMethods = 32;
[[nodiscard]] NvFermiStatus nvf_ce_copy_methods(const NvFermiCeCopy& copy, ArrayView<NvFermiMethodWrite> out, uint32_t* count);

// nouveau's buffer move (13.1): pages of 4096 bytes as lines of a 4096-byte pitch, at most 8191 lines per EXEC (0x110: both linear).
// `bytes` must be a non-zero multiple of 4096 and both ranges must end below 1 << 40. Each chunk is 9 methods: SRC_ADDRESS_HIGH/LOW,
// DST_ADDRESS_HIGH/LOW, SRC_PITCH, DST_PITCH, XCNT, YCNT, EXEC (nvf_ce_move_method_count gives the total). BadArgument / NoSpace as above.
inline constexpr uint32_t kNvfCePage = 4096;
inline constexpr uint32_t kNvfCeMaxLines = 0x1fff;
uint32_t nvf_ce_move_method_count(uint64_t bytes);
[[nodiscard]] NvFermiStatus nvf_ce_move_methods(uint64_t src, uint64_t dst, uint64_t bytes, ArrayView<NvFermiMethodWrite> out,
                                                uint32_t* count);

// M2MF inline upload (13.2) to `dst`: OFFSET_OUT_UPPER, OFFSET_OUT, LINE_LENGTH_IN = data.size(), LINE_COUNT = 1, LAUNCH_DMA (inline
// source, pitch destination; FLUSH_ONLY completion with `flush`), then ceil(size / 4) LOAD_INLINE_DATA words, little-endian, the last
// one padded with zero bytes. BadArgument for empty data, 4 GiB or more (LINE_LENGTH_IN is 32 bits) or a destination range reaching
// 1 << 40; NoSpace when `out` is too short.
inline constexpr uint32_t nvf_m2mf_upload_method_count(uint64_t bytes) { return 5 + static_cast<uint32_t>((bytes + 3) / 4); }
[[nodiscard]] NvFermiStatus nvf_m2mf_upload_methods(uint64_t dst, ArrayView<const uint8_t> data, bool flush,
                                                    ArrayView<NvFermiMethodWrite> out, uint32_t* count);

// One side of an M2MF copy (13.2, NVC0Fermi.MethodsOther.md 0x9039): pitch memory (`pitch` bytes per line) or a block-linear surface of
// section 9.4 (`width_bytes` x `height` x `depth`, slice `layer`, blocks of 2^block_height x 2^block_depth GOBs), the copy starting at
// byte `x_bytes` of row `y`. The surface width is in bytes and the origin X in bytes, as the methods' names give them (Mesa's
// nvc0_m2mf_transfer_rect writes width * cpp: status file).
struct NvFermiM2mfSurface {
  uint64_t address = 0;          // GPU VA below 1 << 40; block linear: a GOB (512-byte) multiple
  bool pitch = true;
  uint32_t pitch_bytes = 0;      // pitch: PITCH_IN / PITCH_OUT
  uint32_t width_bytes = 0, height = 0, depth = 1, layer = 0;   // block linear: SET_*_WIDTH / HEIGHT / DEPTH / LAYER
  uint8_t block_height = 0, block_depth = 0;                    // block linear: SET_*_BLOCK_SIZE HEIGHT / DEPTH (0 .. 5)
  uint32_t x_bytes = 0, y = 0;   // block linear: SET_*_ORIGIN_BYTES_X (20 bits) / SAMPLES_Y (16 bits)
};

struct NvFermiM2mfCopy {
  NvFermiM2mfSurface src, dst;
  uint32_t line_bytes = 0;       // LINE_LENGTH_IN (1 ..)
  uint32_t lines = 1;            // LINE_COUNT (1 ..)
  bool flush = true;             // COMPLETION_TYPE FLUSH_ONLY (else FLUSH_DISABLE) when no semaphore is asked for
  bool semaphore = false;        // COMPLETION_TYPE RELEASE_SEMAPHORE, one word: `payload` written to `semaphore_address`
  uint64_t semaphore_address = 0;
  uint32_t payload = 0;
};

// The methods of one copy, ending with LAUNCH_DMA: OFFSET_IN_UPPER / OFFSET_IN, OFFSET_OUT_UPPER / OFFSET_OUT, per side PITCH_IN /
// PITCH_OUT (pitch) or the block size, width, height, depth, layer and origin (block linear), LINE_LENGTH_IN, LINE_COUNT, the semaphore
// address and payload when asked for, then LAUNCH_DMA with both layouts and the completion. BadArgument for a zero line length or count,
// an address or semaphore range reaching 1 << 40, a semaphore address that is not 4-aligned, a pitch side whose pitch is shorter than the
// line or whose lines run past 1 << 40, a block-linear side that is not GOB-aligned, has a block size above 5, a zero extent, a layer
// outside its depth or an origin outside its fields, or whose copy leaves the surface; NoSpace when `out` is too short.
inline constexpr uint32_t kNvfM2mfCopyMaxMethods = 24;
[[nodiscard]] NvFermiStatus nvf_m2mf_copy_methods(const NvFermiM2mfCopy& copy, ArrayView<NvFermiMethodWrite> out, uint32_t* count);

}  // namespace hardware::nv_fermi
