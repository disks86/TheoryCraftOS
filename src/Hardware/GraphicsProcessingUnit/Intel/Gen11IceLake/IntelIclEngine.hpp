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

// Engines and submission of Gen11 (docs/Hardware/Intel/Gen11IceLake.md 7.4 and 10), on intel_mem's execlist and logical-context code:
//
//  - the software context IDs of 10.3 (11 bits, never 0, unique among the contexts of one engine) and the descriptor;
//  - IntelIclContext: one logical ring context image with the Gen11 initial values of 10.2 (restore inhibited for a first run, or made
//    from the engine class's default image), the tail rules of 10.4 (never the same tail again, a tail moved back only with force
//    restore), the sequence-number slot in its per-process status page, and the repair of 10.8 after a reset;
//  - render_context_fits(): the render image size of 7.3 checked against what CXT_SIZE (0x21A8) says the hardware saves;
//  - IntelIclEngine: the enable sequence of 7.4 (MOCS, then intel_mem's execlist start, the CSB pointer reset of 10.5 with its second
//    write after a read, the engine workarounds and the whitelist), ELSQ submission (10.4) behind a store fence, CSB processing (10.5),
//    preemption with its acknowledge timeout (10.8);
//  - the request of 10.6 (the first request's context workaround block, the invalidate, the batch with arbitration, the flush, the final
//    breadcrumb with the preemption busy-wait), and the default-image request of 10.2 / 16.3.
//
// Threading: IntelIclEngine's calls take its mutex (submission and CSB processing may come from different threads); contexts are
// serialized by their owner (the scheduler holds a context while it submits it). Nothing here runs in interrupt context.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_icl {

// ---------------------------------------------------------------- 10.3 software context IDs and descriptors

class IclContextIds {
 public:
  static constexpr uint32_t kLast = 0x7FF;   // 11 bits; 0 is the idle element and never handed out

  // The lowest free ID. False when all 2047 are in use (an ordinary outcome: the caller waits for a context to go).
  [[nodiscard]] bool allocate(uint32_t* id);
  // Gives an ID back; false for 0, an ID above kLast or one that is not in use.
  [[nodiscard]] bool release(uint32_t id);
  bool in_use(uint32_t id) const;
  uint32_t count() const;

 private:
  static constexpr uint32_t kWords = (kLast + 1) / 64;
  mutable kernel::Mutex mutex_;
  uint64_t used_[kWords] = {1};   // bit 0: ID 0, reserved
  uint32_t count_ = 0;
};

// The 64-bit descriptor of 10.3: valid, 4-level addressing (mode 3), privilege, the context's GGTT address, the software ID, the engine
// instance and class; `force_restore` sets bit 2. BadArgument for an unaligned or 4 GiB+ address or an ID of 0 or above 0x7FF.
[[nodiscard]] intel_mem::MemStatus context_descriptor(const IclDevice& device, IclEngine engine, uint64_t context_ggtt, uint32_t software_id,
                                                      bool force_restore, uint64_t* descriptor);

// ---------------------------------------------------------------- 10.2 context images

inline constexpr uint32_t kCxtSize = 0x21A8;               // render: bits 27:16 engine context size in 64-byte lines
inline constexpr RegisterField kCxtSizeRender{16, 12};
inline constexpr RegisterField kCxtSizeSolOffset{8, 8};
inline constexpr uint32_t kCxtSizeReset = 0x15E;           // 350 lines, 22 400 bytes
inline constexpr uint32_t kCacheLine = 64;
// The PPHWSP dwords the unit uses: the request's sequence number (the i915 convention, dword 0x40) and the post-sync scratch (0x34).
inline constexpr uint32_t kPphwspSequenceDword = 0x40;
inline constexpr uint32_t kPphwspScratchDword = 0x34;
// The engine status page dword of the preemption busy-wait (10.6) is intel_mem's (0x32).
inline constexpr uint32_t kPreemptDword = intel_mem::IntelMemExeclistEngine::kPreemptDword;

// 7.3 / 10.2: CXT_SIZE read and checked: the render image (status page, register-state page, then the engine state) must hold the
// engine state the hardware saves. `*lines` gets the field. Dead for all-ones, Invalid when 14 pages are too small, NoWake.
[[nodiscard]] intel_mem::MemStatus render_context_fits(intel_mem::IntelMemUncore& uncore, uint32_t* lines);

