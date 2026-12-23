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

// Builds PM4 command streams for one generation (docs/Hardware/Qualcomm/AdrenoCommandStream.md 10.2, 10.3, 10.6, 10.7, 10.8, 10.9, 10.11). The
// writer appends to a List<uint32_t>; the ring (AdrenoCsRing.hpp) and indirect buffers are filled from such a list.
//
// It picks the header type and the payload form of the generation: type 0/3 and 32-bit addresses on A2xx to A4xx, type 4/7 and low/high address
// pairs on A5xx and later. A request the generation cannot carry (a packet that does not exist there, an address over 32 bits on A2xx-A4xx, an
// IB over 2^20 - 1 dwords, ...) appends nothing and is remembered; so is running out of memory. Build the whole sequence, then check ok() once:
//
//   List<uint32_t> stream(allocator);
//   StreamWriter out(Generation::A6xx, stream);
//   out.write_register(regs.scratch_base + 2, seqno);
//   out.event_write(event::kCacheFlushTs, true, fence_address, seqno);
//   if (!out.ok()) [[unlikely]] return out.error();
#pragma once
#include <stdint.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_cs {

enum class WriterError : uint8_t {
  None,
  OutOfMemory,
  BadArgument,      // a value outside its field: register, count, address width, alignment
  NotInGeneration,  // the packet or form does not exist in this generation
};
const char* writer_error_name(WriterError error);

inline constexpr uint32_t kMaxIbDwords = (1u << 20) - 1;   // CP_INDIRECT_BUFFER size field, bits 19:0 (A5xx and later)

// CP_WAIT_REG_MEM / CP_COND_WRITE compare functions (cp_cond_function) and poll sources (poll_memory_type).
enum class Compare : uint8_t { Always = 0, Less = 1, LessEqual = 2, Equal = 3, NotEqual = 4, GreaterEqual = 5, Greater = 6 };
enum class PollSource : uint8_t { Register = 0, Memory = 1, Scratch = 2, OnChip = 3 };

// CP_THREAD_CONTROL (10.9).
inline constexpr uint32_t kThreadBr = 1, kThreadBv = 2, kThreadBoth = 3;
inline constexpr uint32_t kThreadConcurrentBinDisable = 1u << 27;
inline constexpr uint32_t kThreadSync = 1u << 31;

// CP_EVENT_WRITE dword 0 (10.6).
inline constexpr uint32_t kEventTimestamp64 = 1u << 30;   // A5xx and later only
inline constexpr uint32_t kEventIrq = 1u << 31;
// CP_EVENT_WRITE7 dword 0 (10.6).
inline constexpr uint32_t kEvent7WriteSampleCount = 1u << 12, kEvent7SampleCountEndOffset = 1u << 13, kEvent7WriteAccumSampleCountDiff = 1u << 14;
inline constexpr uint32_t kEvent7IncBvCount = 1u << 16, kEvent7IncBrCount = 1u << 17;
inline constexpr uint32_t kEvent7ClearRenderResource = 1u << 18, kEvent7ClearLrzResource = 1u << 19;
inline constexpr uint32_t kEvent7SourceShift = 20;   // bits 22:20: 0 user 32-bit, 1 user 64-bit, 2 timestamp sum, 3 always-on, 4 register contents
inline constexpr uint32_t kEvent7DestinationOnChip = 1u << 24;
inline constexpr uint32_t kEvent7WriteEnabled = 1u << 27;
inline constexpr uint32_t kEvent7Irq = 1u << 31;

class StreamWriter {
 public:
  StreamWriter(Generation generation, List<uint32_t>& out) : generation_(generation), out_(out), start_(out.count()) {}

  Generation generation() const { return generation_; }
  bool ok() const { return error_ == WriterError::None; }
  WriterError error() const { return error_; }
  // Records an error found by an emitter built on this writer (AdrenoCsSubmit, AdrenoCsRender): nothing more is appended until the caller checks.
  void reject(WriterError error) { fail(error); }
  // True when the generation is in [first, last]; otherwise records NotInGeneration.
  bool require_generation(Generation first, Generation last = Generation::A8xx) { return at_least(first) && at_most(last); }
  // Dwords appended through this writer.
  uint32_t dwords() const { return static_cast<uint32_t>(out_.count() - start_); }

