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

// User command streams of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md 10.9, 11; the encodings of MaliValhallCsf.Commands.md): the
// instructions a render or compute job is made of, encoded for the GPU's architecture from the generated tables, with the companion's field
// defaults, and checked against the rules of 10.9 a code generator must keep.
//
//   CsEncoding encoding;                       // once per device: every instruction below resolved for `arch`
//   if (!encoding.resolve(arch)) ...
//   CsBuilder b(encoding, words, cs_reg_count);   // `words`: the stream buffer (its GPU VA must be 64-byte aligned to be called, 10.8)
//   b.select_scoreboards(kEndpointSlot, kOtherSlot);
//   b.move64(sr, value); b.run(CsOp::RunCompute).set("Task Increment", 1).set("Task Axis", 2); ...
//   if (!b.finish()) ...                      // Full (the buffer), BadRegister, BadField, ... (error())
//
// Rules kept (10.9): registers the kernel's ring sequence overwrites (the top max(unpreserved, 4) of cs_reg_count) are never written; a 64-bit
// value takes an even/odd pair; a wait mask names existing scoreboard entries only (8 on v10, 16 on v11+) and an instruction never waits on the
// slot it signals. The stream is padded with NOPs to a multiple of 64 bytes by finish().
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_csf {

// The instructions a user stream uses.
enum class CsOp : uint8_t {
  Nop, Move48, Move32, Wait, RunCompute, RunIdvs, RunIdvs2, RunFragment, RunFragment2, RunFullscreen, FinishTiling, FinishFragment,
  HeapSet, HeapOperation, SetSbEntry, SetStateImm32, FlushCache2, SyncAdd64, SyncSet64, SyncWait64, StoreState, LoadMultiple,
  StoreMultiple, Call, Jump, ReqResource, ErrorBarrier, Branch, SetExceptionHandler, Count,
};
const char* cs_op_name(CsOp op);

// One instruction of one architecture: its opcode and default fields (`base`) and where each field goes.
struct CsTemplate {
  static constexpr uint32_t kMaxFields = 14;
  bool valid = false;
  uint64_t base = 0;
  uint32_t field_count = 0;
  struct Slot {
    const char* name = "";
    cs::Placement placement;
  } fields[kMaxFields];
  const Slot* find(const char* name) const;
};

class CsEncoding {
 public:
  // Resolves every CsOp that `arch_major` has (10..14). False for another architecture.
  [[nodiscard]] bool resolve(uint32_t arch_major);
  uint32_t arch() const { return arch_; }
  bool ready() const { return arch_ != 0; }
  uint32_t scoreboards() const { return arch_ == 10 ? 8 : 16; }
  // Null when the architecture has no such instruction (RUN_IDVS before v12 only, RUN_IDVS2 from v12, RUN_FRAGMENT2 on v14, SET_SB_ENTRY v10,
  // SET_STATE_IMM32 from v11).
  const CsTemplate* instruction(CsOp op) const;
  bool has(CsOp op) const { return instruction(op) != nullptr; }
  // The staging register `name` of `set` ("COMPUTE", "IDVS", "FRAGMENT") on this architecture; -1 if there is none.
  int32_t staging_register(const char* set, const char* name) const { return cs::cs_staging_register(set, name, arch_); }

 private:
  uint32_t arch_ = 0;
  CsTemplate templates_[static_cast<uint32_t>(CsOp::Count)];
};

enum class CsError : uint8_t {
  None,
  NotReady,       // the encoding was not resolved
  Missing,        // the architecture has no such instruction
  BadField,       // a field the instruction lacks, or a value that does not fit it
  BadRegister,    // a register outside the stream's own registers, or a 64-bit value in an odd register
  BadScoreboard,  // a wait mask or signal slot outside the scoreboard, or waiting on the slot signalled
  Full,           // the buffer is full
};
const char* cs_error_name(CsError error);

// The BRANCH conditions (enum CS Condition): a signed compare of a 32-bit register against zero.
enum class CsCondition : uint8_t { LessEqual = 0, Greater = 1, Equal = 2, NotEqual = 3, Less = 4, GreaterEqual = 5, Always = 6 };
// SET_EXCEPTION_HANDLER exception types (enum CS Exception Type).
inline constexpr uint32_t kCsExceptionTilerOom = 2;

class CsBuilder;

// One instruction being built (from CsBuilder::emit); written to the stream when it goes out of scope or when the next one starts.
class CsInstruction {
 public:
  CsInstruction& set(const char* field, uint64_t value);
  CsInstruction& set_signed(const char* field, int64_t value);
  uint64_t word() const { return word_; }

 private:
  friend class CsBuilder;
  CsInstruction(CsBuilder* builder, const CsTemplate* t, uint64_t* slot) : builder_(builder), template_(t), slot_(slot), word_(t ? t->base : 0) {}
  CsBuilder* builder_;
  const CsTemplate* template_;
  uint64_t* slot_;   // where the word goes (null after a failure)
  uint64_t word_;

 public:
  CsInstruction(const CsInstruction&) = delete;
  CsInstruction& operator=(const CsInstruction&) = delete;
  ~CsInstruction() {
    if (slot_) *slot_ = word_;
  }
};

class CsBuilder {
 public:
  // `cs_reg_count` (CS_FEATURES, 10.3): the registers the stream may use are r0 .. cs_reg_count - max(unpreserved, 4) - 1.
  CsBuilder(const CsEncoding& encoding, ArrayView<uint64_t> words, uint32_t cs_reg_count, uint32_t unpreserved = 4);

  // A raw instruction from its template; fields are added with set(). Failures are sticky (finish() reports the first).
  CsInstruction emit(CsOp op);

  // Typed helpers (each checks its registers and scoreboard entries).
  void nop() { (void)emit(CsOp::Nop); }
  void move32(uint32_t reg, uint32_t value);
  void move48(uint32_t reg, uint64_t value);
  // A 64-bit value in reg, reg + 1 (even): one MOVE48 when it fits 48 bits, else two MOVE32.
  void move64(uint32_t reg, uint64_t value);
  void wait(uint32_t mask);
  // Which scoreboard entries the RUN_* instructions (endpoint) and the loads, stores and other asynchronous work signal (10.9): SET_SB_ENTRY on
  // v10, SET_STATE_IMM32 SB Sel Endpoint / SB Sel Other on v11+.
  void select_scoreboards(uint32_t endpoint, uint32_t other);
  // FLUSH_CACHE2 (modes of 10.9) with no flush ID register (the comparison is skipped: always flushes), signalling `signal`.
  void flush_caches(uint32_t l2, uint32_t lsc, uint32_t other, uint32_t wait_mask, uint32_t signal, uint32_t flush_id_reg);
  // LOAD_MULTIPLE / STORE_MULTIPLE of the registers in `mask` (bit n: base + n) at [address register pair + offset].
  void load_multiple(uint32_t base, uint32_t mask, uint32_t address_reg, int32_t offset);
  void store_multiple(uint32_t base, uint32_t mask, uint32_t address_reg, int32_t offset);
  // HEAP_SET: the heap context the HEAP_OPERATION and the tiler use (address register pair).
  void heap_set(uint32_t address_reg);
  void heap_operation(uint32_t operation, uint32_t wait_mask, uint32_t signal);
  // SYNC_ADD64 / SYNC_SET64 (system scope, error propagate) of the value in `data_reg` at the address in `address_reg`.
  void sync_add64(uint32_t data_reg, uint32_t address_reg, uint32_t wait_mask, uint32_t signal);
  void sync_set64(uint32_t data_reg, uint32_t address_reg, uint32_t wait_mask, uint32_t signal);
  // REQ_RESOURCE: the endpoints the following RUN_* need (bits: 1 compute, 2 fragment, 4 tiler, 8 IDVS); 0 releases them.
  void request_resources(uint32_t bits);
  // A forward BRANCH on the 32-bit register `reg` (10.9: signed compare against zero; Always ignores it). Its offset is filled in by bind_branch();
  // returns the instruction's index (kNoBranch after a failure).
  static constexpr uint32_t kNoBranch = UINT32_MAX;
  [[nodiscard]] uint32_t branch_forward(CsCondition condition, uint32_t reg);
  // The branch at `index` lands on the next instruction to be emitted (offset in instructions from the one after the branch, signed 16 bits).
  void bind_branch(uint32_t index);
  // SET_EXCEPTION_HANDLER `type`: the handler's address in the pair `address_reg`, its length in bytes in `length_reg`.
  void set_exception_handler(uint32_t type, uint32_t address_reg, uint32_t length_reg);

  // NOPs up to a multiple of 64 bytes (8 instructions). True when every instruction was taken.
  [[nodiscard]] bool finish();
  bool ok() const { return error_ == CsError::None; }
  CsError error() const { return error_; }
  // Instructions written (with the padding after finish()).
  uint32_t count() const { return count_; }
  uint32_t bytes() const { return count_ * 8; }
  ArrayView<const uint64_t> words() const { return ArrayView<const uint64_t>(words_.data(), count_); }
  // The registers the stream may use: [0, usable_registers()).
  uint32_t usable_registers() const { return usable_; }
  const CsEncoding& encoding() const { return encoding_; }

  // For CsInstruction and the helpers.
  void fail(CsError error) {
    if (error_ == CsError::None) error_ = error;
  }
  [[nodiscard]] bool check_register(uint32_t reg, bool wide);
  [[nodiscard]] bool check_scoreboard(uint32_t wait_mask, uint32_t signal);

 private:
  const CsEncoding& encoding_;
  ArrayView<uint64_t> words_;
  uint32_t usable_ = 0;
  uint32_t count_ = 0;
  CsError error_ = CsError::None;
};

// The FAU staging-register value of 11: the push-constant array's address and its size in 64-bit units in the top byte.
[[nodiscard]] bool fau_register_value(uint64_t address, uint32_t count64, uint64_t* value);

}  // namespace hardware::mali_csf
