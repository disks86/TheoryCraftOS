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

// The program layer of Valhall (v9 to v14) and v15 code (docs/Hardware/Arm/MaliShaderIsa.md sections 4, 9.1, 9.3, 9.7 to 9.9, 16):
//
//   - analyze(): what one instruction word reads, writes and waits for (registers, staging ranges, sources, message slot, flow), from the tables;
//   - validate_instruction(): the rules of one instruction the encoding alone does not enforce (FAU limits, register ranges and pairs, special
//     values per architecture, message slots, the destination byte of instructions without a result, the LD_PKA lane bug);
//   - nop_word(): the NOP that carries an extra flow value;
//   - resource handles and the folded table numbers, the LD_VAR_BUF offset limit;
//   - layout_program(): instructions, constant pool and padding as the bytes that go into GPU memory, and the placement rules;
//   - schedule_flow(): the dependency pass. It sets every instruction's flow field (waits, reconverge, discard, end), hands general messages the
//     slots 0, 1, 2 in rotation, and inserts NOPs where one instruction cannot carry everything. Its input and output are ProgramItem lists whose
//     label operands (BRANCH offsets, the BLEND continue offset, ADR) name other items, so offsets stay right when NOPs move code;
//   - append_blend_call(): the BLEND, return-address and BRANCHZI (JUMP) sequence of section 9.9.
//
// Architecture numbers are one byte, major << 4 | minor. The codec passed in must hold the tables of the architecture (kValhallTables for v9 to v14,
// kV15Tables for v15).
//
// The flow field waits before the instruction that carries it executes (section 9.3). The rules the document words as "on the instruction
// immediately before" (ATEST, ZS_EMIT, BLEND, ST_TILE, LD_TILE, BARRIER) are kept literally, and the instruction that carries such a wait is never a
// message instruction itself (a NOP is inserted instead), so the wait covers every message issued before the instruction it protects.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhall.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_isa::valhall {

inline bool is_v15(uint8_t arch) { return (arch >> 4) >= 15; }
// Registers per thread the instruction set can name: 64 on v9 to v14, 128 on v15.
inline uint32_t register_limit(uint8_t arch) { return is_v15(arch) ? 128 : 64; }

// ---- one instruction

struct RegisterRange {
  uint8_t first = 0;
  uint8_t count = 0;   // 0: none
};

// What an instruction is, as far as the program rules of section 9.3 care.
enum class Role : uint8_t { Other, Nop, Atest, ZsEmit, Blend, StTile, LdTile, Barrier, Branch, Jump, Discard };

inline constexpr uint8_t kNoMessageSlot = 0xFF;
inline constexpr uint32_t kMaxSources = 4;

struct InstructionInfo {
  uint16_t index = table::kNone;   // the instruction in the codec's table
  table::Unit unit = table::Unit::Fma;
  Role role = Role::Other;
  bool message = false;            // runs in the message unit (unit `msg`)
  uint8_t flow = 0;
  uint8_t fau_page = 0;
  uint8_t message_slot = kNoMessageSlot;   // 0, 1, 2 or 7
  bool slot_assignable = false;            // the slot is a field allowing 0, 1 and 2 (not fixed by the opcode)
  RegisterRange dest;                      // the ordinary destination (2 registers for a 64-bit result)
  RegisterRange staging_read, staging_write;
  Source sources[kMaxSources];
  uint8_t source_count = 0;
  bool has_label = false;
  int64_t label_bytes = 0;         // the label operand: a byte offset from the next instruction
  bool varying_load = false;       // carries an `update` mode: a load through the hidden varying state
  bool updates_varying = false;    // its update mode is store or clobber
  bool needs_helpers = false;      // reads helper threads: implicit-LOD texturing (lod_mode computed...), cross-lane CLPER
};

// Decodes `word` and fills `out`. False when the word does not decode on `arch`.
[[nodiscard]] bool analyze(const Codec& codec, uint8_t arch, uint64_t word, InstructionInfo* out);

enum class InstructionError : uint8_t {
  None,
  NotDecodable,      // no instruction of the table on this architecture
  RegisterRange,     // a destination or staging range past the register file (64, v15: 128, or the count the caller allows)
  OddRegisterPair,   // a 64-bit operand in an odd register
  UnknownSource,     // a v15 source value without a known coding
  BadSpecial,        // a special FAU value no source names, or one the architecture does not have
  Fau,               // the FAU limits of section 9.5 (InstructionCheck::fau says which)
  MessageSlot,       // a message slot the instruction may not use (ATEST and ZS_EMIT 0, BARRIER 7, others 0 to 2)
  DestinationByte,   // v9 to v14: an instruction without a result whose write width is not 3 ("none")
  HardwareBug,       // LD_PKA into byte lane b1 or b3 (section 9.10): use a full-register load
};
const char* instruction_error_name(InstructionError error);

