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

// Planes and updates of the NV50+ display (docs/Hardware/Nvidia/DisplayEvo.md 9.1, 9.4, 10.2, 10.4): the flip methods of the EVO base
// (507c to 927c) and overlay (507e to 917e) channels with the core's usage bounds for them, the overlay-immediate position, the NVDisplay
// window (c37e, c57e/c67e, ca7e with the GB202 address methods) and window-immediate methods, the notifier and semaphore methods of every
// plane, and the UPDATE and interlock encodings of every channel kind.
//
// Locking: pure encoders over caller-owned lists; nv_evo_overlay_move writes a PIO channel, which its owner serializes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCursorLut.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

// An image a plane scans out (9.1).
struct NvEvoPlaneSurface {
  NvEvoSurfaceRef image;        // ISO ctxdma and offset (256-byte aligned); GB202: the address
  uint32_t width = 0, height = 0;
  uint32_t pitch = 0;           // bytes. Pitch layout: EVO a multiple of 256 (field = pitch >> 8), NVDisplay of 64 (pitch >> 6);
                                // block-linear: a multiple of 64 (the width in GOBs)
  bool block_linear = false;
  uint8_t block_height = 0;     // log2 GOBs per block, 0 to 5
  uint8_t format = 0xcf;        // 9.1 code
  uint8_t kind = 0;             // 507c/507e page kind; 0 elsewhere (the ctxdma carries it)
  uint8_t color_space = 0;      // overlay/window: 0 RGB, 1 YUV 601, 2 YUV 709 (EVO overlay), 3 YUV 2020 (c37e)
};

// The completion objects of one flip (9.4): a notifier and a semaphore in the sync buffer. A handle of 0 (or GB202 enable false) turns
// each off.
struct NvEvoFlipSync {
  bool notifier = false;
  uint32_t notifier_offset = 0;   // byte offset in the sync buffer (EVO: 4-byte aligned; NVDisplay: 16-byte)
  bool semaphore = false;
  uint32_t semaphore_offset = 0;  // byte offset in the sync buffer (EVO: 4-byte aligned; NVDisplay: 16-byte)
  uint32_t acquire = 0, release = 0;
  NvEvoSurfaceRef sync{0xf0000000u, 0, surface_target::kVram};   // the SYNCBUF ctxdma; GB202: the sync buffer's address
};

// ---- EVO base and overlay (10.4) ----

struct NvEvoBaseFlip {
  bool enable = true;           // false: the disable of 10.3 step 1 (non-tearing, ISO 0, notifier and semaphore handles 0)
  bool vsync = true;            // BEGIN_MODE non-tearing and MIN_PRESENT_INTERVAL 1; false: immediate, interval 0
  bool use_core_lut = true;     // SET_BASE_LUT_LO USE_CORE_LUT (the head's LUT) or DISABLE
  NvEvoPlaneSurface surface;
  NvEvoFlipSync sync;
};
// The base channel's flip methods (without UPDATE: nv_evo_base_update). FP16 (0xca) sets SET_PROCESSING USE_GAIN_OFS and
// SET_CONVERSION offset 0x64 (one word before 907c, red/green/blue from 907c); other formats 0. Unsupported on chips without a base
// channel (NV04, NVDisplay); BadArgument for a surface the class cannot take (alignment, field widths, a format the base class lacks,
// a kind after 507c), an unaligned sync offset.
[[nodiscard]] NvEvoStatus nv_evo_base_flip(const NvEvoChip& chip, const NvEvoBaseFlip& flip, NvEvoMethodList& out);

