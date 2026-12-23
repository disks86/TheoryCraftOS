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

// Shader programming of the 3D pipe (GCSeries.md section 11 "Shaders: loading code", "Shaders: uniforms", "Shaders: linking and
// inputs/outputs"): where a vertex/fragment shader pair goes on each core class (separate state memories, unified state memory, the
// instruction cache with code in states or in memory, the HALTI5 instruction cache), the SH_CONTROL steering of the shared state ranges,
// the uniform memories and their limits, the HALTI5 prefetch, and the link states between the vertex shader, the varyings and the fragment
// shader, with the HALTI5 output buffering formulas and the pre-HALTI5 load balancing.
//
// The interface descriptions (VivGcVsInterface, VivGcVarying, VivGcPsInterface) are what a shader compiler reports about the programs it
// produced; the functions turn them into states. Same conventions as VivGc3d.hpp: false (writer failed) for a request the core cannot take.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc3d.hpp"
#include "Utility/Optional.hpp"

namespace hardware::viv_gc {

inline constexpr uint32_t kShaderInstructionWords = 4;   // 128-bit instructions
inline constexpr uint32_t kShaderCodeAlignment = 64;     // bytes, for code in memory (section 11)

enum class ShaderPlacement : uint8_t {
  SeparateStates,   // instruction_count <= 256: VS_INST_MEM and PS_INST_MEM
  UnifiedStates,    // > 256 without INSTRUCTION_CACHE: states from 0xC000, VS then PS, VS_RANGE / PS_RANGE
  ICacheStates,     // INSTRUCTION_CACHE, code in states (SH_INST_MEM and its mirror), the cache off
  ICacheMemory,     // INSTRUCTION_CACHE, code in memory
  Halti5Memory,     // HALTI5: memory only, through the instruction cache
};
const char* shader_placement_name(ShaderPlacement placement);
// Code in states goes through SH_CONTROL steering on HALTI < 5 when the memory is shared.
constexpr bool placement_in_states(ShaderPlacement p) { return p == ShaderPlacement::SeparateStates || p == ShaderPlacement::UnifiedStates || p == ShaderPlacement::ICacheStates; }
constexpr bool placement_unified(ShaderPlacement p) { return p == ShaderPlacement::UnifiedStates || p == ShaderPlacement::ICacheStates; }

// Where the pair goes: memory when the core requires it (HALTI5) or when either shader is too long for the state memory or both together
// overflow it (cores with an instruction cache). Empty when the pair cannot be loaded at all (a shader without instructions, a pair too
// long for a core without an instruction cache).
Optional<ShaderPlacement> choose_shader_placement(const VivGc3dCaps& caps, uint32_t vs_instructions, uint32_t ps_instructions);

struct VivGcShaderCode {
  ArrayView<const uint32_t> words;   // 4 words per instruction
  uint32_t address = 0;              // GPU address of the same code in memory (64-byte aligned), 0 when none
};
// Loads the pair as `placement` says (choose_shader_placement). Refused: a placement the core does not have, code not a whole number of
// instructions, a memory placement without a 64-byte aligned address, more code than the placement holds.
[[nodiscard]] bool emit_shader_code(VivGcCommandWriter& w, const VivGc3dCaps& caps, ShaderPlacement placement, const VivGcShaderCode& vs,
                                    const VivGcShaderCode& ps);

// The uniforms of the pair (four words per vec4): VS_UNIFORMS / PS_UNIFORMS before HALTI1, SH_UNIFORMS (PS after the VS's vec4s, with
// VS_UNIFORM_BASE / PS_UNIFORM_BASE and the steering) on HALTI1-4, the HALTI5 SH_HALTI5_UNIFORMS(_MIRROR). Refused: a count beyond the
// core's VS or PS limit, unified uniforms beyond num_constants or the memory, words not a whole number of vec4s.
[[nodiscard]] bool emit_uniforms(VivGcCommandWriter& w, const VivGc3dCaps& caps, ArrayView<const uint32_t> vs_words, ArrayView<const uint32_t> ps_words);
// HALTI5, after the uniforms: VS_ICACHE_PREFETCH = 0, PS_ICACHE_PREFETCH = 0, SEM + STALL RA->PE. Nothing on other cores.
[[nodiscard]] bool emit_shader_prefetch(VivGcCommandWriter& w, const VivGc3dCaps& caps);

// --- Linking.
inline constexpr uint8_t kNoRegister = 0xFF;
inline constexpr uint32_t kMaxVaryings = 16;
inline constexpr uint32_t kMaxVsInputs = 32;   // VS_HALTI5_INPUT: 8 words of 4; VS_INPUT: 16

struct VivGcVsInterface {
  uint32_t instructions = 0;
  uint32_t temps = 0;                       // temporaries used
  uint8_t input_registers[kMaxVsInputs] = {};   // the temporary each attribute (in element order) is delivered to
  uint32_t input_count = 0;
  uint8_t position_register = 0;
  uint8_t point_size_register = kNoRegister;    // kNoRegister: no point size output
  bool vertex_instance_id = false;          // HALTI5: reads the vertex/instance id (emit_vertex_instance_id)
};

enum class Interpolation : uint8_t { Smooth = 0, NoPerspective = 1, Flat = 2 };
struct VivGcVarying {
  uint8_t vs_register = 0;      // the vertex shader's output temporary; kNoRegister for the point coordinate
  uint8_t components = 4;       // 1..4
  bool color = false;           // a colour varying (affected by flat shading)
  bool point_coord = false;     // the point-sprite coordinate (no VS output)
  bool centroid = false;
  Interpolation interpolation = Interpolation::Smooth;
};

struct VivGcPsInterface {
  uint32_t instructions = 0;
  uint32_t temps = 0;
  uint8_t color_registers[8] = {};   // the temporary holding each colour output
  uint32_t render_targets = 1;       // 1..8 (0: no colour output, written as 1)
  uint8_t saturate_mask = 0;         // render targets that are unorm (saturated)
  uint8_t output_mode[8] = {};       // COLOR_OUTPUT_MODE_* per render target
};

// HALTI5 output buffering (section 11): the per-core vertex-shader USC budget from USC_MAX_PAGES and L1CacheSize.
uint32_t halti5_vs_usc_budget(const VivGc3dCaps& caps);
struct Halti5OutputBuffering {
  uint32_t output_count;   // VS_HALTI5_OUTPUT_COUNT
  uint32_t cache_config;   // VS_VERTEX_CACHE_CONFIG
};
// Empty when `outputs` is 0 or the budget leaves no room (narrow window below 1).
Optional<Halti5OutputBuffering> halti5_output_buffering(const VivGc3dCaps& caps, uint32_t outputs);
// VS_LOAD_BALANCING of a vertex shader with `outputs` vec4 outputs; empty when the vertex output buffer is too small for the formula.
Optional<uint32_t> vs_load_balancing(const VivGc3dCaps& caps, uint32_t outputs);

// The link states of the pair: VS_*/PS_* counts, register maps and controls, the varying states (pre-HALTI5 component use and
// PA_SHADER_ATTRIBUTES, HALTI5 semantics and the specials), RA_CONTROL and PA_ATTRIBUTE_ELEMENT_COUNT, START/END PCs when the code is not
// in unified memory. Refused: more inputs, outputs or varyings than the core has, components outside 1..4, more render targets than the
// core has, a temporary beyond register_max, vertex/instance id before HALTI5, a placement-instruction mismatch.
[[nodiscard]] bool emit_shader_link(VivGcCommandWriter& w, const VivGc3dCaps& caps, ShaderPlacement placement, const VivGcVsInterface& vs,
                                    ArrayView<const VivGcVarying> varyings, const VivGcPsInterface& ps, bool msaa);

}  // namespace hardware::viv_gc
