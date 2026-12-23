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

// The Midgard (v4, v5) bundle encoding of docs/Hardware/Arm/MaliShaderIsa.md sections 4 and 7.1 to 7.7: the words of an ALU bundle (control word,
// register words, vector and scalar bodies and their sources, inline immediates, compact and extended branches, embedded constants), load/store
// words and bundles, texture and texture barrier words, and a program as a sequence of bundles with its next tags, break tag, shader pointer and
// 16 bytes of trailing zeros.
//
// Every unpack function refuses a word holding a value the document does not define (an opcode the companion does not list for that word or unit, a
// reserved bit set, a field value outside its list), so that what unpacks packs back to the same bits. Fields the document names but does not
// explain (texture bits 36:35 and 67:60) are kept as they are. Bundles are bytes in memory order (little-endian); a bundle is 16 to 64 bytes. No
// allocation except the program lists; reentrant.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardTables.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_isa::midgard {

inline constexpr uint8_t kBreakTag = 1;
inline constexpr uint8_t kLoadStoreTag = 5;
inline constexpr uint32_t kQuadwordBytes = 16;
inline constexpr uint32_t kMaxBundleBytes = 64;
inline constexpr uint8_t kPipelineRegister0 = 24, kPipelineRegister1 = 25, kConditionRegister = 31;

// ---- ALU sources and bodies (sections 7.2 to 7.4)

namespace expand {
inline constexpr uint8_t kPassthrough = 0, kReplicateLow = 1, kReplicateHigh = 2, kSwap = 3, kExpandLow = 4, kExpandHigh = 5, kExpandLowSwap = 6,
                         kExpandHighSwap = 7;
}  // namespace expand
namespace reg_mode {
inline constexpr uint8_t k8 = 0, k16 = 1, k32 = 2, k64 = 3;
}  // namespace reg_mode
namespace shrink {
inline constexpr uint8_t kLower = 0, kUpper = 1, kNone = 2;
}  // namespace shrink

inline constexpr uint8_t kIdentitySwizzle = 0xE4;   // x, y, z, w

struct VectorSource {
  uint8_t mod = 0;        // float: bit 0 abs, bit 1 negate; integer: 0 sign-extend, 1 zero-extend, 2 replicate, 3 left shift
  uint8_t expand = expand::kPassthrough;
  uint8_t swizzle = kIdentitySwizzle;   // four 2-bit selectors, lane 0 in bits 1:0
  bool operator==(const VectorSource& o) const { return mod == o.mod && expand == o.expand && swizzle == o.swizzle; }
};
[[nodiscard]] Optional<uint16_t> pack_vector_source(const VectorSource& source);
VectorSource unpack_vector_source(uint16_t bits);   // every 13-bit value is a source

struct ScalarSource {
  uint8_t mod = 0;
  bool full = true;       // a 32-bit operand
  uint8_t component = 0;  // in 16-bit halves: a 32-bit component c is 2c
  bool operator==(const ScalarSource& o) const { return mod == o.mod && full == o.full && component == o.component; }
};
// Empty for a full operand with an odd component (32-bit components are even halves).
[[nodiscard]] Optional<uint8_t> pack_scalar_source(const ScalarSource& source);
[[nodiscard]] Optional<ScalarSource> unpack_scalar_source(uint8_t bits);

struct RegisterWord {
  uint8_t src1_reg = 0, src2_reg = 0, out_reg = 0;   // 5 bits each
  bool src2_imm = false;
  bool operator==(const RegisterWord& o) const { return src1_reg == o.src1_reg && src2_reg == o.src2_reg && out_reg == o.out_reg && src2_imm == o.src2_imm; }
};
[[nodiscard]] Optional<uint16_t> pack_register_word(const RegisterWord& word);
RegisterWord unpack_register_word(uint16_t bits);

struct VectorAlu {
  uint8_t op = 0;
  uint8_t reg_mode = reg_mode::k32;
  uint16_t src1 = 0, src2 = 0;   // 13-bit sources (src2: immediate bits when the register word says so)
  uint8_t shrink_mode = shrink::kNone;
  uint8_t outmod = 0;
  uint8_t mask = 0xFF;           // one bit per 16 bits of the destination
  bool operator==(const VectorAlu& o) const {
    return op == o.op && reg_mode == o.reg_mode && src1 == o.src1 && src2 == o.src2 && shrink_mode == o.shrink_mode && outmod == o.outmod && mask == o.mask;
  }
};
struct ScalarAlu {
  uint8_t op = 0;
  uint8_t src1 = 0;              // 6-bit source
  uint16_t src2 = 0;             // 11 bits: a source in bits 5:0, or immediate bits
  uint8_t outmod = 0;
  bool output_full = true;
  uint8_t output_component = 0;  // in 16-bit halves (even when output_full)
  bool operator==(const ScalarAlu& o) const {
    return op == o.op && src1 == o.src1 && src2 == o.src2 && outmod == o.outmod && output_full == o.output_full && output_component == o.output_component;
  }
};
// `unit`: the unit:: bit the body is for; its opcode must be one the companion lists for that unit.
[[nodiscard]] Optional<uint64_t> pack_vector_alu(const VectorAlu& alu, uint8_t unit);
[[nodiscard]] Optional<VectorAlu> unpack_vector_alu(uint64_t bits, uint8_t unit);
[[nodiscard]] Optional<uint32_t> pack_scalar_alu(const ScalarAlu& alu, uint8_t unit);
[[nodiscard]] Optional<ScalarAlu> unpack_scalar_alu(uint32_t bits, uint8_t unit);

