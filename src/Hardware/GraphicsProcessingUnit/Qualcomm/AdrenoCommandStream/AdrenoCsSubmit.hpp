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

// Command submission (docs/Hardware/Qualcomm/AdrenoCommandStream.md 9.3, 10.5, 10.7, 10.9, 10.10, 7 steps 6 and 10).
//
//   emit_pagetable_switch()        the per-process TTBR0 switch from the ring: A6xx and A7xx/A8xx (Linux, 9.3), the vendor driver's 3-dword form and
//                                  the A5xx / A6xx-without-APRIV variant (9.3.1), and the A3xx/A4xx register sequence through the SMMU window (9.3.2)
//   emit_submit()                  the kernel's ring sequence of one submit for each generation family (10.5), with the skipping rules and the
//                                  CP_WHERE_AM_I cadence
//   build_kernel_postamble()       the 11-dword A7xx/A8xx kernel postamble
//   preemption records             the A5xx and A6xx+ record headers, the SMMU-info block, sizes (10.10), and the preemption-start stream (7 step 10)
//   AdrenoCsRingSchedule           sequence numbers, the in-flight limit (8 per ring), the last context per ring and retiring on the fence interrupt,
//                                  priorities to rings, and the choice of the ring to run (preemption)
//   conditional execution          CP_COND_EXEC, CP_COND_REG_EXEC, CP_COND_WRITE(5), CP_WAIT_MEM_GTE, CP_REG_TEST (10.7), CP_SET_PSEUDO_REG and
//                                  CP_SET_AMBLE (10.5, 11.5)
//
// The emitters only append to a StreamWriter; ring space, the WPTR doorbell and the idle wait are AdrenoCsRing / AdrenoCsCp's. Register offsets that
// belong to the per-generation documents (RBBM_PERFCTR_CP(0), the performance-counter SRAM registers, CP_CONTEXT_SWITCH_SAVE_ADDR on A5xx) are
// passed in by the family unit.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_cs {

// --- 10.7 conditional execution and waits ---
// CP_COND_EXEC (A5xx+ layout of the Packets companion): run the next `dwords` dwords if the boolean at `bool_address` is non-zero and the timestamp at
// `timestamp_address` satisfies `active_timestamp`. A3xx/A4xx (10.11): flag address, the second address, reference, dword count.
void cond_exec(StreamWriter& out, uint64_t bool_address, uint64_t timestamp_address, uint32_t active_timestamp, uint32_t dwords);
void cond_exec_a3xx(StreamWriter& out, uint32_t flag_address, uint32_t second_address, uint32_t reference, uint32_t dwords);
// CP_COND_REG_EXEC modes (dword 0 bits 31:28, compare_mode).
void cond_reg_exec_predicate(StreamWriter& out, uint32_t pred_bit, uint32_t dwords);                     // PRED_TEST (A5xx+)
void cond_reg_exec_compare(StreamWriter& out, uint32_t reg0, uint32_t reg1, uint32_t dwords);           // REG_COMPARE: run when reg0 == reg1
void cond_reg_exec_render_mode(StreamWriter& out, bool binning, bool gmem, bool sysmem, uint32_t dwords);   // RENDER_MODE (A6xx+)
void cond_reg_exec_thread(StreamWriter& out, uint32_t threads, uint32_t dwords);                         // THREAD_MODE (A7xx+), kThreadBr/Bv/Both
// CP_REG_TEST (A5xx+): sets the predicate from bit `bit` of `reg`.
void reg_test(StreamWriter& out, uint32_t reg, uint32_t bit);
// CP_COND_WRITE (A2xx-A4xx, 10.11) and CP_COND_WRITE5 (A5xx+): if (poll & mask) <compare> reference, write `value` to `write_address`.
void cond_write(StreamWriter& out, Compare compare, bool poll_memory, uint64_t poll_address_or_reg, uint32_t reference, uint32_t mask,
                uint64_t write_address, uint32_t value);
// CP_WAIT_MEM_GTE (A6xx): wait until the 32-bit memory value >= reference.
void wait_mem_gte(StreamWriter& out, uint64_t address, uint32_t reference);
// CP_SET_PSEUDO_REG (A6xx+): (id, value) pairs.
struct PseudoReg {
  uint32_t id;
  uint64_t value;
};
void set_pseudo_regs(StreamWriter& out, ArrayView<const PseudoReg> regs);
// CP_SET_AMBLE (A6xx+, 11.5): address, size in dwords (20 bits), type 0-3 (amble_type).
void set_amble(StreamWriter& out, uint64_t address, uint32_t dwords, uint32_t type);