  // --- Framing ---
  // A type-3 (A2xx-A4xx) or type-7 (A5xx+) packet with this payload. Type 3 needs at least one payload dword.
  void packet(uint8_t opcode, ArrayView<const uint32_t> payload);
  // One packet whose payload is `head` followed by `tail`.
  void packet_parts(uint8_t opcode, ArrayView<const uint32_t> head, ArrayView<const uint32_t> tail);
  void packet(uint8_t opcode, std::initializer_list<uint32_t> payload) { packet(opcode, ArrayView<const uint32_t>(payload.begin(), payload.size())); }
  // A predicated type-3 packet (A2xx-A4xx bin test).
  void predicated_packet(uint8_t opcode, ArrayView<const uint32_t> payload);
  // Consecutive registers from `reg` (type 0 or type 4, split into packets of at most 0x4000 / 127 dwords). On A4xx a register beyond the type-0
  // field is written with CP_WIDE_REG_WRITE, one per register.
  void write_registers(uint32_t reg, ArrayView<const uint32_t> values);
  void write_register(uint32_t reg, uint32_t value) { write_registers(reg, ArrayView<const uint32_t>(&value, 1)); }
  // A 64-bit register pair, low dword first.
  void write_register64(uint32_t reg, uint64_t value);
  // Every value to the same register (type 0 with bit 15: A2xx-A4xx only).
  void write_same_register(uint32_t reg, ArrayView<const uint32_t> values);
  // A CP_NOP with `dwords` payload dwords of zero (A2xx-A4xx with 0: a type-2 filler).
  void nop(uint32_t dwords);
  // A CP_NOP whose payload is `payload` (debug markers).
  void nop_payload(ArrayView<const uint32_t> payload);
  // One type-2 filler (A2xx-A4xx).
  void filler();

  // --- Synchronisation (10.3, 10.7) ---
  void wait_for_idle();
  void wait_for_me();
  void wait_mem_writes();
  // CP_WAIT_REG_MEM polling a register (A2xx-A4xx 5 dwords, A5xx+ 6 dwords).
  void wait_register(uint32_t reg, Compare compare, uint32_t reference, uint32_t mask, uint32_t delay, bool signed_compare = false);
  // CP_WAIT_REG_MEM polling memory.
  void wait_memory(uint64_t address, Compare compare, uint32_t reference, uint32_t mask, uint32_t delay, bool signed_compare = false);
  // CP_WAIT_REG_EQ / CP_WAIT_REG_GTE (A2xx-A4xx): register, value, mask, poll interval.
  void wait_register_equal(uint32_t reg, uint32_t value, uint32_t mask, uint32_t interval);
  void wait_register_greater_equal(uint32_t reg, uint32_t value, uint32_t mask, uint32_t interval);
  // CP_WAIT_TIMESTAMP (A7xx+): wait until the 32-bit memory value at `address` >= reference (signed), the 4-dword form of 9.3 and 10.5.
  void wait_timestamp(uint64_t address, uint32_t reference);
  // CP_THREAD_CONTROL (A7xx+).
  void thread_control(uint32_t value);

  // --- Indirect buffers (10.4) ---
  // Calls an IB of `dwords` dwords at `address` (CP_INDIRECT_BUFFER_PFD on A2xx-A4xx, CP_INDIRECT_BUFFER on A5xx+).
  void indirect_buffer(uint64_t address, uint32_t dwords);
  // The same with an explicit opcode of the IB-call family (CP_INDIRECT_BUFFER, _PFD, _PFE).
  void indirect_buffer_with(uint8_t opcode, uint64_t address, uint32_t dwords);
  // CP_INDIRECT_BUFFER_CHAIN (A5xx+): jumps; must be the last packet of its buffer.
  void indirect_buffer_chain(uint64_t address, uint32_t dwords);

  // --- Memory and registers (10.8) ---
  void mem_write(uint64_t address, ArrayView<const uint32_t> values);
  // CP_REG_TO_MEM: `count` registers (12 bits) from `reg` to `address`; `read_64` reads them as one 64-bit value, `accumulate` adds.
  void reg_to_mem(uint32_t reg, uint32_t count, uint64_t address, bool read_64 = false, bool accumulate = false);
  // CP_MEM_TO_REG: `count` (11 bits) dwords from `address` into registers from `reg`.
  void mem_to_reg(uint32_t reg, uint32_t count, uint64_t address, bool one_register = false);
  // CP_REG_RMW: reg = (reg & and_mask) | or_value (both immediate, no rotation).
  void reg_rmw(uint32_t reg, uint32_t and_mask, uint32_t or_value);
  // CP_REG_WR_NO_CTXT (A2xx-A4xx, 10.11): register, value.
  void reg_write_no_context(uint32_t reg, uint32_t value);
  // CP_WHERE_AM_I (A5xx+): the CP writes its RPTR to `address`.
  void where_am_i(uint64_t address);

