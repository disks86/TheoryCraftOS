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

// Execlist submission, gen 8 and later (docs/Hardware/Intel/MemoryAndSubmission.md 10.3, 10.5):
//
//  - the context descriptor of every generation (10.3.2);
//  - IntelMemExeclistEngine: one engine's execlist setup in the i915 and xe forms (10.3.1), submission through ELSP (gen 8 to 10) or the
//    submission queue and EXECLIST_CONTROL (gen 11 and later) with the lite-restore and one-context-per-element rules (10.3.3), the
//    context status buffer: pointer reset, processing of the three entry formats from the status page with the torn-read fallback to
//    MMIO (10.3.4), EXECLIST_STATUS decoding, and preemption through the status-page busy-wait flag (10.3.5);
//  - IntelMemTimeslicer: the software timeslice of 10.5.
//
// Threading: IntelMemExeclistEngine's calls take its mutex; submit() and process_csb() may come from different threads (the submitting
// thread and the context-switch interrupt's deferred work). Not for interrupt context itself: the MMIO fallback may need forcewake.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;

// ---------------------------------------------------------------- context descriptor (10.3.2)

struct DescriptorFields {
  uint64_t context = 0;          // GGTT address of the context object (its per-process status page): page aligned, below 4 GiB
  uint32_t software_id = 0;      // gen 8-10: 21 bits; gen 11 to 12.10: 11 bits (gen 12: not 0x7ff); 12.50+: 16 bits (not 0xffff)
  uint8_t software_counter = 0;  // 12.50 and later: 6 bits
  EngineClass engine_class = EngineClass::Render;   // gen 11 to 12.10
  uint8_t engine_instance = 0;                      // gen 11 to 12.10: 6 bits
  bool legacy_32bit = false;     // three-level tables (addressing mode 1); otherwise mode 3 (legacy 64-bit, 4 and 5 levels)
  bool privileged = true;        // bit 8: the context uses its PPGTT
  uint8_t priority = 1;          // gen 12 and later: 0 low, 1 normal, 2 high
  bool l3_llc_coherent = false;  // gen 8 only, bit 5
  bool force_pd_restore = false; // bit 1
  bool force_restore = false;    // bit 2
};

inline constexpr uint64_t kDescriptorValid = 1u << 0, kDescriptorForcePdRestore = 1u << 1, kDescriptorForceRestore = 1u << 2;

[[nodiscard]] MemStatus encode_descriptor(const IntelMemDevice& device, const DescriptorFields& fields, uint64_t* descriptor);
// The context object's GGTT address in a descriptor (bits 31:12): what identifies "the same context" for 10.3.3.
inline uint32_t descriptor_context(uint64_t descriptor) { return static_cast<uint32_t>(descriptor) & 0xFFFFF000u; }

// ---------------------------------------------------------------- EXECLIST_STATUS (10.3.3, 10.3.4)

struct ExeclistStatus {
  uint32_t context_id = 0;           // high dword: the running context's ID
  // Gen 11 and later.
  bool queue_invalid = false;        // bit 0
  bool two_loads_pending = false;    // bit 1
  bool preempt_to_idle_pending = false;   // bit 2
  bool queue_valid = false;          // bits 3, 4
  bool context_active = false;       // bit 7
  uint8_t active_element = 0;        // bits 11:8
  uint32_t switch_reason = 0;        // bits 26:12 (gen 11), 13:5 (gen 8 to 10)
  bool arbitration_enabled = false;  // bit 27 (gen 11), 16 (gen 8 to 10)
  bool load_pending = false;         // bit 30
  // Gen 8 to 10.
  uint8_t current_pointer = 0;       // bit 0
  uint8_t write_pointer = 0;         // bit 1
  bool queue_full = false;           // bit 2
  bool element0_valid = false, element1_valid = false;     // bits 4, 3
  uint8_t active_status = 0;         // bits 15:14
  bool element0_active = false, element1_active = false;   // bits 18, 17
};
ExeclistStatus decode_execlist_status(const IntelMemDevice& device, uint32_t low, uint32_t high);