// --- 9.3 page-table switch ---
enum class TableUpdateForm : uint8_t {
  Linux4,   // TTBR0 low, (TTBR0 47:32 | ASID << 16), CONTEXTIDR 0, bank 0
  Kgsl3,    // TTBR0 low, high (ASID in 63:48), context ID
};
struct PageTableSwitch {
  Generation generation = Generation::A6xx;
  bool has_apriv = false;
  uint64_t ttbr0 = 0;              // the process's level-0 table (physical)
  uint16_t asid = 0;               // 0 in Linux
  uint32_t context_seqno = 0;      // written to memptrs.context_idr (and CONTEXTIDR with the 3-dword form)
  uint32_t submit_seqno = 0;       // A7xx+: waits for submit_seqno - 1
  const Memptrs* memptrs = nullptr;
  bool sysprof = false;            // MSM_PARAM_SYSPROF: keep the performance counters, skip the SRAM re-initialisation
  TableUpdateForm form = TableUpdateForm::Linux4;
  // Per-generation documents (dword offsets).
  uint32_t perfctr_sram_init_cmd = kNoRegister, perfctr_sram_init_status = kNoRegister, slice_perfctr_sram_init_cmd = kNoRegister;
};
// The A6xx-and-later sequence of 9.3 (with Linux4 or Kgsl3), or on A5xx and A6xx without APRIV the [KGSL] variant of 9.3.1 (form Kgsl3 only).
void emit_pagetable_switch(StreamWriter& out, const PageTableSwitch& p);

// 9.3.2: A3xx/A4xx, SMMU-500 ("IOMMU v2") systems.
struct LegacySmmuSwitch {
  Generation generation = Generation::A3xx;
  uint32_t window_base_bytes = 0xa000;   // the SMMU window in the GPU register space (0x48000 on A405)
  uint32_t context_bank = 0;             // the user context's bank: at window + bank * 0x1000
  uint64_t nop_ib_address = 0;           // a 2-dword NOP buffer (forces the prefetcher to drain)
  uint64_t default_ttbr0 = 0;            // the default table's TTBR0: its bits outside 39:5 are kept
  uint64_t table = 0;                    // the new table's physical address
  bool write_high = false;               // the address may exceed 32 bits: write TTBR0 high too
};
inline constexpr uint32_t kVbifHaltCtrl0 = 0x3800, kVbifHaltCtrl1 = 0x3801;
inline constexpr uint64_t kLegacyTtbr0TableMask = 0x0000'00FF'FFFF'FFE0ull;   // bits 39:5
void emit_legacy_smmu_switch(StreamWriter& out, const LegacySmmuSwitch& p);

// --- 10.5 kernel ring sequence ---
enum class CmdType : uint8_t { Buffer = 1, IbTarget = 2, ContextRestore = 3 };
struct SubmitCmd {
  uint64_t address = 0;
  uint32_t dwords = 0;
  CmdType type = CmdType::Buffer;
};
struct SubmitParams {
  Generation generation = Generation::A6xx;
  bool has_apriv = false;
  bool firmware_where_am_i = false;   // A5xx/A6xx firmware with CP_WHERE_AM_I
  uint32_t ring_count = 1;
  const Memptrs* memptrs = nullptr;   // this ring's
  uint64_t rptr_shadow = 0;           // the RPTR shadow CP_WHERE_AM_I writes (0: none)
  uint32_t seqno = 0;
  bool same_context = false;          // the submitting context ran last on this ring: no table switch, context-restore buffers skipped
  const PageTableSwitch* pagetable = nullptr;   // A6xx+: the switch to emit when !same_context (null: none, e.g. a GPU without per-process tables)
  ArrayView<const SubmitCmd> cmds;
  // A5xx
  uint32_t context_switch_save_addr = kNoRegister;   // CP_CONTEXT_SWITCH_SAVE_ADDR (0x83e)
  uint64_t preempt_record = 0;
  // A6xx+ statistics (per-generation document)
  uint32_t perfctr_cp0 = kNoRegister;     // RBBM_PERFCTR_CP(0)
  // A7xx+
  uint64_t kernel_postamble = 0;          // the 11-dword buffer (build_kernel_postamble)
  bool allow_preempt = false;             // the queue was created with MSM_SUBMITQUEUE_ALLOW_PREEMPT
};
struct SubmitEmitted {
  bool where_am_i_on_flush = false;   // the flush appends CP_WHERE_AM_I to the RPTR shadow first (A5xx/A6xx without APRIV; never right after a yield)
  bool check_preemption = false;      // after the flush, see whether a higher-priority ring should preempt this one
};
inline constexpr uint32_t kWhereAmIEvery = 32;   // IBs between two CP_WHERE_AM_I inside a submit
// Appends the whole sequence of one submit (without the final WPTR flush). Errors are in the writer.
SubmitEmitted emit_submit(StreamWriter& out, const SubmitParams& p);
// Whether a command buffer is called: IB targets never, context-restore buffers only when another context ran last.
constexpr bool cmd_is_called(CmdType type, bool same_context) { return type == CmdType::Buffer || (type == CmdType::ContextRestore && !same_context); }