// Inline immediates (section 7.3, 7.4): the 16-bit value spread over the register word's src2_reg and the body's src2 field.
uint16_t vector_immediate(uint8_t src2_reg, uint16_t src2);
void set_vector_immediate(uint16_t imm, uint8_t* src2_reg, uint16_t* src2);
uint16_t scalar_immediate(uint8_t src2_reg, uint16_t src2);
void set_scalar_immediate(uint16_t imm, uint8_t* src2_reg, uint16_t* src2);

// ---- branches (section 7.5)

namespace branch_op {
inline constexpr uint8_t kUnconditional = 1, kConditional = 2, kDiscard = 4, kTileWait = 6, kWriteout = 7;
}  // namespace branch_op
namespace cond {
inline constexpr uint8_t kWrite0 = 0, kFalse = 1, kTrue = 2, kAlways = 3;
}  // namespace cond
namespace call_mode {
inline constexpr uint8_t kJump = 1, kCall = 2, kReturn = 3;
}  // namespace call_mode

struct Branch {
  bool extended = false;
  uint8_t op = branch_op::kConditional;
  uint8_t dest_tag = 0;
  uint8_t call_mode = call_mode::kJump;   // compact conditional forms carry none: it reads as kJump
  int32_t offset = 0;                     // quadwords from the start of the next bundle: 7 bits signed (compact), 23 (extended)
  uint16_t cond = cond::kAlways;          // compact: 2 bits (compact unconditional: always); extended: the 16-bit truth table
  bool operator==(const Branch& o) const;
};
// The 16-bit extended condition for a 2-bit one on the single r31.w input (the only form drivers emit): v * 0x5555.
inline uint16_t extended_condition(uint8_t compact) { return static_cast<uint16_t>((compact & 3u) * 0x5555u); }
// Discard: op 4, offset 2, dest_tag 0. Tile buffer wait: op 6 to itself (offset -1, the bundle's own tag).
Branch discard_branch(bool extended, uint8_t condition);
Branch tile_wait_branch(uint8_t own_tag);
Branch writeout_branch(uint8_t own_tag, uint8_t condition = cond::kWrite0);
// 16 bits (compact) or 48 bits (extended). Empty for an op the document does not list, a call mode of 0, an offset out of range, a discard not at
// offset 2 to tag 0, or a compact unconditional branch with a condition other than always.
[[nodiscard]] Optional<uint64_t> pack_branch(const Branch& branch);
[[nodiscard]] Optional<Branch> unpack_branch(uint64_t bits, bool extended);

// ---- ALU bundles (sections 7.1, 7.2)

enum AluUnit : uint8_t { kVmul = 0, kSadd = 1, kVadd = 2, kSmul = 3, kVlut = 4 };
inline constexpr uint32_t kAluUnits = 5;
inline bool is_vector_unit(uint32_t u) { return u == kVmul || u == kVadd || u == kVlut; }
uint8_t unit_bit(uint32_t u);   // the unit:: bit

struct AluBundle {
  uint8_t next_tag = kBreakTag;
  bool writeout = false;           // tags 12 to 15
  bool present[kAluUnits] = {};
  RegisterWord regs[kAluUnits];
  VectorAlu vector[kAluUnits];     // for VMUL, VADD, VLUT
  ScalarAlu scalar[kAluUnits];     // for SADD, SMUL
  bool has_branch = false;
  Branch branch;
  bool has_constants = false;
  uint32_t constants[4] = {};

  bool operator==(const AluBundle& o) const;
};

// Quadwords of the bundle (1 to 4), and its tag (8 to 15). Empty when the content does not fit 4 quadwords.
[[nodiscard]] Optional<uint32_t> alu_quadwords(const AluBundle& bundle);
[[nodiscard]] Optional<uint8_t> alu_tag(const AluBundle& bundle);