namespace overlay_composition {
inline constexpr uint8_t kSourceColorKey = 0, kDestinationColorKey = 1, kOpaqueSuspendBase = 2;
}
struct NvEvoOverlayFlip {
  bool enable = true;
  bool vsync = true;
  NvEvoPlaneSurface surface;
  uint32_t src_x = 0, src_y = 0;              // SET_POINT_IN
  uint32_t out_width = 0;                     // SET_SIZE_OUT width (horizontal scaling); 0 = the surface width
  uint8_t composition = overlay_composition::kOpaqueSuspendBase;
  uint32_t key_color = 0, key_mask = 0;       // colour keying modes (507e to 857e KEY_COLOR/KEY_MASK; 907e on the _LO words)
  NvEvoFlipSync sync;
};
// The overlay channel's flip methods: present control, semaphore, notifier, ISO ctxdma, POINT_IN, SIZE_IN, SIZE_OUT, composition (and
// key), the surface, the overlay LUT off (837e on), processing and conversion for FP16 (907e on). The position on the head is the
// overlay-immediate channel's (nv_evo_overlay_move). Unsupported without an EVO overlay; BadArgument as for the base and for formats the
// overlay lacks (507e to 857e: YUV 4:2:2, A8R8G8B8, A1R5G5B5; 907e on also A2B10G10R10, A8B8G8R8, R5G6B5, FP16).
[[nodiscard]] NvEvoStatus nv_evo_overlay_flip(const NvEvoChip& chip, const NvEvoOverlayFlip& flip, NvEvoMethodList& out);

// Overlay-immediate (PIO) SET_POINT_OUT (index 0 on 917b) and UPDATE (no core interlock). BadArgument outside -32768..32767.
[[nodiscard]] NvEvoStatus nv_evo_overlay_move(NvEvoEngine& engine, const NvEvoChip& chip, uint32_t head, int32_t x, int32_t y);

// The core's announcement of the base and overlay depth (10.4): HEAD_SET_BASE_CHANNEL_USAGE_BOUNDS (USABLE, PIXEL_DEPTH 8/16/32/64 bpp,
// super-sample X1; 917d on BASE_LUT 257 or 1025 and OUTPUT_LUT) and HEAD_SET_OVERLAY_USAGE_BOUNDS (USABLE, 16/32 bpp, 64 from 907d; 917d
// on OVERLAY_LUT). `bpp` 0 marks the plane unusable.
struct NvEvoPlaneUsage {
  uint32_t base_bpp = 32;
  uint32_t base_lut = 257;      // 917d on: 0 none, 257, 1025
  uint32_t output_lut = 0;      // 917d on: 0 none, 257, 1025
  uint32_t overlay_bpp = 0;
  uint32_t overlay_lut = 0;     // 917d on
};
// Unsupported on NVDisplay and NV04; BadArgument for a depth the field has no code for or a LUT size other than 0/257/1025.
[[nodiscard]] NvEvoStatus nv_evo_plane_usage_bounds(const NvEvoChip& chip, uint32_t head, const NvEvoPlaneUsage& usage, NvEvoMethodList& out);

// ---- NVDisplay windows (10.4) ----

namespace window_blend {
inline constexpr uint8_t kOpaque = 0, kPremultiplied = 1, kCoverage = 2;
}
struct NvEvoWindowFlip {
  bool enable = true;           // false: ISO ctxdma 0 (GB202: address disabled), notifier and semaphore off
  bool vsync = true;
  NvEvoPlaneSurface surface;
  uint32_t src_x = 0, src_y = 0, src_width = 0, src_height = 0;   // SET_POINT_IN, SET_SIZE_IN (0 size: the whole surface)
  uint32_t out_width = 0, out_height = 0;                         // SET_SIZE_OUT (0: the source size)
  uint8_t depth = 0;            // composition DEPTH (z order: 0 in front)
  uint8_t alpha = 0xff;         // composition constant K1 (plane alpha)
  uint8_t blend = window_blend::kOpaque;
  bool input_lut = false;       // c37e: SET_CONTROL_INPUT_LUT as 9.3 (257/1025 entries); c57e on: the ILUT in the c57d OLUT form
  uint32_t input_lut_entries = 256;
  NvEvoSurfaceRef input_lut_table;
  bool csc = false;             // c37e: SET_PARAMS CSC enable and the 12 raw 19-bit matrix words below
  uint32_t csc_words[12] = {};
  NvEvoFlipSync sync;
};
// The window channel's flip methods (without UPDATE: nv_evo_window_update). c37e: present control, size, storage, params (format, colour
// space, input range bypass, no de-gamma, CSC, no clamp, no UV swap), planar storage 0 (pitch >> 6), ISO ctxdma 0, offset 0, point in,
// size in, size out, input LUT, CSC, composition (key off, depth, K1, factors, full key ranges), notifier and semaphore. c57e/c67e: the same
// without colour space and CSC fields; the CSC stages (CSC00, CSC0LUT, CSC01, CSC10, CSC1LUT, CSC11) are written disabled; the ILUT is
// optional. ca7e: SURFACE_ADDRESS methods for ISO, ILUT, notifier and semaphore. Unsupported without windows; BadArgument for a surface
// or rectangle that does not fit, a raw CSC on c57e on (the document does not give its coefficient form), a bad LUT.
[[nodiscard]] NvEvoStatus nv_evo_window_flip(const NvEvoChip& chip, const NvEvoWindowFlip& flip, NvEvoMethodList& out);
// The window-immediate channel's SET_POINT_OUT(0) (signed 16-bit X and Y). BadArgument outside -32768..32767; Unsupported on EVO.
[[nodiscard]] NvEvoStatus nv_evo_window_imm_point(const NvEvoChip& chip, int32_t x, int32_t y, NvEvoMethodList& out);