inline constexpr uint32_t kKernelPostambleDwords = 11;
// The kernel postamble (10.5 A7xx step 3): CP_REG_RMW of RBBM_PERFCTR_SRAM_INIT_CMD (AND 0, OR 1), then CP_WAIT_REG_MEM for bit 0 of
// RBBM_PERFCTR_SRAM_INIT_STATUS. With system profiling, its first header becomes a CP_NOP over all 11 dwords. False: an offset out of range.
[[nodiscard]] bool build_kernel_postamble(uint32_t sram_init_cmd, uint32_t sram_init_status, bool sysprof, uint32_t (&out)[kKernelPostambleDwords]);

// --- 10.10 preemption ---
inline constexpr uint32_t kA5xxPreemptMagic = 0x27C4BAFC, kA6xxPreemptMagic = 0xAE399D6E, kSmmuInfoMagic = 0x241350d5;
inline constexpr uint32_t kSmmuInfoBytes = 4096;
inline constexpr uint32_t kSmmuInfoInitialAsid = 0xdecafbad;
inline constexpr uint32_t kA5xxRecordHeaderBytes = 48, kA6xxRecordHeaderBytes = 64, kSmmuInfoHeaderBytes = 28;
struct PreemptRecordInit {
  uint32_t cntl = 0;               // CP_RB_CNTL of the ring
  uint64_t rptr_shadow = 0;        // RPTR shadow address
  uint64_t ring_base = 0;
  uint64_t counter = 0;            // the counter area after the record
  uint64_t bv_rptr_shadow = 0;     // A7xx+: memptrs.bv_rptr
};
// The bytes of one ring's record plus its 64-byte counter area: A5xx 64 KiB, A6xx+ the chip's size (preemption_record_kib()) or the size from the
// A8xx SQE image's table when it gives one (`record_bytes_override` non-zero).
uint64_t preempt_buffer_bytes(Generation generation, uint32_t chip_id, uint64_t record_bytes_override = 0);
// Writes the record header (magic, zeros, cntl, the addresses) at the start of `record`, the rest zero. False: not A5xx+, or the view too small.
[[nodiscard]] bool write_preempt_record(Generation generation, ByteView record, const PreemptRecordInit& init);
// The SMMU-info block (A7xx/A8xx): magic, pad, TTBR0, ASID, context ID, context bank. Initially the global table with ASID 0xdecafbad.
[[nodiscard]] bool write_smmu_info(ByteView block, uint64_t ttbr0, uint32_t asid, uint32_t context_id, uint32_t context_bank = 0);

// 7 step 10: CP_SET_PROTECTED_MODE 0, the CP_SET_PSEUDO_REG / CP_SET_AMBLE block of 10.5, then CP_CONTEXT_SWITCH_YIELD. The caller flushes and waits for
// idle (bring-up does). A6xx and later with more than one ring.
struct PreemptStart {
  Generation generation = Generation::A7xx;
  uint64_t preempt_record = 0;
  uint64_t kernel_postamble = 0;   // A7xx+ (0 on A6xx: no amble)
};
void emit_preemption_start(StreamWriter& out, const PreemptStart& p);
// The CP_SET_PSEUDO_REG + CP_SET_AMBLE block itself (A7xx step 3).
void emit_preemption_setup(StreamWriter& out, uint64_t preempt_record, uint64_t kernel_postamble);

// --- 10.5 / 17.4 rings, priorities, in-flight submits ---
inline constexpr uint32_t kMaxRings = 4;
inline constexpr uint32_t kMaxInflightPerRing = 8;
inline constexpr uint32_t kPrioritiesPerRing = 3;
// MSM_SUBMITQUEUE priority p: ring p / 3, scheduler priority p mod 3. False when p >= rings * 3.
[[nodiscard]] constexpr bool priority_to_ring(uint32_t priority, uint32_t rings, uint32_t* ring, uint32_t* sched_priority) {
  if (rings == 0 || priority >= rings * kPrioritiesPerRing) return false;
  *ring = priority / kPrioritiesPerRing;
  *sched_priority = priority % kPrioritiesPerRing;
  return true;
}
// The default queue's priority: ceil((R * 3 - 1) / 2).
constexpr uint32_t default_priority(uint32_t rings) { return rings * kPrioritiesPerRing / 2; }   // = ceil((3R - 1) / 2)

