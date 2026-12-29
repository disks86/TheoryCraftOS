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

// The program state of a vertex / fragment program pair (docs/Hardware/Nvidia/NV50Tesla.md 11.2), filled from what the ShaderIsa unit's
// NV50 backend reports (ShaderMetadata and its target words 26-31, NvIsaNv50Backend.hpp), and the output linking between the two.
//
// The interpolant slots. VP_RESULT_MAP byte j names the o[] word of the vertex program that feeds interpolant slot j, or a constant
// (kNv50MapZero, kNv50MapOne). Slots 0-3 are the position (x, y, z, w: all four, always); FP_INTERPOLANT_CTRL.UMASK picks which of them the
// fragment program sees at v[0 ..]. Slot OFFSET onwards (FP_INTERPOLANT_CTRL.OFFSET) are the fragment program's other inputs in v[] order:
// v[P + k] is slot OFFSET + k, P being the position words. COUNT is the number of those inputs' words, COUNT_NONFLAT the leading part that
// is interpolated. After them comes the point size when the vertex program supplies it per vertex (SEMANTIC_PTSZ). This layout and the
// two constants are not spelled out by the document, which gives the fields only (Methods companion); they come from Mesa's NV50 driver
// (status file, "Linkage layout").
//
// The parsed TGSI has no clip distances, back-face colours, layer, viewport index or primitive id, so SEMANTIC_CLIP carries no distance,
// SEMANTIC_COLOR names no colours (no two-sided lighting, no vertex colour clamp), and SEMANTIC_LAYER / SEMANTIC_PRIM_ID / SEMANTIC_VIEWPORT
// are 0. A fragment program that reads the front-face input is refused: the backend places it like a varying, which no vertex output feeds.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Graphics.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint8_t kNv50MapZero = 0x40;   // the slot reads 0.0
inline constexpr uint8_t kNv50MapOne = 0x41;    // the slot reads 1.0 (the w of an input no vertex output feeds)
inline constexpr uint32_t kNv50PositionSlots = 4;
inline constexpr uint32_t kNv50MapSlots = 68;   // VP_RESULT_MAP: 17 words of 4 bytes
inline constexpr uint32_t kNv50MaxIfDepth = 64; // the 64 stack entries per warp of 11.6 (one per open IF)

struct Nv50LinkOptions {
  uint32_t vp_offset = 0, fp_offset = 0;   // the programs' places in their code segments (0x40-aligned)
  bool point_size_per_vertex = false;      // the vertex program's PSIZE output sets the point size (it must write one)
  uint32_t multisample = 0;                // FP_MULTISAMPLE (GT215 family only; 0 elsewhere)
};

struct Nv50LinkedPrograms {
  Nv50VertexProgram vp;
  Nv50FragmentProgram fp;
  uint32_t builtin_attr_en = 0;    // VP_GP_BUILTIN_ATTR_EN
  uint32_t semantic_color = 0;     // SEMANTIC_COLOR
  uint32_t semantic_clip = 0;      // SEMANTIC_CLIP
  uint32_t semantic_ptsz = 0;      // SEMANTIC_PTSZ
  uint32_t constant_inputs = 0;    // bit i: fragment input i has no vertex output and reads (0, 0, 0, 1)
  bool relocate_vp = false, relocate_fp = false;   // the code holds absolute code addresses: nv50_relocate after placing it
};

// Fills `out` from the two programs' metadata. BadArgument for metadata that is not an NV50 vertex / fragment pair as the backend
// describes it (stages, counts, places outside the interface, overlapping inputs, a missing PSIZE output when the options want one);
// Unsupported for a pair the hardware cannot link (an o[] word above the map's 6-bit range, more slots than VP_RESULT_MAP holds, nesting
// deeper than the stack, the front-face input). `out` is left unchanged on failure.
[[nodiscard]] Nv50GfxStatus nv50_link_programs(const gpu::ShaderMetadata& vertex, const gpu::ShaderMetadata& fragment,
                                               const Nv50LinkOptions& options, Nv50LinkedPrograms* out);

// The linked state on the 3D class: the vertex program (11.2), no geometry program, the fragment program, then the linkage
// (VP_GP_BUILTIN_ATTR_EN, SEMANTIC_PRIM_ID, GP_VIEWPORT_ID_ENABLE .. SEMANTIC_PTSZ, SEMANTIC_VIEWPORT, LAYER). All or nothing.
[[nodiscard]] Nv50GfxStatus nv50_emit_linked_programs(Nv50PushBuffer& push, const Nv50GfxClasses& classes, const Nv50LinkedPrograms& linked);

}  // namespace hardware::nv_nv50