// ---- UPDATE and interlocks (10.2) ----

// The channels an update of the core interlocks with: per head the cursor, base, overlay and overlay-immediate (EVO), per head the
// cursor and per window the window (NVDisplay).
struct NvEvoCoreInterlock {
  uint32_t cursor_heads = 0;
  uint32_t base_heads = 0, overlay_heads = 0, overlay_imm_heads = 0;   // EVO
  uint32_t windows = 0;                                                 // NVDisplay
};
// The core UPDATE: EVO 0x0080 with the interlock bits (h*8 on 507d to 887d, h*4 from 907d; NOT_DRIVER_FRIENDLY, NOT_DRIVER_UNFRIENDLY
// and INHIBIT_INTERRUPTS 0); NVDisplay SET_INTERLOCK_FLAGS (bit h cursor h), SET_WINDOW_INTERLOCK_FLAGS (bit n window n) and UPDATE = 1
// (SPECIAL_HANDLING none; GB202's RELEASE_ELV). `notify` wraps the UPDATE in SET_NOTIFIER_CONTROL with NOTIFY on and off again (10.3 step
// 9), the core notifier at `notifier_offset` in the sync buffer. BadArgument for a head or window the class has no bit for.
[[nodiscard]] NvEvoStatus nv_evo_core_update(const NvEvoChip& chip, const NvEvoCoreInterlock& interlock, bool notify, uint32_t notifier_offset,
                                             NvEvoMethodList& out);
// Base and overlay UPDATE (bit 0 interlock with core).
[[nodiscard]] NvEvoStatus nv_evo_base_update(const NvEvoChip& chip, bool interlock_core, NvEvoMethodList& out);
[[nodiscard]] NvEvoStatus nv_evo_overlay_update(const NvEvoChip& chip, bool interlock_core, NvEvoMethodList& out);
// Window: SET_INTERLOCK_FLAGS (bit 0 core, bit 1 + h cursor h), SET_WINDOW_INTERLOCK_FLAGS, UPDATE = 1 | INTERLOCK_WITH_WIN_IMM << 12.
[[nodiscard]] NvEvoStatus nv_evo_window_update(const NvEvoChip& chip, bool interlock_core, uint32_t cursor_heads, uint32_t windows, bool with_imm,
                                               NvEvoMethodList& out);
// Window-immediate: UPDATE = 1 | INTERLOCK_WITH_WINDOW << 1.
[[nodiscard]] NvEvoStatus nv_evo_window_imm_update(const NvEvoChip& chip, bool interlock_window, NvEvoMethodList& out);

// ---- Window ownership (7.5 step 6, 10.3 step 6) ----

// WINDOW_SET_CONTROL(n).OWNER: the head that owns window n, or none (0xf). The static mapping gives windows 2h and 2h + 1 to head h.
constexpr uint32_t nv_evo_window_default_owner(uint32_t window) { return window >> 1; }
// Appends WINDOW_SET_CONTROL for each window in `windows` with `owner[n]` (kNvEvoWindowNoOwner for none). BadArgument for an owner head
// the class lacks or a window above 31; Unsupported on EVO.
inline constexpr uint32_t kNvEvoWindowNoOwner = 0xf;
[[nodiscard]] NvEvoStatus nv_evo_window_owner(const NvEvoChip& chip, uint32_t window, uint32_t owner_head, NvEvoMethodList& out);

}  // namespace hardware::nv_evo
