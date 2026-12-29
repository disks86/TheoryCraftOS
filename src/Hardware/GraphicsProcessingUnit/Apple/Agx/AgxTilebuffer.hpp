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

// The tilebuffer layout of a render pass (Agx.md 11.3) and its depth/stencil (ZLS) state (11.7).
//
// Tilebuffer: render targets sorted by the block size of their render format (stable, largest first); each gets the next offset in the
// per-sample record, sized block x API components for single-channel render formats; a target that would end past 64 bytes per sample or
// push align(end, 8) x 256 x samples above 32767 bytes is spilled (shaders reach it in memory) and later, smaller targets may still fit.
// From the sample size follow the tile size (32x32, 32x16 or 16x16), the fragment USC Shared record and the render command's utile size.
//
// ZLS: the ZLS Control word (a second one with loads forced on for partial renders), the depth and stencil buffer fields of
// drm_asahi_cmd_render (base, metadata base, layer stride and metadata layer stride in their register encodings), isp_zls_pixels and the
// clear values.
#pragma once
#include <stdint.h>
#include "AgxImage.hpp"
#include "AgxStatus.hpp"
#include "AgxStructures.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

inline constexpr uint32_t kAgxMaxRenderTargets = 8;
inline constexpr uint32_t kAgxTilebufferMaxSampleBytes = 64;
inline constexpr uint32_t kAgxTilebufferBudget = 32767;

struct AgxTilebufferLayout {
  uint32_t target_count = 0;
  uint32_t offset[kAgxMaxRenderTargets] = {};   // byte offset in the per-sample record
  uint32_t bytes[kAgxMaxRenderTargets] = {};    // bytes per sample of each target
  bool spilled[kAgxMaxRenderTargets] = {};
  bool present[kAgxMaxRenderTargets] = {};
  uint32_t sample_size = 0;                     // per-sample record, aligned to 8 (at least 8 with MSAA)
  uint32_t samples = 1;
  uint32_t tile_width = 32, tile_height = 32;
  cs::USCShared shared;                         // the fragment and end-of-tile programs' Shared record
  uint8_t utile_width_px = 32, utile_height_px = 32;
};

// `targets[i]` is the format of render target i, or null when unbound; `samples` 1, 2 or 4.
[[nodiscard]] Status agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const> targets, uint32_t samples, AgxTilebufferLayout* out);
// Whether a target's render format supports a per-channel write mask (RGB10A2, RG11B10F and RGB9E5 do not).
bool agx_render_format_masks(uint8_t render_format);

// One depth or stencil attachment of a render pass.
struct AgxZlsAttachment {
  bool present = false;
  const AgxImageDesc* desc = nullptr;
  const AgxImagePlan* plan = nullptr;
  uint64_t address = 0;            // image base
  uint32_t level = 0;
  uint32_t first_layer = 0;
  bool load = false;               // the attachment is loaded at the start of the pass
  bool store = true;               // Mesa always stores
};

struct AgxZlsInputs {
  AgxZlsAttachment depth;          // Z16 unorm (R16 unorm) or Z32 float (R32 float)
  AgxZlsAttachment stencil;        // S8 (R8 uint)
  uint32_t layers = 1;             // layers the pass renders
  bool incomplete_area = false;    // the render area does not cover the attachment: load it
  uint32_t depth_clear = 0;        // fp32 bits (Z32) or unorm16 (Z16)
  uint8_t stencil_clear = 0;
};

struct AgxZlsBuffer {
  uint64_t base = 0, comp_base = 0;
  uint32_t stride = 0, comp_stride = 0;
};

struct AgxZlsSetup {
  uint64_t zls_ctrl = 0;
  uint64_t zls_ctrl_partial = 0;   // loads forced on (partial renders, passes continued in a later command)
  AgxZlsBuffer depth, stencil;
  uint32_t isp_zls_pixels = 0;
  uint32_t isp_bgobjdepth = 0;
  uint32_t isp_bgobjvals = 0;      // stencil clear | 0x300 (Mesa's value)
};

[[nodiscard]] Status agx_zls_setup(const AgxZlsInputs& inputs, AgxZlsSetup* out);

}  // namespace hardware::agx
