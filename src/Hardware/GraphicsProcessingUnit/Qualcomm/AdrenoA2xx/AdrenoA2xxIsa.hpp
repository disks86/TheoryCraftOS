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

// The A2xx shader instruction set (ir2; docs/Hardware/Qualcomm/AdrenoA2xx.Isa.md, main document 11 "Shader instruction set"):
//
//   encode_cf / decode_cf          one 48-bit control-flow instruction in its layout (EXEC family, LOOP, JMP/CALL/RETURN, ALLOC, NOP, MARK_VS_FETCH_DONE)
//   encode_alu / decode_alu        one 96-bit ALU slot (a vector and a scalar operation)
//   encode_texture_fetch / ...     one 96-bit texture fetch slot (TEX_FETCH and the TEX_* helpers)
//   encode_vertex_fetch / ...      one 96-bit vertex fetch slot
//   decode_program / encode_program a whole program: the CF program (two instructions per slot, padded with a NOP) and the slots it executes; the
//                                  decoder checks every rule below and the encoder writes exactly what the decoder accepted
//   ProgramBuilder                 the assembler a shader compiler uses: slots in program order, ALLOCs before exports; it groups them into EXECs as
//                                  Mesa does (a new EXEC on a change between ALU, vertex and texture fetch, at most 6 slots, the wait bit on the first slot
//                                  after a change), ends with EXEC_END, pads the CF program and fixes the exec addresses
//   patch_vertex_fetch             rewrites the format fields of a compiled vertex fetch when the vertex layout changes (11 "Vertex input")
//
// Field widths follow the Xenos reading where the Isa companion gives one (12-bit EXEC address, 13-bit LOOP/JMP/CALL address, is_predicate_clean,
// is_repeat, is_predicated_break, the vertex fetch's prefetch count, index rounding and mini-fetch bits), since the A225's 1536-instruction store needs
// the wider address; every other reserved bit must be zero. A decoded instruction encodes back to the same bits, so a program the decoder accepts has
// no bit it did not account for.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxIsaTables.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a2xx::isa {

inline constexpr uint32_t kSlotDwords = 3;
inline constexpr uint32_t kMaxExecSlots = 6;           // EXEC count 0-6
inline constexpr uint32_t kMaxProgramSlots = 4096;     // the 12-bit exec address
inline constexpr uint32_t kMesaMaxSlots = 384;         // Mesa's limit: the vertex half of the store in its split (11)
inline constexpr uint32_t kRegisters = 64;             // general registers (6-bit numbers)

// --- Export numbers (Isa companion, ALU field semantics) ---
inline constexpr uint8_t kExportVsParameterLast = 15, kExportVsPosition = 62, kExportVsPointSize = 63;
inline constexpr uint8_t kExportPsColorLast = 3, kExportPsDepth = 61;
inline constexpr uint8_t kExportMemoryAddress = 32, kExportMemoryDataFirst = 33, kExportMemoryDataLast = 37;

// --- Swizzles ---
// ALU source swizzle: 2 bits per channel, relative: channel i reads component (field_i + i) & 3. Takes the absolute components (0-3) per channel.
constexpr uint8_t alu_swizzle(uint8_t x, uint8_t y, uint8_t z, uint8_t w) {
  return static_cast<uint8_t>(((x - 0u) & 3u) | ((y - 1u) & 3u) << 2 | ((z - 2u) & 3u) << 4 | ((w - 3u) & 3u) << 6);
}
inline constexpr uint8_t kAluSwizzleIdentity = 0;   // xyzw
// The component channel `channel` (0-3) of an ALU source swizzle reads.
constexpr uint8_t alu_swizzle_component(uint8_t swizzle, uint8_t channel) { return static_cast<uint8_t>(((swizzle >> (2 * channel)) + channel) & 3u); }
// Texture fetch source swizzle: the same relative rule for x, y, z (6 bits).
constexpr uint8_t tex_source_swizzle(uint8_t x, uint8_t y, uint8_t z) {
  return static_cast<uint8_t>(((x - 0u) & 3u) | ((y - 1u) & 3u) << 2 | ((z - 2u) & 3u) << 4);
}
// Fetch destination swizzle: 3 bits per channel, 0-3 = x, y, z, w of the fetched value, 4 = 0, 5 = 1, 7 = do not write.
inline constexpr uint8_t kDstX = 0, kDstY = 1, kDstZ = 2, kDstW = 3, kDstZero = 4, kDstOne = 5, kDstMasked = 7;
constexpr uint16_t fetch_dst_swizzle(uint8_t x, uint8_t y, uint8_t z, uint8_t w) {
  return static_cast<uint16_t>((x & 7u) | (y & 7u) << 3 | (z & 7u) << 6 | (w & 7u) << 9);
}
inline constexpr uint16_t kDstSwizzleAllMasked = 0xFFF;
// Mesa's internal programs: XYZ1 (32_32_32_FLOAT) and XY01 (32_32_FLOAT) (11 "Vertex input").
static_assert(fetch_dst_swizzle(kDstX, kDstY, kDstZ, kDstOne) == 0xA88);
static_assert(fetch_dst_swizzle(kDstX, kDstY, kDstZero, kDstOne) == 0xB08);