  // --- Events (10.6) ---
  // CP_EVENT_WRITE (A2xx-A6xx). With `address` non-zero the event writes `value` there when done ("_TS" events). `irq`: bit 31.
  void event_write(uint8_t event, bool irq = false, uint64_t address = 0, uint32_t value = 0, bool timestamp_64 = false);
  // CP_EVENT_WRITE7 (A7xx+): `flags` are the kEvent7* bits above; with a RAM destination the address and up to two payload dwords follow.
  void event_write7(uint8_t event, uint32_t flags, uint64_t address, ArrayView<const uint32_t> payload);
  void event_write7_no_data(uint8_t event, uint32_t flags);

  // --- Modes and the kernel's packets (10.3) ---
  void set_protected_mode(bool on);
  void set_secure_mode(bool on);
  void set_marker(uint32_t value);              // A6xx+
  // CP_RESET_CONTEXT_STATE (A7xx+), bits 3:0.
  void reset_context_state(uint32_t bits);
  // CP_SMMU_TABLE_UPDATE (A5xx+), Linux's 4-dword form: TTBR0 low, (TTBR0 bits 47:32 | ASID << 16), CONTEXTIDR, context bank.
  void smmu_table_update(uint64_t ttbr0, uint16_t asid, uint32_t contextidr, uint32_t context_bank);
  // The vendor driver's 3-dword form: TTBR0 low, high (ASID in bits 63:48), context ID.
  void smmu_table_update_3(uint64_t ttbr0_with_asid, uint32_t context_id);
  // CP_CONTEXT_SWITCH_YIELD (A5xx+): optional address written with `value` on preemption, `write` enable... in the document's order: address low,
  // high, value-or-disable, interrupt flag.
  void context_switch_yield(uint64_t address, uint32_t third, uint32_t interrupt);
  // CP_INVALIDATE_STATE: mask of state base pointers (0x7fff: all).
  void invalidate_state(uint32_t mask);

  // --- Packets known from the vendor driver and from Mesa (10.11) ---
  // CP_REG_TO_SCRATCH / CP_SCRATCH_TO_REG (A3xx/A4xx, [KGSL-8994] form): count in bits 31:24, CP scratch-RAM index in 23:16, register in the
  // low bits. The A5xx-and-later layout of the Packets companion has a 3-bit CNT whose meaning (count or count - 1) no source states: refused
  // there with NotInGeneration (status file, open gaps).
  void reg_to_scratch(uint32_t reg, uint32_t scratch_index, uint32_t count);
  void scratch_to_reg(uint32_t reg, uint32_t scratch_index, uint32_t count);
  // CP_TEST_TWO_MEMS (A2xx-A4xx): address A, address B, value. Like CP_WAIT_REG_MEM it turns protected mode back on when it completes.
  void test_two_mems(uint32_t address_a, uint32_t address_b, uint32_t value);
  // CP_CONTEXT_UPDATE (A2xx/A3xx): one dword, 0.
  void context_update();
  // CP_CCHE_INVALIDATE (A7xx+): no payload; executed like a register write, so precede it with CP_WAIT_FOR_IDLE.
  void cche_invalidate();
  // CP_BARRIER (A8xx): one dword, 1 (the only value any driver uses).
  void barrier();
  // CP_SCOPE_CNTL (A7xx+): DISABLE_PREEMPTION (bit 0) with SCOPE (bits 31:28) INTERRUPTS (0), the only scope known.
  void scope_cntl(bool disable_preemption);

 private:
  void fail(WriterError error) {
    if (error_ == WriterError::None) error_ = error;
  }
  bool push(uint32_t value) {
    if (!out_.push_back(value)) [[unlikely]] {
      fail(WriterError::OutOfMemory);
      return false;
    }
    return true;
  }
  // Rolls the list back to `mark` and records the error: a packet is appended whole or not at all.
  void undo(uint64_t mark, WriterError error);
  bool require(bool condition, WriterError error) {
    if (!condition) [[unlikely]] fail(error);
    return condition;
  }
  bool at_least(Generation first) { return require(generation_ >= first, WriterError::NotInGeneration); }
  bool at_most(Generation last) { return require(generation_ <= last, WriterError::NotInGeneration); }
  // The address dwords of the generation's form: one 32-bit dword (A2xx-A4xx, false when it does not fit) or low, high.
  bool fits_address(uint64_t address) { return require(uses_pkt4_pkt7(generation_) || address <= 0xFFFFFFFFull, WriterError::BadArgument); }
  void address_dwords(uint64_t address);

  Generation generation_;
  List<uint32_t>& out_;
  uint64_t start_;
  WriterError error_ = WriterError::None;
};

}  // namespace hardware::adreno_cs