struct IclContextSetup {
  IclEngine engine = IclEngine::Rcs0;
  ArrayView<uint32_t> image;         // the whole context object as the CPU sees it (image_bytes() of the engine)
  uint64_t image_ggtt = 0;           // its GGTT address (page aligned, below 4 GiB)
  uint64_t ring_ggtt = 0;            // the context's ring
  uint32_t ring_size = 0;            // 4 KiB to 2 MiB, a power of two (10.1)
  uint64_t pml4 = 0;                 // PDP0: the DMA address of the PML4 page
  uint32_t power_clock_state = 0;    // render: R_PWR_CLK_STATE (rpcs_value(); 0 = all on)
  uint32_t software_id = 0;          // from the engine's IclContextIds
};

class IntelIclContext {
 public:
  explicit IntelIclContext(const IclDevice& device) : device_(device), logical_(device.mem) {}
  IntelIclContext(const IntelIclContext&) = delete;
  IntelIclContext& operator=(const IntelIclContext&) = delete;

  // The size of an engine's context object (render 14 pages, the others 2).
  static uint32_t image_bytes(IclEngine engine) { return context_pages(engine) * 4096u; }

  // A fresh image (10.2 table and initial values): CONTEXT_CONTROL 0x00090009 (restore inhibited for the first run), the ring, RING_CTL
  // (size - 4096) | 1, PDP0 = the PML4, R_PWR_CLK_STATE (render), MI_MODE 0x01000000 (other engines), the rest 0. BadArgument for an
  // engine that is not in the topology handed to the engine, a ring size that is not a power of two, a PML4 past 2^39, an ID of 0.
  [[nodiscard]] intel_mem::MemStatus create(const IclContextSetup& setup);
  // A context from the engine class's default image (10.2 "a robust way"): restore inhibit clear.
  [[nodiscard]] intel_mem::MemStatus create_from_golden(const IclContextSetup& setup, ConstByteView golden);

  // 10.4 step 1 and its rules: the new tail into the image, the descriptor (force restore when the tail moved back or after a repair).
  // BadArgument for a tail outside the ring, not 8-byte aligned, or equal to the tail of the last submission (the hardware would run
  // garbage or hang): there is nothing new to submit. NotReady before create().
  [[nodiscard]] intel_mem::MemStatus prepare_submission(uint32_t tail, uint64_t* descriptor);
  // The submission prepared last did not reach the hardware: a retry with the same tail is allowed (and forces a restore).
  void submission_failed() { tail_valid_ = false; }

  // 10.8 after an engine reset: HEAD (= TAIL) at `head`, the start of the next request; with a default image the register state is
  // rewritten from it first (the sequence number in the status page is kept). The next submission forces a restore.
  [[nodiscard]] intel_mem::MemStatus repair(uint32_t head, ConstByteView golden);

  // The scheduler's account of the ring: where the next request starts (the tail of the last one queued) and that request's sequence
  // number. Both start at 0 when the image is created.
  uint32_t ring_end() const { return ring_end_; }
  uint32_t last_sequence() const { return last_sequence_; }
  void queued(uint32_t tail, uint32_t sequence) {
    ring_end_ = tail;
    last_sequence_ = sequence;
  }

  // 10.6 step 1: the context workaround block goes into the first request of a (render) context.
  bool first_request() const { return first_request_; }
  void first_request_emitted() { first_request_ = false; }

  // The sequence-number slot (PPHWSP dword 0x40) and what the GPU last wrote there.
  uint64_t sequence_ggtt() const { return setup_.image_ggtt + kPphwspSequenceDword * 4u; }
  uint32_t completed_sequence() const;
  uint32_t software_id() const { return setup_.software_id; }
  IclEngine engine() const { return setup_.engine; }
  uint64_t image_ggtt() const { return setup_.image_ggtt; }
  uint32_t ring_size() const { return setup_.ring_size; }
  bool created() const { return created_; }
  // CONTEXT_CONTROL as written into the image (register state dword 0x03).
  uint32_t context_control() const;
  intel_mem::IntelMemLogicalContext& logical() { return logical_; }
  const intel_mem::IntelMemLogicalContext& logical() const { return logical_; }