// --- Control flow ---
struct CfInstruction {
  uint8_t opcode = kCfNop;
  // EXEC family: the first slot (12 bits, from the program start); LOOP_START/LOOP_END/COND_CALL/COND_JMP/RETURN: a CF index (13 bits).
  uint16_t address = 0;
  uint8_t count = 0;            // EXEC: slots run, 0-6
  bool yield = false;
  uint16_t serialize = 0;       // EXEC: 2 bits per slot (bit 0 fetch, bit 1 wait); bits beyond `count` slots are zero
  uint8_t vc = 0;               // EXEC: 6 bits
  uint8_t bool_addr = 0;        // COND_EXEC*, COND_EXEC_PRED_CLEAN*, COND_CALL, COND_JMP, RETURN
  bool predicate_clean = false; // EXEC, EXEC_END, COND_PRED_EXEC*: bit 41
  bool condition = false;
  uint8_t address_mode = kAddressModeRelativeAddr;   // bit 43 (EXEC family, LOOP, JMP/CALL)
  // LOOP_START / LOOP_END
  uint8_t loop_id = 0;          // 0-31
  bool is_repeat = false;       // LOOP_START
  bool predicated_break = false;// LOOP_END
  // COND_CALL / COND_JMP / RETURN
  bool force_call = false;      // unconditional
  bool predicated_jmp = false;  // compare the predicate instead of a boolean
  bool direction = false;       // COND_JMP only: the target comes later (a hint)
  // ALLOC
  uint8_t size = 0;             // 4 bits
  bool no_serial = false;
  uint8_t buffer_select = kBufferSqNoAlloc;
  bool alloc_mode = false;
};
bool cf_is_exec(uint8_t opcode);       // EXEC, EXEC_END, COND_EXEC*, COND_PRED_EXEC*, COND_EXEC_PRED_CLEAN*
bool cf_ends_program(uint8_t opcode);  // EXEC_END (the unconditional end)
// The 48 bits of `cf` (in the low bits of `out`); false when an opcode is unknown or a value does not fit its field or does not belong to the opcode.
[[nodiscard]] bool encode_cf(const CfInstruction& cf, uint64_t& out);
// `bits` (48 bits; anything above is refused) into `out`; false when the opcode's layout has a reserved bit set or a value is out of range.
[[nodiscard]] bool decode_cf(uint64_t bits, CfInstruction& out);

// --- ALU ---
struct AluSource {
  bool is_register = true;   // srcN_sel: 1 register, 0 constant
  uint8_t index = 0;         // register 0-63, or constant 0-255 (relative to the stage's constant base)
  bool relative = false;     // register only: add aL
  bool absolute = false;     // register only: |value|
  bool negate = false;
  uint8_t swizzle = kAluSwizzleIdentity;
};
struct AluInstruction {
  uint8_t vector_opcode = kVecVectorNone;
  uint8_t scalar_opcode = kScaScalarNone;
  uint8_t vector_dest = 0, scalar_dest = 0;        // registers 0-63, or export numbers with export_data
  bool vector_dest_rel = false, scalar_dest_rel = false;
  bool export_data = false;
  uint8_t vector_write_mask = 0, scalar_write_mask = 0;
  bool vector_clamp = false, scalar_clamp = false;
  bool abs_constants = false;                      // bit 7 (Mesa: low_precision_16b_fp; never set by Mesa)
  uint8_t pred_select = 0;                         // 0 always, 2 if the predicate is false, 3 if true
  bool relative_addr = false, const0_relative = false, const1_relative = false;
  AluSource src[3];                                // src1, src2, src3 (the scalar operation reads src3)
};
[[nodiscard]] bool encode_alu(const AluInstruction& alu, ArrayView<uint32_t> out);   // out: 3 dwords
[[nodiscard]] bool decode_alu(ArrayView<const uint32_t> words, AluInstruction& out);
// Operands the vector operation reads (0 for VECTOR_NONE).
uint8_t vector_sources(uint8_t vector_opcode);
bool vector_opcode_known(uint8_t opcode);
bool scalar_opcode_known(uint8_t opcode);

