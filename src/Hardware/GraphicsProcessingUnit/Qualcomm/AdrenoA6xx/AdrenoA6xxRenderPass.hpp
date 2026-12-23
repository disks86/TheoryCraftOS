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

// The render pass of the Adreno A6xx user-space library (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.5): the control stream that sequences one
// pass in GMEM mode (bin preamble, the hardware binning pass with its VSC setup and overflow check, then every bin with its window offset,
// CP_SET_BIN_DATA5, the loads and stores behind the bin's visibility bit and the RM6 markers) or in sysmem mode.
//
// The pass calls IBs the caller built with the other emitters of this library (LRZ clears and the prologue, the buffer registers, loads,
// clears, stores, the draws) and writes the pass-level registers itself. Every emitter appends through an adreno_cs::StreamWriter for
// Generation::A6xx and records a refusal in it (BadArgument) before appending anything.
//
// Points the document leaves open, decided here (status file, open gaps): the bin grid starts at the render area's origin; bins are visited pipe
// by pipe and row by row inside a pipe, the bin index within the pipe being (y - pipe y) x pipe w + (x - pipe x) (the VSC_CHANNEL_VISIBILITY
// bit); the per-bin markers all carry the uses-GMEM flag; step 11 also writes VFD_RENDER_MODE back to RENDERING_PASS and the caller's
// rendering RB_RENDER_CNTL (step 1 left FS_DISABLE in it); a pass without hardware binning uses the same rendering bin-control value as step 11;
// sysmem fast clears are bracketed by CCU colour and depth flushes before and after.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGmem.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a6xx {

// An IB the pass calls. Both zero: nothing to call. An address with no size or a size with no address is refused.
struct IbRef {
  uint64_t address = 0;
  uint32_t dwords = 0;
  bool present() const { return address != 0 || dwords != 0; }
};

// The render area in pixels. Its origin is where the bin grid starts.
struct RenderArea {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};

// The window offset and scissor fields hold 14 bits: a render area must end at or below this.
inline constexpr uint32_t kMaxRenderCoordinate = 1u << 14;
inline constexpr uint32_t kVisibilityDwords = 32;   // VSC_CHANNEL_VISIBILITY[0..31]

// a6xx_render_mode, a6xx_buffers_location, a6xx_lrz_feedback_mask (CpAndDescriptors.md enums).
inline constexpr uint32_t kRenderingPass = 0, kBinningPass = 1;
inline constexpr uint32_t kBuffersInGmem = 0, kBuffersInSysmem = 3;
inline constexpr uint32_t kLrzFeedbackEarlyZLateZ = 2;

// The GRAS_SC_BIN_CNTL / RB_CNTL value (bitset a6xx_bin_cntl): bin size, render mode and buffer location, and for the rendering pass the LRZ
// feedback rule of step 11 (LRZ_FEEDBACK_ZMODE_MASK = EARLY_Z_LATE_Z on parts with LRZ feedback, FORCE_LRZ_WRITE_DIS otherwise). Empty when
// the bin size does not fit the BINW / BINH fields or is not a multiple of 32 x 16.
[[nodiscard]] Optional<uint32_t> bin_cntl(const tables::DeviceProperties& properties, uint32_t bin_w, uint32_t bin_h, uint32_t render_mode,
                                          uint32_t buffers_location);

// The memory hardware binning uses (11.5 step 5.4, 5.9, 5.11).
struct BinningMemory {
  adreno_cs::VscLayout vsc;      // pitches; vsc.pipes must equal the bin layout's pipe count
  uint64_t draw_base = 0;        // pipes x draw pitch of draw streams, then a size dword per pipe (VSC_SIZE_BASE)
  uint64_t prim_base = 0;        // pipes x primitive pitch
  uint64_t overflow_word = 0;    // the overflow word of step 5.9 (zero it before the job)
  uint64_t visibility = 0;       // 32 dwords: VSC_CHANNEL_VISIBILITY saved after binning and restored by the bin preamble
};