// ---------------------------------------------------------------- one engine

enum class DriverFlavour : uint8_t {
  I915,   // the i915 setup and image conventions (gen 8 to Meteor Lake)
  Xe,     // the xe driver's (Xe_LP and later)
};

struct ExeclistElement {
  uint64_t descriptor = 0;
  uint32_t tag = 0;              // the caller's handle for the context, returned in events
};

enum class ExeclistEventKind : uint8_t {
  Promoted,     // the pending submission is now running (tag: its element 0)
  SwitchedOut,  // a context left the hardware: completed (the status said so) or preempted; requests finish by sequence number
  Idle,         // nothing runs any more
};
struct ExeclistEvent {
  ExeclistEventKind kind = ExeclistEventKind::Idle;
  bool completed = false;        // SwitchedOut: the status entry reported completion (gen 8-11 bit 4, gen 12 switch detail 0)
  uint32_t tag = 0;
  uint64_t descriptor = 0;
};

struct ExeclistConfig {
  EngineClass engine_class = EngineClass::Render;
  uint8_t instance = 0;
  DriverFlavour flavour = DriverFlavour::I915;
  ArrayView<uint32_t> status_page;   // the CPU's view of the engine's global status page (1024 dwords)
  uint64_t status_page_ggtt = 0;     // its GGTT address (page aligned, below 4 GiB)
  bool msix = false;                 // xe: MSI-X interrupts (RING_MODE bit 13)
  bool clean_status_page = true;     // write the CPU's lines of the status page back after writing it (memory the GPU does not snoop)
};

class IntelMemExeclistEngine {
 public:
  static constexpr uint32_t kCsbStatusPageDword = 0x10;
  static constexpr uint32_t kPreemptDword = 0x32;      // i915 convention: the busy-wait flag (10.3.5)
  static constexpr uint64_t kTornReadUs = 10;
  static constexpr uint32_t kMaxEvents = 64;

  IntelMemExeclistEngine(IntelMemUncore& uncore, const ExeclistConfig& config);
  IntelMemExeclistEngine(const IntelMemExeclistEngine&) = delete;
  IntelMemExeclistEngine& operator=(const IntelMemExeclistEngine&) = delete;

  // Number of CSB entries (6 on gen 8 to 10, 12 from gen 11), and the status-page dword that mirrors the write pointer.
  uint32_t csb_entries() const { return entries_; }
  uint32_t csb_write_pointer_dword() const { return gen11_ ? 0x2F : 0x1F; }
  uint32_t base() const { return base_; }

  // 10.3.1 (i915 flavour: HWSTAM, execlist mode, STOP_RING cleared, status page with a posting read, the error registers, then the CSB reset;
  // xe flavour: HWSTAM, legacy mode disabled, status page, RCU_MODE on 12.55+, MSI-X). `*esr` gets RING_ESR, which should read 0 (i915).
  // Unsupported before gen 8 or for a missing engine; BadArgument for a bad status page; Dead if the device answers all-ones.
  [[nodiscard]] MemStatus start(uint32_t* esr = nullptr);
  // 10.3.4: the CSB pointers at engine start and after reset; forgets every submission.
  [[nodiscard]] MemStatus reset_csb();

  // 10.3.3: submits one or two elements (element 0 runs first). Busy while a previous submission is not acknowledged, unless this one has
  // the same first context (a lite restore). BadArgument if the same context is in both elements or a descriptor is not valid.
  [[nodiscard]] MemStatus submit(ArrayView<const ExeclistElement> elements);
  // Preemption with the status-page busy-wait (10.3.5): sets dword 0x32 to 1, submits; the flag is cleared when the new submission is
  // promoted. On a failed submit the flag is cleared again.
  [[nodiscard]] MemStatus preempt(ArrayView<const ExeclistElement> elements);
  bool preempt_flag() const;
  // Gen 11 and later: EXECLIST_CONTROL bit 1, preempt to idle (a Load must follow; the next submit() is one).
  [[nodiscard]] MemStatus preempt_to_idle();