// --- Fetches ---
struct TextureFetch {
  uint8_t opcode = kFetchTexFetch;
  uint8_t src_reg = 0, dst_reg = 0;
  bool src_relative = false, dst_relative = false;
  bool fetch_valid_only = false;
  uint8_t const_index = 0;                         // texture fetch constant 0-31
  bool unnormalized = false;                       // tx_coord_denorm (rectangle textures)
  uint8_t src_swizzle = 0;                         // tex_source_swizzle()
  uint16_t dst_swizzle = 0;                        // fetch_dst_swizzle()
  uint8_t mag_filter = kTexFilterUseFetchConst, min_filter = kTexFilterUseFetchConst, mip_filter = kTexFilterUseFetchConst;
  uint8_t aniso_filter = kAnisoFilterUseFetchConst, arbitrary_filter = kArbitraryFilterUseFetchConst;
  uint8_t vol_mag_filter = kTexFilterUseFetchConst, vol_min_filter = kTexFilterUseFetchConst;
  bool use_comp_lod = false;
  uint8_t use_reg_lod = 0;                         // 2 bits
  bool predicated = false, pred_condition = false;
  bool use_reg_gradients = false;
  uint8_t sample_location = kSampleCenter;
  uint8_t lod_bias = 0;                            // 7 bits as written
  uint8_t dimension = kDimension2d;
  uint8_t offset_x = 0, offset_y = 0, offset_z = 0;// 5 bits each as written
};
struct VertexFetch {
  uint8_t src_reg = 0, dst_reg = 0;
  bool src_relative = false, dst_relative = false;
  uint8_t const_index = 0;                         // 6-dword slot 0-31
  uint8_t const_index_sel = 0;                     // sub-slot 0-2: fetch constant const_index x 3 + sel
  uint8_t prefetch_count = 0;                      // reserved0, prefetch count minus 1 (Mesa: 3 on the first fetch, else 2)
  uint8_t src_swizzle = 0;                         // the source component holding the index
  uint16_t dst_swizzle = 0;
  bool is_signed = false;                          // format_comp_all
  bool integer = false;                            // num_format_all: 1 INT (unnormalized), 0 FRAC
  bool signed_rf_mode = false;                     // signed_rf_mode_all
  bool round_index = false;                        // reserved1
  uint8_t format = 0;                              // a2xx_sq_surfaceformat
  int8_t exp_adjust = 0;                           // -32..31
  bool mini_fetch = false;                         // reserved3 (Mesa: set on every fetch but the first)
  bool predicated = false, pred_condition = false;
  uint8_t stride = 0;                              // bytes (Mesa's use on A2xx)
  uint32_t offset = 0;                             // bytes, 22 bits
};
// The fetch constant number of a vertex fetch: const_index x 3 + const_index_sel (0-95).
constexpr uint32_t vertex_fetch_constant(const VertexFetch& f) { return uint32_t{f.const_index} * 3 + f.const_index_sel; }
bool fetch_opcode_known(uint8_t opcode);           // VTX_FETCH, TEX_FETCH and the defined TEX_* helpers (not TEX_RESERVED_4)
bool surface_format_known(uint32_t format);
[[nodiscard]] bool encode_texture_fetch(const TextureFetch& f, ArrayView<uint32_t> out);
[[nodiscard]] bool decode_texture_fetch(ArrayView<const uint32_t> words, TextureFetch& out);
[[nodiscard]] bool encode_vertex_fetch(const VertexFetch& f, ArrayView<uint32_t> out);
[[nodiscard]] bool decode_vertex_fetch(ArrayView<const uint32_t> words, VertexFetch& out);

// --- Programs ---
enum class SlotKind : uint8_t { Alu, VertexFetch, TextureFetch };
struct Instruction {
  SlotKind kind = SlotKind::Alu;
  AluInstruction alu;
  VertexFetch vertex;
  TextureFetch texture;
};
struct Program {
  explicit Program(allocators::IAllocator& allocator) : allocator(allocator), cf(allocator), slots(allocator) {}
  allocators::IAllocator& allocator;
  List<CfInstruction> cf;        // in order, an even count (the decoder keeps the padding NOP)
  uint32_t cf_slots = 0;         // slots the CF program takes (= cf.count() / 2)
  List<Instruction> slots;       // slot cf_slots + i is slots[i]
};