enum class BundleError : uint8_t {
  None,
  Truncated,    // the bytes end inside the bundle
  BadTag,       // a tag (or next tag) the document does not define for this place
  BadControl,   // control word bits that must be zero, or both branch forms
  BadWord,      // a body, source or word the document does not define
  TooLarge,     // the content does not fit 4 quadwords
  Padding,      // non-zero padding bits
  BadSize,      // the tag's size does not match the content (more than one quadword of constants, or less than the content)
};
const char* bundle_error_name(BundleError error);

// Writes the bundle into `out` (at least 64 bytes) and sets `*bytes`.
[[nodiscard]] BundleError pack_alu_bundle(const AluBundle& bundle, ArrayView<uint8_t> out, uint32_t* bytes);
[[nodiscard]] BundleError unpack_alu_bundle(ArrayView<const uint8_t> in, AluBundle* bundle, uint32_t* bytes);

// ---- load/store (section 7.6)

namespace arg_reg {
inline constexpr uint8_t kR26 = 0, kR27 = 1, kPcSp = 2, kLocalStorage = 3, kLocalThreadId = 4, kGroupId = 5, kGlobalThreadId = 6, kZero = 7;
}  // namespace arg_reg
inline constexpr uint8_t kLoadStoreNop = 3;

// A default word is the no-op value 3 (every field zero but the opcode).
struct LoadStoreWord {
  uint8_t op = kLoadStoreNop;
  uint8_t reg = 0;            // 5 bits
  uint8_t mask = 0;           // 4 bits
  uint8_t swizzle = 0;
  uint8_t arg_comp = 0, arg_reg = 0;
  bool bitsize_toggle = false;
  uint8_t index_format = 0, index_comp = 0, index_reg = 0, index_shift = 0;
  int32_t signed_offset = 0;  // 18 bits
  bool operator==(const LoadStoreWord& o) const;
};
[[nodiscard]] Optional<uint64_t> pack_load_store(const LoadStoreWord& word);
[[nodiscard]] Optional<LoadStoreWord> unpack_load_store(uint64_t bits);

// Address forms of the word.
enum class MemoryBase : uint8_t { Register, Global, Shared, Scratch };
struct MemoryAddress {
  MemoryBase base = MemoryBase::Global;
  uint8_t base_reg = arg_reg::kR26, base_comp = 0;   // MemoryBase::Register: the argument register selector and component
  bool base_64 = true;                               // MemoryBase::Register: a 64-bit base
  bool indexed = false;
  uint8_t index_reg = 0, index_comp = 0, index_format = 2, index_shift = 0;   // index_format 1 u64, 2 u32, 3 s32
  int32_t offset = 0;                                // bytes, 18-bit signed
};
// Sets the address fields of a memory (global, shared, scratch) access. False for a value out of range.
[[nodiscard]] bool set_memory_address(LoadStoreWord& word, const MemoryAddress& address);
[[nodiscard]] Optional<MemoryAddress> memory_address(const LoadStoreWord& word);

// UBO loads: a byte offset (multiple of 4 is not required by the field; it is stored shifted left by 2) and an immediate UBO index (0 to 255) or
// the index from a register (arg_reg, arg_comp).
struct UboAddress {
  bool immediate_index = true;
  uint8_t index = 0;           // immediate: the UBO index; else unused
  uint8_t index_reg = 0, index_comp = 0;
  uint32_t byte_offset = 0;    // below 2^15 (18-bit signed field holding offset << 2 | flag)
};
[[nodiscard]] bool set_ubo_address(LoadStoreWord& word, const UboAddress& address);
UboAddress ubo_address(const LoadStoreWord& word);

// Varying load interpolation parameters (the low 17 bits of signed_offset).
struct VaryingParameters {
  uint8_t modifier = 0;   // 0 none, 1 to 3 perspective divide by y, z, w, 4 cube map
  bool flat = false, perspective = true, centroid = false, sample = false;
  uint8_t position_x = 0, position_y = 0;   // direct sample position, 4 bits each
  bool operator==(const VaryingParameters& o) const;
};
[[nodiscard]] Optional<uint32_t> pack_varying_parameters(const VaryingParameters& p);
[[nodiscard]] Optional<VaryingParameters> unpack_varying_parameters(uint32_t bits);

// Atomics: the source value's component (0 to 3) and its register (r26 or r27) in the swizzle field.
inline uint8_t atomic_source(uint8_t component, bool r27) { return static_cast<uint8_t>((component & 3u) | (r27 ? 4u : 0u)); }

struct LoadStoreBundle {
  uint8_t next_tag = kBreakTag;
  LoadStoreWord words[2];
  bool operator==(const LoadStoreBundle& o) const { return next_tag == o.next_tag && words[0] == o.words[0] && words[1] == o.words[1]; }
};
[[nodiscard]] BundleError pack_load_store_bundle(const LoadStoreBundle& bundle, ArrayView<uint8_t> out);
[[nodiscard]] BundleError unpack_load_store_bundle(ArrayView<const uint8_t> in, LoadStoreBundle* bundle);