  // 10.3.4: processes the CSB entries written since the last call (on the context-switch interrupt). Events go to `events` (at most its size;
  // a CSB pass yields at most kMaxEvents); `*count` gets how many. Invalid if the write pointer read back is out of range (nothing is consumed).
  [[nodiscard]] MemStatus process_csb(ArrayView<ExeclistEvent> events, uint32_t* count);

  // EXECLIST_STATUS read and decoded.
  [[nodiscard]] MemStatus status(ExeclistStatus* out);

  // What is on the hardware (for the scheduler and for tests).
  uint32_t inflight(ArrayView<ExeclistElement> out) const;
  bool pending() const;
  // CSB entries that read all-ones past the 10 us window and came from MMIO instead; entries whose gen 12 switch detail was not 0.
  uint32_t torn_reads() const { return __atomic_load_n(&torn_reads_, __ATOMIC_RELAXED); }
  uint32_t unexpected_waits() const { return __atomic_load_n(&unexpected_waits_, __ATOMIC_RELAXED); }

 private:
  struct Port {
    uint64_t descriptor = 0;
    uint32_t tag = 0;
    bool valid = false;
  };
  [[nodiscard]] MemStatus submit_locked(ArrayView<const ExeclistElement> elements);
  [[nodiscard]] MemStatus reset_csb_locked();
  [[nodiscard]] bool read_entry(uint32_t index, uint32_t* low, uint32_t* high);
  void write_page(uint32_t dword, uint32_t value);
  void consume(uint32_t low, uint32_t high, ArrayView<ExeclistEvent> events, uint32_t* count);
  void promote(bool completed_running, ArrayView<ExeclistEvent> events, uint32_t* count);
  void advance(bool completed, ArrayView<ExeclistEvent> events, uint32_t* count);
  static void push(ArrayView<ExeclistEvent> events, uint32_t* count, ExeclistEventKind kind, const Port& port, bool completed);

  IntelMemUncore& uncore_;
  IntelMemDevice device_;
  ExeclistConfig config_;
  uint32_t base_ = 0;
  bool engine_present_ = false;
  bool gen11_ = false;
  uint32_t entries_ = 6;
  uint32_t csb_mmio_ = 0;          // offset from the engine base of the MMIO copy of entry 0

  mutable kernel::Mutex mutex_;
  Port inflight_[2];
  uint32_t active_ = 0;            // the element of inflight_ that runs
  Port pending_[2];
  bool pending_valid_ = false;
  bool preempting_ = false;
  bool idle_pending_ = false;      // a preempt-to-idle is outstanding
  uint32_t csb_head_ = 0;          // the software read pointer
  uint32_t torn_reads_ = 0;
  uint32_t unexpected_waits_ = 0;
};

// ---------------------------------------------------------------- timeslicing without the GuC (10.5)

// The hardware has no timeslice of its own in execlist mode: when more than one context of the top runnable priority is waiting, a
// software timer runs, and when it expires the scheduler preempts by resubmitting with another context first (IntelMemExeclistEngine::preempt).
class IntelMemTimeslicer {
 public:
  explicit IntelMemTimeslicer(uint64_t slice_us) : slice_us_(slice_us) {}

  // The runnable contexts of the top priority changed (`count` of them, the running one included). Arms the timer when there are two or
  // more and it is not running; disarms it otherwise.
  void update(uint32_t count, uint64_t now_us);
  // The running context changed (a switch happened): a new slice starts if the timer is armed.
  void switched(uint64_t now_us);
  bool armed() const { return armed_; }
  uint64_t deadline() const { return deadline_; }
  // True once the slice has run out: preempt, then call switched().
  bool expired(uint64_t now_us) const { return armed_ && now_us >= deadline_; }

  // The order for the resubmission: the running element (index 0 of `queue`) moves behind the others of its priority, which all move up.
  static void rotate(ArrayView<ExeclistElement> queue);

 private:
  uint64_t slice_us_;
  uint64_t deadline_ = 0;
  bool armed_ = false;
};

}  // namespace hardware::intel_mem