enum class ProgramError : uint8_t {
  None,
  Truncated,        // not whole 3-dword slots, or no slot
  TooLarge,         // over kMaxProgramSlots, or over the builder's limit
  BadCf,            // a CF instruction the decoder refuses (or the encoder cannot write)
  BadExecAddress,   // an exec's slots point into the CF program or past the end
  BadTarget,        // a LOOP/JMP/CALL address past the CF program
  NoEnd,            // no EXEC_END
  SlotConflict,     // two execs give one slot different kinds
  UnusedSlot,       // a slot after the CF program that no exec runs
  BadAlu,
  BadFetch,
  BadArgument,      // a builder call out of order (an ALLOC with no slot after it, nothing to build)
  OutOfMemory,
};
const char* program_error_name(ProgramError error);

// Checks and decodes a whole program (`words`: 3 dwords a slot). On failure `out` is left empty.
[[nodiscard]] ProgramError decode_program(ArrayView<const uint32_t> words, Program& out);
// Writes `program` (CF pairs, then the slots) to `words` (cleared first). The CF list is padded with a NOP to an even count; cf_slots must match it.
[[nodiscard]] ProgramError encode_program(const Program& program, List<uint32_t>& words);

// What the builder reports about the program it wrote.
struct ProgramInfo {
  uint32_t cf_slots = 0;
  uint32_t slots = 0;                // instruction slots
  uint32_t execs = 0;
  int32_t highest_register = -1;     // the highest general register read or written (-1: none), for SQ_PROGRAM_CNTL
};

class ProgramBuilder {
 public:
  explicit ProgramBuilder(allocators::IAllocator& allocator, uint32_t max_slots = kMesaMaxSlots);
  // ALLOC before the next slot: buffer 1 position, 2 parameters / pixel colour, 3 memory; `size` as the Isa companion gives it.
  void alloc(uint8_t buffer_select, uint8_t size);
  // Each returns the instruction's ordinal (slot cf_slots + ordinal of the finished program), or UINT32_MAX after a failure.
  uint32_t alu(const AluInstruction& alu);
  uint32_t texture_fetch(const TextureFetch& fetch);
  // Vertex fetches get Mesa's hints: prefetch count 3 and mini fetch 0 on the program's first, 2 and 1 on the others.
  uint32_t vertex_fetch(const VertexFetch& fetch);
  ProgramError error() const { return error_; }
  // Lays out the program into `words` (cleared first).
  [[nodiscard]] ProgramError finish(List<uint32_t>& words, ProgramInfo* info = nullptr);

 private:
  struct Entry {
    bool is_alloc = false;
    uint8_t buffer_select = 0, size = 0;
    Instruction instruction;
  };
  uint32_t add(const Instruction& instruction);
  void fail(ProgramError error) {
    if (error_ == ProgramError::None) error_ = error;
  }
  allocators::IAllocator& allocator_;
  List<Entry> entries_;
  uint32_t max_slots_;
  uint32_t slot_count_ = 0;
  bool seen_vertex_fetch_ = false;
  ProgramError error_ = ProgramError::None;
};

// The highest general register an instruction reads or writes (-1: none; exports and constants do not count).
int32_t highest_register(const Instruction& instruction);

// --- Vertex fetch patching (11 "Vertex input"; L3) ---
struct VertexFetchFormat {
  uint8_t format = 0;          // a2xx_sq_surfaceformat
  bool is_signed = false;
  bool integer = false;
  int8_t exp_adjust = 0;
  uint16_t dst_swizzle = 0;    // the shader's components reading the fetched value (fetch_dst_swizzle)
  uint8_t stride = 0;          // bytes
  uint32_t offset = 0;         // bytes
  uint8_t const_index = 0, const_index_sel = 0;
};
// Rewrites the vertex fetch in `slot` (absolute slot number) of an encoded program with `format`; the rest of the instruction (registers, predicate,
// Mesa's hints) is kept. False, with nothing changed, when the slot is past the program, is not a vertex fetch, or a value does not fit.
[[nodiscard]] bool patch_vertex_fetch(ArrayView<uint32_t> program, uint32_t slot, const VertexFetchFormat& format);

}  // namespace hardware::adreno_a2xx::isa
