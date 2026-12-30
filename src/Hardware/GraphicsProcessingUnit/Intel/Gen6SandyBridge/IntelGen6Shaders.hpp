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

// The shaders of the Sandy Bridge 3D device: TGSI programs compiled by the ExecutionUnitIsa unit's back end for Gen6
// (hardware::intel_eu::IntelEuShaderBackend, docs/Hardware/Intel/ExecutionUnitIsa.md section 18), and the link of a vertex kernel to a
// pixel kernel into what the state of docs/Hardware/Intel/Gen6SandyBridge.md section 11.4 needs:
//
//  - 3DSTATE_VS: the kernel's push-constant registers (3DSTATE_CONSTANT_VS delivers them from r1, so their size is exactly the kernel's
//    constant register count), the dispatch GRF start of the URB data and the read length (two vec4 slots per unit: one register of the
//    SIMD4x2 kernel holds one element of two vertices), the per-thread scratch;
//  - 3DSTATE_URB: the VS entry size in 128-byte units, from the larger of the vertex the fetcher writes and the VUE the kernel writes
//    (the two share the entry);
//  - 3DSTATE_SF: one input per pixel-kernel setup input, in the kernel's setup order, each from the VUE slot of the vertex output of the
//    same semantic (an input without one is overridden, 11.4), flat inputs constant-interpolated;
//  - 3DSTATE_WM: the 8-wide kernel, its dispatch GRF start (the constants, then the setup data), the barycentric modes, source depth and
//    W, computed depth, kill, the render targets it writes;
//  - the pixel binding table: render target i at entry i, texture i at the kernel's texture base + i.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Draw.hpp"

namespace hardware::intel_gen6 {

// The width the device compiles pixel kernels for (ExecutionUnitIsa.md 18: Gen6 dispatches 8 or 16).
inline constexpr uint8_t kGen6FragmentSimd = 8;

// Compiles `source` (vertex or fragment TGSI) to a Gen6 kernel. Fragment kernels are 8 wide and write `color_targets` render targets
// (1 to 8: COLOR[n] to binding table entry n, with the message header that several targets need; COLOR[0] to each with
// FS_COLOR0_WRITES_ALL_CBUFS).
[[nodiscard]] gpu::ShaderError compile_gen6_shader(allocators::IAllocator& allocator, const gpu::ShaderSource& source, gpu::ShaderBinary& out,
                                                   uint32_t color_targets = 1);

// What the vertex kernel needs from the pipeline.
struct Gen6VertexKernel {
  uint32_t constant_registers = 0;   // 32-byte registers of push constants from r1 (two vec4 rows each)
  uint32_t urb_grf_start = 1;        // dispatch GRF start register for URB data
  uint32_t urb_read_length = 1;      // 3DSTATE_VS read length (pairs of slots)
  uint32_t elements = 0;             // vertex elements the fetch delivers (the system-value element included)
  uint32_t sgv_element = 0xFFFFFFFFu;            // the element carrying the vertex / instance ID (0xFFFFFFFF: none)
  uint32_t vertex_id_component = 0xFFFFFFFFu, instance_id_component = 0xFFFFFFFFu;
  uint32_t vue_slots = 2;            // slots the kernel writes (header and position included)
  uint32_t entry_units = 1;          // 3DSTATE_URB VS entry size (128-byte units)
  uint32_t scratch_bytes = 0;        // per thread (0: none; else a power of two from 1 KiB)
  uint32_t samplers = 0;             // SAMP[] the kernel reads (highest + 1)
};

struct Gen6PixelKernel {
  uint32_t grf_start = 2;            // dispatch GRF start register for constant/setup data
  uint32_t constant_registers = 0;
  uint32_t setup_inputs = 0;         // interpolated inputs (3DSTATE_SF / WM output attributes)
  uint32_t barycentric_modes = 0;
  bool source_depth = false, source_w = false, kills = false, computed_depth = false;
  uint32_t render_target_mask = 0;   // bit t: render target t written (0: the null write to entry 0)
  uint32_t texture_base = 8;         // binding table entry of texture 0
  uint32_t samplers = 0;             // SAMP[] sampled (highest + 1)
  uint32_t scratch_bytes = 0;
};

// The link of one pair: the per-stage facts and the SF input table.
struct Gen6Link {
  Gen6VertexKernel vs;
  Gen6PixelKernel ps;
  SfInput inputs[16];
  uint32_t input_count = 0;
  SfPlan plan;                        // the SF read window (plan_sf_inputs)
};

enum class Gen6LinkError : uint8_t {
  None,
  NotGen6,          // the binaries are not Gen6 kernels of the right stages (or the vertex kernel is not SIMD4x2, the pixel one not SIMD8)
  TooManyInputs,    // more than 16 pixel inputs (3DSTATE_SF has 16 entries)
  VueTooLarge,      // the VUE needs more than five 128-byte units (11.5)
  BadSlot,          // a vertex output's VUE slot beyond what the kernel writes
  Scratch,          // a scratch size the stage state cannot express
};
const char* gen6_link_error_name(Gen6LinkError error);

// The pixel kernel's facts alone (for rectangle draws, whose VUE comes from the vertex fetcher, 11.11).
[[nodiscard]] Gen6LinkError read_gen6_pixel_kernel(const gpu::ShaderMetadata& fragment, Gen6PixelKernel* out);

// Reads the target words of both binaries (IntelEuShaderBackend.hpp, shader_target) and builds the link.
[[nodiscard]] Gen6LinkError link_gen6_kernels(const gpu::ShaderMetadata& vertex, const gpu::ShaderMetadata& fragment, Gen6Link* out);

// The per-thread scratch size the stage state takes for `bytes` of spilled values: 0 for none, else the next power of two from 1 KiB to
// 2 MiB (11.4). 0xFFFFFFFF when it does not fit.
uint32_t gen6_scratch_size(uint32_t bytes);

}  // namespace hardware::intel_gen6