struct InstructionCheck {
  InstructionError error = InstructionError::None;
  FauError fau = FauError::None;
};

// `registers`: the registers the program may use (0: the whole register file).
[[nodiscard]] InstructionCheck validate_instruction(const Codec& codec, uint8_t arch, uint64_t word, uint32_t registers = 0);

// The NOP word that carries `flow` (section 9.1 for v9 to v14, 9.6 for v15).
uint64_t nop_word(uint8_t arch, uint8_t flow);

// `word` with one named field changed (decoded, set and encoded again). Empty when the word does not decode, the instruction has no such field,
// or the value does not encode.
[[nodiscard]] Optional<uint64_t> with_field(const Codec& codec, uint8_t arch, uint64_t word, StringView name, int64_t value);
// The flow field set; for v9 to v14 and v15 alike.
[[nodiscard]] Optional<uint64_t> with_flow(const Codec& codec, uint8_t arch, uint64_t word, uint8_t flow);

// ---- resources (section 9.7)

// A resource handle (table << 24) | index. Empty for table >= 64 or an index of more than 24 bits.
[[nodiscard]] Optional<uint32_t> resource_handle(uint32_t table, uint32_t index);
inline uint32_t handle_table(uint32_t handle) { return handle >> 24; }
inline uint32_t handle_index(uint32_t handle) { return handle & 0xFFFFFF; }
// The table number in a 4-bit instruction field: 0 to 11 as is, the internal tables 60 to 63 as 12 to 15. Empty for 12 to 59.
[[nodiscard]] Optional<uint8_t> fold_table(uint32_t table);
inline uint32_t unfold_table(uint8_t folded) { return (folded & 12) == 12 ? (folded & 15u) + 48 : folded & 15u; }
// LD_VAR_BUF and LD_VAR_BUF_IMM: byte offsets below 256 on v9 and v10, below 2048 from v11.
inline uint32_t ld_var_buf_offset_limit(uint8_t arch) { return arch >= 0xB0 ? 2048 : 256; }
inline bool ld_var_buf_offset_fits(uint32_t offset, uint8_t arch) { return offset < ld_var_buf_offset_limit(arch); }

// ---- program layout (sections 4 and 9.8)

inline constexpr uint32_t kProgramAlignment = 128;   // what every driver uses (the hardware's requirement is a section 19 gap)
inline constexpr uint32_t kBlendEntryAlignment = 16;
inline constexpr uint32_t kMinimumPadding = 16;

enum class LayoutError : uint8_t { None, OutOfMemory, PoolWithoutCode, AllZero, TooLarge };
const char* layout_error_name(LayoutError error);

struct ProgramLayout {
  uint32_t code_bytes = 0;    // the instructions
  uint32_t pool_offset = 0;   // where the constant pool starts (0 without one)
  uint32_t pool_bytes = 0;
  uint32_t total_bytes = 0;   // what goes into GPU memory, padding included
};

// The offset of the constant pool for a program of `instructions` instructions: the first 128-byte boundary at or after the code plus 8 bytes.
inline uint64_t constant_pool_offset(uint64_t instructions) { return (instructions * 8 + 8 + 127) & ~uint64_t{127}; }
// What an instruction at `index` adds to the program counter special value (the address of the next instruction) to reach `pool_offset`.
inline int64_t pool_pc_offset(uint64_t index, uint64_t pool_offset) { return static_cast<int64_t>(pool_offset) - static_cast<int64_t>((index + 1) * 8); }

// Writes the program into `out` (replacing its contents): the instructions little-endian, the constant pool, then zeros so that at least 16 zero
// bytes follow and the size is a multiple of 128. An empty program stays empty. A program whose instructions are all zero is refused (it raises an
// encoding fault), as is a pool without code and a program of 4 GiB or more.
[[nodiscard]] LayoutError layout_program(ArrayView<const uint64_t> instructions, ArrayView<const uint8_t> pool, List<uint8_t>& out, ProgramLayout* layout);

// Whether a program of `bytes` at GPU address `address` may run there: aligned (128 bytes; a blend shader's entry at least 16), and not crossing a
// 4 GiB boundary (PC-relative constants and the 32-bit blend addresses).
bool placement_ok(uint64_t address, uint64_t bytes, bool blend_shader);
// Whether a fragment shader at `fragment` and a blend shader at `blend` share the 4 GiB region a blend call needs.
inline bool same_4gib_region(uint64_t fragment, uint64_t blend) { return (fragment >> 32) == (blend >> 32); }

