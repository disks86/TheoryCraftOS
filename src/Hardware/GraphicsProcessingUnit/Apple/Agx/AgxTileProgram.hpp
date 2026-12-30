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

// The background and end-of-tile programs of a render pass (Agx.md 11.3) and their USC word blocks (11.2).
//
// The background program (`bg`, `partial_bg`) runs like a fragment program at the start of every tile and fills the tilebuffer: a
// cleared target gets its clear colour, a loaded target the contents of its image (a texel fetch at the pixel, level 0, every sample),
// each written with st_tile at the target's tilebuffer offset and render format. The end-of-tile program (`eot`, `partial_eot`) runs
// like a compute program at the end of every tile and writes each stored target's tile to memory with one imgwblk through its PBE
// descriptor. Depth and stencil are not touched: the ZLS unit loads and stores them (11.7).
//
// Conventions of these programs (the driver writes both sides, so they are this unit's choice where Agx.md leaves them open):
// - target i's texture descriptor (background loads) or PBE descriptor (end-of-tile stores) is in texture state register i;
// - background loads fetch through sampler state register 0, which holds agx_txf_sampler();
// - target i's clear colour is four 32-bit words (the values st_tile converts to the render format: floats for float and normalized
//   formats, integers for integer formats, already within the format's range) at uniform halves kAgxClearUniformBase + 8i, which
//   leaves u0..u3 for the spilled render-target heap address of the fragment convention (11.9);
// - a PBE descriptor of an sRGB target uses the linear format: the tilebuffer already holds sRGB values.
//
// Facts taken from Mesa where Agx.md is silent (listed in the status file): a texel fetch at level 0 is smpi with lod_type auto_lod and
// an immediate 0 LOD; 16-bit pixel coordinates for one sample, and for several the 32-bit x, y and sample index; the background program
// of a multisampled pass loops over the samples itself, storing each with a one-bit sample mask; the background program does not wait
// for the pixel (no other fragment of the tile runs before it); imgwblk takes the tilebuffer byte offset in a 32-bit register, a zero
// coordinate operand when the coordinates are implicit, an immediate 0 in its uvs operand, and the i16 format in place of f16. Layered
// passes: the layer is the threadgroup's z position in the grid (sr threadgroup_in_grid_z, one threadgroup per tile and layer); a
// background load passes it as the third 32-bit coordinate (2D array), or in the high half of the third coordinate with the sample
// index in the low half (2D MS array); an end-of-tile store with implicit coordinates passes it in the low half of the coordinate
// operand, or in the high half with 0 in the low half when multisampled. The layer is in range, so it is not clamped.
//
// Partial programs (11.3, 11.7, 18 item 6): when the hardware splits a pass (a partial render, or a pass continued in a later command),
// the partial end-of-tile program stores every target the tilebuffer holds and the partial background program loads every one back,
// whatever the main programs clear, load or store; spilled targets stay in memory as for the main programs.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxTilebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::agx {

inline constexpr uint32_t kAgxClearUniformBase = 4;      // uniform half of target 0's clear colour
inline constexpr uint32_t kAgxClearUniformStride = 8;    // halves per target
inline constexpr uint32_t kAgxTileProgramFlag = 1u << 2; // Mesa's flag bit in the render command's four program addresses (11.3)

enum class AgxBackgroundOp : uint8_t { None, Clear, Load };

struct AgxTileTarget {
  uint8_t render_format = 0;   // AgxRenderFormat of the target's API format
  uint8_t components = 4;      // channels of the API format (1..4)
};

struct AgxBackgroundKey {
  const AgxTilebufferLayout* layout = nullptr;
  AgxBackgroundOp op[kAgxMaxRenderTargets] = {};
  AgxTileTarget targets[kAgxMaxRenderTargets];
  bool layered = false;        // a layered pass: array render targets, the texture descriptors 2D array or 2D MS array
};

struct AgxEndOfTileKey {
  const AgxTilebufferLayout* layout = nullptr;
  bool store[kAgxMaxRenderTargets] = {};
  AgxTileTarget targets[kAgxMaxRenderTargets];
  bool layered = false;
};

// What a compiled program needs from its USC word block and the render command's Counts word.
struct AgxTileProgramInfo {
  bool end_of_tile = false;
  uint32_t general_halves = 0;    // a multiple of 8
  uint32_t uniform_halves = 0;    // the uniform registers read: 0, or up to the last cleared target's colour
  uint32_t texture_states = 0;    // texture state registers read (the highest + 1)
  bool uses_sampler = false;      // sampler state register 0 (a background load)
  bool uses_spilled_heap = false; // u0..u3: the spilled-target heap address (a cleared spilled target, AgxSpilledTarget.hpp)
};

// Builds the background program for `key` into `code` (replacing its contents). Targets with op None, and loads of spilled targets
// (whose contents are already in memory), are left alone. A cleared spilled target gets its clear colour written to every sample of
// every pixel inside its image with imgw through the spilled-target heap at u0 (AgxSpilledTarget.hpp).
[[nodiscard]] gpu::ShaderError agx_background_program(const AgxBackgroundKey& key, ByteBuffer& code, AgxTileProgramInfo* info,
                                                      const char** message);

// Builds the end-of-tile program for `key`. Spilled targets are skipped (the fragment program wrote them to memory).
[[nodiscard]] gpu::ShaderError agx_end_of_tile_program(const AgxEndOfTileKey& key, ByteBuffer& code, AgxTileProgramInfo* info,
                                                       const char** message);

// The partial background program: every present target of `key.layout` loaded (key.targets must describe each; key.op is ignored).
[[nodiscard]] gpu::ShaderError agx_partial_background_program(const AgxBackgroundKey& key, ByteBuffer& code, AgxTileProgramInfo* info,
                                                              const char** message);
// The partial end-of-tile program: every present target stored (key.store is ignored).
[[nodiscard]] gpu::ShaderError agx_partial_end_of_tile_program(const AgxEndOfTileKey& key, ByteBuffer& code, AgxTileProgramInfo* info,
                                                               const char** message);

// The memory a program's USC word block points at.
struct AgxTileProgramResources {
  uint32_t code = 0;          // the program's 32-bit USC offset
  uint64_t uniforms = 0;      // clear colours: target i's four words at byte 16i (needed when info.uniform_halves != 0)
  uint64_t textures = 0;      // info.texture_states descriptors of 24 bytes (needed when info.texture_states != 0)
  uint64_t sampler = 0;       // one agx_txf_sampler() record (needed when info.uses_sampler)
  uint64_t spilled_heap = 0;  // 8 bytes holding the spilled-target heap's address, loaded into u0..u3 (needed when info.uses_spilled_heap)
};

// Writes the USC word block (uniforms, textures, sampler, the tilebuffer's Shared record, Shader and Registers with the background and
// end-of-tile values of 11.2, No preshader) into `out` and the render command's Counts word into `*rsrc_spec`. Invalid when a needed
// address is missing or misaligned, `out` is too small, or the layout is not given.
[[nodiscard]] Status agx_tile_program_usc(const AgxTileProgramInfo& info, const AgxTilebufferLayout& layout,
                                          const AgxTileProgramResources& resources, ByteView out, uint32_t* bytes, uint32_t* rsrc_spec);

// The value of a render command's bg/eot/partial_bg/partial_eot address field for a USC word block at `usc_block` (64-byte aligned,
// 32-bit): the address with Mesa's flag bit 2. False when misaligned or too large.
[[nodiscard]] bool agx_tile_program_address(uint64_t usc_block, uint32_t* out);

}  // namespace hardware::agx