  // The fences of this context's requests (IntelIclScheduler::queue hands them out). A context's requests run in ring order, so its
  // fences finish in order; requests of different contexts may finish in any order once the scheduler timeslices (10.8).
  driver::FenceTimeline& timeline() { return timeline_; }
  const driver::FenceTimeline& timeline() const { return timeline_; }
  // The scheduling priority (10.8): a waiting context of a higher priority preempts the running one at once; contexts of the running
  // one's priority share the engine by timeslice. Higher values run first; 0 is the default. Set it while the context has nothing queued.
  int32_t priority() const { return priority_; }
  void set_priority(int32_t priority) { priority_ = priority; }
  // The scheduler's mark of when the context last reached element 0 (smaller: longer ago); waiting contexts of one priority run in
  // that order, so that a timesliced context goes behind the others.
  uint64_t run_stamp() const { return run_stamp_; }
  void set_run_stamp(uint64_t stamp) { run_stamp_ = stamp; }

 private:
  [[nodiscard]] intel_mem::MemStatus check(const IclContextSetup& setup) const;
  intel_mem::ContextSetup mem_setup(const IclContextSetup& setup) const;

  IclDevice device_;
  intel_mem::IntelMemLogicalContext logical_;
  IclContextSetup setup_;
  bool created_ = false;
  bool first_request_ = true;
  bool tail_valid_ = false;      // `last_tail_` was submitted
  uint32_t last_tail_ = 0;
  uint32_t ring_end_ = 0;
  uint32_t last_sequence_ = 0;
  int32_t priority_ = 0;
  uint64_t run_stamp_ = 0;
  driver::FenceTimeline timeline_;
};

// ---------------------------------------------------------------- 10.6 requests

struct IclRequest {
  IclEngine engine = IclEngine::Rcs0;
  uint64_t batch = 0;                // the batch's address (PPGTT for a user batch)
  intel_mem::BatchMode mode = intel_mem::BatchMode::User;
  bool has_batch = true;             // false: no batch (the default-image request)
  bool context_workarounds = false;  // render: the 16.3 block first (the context's first request)
  bool invalidate = true;            // render: the 10.6 "invalidate" before the batch; other engines: MI_FLUSH_DW with TLB invalidate
  bool flush = true;                 // render: the 10.6 "flush" after the batch
  uint32_t sequence = 0;
  uint64_t sequence_ggtt = 0;        // IntelIclContext::sequence_ggtt() (8-byte aligned)
  uint64_t preempt_ggtt = 0;         // the engine status page's busy-wait dword (IntelIclEngine::preempt_ggtt())
};

// The dwords emit_request() writes (an even count).
uint32_t request_dwords(const IclDevice& device, const IclRequest& request);
// 10.6 in order. `workarounds` is needed for the context block (render, first request). BadArgument for unaligned addresses or a
// context block asked of another engine or without `workarounds`; NoSpace when the writer has no room for all of it (nothing written).
[[nodiscard]] intel_mem::MemStatus emit_request(const IclDevice& device, const IntelIclWorkarounds* workarounds, const IclRequest& request,
                                                intel_mem::IntelMemCommandWriter& writer);

// ---------------------------------------------------------------- 7.4, 10.4, 10.5, 10.8: one engine

struct IclEngineConfig {
  IclEngine engine = IclEngine::Rcs0;
  ArrayView<uint32_t> status_page;   // the engine's (global) hardware status page, 1024 dwords, zeroed
  uint64_t status_page_ggtt = 0;     // its GGTT address
  bool clean_status_page = true;     // false only where the page is coherent with the GPU (tests)
  uint64_t preempt_timeout_us = 100'000;   // 10.8: the driver's preemption acknowledge timeout
};

// One submission element: the context, the ring tail to run to, the scheduler's tag returned in the events.
struct IclElement {
  IntelIclContext* context = nullptr;
  uint32_t tail = 0;
  uint32_t tag = 0;
};

