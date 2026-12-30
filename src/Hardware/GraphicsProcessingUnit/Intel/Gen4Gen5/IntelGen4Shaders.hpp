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

// The programmable kernels of the Intel Gen4 unit (checklist 18.16 with DriverArchitecture.md 4.4): vertex and pixel kernels compiled
// by the EU unit's shader back end (IntelEuShaderBackend; this unit never encodes shader instructions itself), and the glue that turns
// the back end's metadata into the unit-state fields of Gen4Gen5.md 11.6 (VS) and 11.10 (WM), and links a vertex kernel's VUE to a
// pixel kernel's setup inputs through the setup kernel's attribute map (11.9).
//
// The VUE of a Gen4/5 vertex kernel is slot 0 the header, 1 the NDC position, 2 the clip-space position, then the outputs (ShaderLink
// location = the slot). The pixel kernel's setup input 0 is the position and input k is setup attribute slot 2 + k (ShaderLink location
// = k). The link matches outputs and inputs by semantic and index; an input no vertex output writes is undefined in the APIs and reads
// the first varying slot (3) here, or the position when the VUE has no varying. Every non-flat input is interpolated perspective-correct
// (the TGSI the back end reads carries no noperspective qualifier; the pixel kernel divides by the interpolated 1/W for every one).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4FfKernels.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4UnitState.hpp"

namespace hardware::intel_gen4 {

// The back end's configuration for this group: SIMD8 or SIMD16 pixel kernels (0: SIMD8) compiled for one depth/stencil/alpha state.
intel_eu::ShaderBackendConfig gen4_shader_config(uint8_t fragment_simd, const intel_eu::Gen4FragmentState& state);

// Compiles TGSI for `group` (vertex or fragment). A fragment program writes its COLOR[n] to render target n of the `color_targets`
// bound (1 to 8; COLOR[0] to each with FS_COLOR0_WRITES_ALL_CBUFS). The back end's error and message are passed through.
[[nodiscard]] gpu::ShaderError compile_gen4_shader(allocators::IAllocator& allocator, Group group, const gpu::ShaderSource& source,
                                                   const intel_eu::ShaderBackendConfig& config, gpu::ShaderBinary& out,
                                                   uint32_t color_targets = 1);

// The per-thread scratch size the state needs for `bytes` of spills: 0, or the next power of two from 1 KiB (11.10). False past 2 MiB.
[[nodiscard]] bool gen4_scratch_size(uint32_t bytes, uint32_t* out);

// VS_STATE fields from a vertex kernel's metadata: GRF count, dispatch start, vertex read length ((elements + 1) / 2 256-bit rows),
// constant read length, scratch size. The kernel address, constant offset and the rest stay as they are. False unless the metadata is a
// Gen4/G45/Gen5 vertex kernel for `group`.
[[nodiscard]] bool apply_vertex_kernel(Group group, const gpu::ShaderMetadata& m, VsStateDesc& d);

// WM_STATE fields from a pixel kernel's metadata: the width's slot (SIMD8 or SIMD16, at `offset` from the program start), its GRF count,
// dispatch start, constant read length, binding table and sampler counts, scratch, and what the kernel does (colour, discard, computed
// depth, source depth). `varying_slots` comes from the setup kernel (its attribute rows). The depth/stencil/alpha state the kernel was
// compiled for must be programmed by the caller unchanged. False unless the metadata is a Gen4/G45/Gen5 pixel kernel for `group`, or when
// the width is already set, or on 965/G4X when any width is (one width per state there; Ironlake takes SIMD8 and SIMD16 together).
[[nodiscard]] bool apply_pixel_kernel(Group group, const gpu::ShaderMetadata& m, uint32_t offset, WmStateDesc& d);

enum class LinkStatus : uint8_t { Ok, NotVertex, NotFragment, TooManyVaryings };
const char* link_status_name(LinkStatus s);
// The setup kernel description linking vertex kernel `vs` to pixel kernel `fs` for `primitive`.
[[nodiscard]] LinkStatus link_setup(const gpu::ShaderMetadata& vs, const gpu::ShaderMetadata& fs, SfPrimitiveClass primitive,
                                    SfKernelDesc& out);

}  // namespace hardware::intel_gen4