// ---- programs of items with labels

inline constexpr uint32_t kNoTarget = 0xFFFFFFFF;
inline constexpr uint8_t kItemNeedsHelpers = 1;   // the caller knows this instruction needs helper threads (derivatives)
inline constexpr uint8_t kItemUniform = 2;        // a branch every thread of the warp takes alike: no reconvergence around it
inline constexpr uint8_t kItemBoundToNext = 4;    // nothing may be inserted between this item and the next (the blend return address)
inline constexpr uint8_t kItemTailCall = 8;       // a JUMP that never returns (a blend call with return address zero): the program's end

struct ProgramItem {
  uint64_t word = 0;
  uint32_t target = kNoTarget;   // the item the label operand names (an index into the list; the list's count is the end of the program)
  uint8_t flags = 0;
};

enum class ProgramError : uint8_t {
  None,
  OutOfMemory,
  NotDecodable,     // an item's word does not decode
  BadTarget,        // a target past the end, or a target on an item without a label operand
  OffsetRange,      // a label offset that does not fit its field (BLEND: 0 to 2040 bytes forward)
  BoundSplit,       // the pass had to insert a NOP after an item marked kItemBoundToNext
  NotEncodable,     // a flow or slot value the instruction does not take
};
const char* program_error_name(ProgramError error);

// Writes each item's label operand from its target. Items without a target keep the offset their word holds. On failure `failed` (when given)
// names the item.
[[nodiscard]] ProgramError resolve_targets(const Codec& codec, uint8_t arch, ArrayView<ProgramItem> items, uint32_t* failed = nullptr);

struct ScheduleOptions {
  bool fragment = false;          // place the discard flow (section 9.3)
  bool blend_shader = false;      // ZS_EMIT, BLEND, ST_TILE and LD_TILE need no wait (the caller waited)
  bool assign_slots = true;       // hand general messages slots 0, 1, 2 in rotation (false: keep the slots the words hold)
  bool end = true;                // the last instruction ends the program (flow 15)
};

struct ScheduleStats {
  uint32_t nops = 0;              // NOPs inserted
  uint32_t waits = 0;             // instructions that carry a wait
};

// The dependency pass (section 9.3) over `items`, replaced by the scheduled program: every flow field is computed again (the input's flow values are
// ignored), targets keep naming the same instructions (or the NOP inserted in front of them). Blocks start at branch targets and after BRANCH and
// JUMP. A message result read or overwritten waits on its slot; varying loads that update the hidden state wait for pending varying loads; every
// pending message is waited for at the end of each block; ATEST, ZS_EMIT, BLEND, ST_TILE, LD_TILE and BARRIER get their waits; reconverge goes before
// every branch not marked kItemUniform and on the last instruction of a block that falls into a branch target; the last instruction gets end.
// Fragment shaders get a discard after the last instruction that needs helper threads, past the loop that contains it and at the end of the IF or
// ELSE block it is in (where every path meets again), or at the start when none does.
[[nodiscard]] ProgramError schedule_flow(const Codec& codec, uint8_t arch, allocators::IAllocator& allocator, List<ProgramItem>& items,
                                         const ScheduleOptions& options, ScheduleStats* stats = nullptr);

// ---- blend shader call (section 9.9)

struct BlendCall {
  uint8_t colour = 0;              // first staging register of the colour (four components)
  StringView register_format;      // a register_file_format_general_m symbol: f32, f16, s32, ...
  uint8_t render_target = 0;       // 0 to 7: the blend descriptor special value
  Source coverage = register_source(60);
  bool last = false;               // nothing follows: return address zero, the blend shader ends the thread
};

// Appends BLEND (continue offset past the call), the return address in r48 (ADR: PC + 8, the instruction after the call; zero when `last`) and
// BRANCHZI (JUMP to the shader address in the high word of the blend descriptor, taken when the zero source equals zero). BLEND and ADR carry the
// continuation as their target; the JUMP is marked kItemUniform (and kItemTailCall when `last`).
[[nodiscard]] ProgramError append_blend_call(const Codec& codec, uint8_t arch, List<ProgramItem>& items, const BlendCall& call);

// One instruction from its text form (MaliIsaText.hpp). Empty when it does not assemble.
[[nodiscard]] Optional<uint64_t> assemble_one(const Codec& codec, uint8_t arch, StringView text);

}  // namespace hardware::mali_isa::valhall