// What runs on the rings: sequence numbers, the submits in flight on each ring (at most 8), the last context per ring, retiring. Locks itself: submit
// from threads, retire from the fence interrupt's deferred work.
class AdrenoCsRingSchedule {
 public:
  explicit AdrenoCsRingSchedule(uint32_t rings) : rings_(rings == 0 ? 1 : rings > kMaxRings ? kMaxRings : rings) {}
  uint32_t rings() const { return rings_; }

  enum class Admit : uint8_t { Ok, Full, BadRing };
  // Reserves the next sequence number on `ring` for a submit identified by `cookie` (the caller's). Full: 8 already in flight.
  [[nodiscard]] Admit admit(uint32_t ring, uint64_t cookie, uint32_t* seqno);
  // Whether `context_seqno` ran last on `ring` (false after a reset: the last context is 0, so the first submit always switches), and records it.
  bool switch_context(uint32_t ring, uint32_t context_seqno);
  // The fence interrupt: every submit up to `completed` (the value the CP wrote to memptrs.fence) is done. Calls `done(cookie, seqno)` for each,
  // oldest first, outside the lock. Returns how many retired.
  template <typename Done>
  uint32_t retire(uint32_t ring, uint32_t completed, Done&& done) {
    uint64_t cookies[kMaxInflightPerRing];
    uint32_t seqnos[kMaxInflightPerRing];
    uint32_t count = 0;
    {
      kernel::ScopedMutex guard(mutex_);
      if (ring >= rings_) [[unlikely]] return 0;
      RingState& r = state_[ring];
      while (r.count > 0 && fence_passed(completed, r.seqno[r.head])) {
        cookies[count] = r.cookie[r.head];
        seqnos[count] = r.seqno[r.head];
        ++count;
        r.head = (r.head + 1) % kMaxInflightPerRing;
        --r.count;
      }
      r.completed = completed;
    }
    for (uint32_t i = 0; i < count; ++i) done(cookies[i], seqnos[i]);
    return count;
  }
  // Calls `each(cookie, seqno)` for every submit in flight on `ring`, oldest first, outside the lock (recovery resubmits them, 15.3 step 7).
  template <typename Each>
  uint32_t for_each_inflight(uint32_t ring, Each&& each) const {
    uint64_t cookies[kMaxInflightPerRing];
    uint32_t seqnos[kMaxInflightPerRing];
    uint32_t count = 0;
    {
      kernel::ScopedMutex guard(mutex_);
      if (ring >= rings_) [[unlikely]] return 0;
      const RingState& r = state_[ring];
      for (uint32_t i = 0; i < r.count; ++i) {
        const uint32_t at = (r.head + i) % kMaxInflightPerRing;
        cookies[count] = r.cookie[at];
        seqnos[count] = r.seqno[at];
        ++count;
      }
    }
    for (uint32_t i = 0; i < count; ++i) each(cookies[i], seqnos[i]);
    return count;
  }
  uint32_t inflight(uint32_t ring) const;
  // The oldest submit not yet retired on `ring` (the one a hang is blamed on: fence + 1). False when none.
  [[nodiscard]] bool oldest(uint32_t ring, uint64_t* cookie, uint32_t* seqno) const;
  uint32_t last_issued(uint32_t ring) const;
  uint32_t last_completed(uint32_t ring) const;
  // After a GPU reset: no context ran last on any ring. In-flight submits stay (they are resubmitted).
  void forget_contexts();
  // The ring that should run: the highest-priority (lowest-numbered) ring with submits in flight, or `current` when none has.
  uint32_t ring_to_run(uint32_t current) const;

 private:
  struct RingState {
    uint64_t cookie[kMaxInflightPerRing] = {};
    uint32_t seqno[kMaxInflightPerRing] = {};
    uint32_t head = 0, count = 0;
    uint32_t issued = 0, completed = 0;
    uint32_t last_context = 0;
  };
  mutable kernel::Mutex mutex_;
  uint32_t rings_;
  RingState state_[kMaxRings];
};

}  // namespace hardware::adreno_cs
