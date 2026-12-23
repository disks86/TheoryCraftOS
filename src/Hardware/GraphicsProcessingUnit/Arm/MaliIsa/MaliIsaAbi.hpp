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

// The shader ABI of Bifrost (v6, v7), Valhall (v9 to v14) and v15 (docs/Hardware/Arm/MaliShaderIsa.md sections 5.2, 9.6 and 11.1): which register
// the hardware preloads each value into, the preload enable bits of the renderer state or shader program descriptor, the register allocation and
// register count fields, the v15 compute program pointer, and the FAU uniform count. The descriptors themselves belong to the Mali family units;
// these functions give the values of the fields that come from the compiler and say where in the descriptor word they go.
//
// v15 preloads: the descriptor's 16 bits enable r0 to r15, but which value lands in which register is not documented (section 9.6, "Needs a
// hardware test"), so preload_register() has no answer for v15 and v15_preload_mask() only turns the live-in mask into the field.
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::mali_isa::abi {

enum class Stage : uint8_t { Vertex, Fragment, Compute };

enum class Preload : uint8_t {
  PositionResultPointer,   // vertex, v6/v7: r58 and r59 (64-bit)
  InternalVertexIndex,     // vertex, v9+: r59 (addresses the IDVS output buffers)
  VertexId,                // vertex: r61 on v6/v7 (zero-based), r60 on v9+
  InstanceId,              // vertex: r62 on v6/v7, r61 on v9+
  DrawId,                  // vertex, v9+: r62
  ViewId,                  // vertex, v9+: r63
  PrimitiveId,             // fragment: r57
  PrimitiveFlags,          // fragment: r58, bit 0 back-facing
  PixelPosition,           // fragment: r59, x and y as two 16-bit integers
  Coverage,                // fragment: r60, cumulative coverage in bits 15:0
  SampleInfo,              // fragment: r61, rasterizer coverage 15:0, sample ID 23:16, centroid ID 31:24
  FrameArgument,           // fragment: r62 and r63 (64-bit)
  LocalIdXY,               // compute: r55, x in 15:0, y in 31:16
  LocalIdZ,                // compute: r56
  WorkgroupIdX,            // compute: r57
  WorkgroupIdY,            // compute: r58
  WorkgroupIdZ,            // compute: r59
  GlobalIdX,               // compute: r60
  GlobalIdY,               // compute: r61
  GlobalIdZ,               // compute: r62
};

// The register a value is preloaded into on `arch` (major << 4 | minor). Empty when the stage has no such value on that architecture, before v6
// (Midgard reads these through attributes, section 11.2), and on v15 (not documented).
[[nodiscard]] Optional<uint8_t> preload_register(Stage stage, Preload value, uint8_t arch);
// Registers that hold a 64-bit preload (the position result pointer and the frame argument): 2; others 1.
uint8_t preload_width(Preload value);

// The preload bits of the v6/v7 renderer state word for the preloaded registers in `registers` (bit n for rn). Bit n enables r(48 + n) for n = 6 to
// 14, except the fragment coverage r60, which is bit 7. Empty when a register has no bit in that stage's layout.
[[nodiscard]] Optional<uint32_t> bifrost_preload_bits(Stage stage, uint64_t registers);
// The 16-bit v9 to v14 preload mask (bit n enables r(48 + n)) for the preloaded registers in `registers`. Fragment shaders always get r60 and r61
// (the blend shaders they call read them). Empty for a register below r48 or one the stage has no value for.
[[nodiscard]] Optional<uint16_t> valhall_preload_mask(Stage stage, uint64_t registers);
// v15: bit n enables rn for n = 0 to 15, filled from the low 16 bits of the shader's live-in register mask.
inline uint16_t v15_preload_mask(uint64_t live_in) { return static_cast<uint16_t>(live_in & 0xFFFF); }

// Blend shaders (section 11.1): the colour inputs, the return address, and the registers a blend shader may use.
inline constexpr uint8_t kBlendColour0 = 0, kBlendColour1 = 4, kBlendReturn = 48, kBlendLastWorkRegister = 15;

// ---- register allocation and count

// Whether a shader using `used` (bit n for rn, r0 to r63) fits the 32-register mode of v7 to v14: r0 to r15 and r48 to r63 only.
inline bool fits_32_registers(uint64_t used) { return (used & 0x0000FFFFFFFF0000ULL) == 0; }
// The v9 to v14 "register allocation" field (shader program descriptor word 0 bits 31:30): 2 for 32 registers per thread, 0 for 64.
inline uint8_t valhall_register_allocation(uint64_t used) { return fits_32_registers(used) ? 2 : 0; }
inline uint32_t with_valhall_register_allocation(uint32_t word0, uint8_t field) { return (word0 & ~0xC0000000u) | (uint32_t{field & 3u} << 30); }
// v6 has no such field: every v6 shader runs with 64 registers. v7 has it in the renderer state.
inline bool has_register_allocation(uint8_t arch) { return arch >= 0x70 && (arch >> 4) < 15; }

// v15: the register count rounded up to a multiple of 16 (at least 16, at most 128), as the 5-bit field count / 8 - 1. Empty above 128.
[[nodiscard]] Optional<uint8_t> v15_register_count_field(uint32_t registers);
// The register count a field names; empty for a field that is not count / 8 - 1 of a multiple of 16 (even fields, 31).
[[nodiscard]] Optional<uint32_t> v15_registers_from_field(uint8_t field);
// Shader program descriptor word 0 bits 24:20.
inline uint32_t with_v15_register_count(uint32_t word0, uint8_t field) { return (word0 & ~(0x1Fu << 20)) | (uint32_t{field & 0x1Fu} << 20); }
// Shader program descriptor word 1 bits 15:0.
inline uint32_t with_v15_preload(uint32_t word1, uint16_t mask) { return (word1 & 0xFFFF0000u) | mask; }
// The RUN_COMPUTE shader program pointer: the register count field in bits 4:0, the 32-byte-aligned address above. Empty for a misaligned address
// or an invalid count.
[[nodiscard]] Optional<uint64_t> v15_program_pointer(uint64_t address, uint32_t registers);
// Threads resident per core on v15: the register file (in 32-bit registers per core) divided by the rounded register count, rounded down to the
// GPU's active thread granularity, at most `max_threads`. 0 when the count is invalid.
uint32_t v15_resident_threads(uint32_t register_file, uint32_t registers, uint32_t granularity, uint32_t max_threads);

// ---- uniforms (section 11.1)

inline constexpr uint32_t kFauSlots = 64;           // 64-bit FAU slots per draw
inline constexpr uint32_t kMaxPushWords = 128;      // 32-bit push words Mesa uses at most (= 64 slots)
// The uniform count of Bifrost and Valhall descriptors: 64-bit FAU slots for `words` 32-bit words. Empty above 64 slots.
[[nodiscard]] Optional<uint32_t> fau_uniform_slots(uint32_t words);

// ---- v7 message preload (section 11.1; layout in MaliBifrost.Descriptors.md, "Message Preload", renderer state word 15)

enum class MessagePreloadType : uint8_t { Disabled = 0, LdVar = 1, VarTex = 2 };
enum class PreloadFormat : uint8_t { F32 = 0, F16 = 1 };

struct MessagePreload {
  MessagePreloadType type = MessagePreloadType::Disabled;
  uint8_t varying_index = 0;   // LD_VAR 0 to 31, VAR_TEX 0 to 7
  PreloadFormat format = PreloadFormat::F32;
  uint8_t components = 1;      // LD_VAR: 1 to 4
  uint8_t texture_index = 0;   // VAR_TEX: 0 to 3
  bool skip = false;           // VAR_TEX
  bool zero_lod = false;       // VAR_TEX
  bool operator==(const MessagePreload& o) const;
};
// The 16-bit message preload: type in bits 3:0; LD_VAR: varying index 8:4, register format 10:9, components - 1 in 12:11; VAR_TEX: varying index
// 6:4, texture index 8:7, register format 10:9, skip 14, zero LOD 15. Empty for a value out of range.
[[nodiscard]] Optional<uint16_t> pack_message_preload(const MessagePreload& preload);
// Empty for a type the layout does not define, a register format other than F32/F16, or a bit the type does not use.
[[nodiscard]] Optional<MessagePreload> unpack_message_preload(uint16_t bits);
// Renderer state word 15: message preload 1 in bits 15:0, preload 2 in bits 31:16.
inline uint32_t message_preload_word(uint16_t first, uint16_t second) { return uint32_t{first} | uint32_t{second} << 16; }
// The register component `component` of preload `slot` (0 or 1) arrives in: r(4 x slot + component).
inline uint8_t message_preload_register(uint32_t slot, uint32_t component) { return static_cast<uint8_t>(4 * (slot & 1) + (component & 3)); }

// A varying message at the start of a v7 fragment shader, in the terms of the LD_VAR_IMM and VAR_TEX encodings (MaliShaderIsa.Bifrost.md).
enum class VaryingSample : uint8_t { Center = 0, Centroid = 1, Sample = 2, Explicit = 3, None = 4 };   // sample_pos_m
enum class VaryingUpdate : uint8_t { Store = 0, Retrieve = 1, Conditional = 2, Clobber = 3 };        // update_mode_m
struct VaryingMessage {
  bool texture = false;               // VAR_TEX; otherwise LD_VAR_IMM
  VaryingSample sample = VaryingSample::Center;
  bool sample_source_r61 = false;     // LD_VAR_IMM .sample: the sample index source is the preloaded r61
  VaryingUpdate update = VaryingUpdate::Store;
  uint8_t register_format = 0;        // ld_var_not_flat_register_file_format_m: 0 f32, 1 f16, 2 auto; VAR_TEX: its .f32 / .f16 form
  uint8_t components = 1;             // LD_VAR_IMM vecsize + 1
  uint8_t varying_index = 0;
  uint8_t image_index = 0;            // VAR_TEX
  bool skip = false;
  bool zero_lod = true;               // VAR_TEX lod_mode zero_lod (its default)
};
// The preload that replaces the message on `arch` (major << 4 | minor): v7 only; the varying interpolated at the sample position, so only the .center
// form or the .sample form reading r61, stored (update store), with an explicit register format. Empty when the message cannot be preloaded.
[[nodiscard]] Optional<MessagePreload> message_preload_for(const VaryingMessage& message, uint8_t arch);

}  // namespace hardware::mali_isa::abi