// ---- texture (section 7.7)

namespace tex_op {
inline constexpr uint8_t kNormal = 1, kGradient = 2, kFetch = 4, kGradientFromDerivatives = 9, kMov = 10, kBarrier = 11, kGradientFromCoordinates = 12,
                         kDerivative = 13;
}  // namespace tex_op

struct TextureWord {
  uint8_t tag = 3;            // 2, 3 (or 4 with a barrier)
  uint8_t next_tag = kBreakTag;
  uint8_t op = tex_op::kNormal;
  uint8_t mode = 1;           // 1 normal, 5 shadow, 6 gather with compare, 8 to 11 gather x to w; op 13: 0 dFdx, 1 dFdy
  uint8_t exec = 3;           // 1 skip, 2 kill, 3 none
  uint8_t format = 2;         // 0 cube, 1 1D, 2 2D, 3 3D
  bool sampler_register = false, texture_register = false, lod_register = false, offset_register = false;
  bool in_reg_full = true, in_reg_select = false, in_reg_upper = false;
  uint8_t in_reg_swizzle = kIdentitySwizzle;
  uint8_t unknown_35 = 0;     // bits 36:35, meaning unknown: kept
  bool out_full = true;
  uint8_t sampler_type = 1;   // 1 float, 2 unsigned, 3 signed
  bool out_reg_select = false, out_upper = false;
  uint8_t mask = 15, outmod = 0;
  uint8_t swizzle = kIdentitySwizzle;
  uint8_t out_of_order = 0;
  uint8_t unknown_60 = 0;     // bits 67:60, meaning unknown: kept
  uint16_t offset = 0;        // bits 79:68 as stored (see texel_offsets / set_texel_offsets)
  uint8_t bias = 0;
  int8_t bias_int = 0;
  uint16_t sampler_handle = 0, texture_handle = 0;
  bool operator==(const TextureWord& o) const;
};
[[nodiscard]] BundleError pack_texture(const TextureWord& word, ArrayView<uint8_t> out);
[[nodiscard]] BundleError unpack_texture(ArrayView<const uint8_t> in, TextureWord* word);

// Immediate texel offsets: -8 to 7 for texel fetches, 0 to 7 for filtered sampling (bits 71:68 x, 75:72 y, 79:76 z).
[[nodiscard]] bool set_texel_offsets(TextureWord& word, int8_t x, int8_t y, int8_t z);
// The 8-bit register selector (LOD, offset, sampler and texture index registers): bit 0 full, bit 1 select r28/r29, bit 2 upper, bits 4:3 component.
struct RegisterSelector {
  bool full = true, select = false, upper = false;
  uint8_t component = 0;
};
uint8_t pack_register_selector(const RegisterSelector& s);
[[nodiscard]] Optional<RegisterSelector> unpack_register_selector(uint8_t bits);
// The texture barrier word: tag 4, op 11, cont and last set.
TextureWord barrier_word(uint8_t next_tag, uint8_t out_of_order);

// ---- programs (sections 4, 7.1)

enum class BundleKind : uint8_t { Alu, LoadStore, Texture };
struct Bundle {
  BundleKind kind = BundleKind::Alu;
  AluBundle alu;
  LoadStoreBundle load_store;
  TextureWord texture;
};

inline constexpr uint32_t kTrailingZeros = 16;   // after the last bundle (a program ending on a 16 MiB boundary faults)

enum class MidgardProgramStatus : uint8_t { Ok, OutOfMemory, Empty, BadBundle, NextTagMismatch, NoBreak, NonZeroTail };

struct MidgardProgramResult {
  MidgardProgramStatus status = MidgardProgramStatus::Ok;
  BundleError bundle = BundleError::None;
  uint32_t offset = 0;      // where the failing bundle starts
  uint8_t first_tag = 0;    // the tag the shader pointer carries
};

// The tag a bundle starts with.
[[nodiscard]] Optional<uint8_t> bundle_tag(const Bundle& bundle);
// Packs the bundles with each next tag set to the following bundle's tag (1 after the last) and 16 zero bytes after the last bundle. A Midgard
// program has at least one bundle.
[[nodiscard]] MidgardProgramResult layout_program(ArrayView<const Bundle> bundles, List<uint8_t>& out);
// Reads bundles until the one whose next tag is 1; each next tag must be the tag of the bundle that follows; what follows the break is zero.
[[nodiscard]] MidgardProgramResult decode_program(ArrayView<const uint8_t> bytes, List<Bundle>& out);
// The renderer state's shader pointer: the 16-byte aligned address with the first bundle's tag in bits 3:0. Empty when misaligned or the tag is not
// one a bundle can start with.
[[nodiscard]] Optional<uint64_t> shader_pointer(uint64_t address, uint8_t first_tag);

}  // namespace hardware::mali_isa::midgard
