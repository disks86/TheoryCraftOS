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

// The kernel's part of a job on a Mali CSF queue (docs/Hardware/Arm/MaliValhallCsf.md sections 10.8, 10.9): the CS instruction sequence that
// flushes, calls the user stream and signals the queue's sync object, the submit checks, the copy into the ring buffer with wrap-around and
// room accounting, and the sync object layouts.
//
// The instruction words come from the generated encoding tables (MaliCsfCommands.hpp), resolved once per architecture (RingEncoding), so a
// field that moves between versions is placed correctly; the tests compare the result with the document's literal words.
//
//   RingEncoding encoding;
//   if (!encoding.resolve(id.arch_major)) ...                    // Unsupported: an architecture without the instructions
//   JobSequence seq;
//   if (build_job_sequence(encoding, job, &seq) != Status::Ok) ...
//   uint64_t insert = ...;
//   if (write_ring(ring, insert, extract, seq.words(), &insert) != Status::Ok) ...   // Busy: no room yet
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_csf {

// The fields the kernel sequence uses, placed for one architecture.
struct RingEncoding {
  uint32_t arch = 0;
  uint32_t scoreboards = 0;            // 8 on v10, 16 on v11+ (10.9)
  uint8_t op_nop = 0, op_move48 = 0, op_move32 = 0, op_wait = 0, op_call = 0, op_flush = 0, op_store_state = 0, op_error_barrier = 0, op_sync_add64 = 0;
  cs::Placement move48_dst, move48_imm, move32_dst, move32_imm;
  cs::Placement wait_mask;
  cs::Placement call_address, call_length;
  cs::Placement flush_l2, flush_lsc, flush_other, flush_wait, flush_id, flush_signal;
  cs::Placement store_offset, store_wait, store_state, store_address, store_signal;
  cs::Placement sync_propagate, sync_scope, sync_wait, sync_data, sync_address, sync_signal;
  cs::Placement opcode;

  // False when `arch_major` lacks one of the instructions or fields (v15 is listed by the tables but has no driver, 8.2).
  [[nodiscard]] bool resolve(uint32_t arch_major);
  bool ready() const { return arch != 0; }

  uint64_t op(uint8_t value) const { return opcode.place(value); }
  uint64_t nop() const { return op(op_nop); }
  uint64_t move48(uint32_t reg, uint64_t value) const { return op(op_move48) | move48_dst.place(reg) | move48_imm.place(value); }
  uint64_t move32(uint32_t reg, uint32_t value) const { return op(op_move32) | move32_dst.place(reg) | move32_imm.place(value); }
  uint64_t wait(uint32_t mask) const { return op(op_wait) | wait_mask.place(mask); }
  uint64_t call(uint32_t address_reg, uint32_t length_reg) const { return op(op_call) | call_address.place(address_reg) | call_length.place(length_reg); }
  uint64_t flush_cache2(uint32_t l2, uint32_t lsc, uint32_t other, uint32_t flush_id_reg, uint32_t wait, uint32_t signal) const {
    return op(op_flush) | flush_l2.place(l2) | flush_lsc.place(lsc) | flush_other.place(other) | flush_id.place(flush_id_reg) | flush_wait.place(wait) |
           flush_signal.place(signal);
  }
  uint64_t store_state_word(uint32_t address_reg, uint32_t state, uint32_t offset = 0) const {
    return op(op_store_state) | store_address.place(address_reg) | store_state.place(state) | store_offset.place(offset);
  }
  uint64_t sync_add64(uint32_t scope, bool propagate, uint32_t data_reg, uint32_t address_reg, uint32_t wait, uint32_t signal) const {
    return op(op_sync_add64) | sync_scope.place(scope) | sync_propagate.place(propagate ? 1 : 0) | sync_data.place(data_reg) | sync_address.place(address_reg) |
           sync_wait.place(wait) | sync_signal.place(signal);
  }
  uint64_t error_barrier() const { return op(op_error_barrier); }
};

// STORE_STATE states and FLUSH_CACHE2 modes (10.9).
inline constexpr uint32_t kStateTimestamp = 0, kStateCycleCount = 1;
inline constexpr uint32_t kCsFlushNone = 0, kCsFlushClean = 1, kCsFlushCleanInvalidate = 3, kCsFlushInvalidateOther = 2;
inline constexpr uint32_t kSyncScopeSystem = 0, kSyncScopeCsg = 2;
inline constexpr uint32_t kUnpreservedRegisters = 4;

// Profiling of one job (10.8): what to store and the 32-byte slot (cycles before at 0, after at 8, timestamps before at 16, after at 24).
inline constexpr uint32_t kProfileCycles = 1u << 0, kProfileTimestamp = 1u << 1;

struct JobDescription {
  uint32_t cs_reg_count = 0;     // the CS's register count (CS_FEATURES); X = cs_reg_count - 4
  uint32_t latest_flush = 0;     // the flush ID sampled at submit (bits [30:24] zero)
  uint64_t stream_addr = 0;      // the user stream: 64-byte aligned, below 2^48
  uint32_t stream_size = 0;      // bytes, a multiple of 8
  uint64_t sync_address = 0;     // the queue's sync object (GPU VA)
  uint32_t profile = 0;          // kProfile* bits; 0: no profiling
  uint64_t profile_slot = 0;     // the slot's GPU VA when profiling (8-byte aligned)
};

class JobSequence {
 public:
  static constexpr uint32_t kMaxWords = 24;   // the longest sequence (19) padded to 8 (10.8)
  ArrayView<const uint64_t> words() const { return ArrayView<const uint64_t>(words_, count_); }
  uint32_t count() const { return count_; }
  uint32_t bytes() const { return count_ * 8; }

 private:
  friend Status build_job_sequence(const RingEncoding&, const JobDescription&, JobSequence*);
  uint64_t words_[kMaxWords] = {};
  uint32_t count_ = 0;
};

// 10.8 submit step 1. Ok also for the empty submit (size and address 0), which writes nothing to the ring.
[[nodiscard]] Status check_submit(const JobDescription& job);
// The sequence of 10.8 for `job`, padded with NOPs to a multiple of 8 instructions. InvalidArgument: a check of check_submit() failed, a register
// count the encoding cannot address (fewer than 8, odd, more than 256), or a profiling slot that does not fit MOVE48.
[[nodiscard]] Status build_job_sequence(const RingEncoding& encoding, const JobDescription& job, JobSequence* out);

// 10.8 submit step 2: copies `words` into `ring` (a power-of-two size, at least 64 bytes) at `insert & (size - 1)`, wrapping at the end. The ring
// must have room: insert - extract <= size - bytes. Busy when it does not (retry after the extract pointer moves); InvalidArgument for a bad ring
// or an extract ahead of insert. `*new_insert` = insert + bytes.
[[nodiscard]] Status write_ring(ByteView ring, uint64_t insert, uint64_t extract, ArrayView<const uint64_t> words, uint64_t* new_insert);

// The sync objects (10.8): 64-bit (seqno u64 at 0, status u32 at 8, 16 bytes) and 32-bit (seqno u32 at 0, status u32 at 4, 8 bytes).
struct SyncObject {
  uint64_t seqno = 0;
  uint32_t status = 0;
};
inline constexpr uint32_t kSyncObject64Bytes = 16, kSyncObject32Bytes = 8;
[[nodiscard]] bool read_sync_object(ConstByteView memory, bool wide, SyncObject* out);
// 10.5 terminate: the queue's sync object gets `status` = 0xFFFFFFFF and `seqno` = the last sequence number issued, so every waiter is released.
// False when `memory` is too short. The caller cleans the bytes to memory (dma_clean) when the GPU does not snoop the CPU's caches.
inline constexpr uint32_t kSyncStatusFailed = 0xFFFFFFFFu;
[[nodiscard]] bool fail_sync_object(ByteView memory, bool wide, uint64_t last_seqno);
// True when the job with `seqno` has finished (sequence numbers increase by 1 per non-empty job; the comparison survives wrap-around).
constexpr bool sync_reached(uint64_t current, uint64_t seqno) { return static_cast<int64_t>(current - seqno) >= 0; }

}  // namespace hardware::mali_csf