// The bin preamble of step 2 (the IB that CP_SET_AMBLE BIN_PREAMBLE points at): the caller's static registers (an IB call, may be absent), the
// GMEM CCU placement, and with hardware binning VSC_CHANNEL_VISIBILITY[0..31] restored from `visibility` with CP_MEM_TO_REG. `visibility` 0: a
// pass without hardware binning. Refused: an unaligned visibility address, a CCU placement that does not fit.
void emit_bin_preamble(StreamWriter& out, const StreamDevice& device, bool concurrent_resolve, const IbRef& static_registers,
                       uint64_t visibility);

// One bin of the per-bin loop, as the pass visits them.
struct BinVisit {
  uint32_t x = 0, y = 0;                 // origin in pixels (the window offset)
  uint32_t x1 = 0, y1 = 0;               // inclusive maxima, clipped to the render area (the scissor)
  uint32_t pipe = 0;
  uint32_t index_in_pipe = 0;            // the VSC_CHANNEL_VISIBILITY bit and CP_SET_BIN_DATA5 VSC_N
  uint32_t bins_in_pipe = 0;             // pipe w x h (CP_SET_BIN_DATA5 VSC_SIZE)
};
// The bins of `layout` over `area` in visiting order. Returns the count written to `out` (at most out.size()); 0 when the layout is
// inconsistent with the area (does not cover it, or a pipe holds more than 32 bins) or `out` is too small.
[[nodiscard]] uint32_t bin_visits(const BinLayout& layout, const RenderArea& area, ArrayView<BinVisit> out);

struct GmemPass {
  const BinLayout* layout = nullptr;
  RenderArea area;
  uint64_t border_colors = 0;            // for the state restore (11.1)
  IbRef bin_preamble;                    // built with emit_bin_preamble
  IbRef prologue;                        // LRZ clears (11.6) and anything else before the pass
  IbRef buffers;                         // depth/stencil, MRT and MSAA registers (step 4)
  uint32_t rb_render_cntl = 0;           // the rendering RB_RENDER_CNTL, restored after the binning pass
  bool concurrent_resolve = false;
  IbRef draws;                           // the pass's draws (binning and rendering use the same IB; draw-state groups pick per pass)
  ArrayView<const IbRef> loads;          // GMEM restores, conditional per bin with binning
  IbRef clears;                          // GMEM clears
  ArrayView<const IbRef> stores;         // resolves, conditional per bin with binning
  BinningMemory binning;                 // used when layout->binning
  EventTarget scratch;                   // where the time-stamp events (CACHE_FLUSH_TS, PC_CCU_RESOLVE_TS) write
};
// 11.5 steps 2-7 in GMEM mode, with the hardware binning pass when layout->binning, then every bin. Refused (nothing appended): no layout, no
// draws, an area the layout does not cover or beyond 14 bits, a bin size the bin-control fields cannot hold, IB references with an address
// and no size (or a size and no address), binning memory that is unaligned or whose VSC layout does not match the pipes, a device without
// a GMEM CCU placement.
void emit_gmem_pass(StreamWriter& out, const StreamDevice& device, const GmemPass& pass);

struct SysmemPass {
  RenderArea area;                       // the framebuffer area (scissor)
  uint64_t border_colors = 0;
  IbRef prologue;                        // LRZ clears and the rest before the pass
  uint64_t tess_base = 0;                // PC_TESS_BASE; 0: not written (no tessellation in the pass)
  IbRef buffers;
  IbRef clears;                          // 2D-engine fast clears, bracketed by CCU flushes
  IbRef draws;
  EventTarget scratch;
};
// The sysmem-mode pass of 11.5. Refused like emit_gmem_pass.
void emit_sysmem_pass(StreamWriter& out, const StreamDevice& device, const SysmemPass& pass);

// After the job: the VSC layout for later passes from the overflow word (11.5 step 5.9: the overflowing stream's pitch doubled). Empty when the
// word is corrupt or doubling would overflow; the current layout when nothing overflowed or the word is stale.
[[nodiscard]] Optional<adreno_cs::VscLayout> vsc_layout_after_job(uint32_t overflow_word, const adreno_cs::VscLayout& current);

}  // namespace hardware::adreno_a6xx