class IntelIclEngine {
 public:
  static constexpr uint32_t kCsbEntries = 12;
  static constexpr uint32_t kCsbPointerReset = 0xFFFF0B0B;   // write mask, read pointer 11, write pointer 11
  static constexpr uint32_t kEmrAllMasked = 0xFFFFFFFF, kEmrInstructionError = 0xFFFFFFFE;

  IntelIclEngine(intel_mem::IntelMemUncore& uncore, IntelIclWorkarounds& workarounds, const IclDevice& device, const IclTopology& topology,
                 const IclEngineConfig& config);
  IntelIclEngine(const IntelIclEngine&) = delete;
  IntelIclEngine& operator=(const IntelIclEngine&) = delete;

  // 7.4: step 1 (the MOCS table, skipped after a reset: 15.5 step 6 re-runs steps 2 to 8), steps 2 to 6 (HWSTAM, MODE, MI_MODE,
  // HWS_PGA, the error registers; `*esr` gets ESR, which should read 0), step 7 (the CSB pointers) and step 8 (engine workarounds and
  // whitelist). Unsupported for an engine the topology lacks; BadArgument for a bad status page; NoWake / Dead.
  [[nodiscard]] intel_mem::MemStatus start(bool after_reset, uint32_t* esr = nullptr);
  // Stops the engine from fetching (15.5 step 1: masked set of STOP_RING, then up to 1 ms for MI_MODE "idle"), before suspend and when the
  // GT is taken down. Timeout when it did not idle (it is stopped all the same: nothing more is submitted); NoWake / Dead.
  [[nodiscard]] intel_mem::MemStatus stop();
  static constexpr uint64_t kStopTimeoutUs = 1'000;

  // 10.5 pointer reset: CONTEXT_STATUS_PTR = 0xFFFF0B0B, the status page's copy and entries reset, the register written again after a
  // read (Ice Lake sometimes ignores the first write). Forgets every submission.
  [[nodiscard]] intel_mem::MemStatus reset_csb();

  // 10.4: one or two elements, element 0 first. Busy while the previous submission is not acknowledged (unless it is a lite restore of
  // the same first context); BadArgument for an empty or three-element list, a context of another engine, the same context twice, or a
  // tail rule broken (IntelIclContext::prepare_submission).
  [[nodiscard]] intel_mem::MemStatus submit(ArrayView<const IclElement> ports);
  // 10.8: the same as a preempting submission, with the busy-wait flag and the acknowledge timer started at `now_us`.
  [[nodiscard]] intel_mem::MemStatus preempt(ArrayView<const IclElement> ports, uint64_t now_us);
  // True when a preemption was not acknowledged within the timeout: the engine must be reset (15.5).
  bool preempt_timed_out(uint64_t now_us) const;

  // 10.5 on a context-switch interrupt (or when polling).
  [[nodiscard]] intel_mem::MemStatus process_csb(ArrayView<intel_mem::ExeclistEvent> events, uint32_t* count);

  // The engine status page's busy-wait dword (10.6) as a GGTT address.
  uint64_t preempt_ggtt() const { return config_.status_page_ggtt + kPreemptDword * 4u; }
  IclEngine engine() const { return config_.engine; }
  const IclEngineInfo& info() const { return engine_info(config_.engine); }
  uint32_t base() const { return engine_info(config_.engine).base; }
  bool started() const { return started_; }
  intel_mem::IntelMemExeclistEngine& execlist() { return execlist_; }
  IclContextIds& ids() { return ids_; }

 private:
  [[nodiscard]] intel_mem::MemStatus submit_locked(ArrayView<const IclElement> ports, bool preempt);
  [[nodiscard]] intel_mem::MemStatus reset_csb_locked();

  intel_mem::IntelMemUncore& uncore_;
  IntelIclWorkarounds& workarounds_;
  IclDevice device_;
  IclTopology topology_;
  IclEngineConfig config_;
  intel_mem::IntelMemExeclistEngine execlist_;
  IclContextIds ids_;
  mutable kernel::Mutex mutex_;
  bool started_ = false;
  bool preempting_ = false;
  IntelIclContext* pending_context_ = nullptr;   // element 0 of the submission not yet acknowledged
  uint64_t preempt_since_us_ = 0;
};

}  // namespace hardware::intel_icl
