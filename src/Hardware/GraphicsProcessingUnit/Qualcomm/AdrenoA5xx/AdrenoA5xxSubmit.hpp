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

// Command submission, retirement and preemption on an A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 10 "Submission sequence", "Fences and retire",
// "Preemption"):
//
//   emit_a5xx_submit()     the ring stream of one submit, packet by packet as the table of section 10 gives it, with the skipping rules (IB targets
//                          never called, context-restore buffers only when another context ran last) and the CP_WHERE_AM_I cadence (after each
//                          command-buffer entry whose count of emitted IBs is a multiple of 32, 0 included)
//   AdrenoA5xxScheduler    the seqnos and in-flight submits per ring (adreno_cs::AdrenoCsRingSchedule, at most 8 per ring), one FenceTimeline per
//                          ring, retiring on CP_CACHE_FLUSH_TS, the debug "copy into the ring" mode, the preemption state machine (trigger after
//                          each submit and fence interrupt, completion on CP_SW, the 10 s watchdog, ABORT and FAULTED), and the recovery steps
//                          that belong to submission (blame, advance the fence, retire, resubmit; section 15)
//
// Not synchronized: the device holds its lock around every call, which also serializes the triggers "up to step 3" as section 10 asks. Fences are
// signalled from the caller, so retire() and the routines that call it run in a thread (the deferred work), never in the fast interrupt routine.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRings.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a5xx {

inline constexpr uint32_t kMaxInflight = adreno_cs::kMaxInflightPerRing;
inline constexpr uint64_t kPreemptTimeoutUs = 10'000'000;   // the watchdog of section 10
inline constexpr uint32_t kWhereAmIEvery = 32;
inline constexpr uint32_t kCacheFlushTsIrq = 1u << 31;

// One command buffer of a submit. `contents` is read only in the debug copy-into-ring mode (the dwords at `address`, as the CPU sees them).
struct A5xxCommand {
  uint64_t address = 0;
  uint32_t dwords = 0;
  adreno_cs::CmdType type = adreno_cs::CmdType::Buffer;
  ArrayView<const uint32_t> contents;
};

struct A5xxSubmitStream {
  uint64_t record = 0;            // this ring's preemption record (0 with one ring)
  uint64_t fence_address = 0;     // this ring's memptrs fence dword
  uint64_t rptr_shadow = 0;       // this ring's CP_WHERE_AM_I shadow dword (0: none)
  bool where_am_i = false;        // the microcode has CP_WHERE_AM_I
  uint32_t seqno = 0;
  bool same_context = false;
  ArrayView<const adreno_cs::SubmitCmd> commands;
};
// Appends the section 10 sequence of one submit. False (and the writer's error) on a command buffer the CP cannot call (empty, over 2^20 - 1
// dwords, not dword-aligned).
[[nodiscard]] bool emit_a5xx_submit(adreno_cs::StreamWriter& out, const A5xxSubmitStream& p);

struct A5xxSubmission {
  uint32_t ring = 0;
  uint32_t context = 0;            // the submitting context's number (0: none; then context-restore buffers are always emitted)
  ArrayView<const A5xxCommand> commands;
  bool copy_into_ring = false;     // the debug mode of section 10: the command dwords go into the ring, the CPU writes the fence
};

enum class SubmitStatus : uint8_t {
  Ok,
  BadRing,       // no such ring
  BadArgument,   // a command buffer the CP cannot call, no commands, or copy mode on a ring that is not the current one
  Full,          // 8 submits in flight on that ring: retire first (an ordinary outcome)
  OutOfMemory,   // the stream could not be built
  Hung,          // the ring did not take the stream within 1 s: the submit is in flight and runs after recovery (the device recovers now)
  NotIdle,       // copy mode: the GPU did not go idle (the submit is in flight; recover)
  NotRunning,    // the device is stopped, suspended, lost, or could not be powered up
};
const char* submit_status_name(SubmitStatus status);

enum class PreemptState : uint8_t { None, Start, Triggered, Pending, Abort, Faulted };
const char* preempt_state_name(PreemptState state);

class AdrenoA5xxScheduler {
 public:
  AdrenoA5xxScheduler(driver::IRegisterSpace& gpu, allocators::IAllocator& allocator, driver::ITimeSource& time, AdrenoA5xxCp& cp,
                      AdrenoA5xxRings& rings, bool where_am_i)
      : gpu_(gpu),
        allocator_(allocator),
        time_(time),
        cp_(cp),
        rings_(rings),
        where_am_i_(where_am_i),
        schedule_(kMaxRings),
        commands_{List<adreno_cs::SubmitCmd>(allocator), List<adreno_cs::SubmitCmd>(allocator), List<adreno_cs::SubmitCmd>(allocator),
                  List<adreno_cs::SubmitCmd>(allocator)} {}
  AdrenoA5xxScheduler(const AdrenoA5xxScheduler&) = delete;
  AdrenoA5xxScheduler& operator=(const AdrenoA5xxScheduler&) = delete;

  // Whether the microcode has CP_WHERE_AM_I (known once the PFP image is loaded).
  void set_where_am_i(bool where_am_i) { where_am_i_ = where_am_i; }
  // After every hardware init (AdrenoA5xxCp::start): ring 0 current, no switch, no context ran last.
  void reset_after_init();

  // Section 10: the sequence on the submit's ring, its WPTR when the ring is current and no switch is in flight, then a preemption trigger. `fence`
  // is the number to wait for on timeline(ring).
  [[nodiscard]] SubmitStatus submit(const A5xxSubmission& submission, uint64_t* fence);
  driver::FenceTimeline& timeline(uint32_t ring) { return timelines_[ring < kMaxRings ? ring : 0]; }

  // CP_CACHE_FLUSH_TS (section 14 step 6): a preemption trigger, then every ring retired. Returns how many submits retired.
  uint32_t on_fence_interrupt();
  // Retires every submit whose seqno the ring's memptrs fence has passed (wrap-safe).
  uint32_t retire();
  // CP_SW (section 14 step 7): completion of a switch. False: CP_CONTEXT_SWITCH_CNTL was not 0 (state FAULTED, recover the GPU).
  [[nodiscard]] bool on_preemption_interrupt();
  // The 10 s watchdog, checked from the device's poll. True when it fired while TRIGGERED (state FAULTED: recover the GPU).
  [[nodiscard]] bool preemption_timed_out();
  // The trigger of section 10 (also after each submit and each fence interrupt).
  void trigger_preemption();
  PreemptState preemption_state() const { return state_; }
  uint32_t current_ring() const { return cp_.current_ring(); }

  // Submits issued and not yet retired, on any ring.
  bool work_pending() const;
  uint32_t inflight(uint32_t ring) const { return schedule_.inflight(ring); }
  uint32_t last_submitted(uint32_t ring) const { return schedule_.last_issued(ring); }
  uint32_t last_completed(uint32_t ring) const { return schedule_.last_completed(ring); }
  // The memptrs fence of a ring as the CP wrote it.
  uint32_t ring_fence(uint32_t ring);
  // The last submitted seqno of every ring (AdrenoA5xxCp::start's fence clamp).
  void last_fences(uint32_t (&out)[kMaxRings]) const;

  // Recovery (section 15, "Hang detection and recovery"; AdrenoCommandStream 15.3 steps 1, 4): the submit after the hung ring's fence is blamed and
  // will be signalled as failed; that ring's memptrs fence is advanced to it so that it counts as completed. False when nothing was in flight there.
  bool blame_hung(uint32_t ring, uint64_t* fence = nullptr, uint32_t* seqno = nullptr);
  // After the GPU was reset and initialised again (step 7): every submit still in flight is emitted again with its seqno, highest-priority ring
  // first, and the current ring kicked. Hung when a ring did not take a stream.
  [[nodiscard]] SubmitStatus resubmit();
  // The device stops or is lost: every submit in flight is signalled as failed.
  void abandon_all();

 private:
  // One submit in flight: its timeline number, how many command buffers it has in commands_[ring], and whether it is to be signalled as failed.
  struct Slot {
    uint64_t fence = 0;
    uint32_t commands = 0;
    bool failed = false;
  };
  Slot& slot(uint32_t ring, uint32_t seqno) { return slots_[ring % kMaxRings][seqno % kMaxInflight]; }
  [[nodiscard]] bool build_stream(uint32_t ring, uint32_t seqno, bool same_context, ArrayView<const adreno_cs::SubmitCmd> commands, List<uint32_t>& words);
  [[nodiscard]] bool keep_commands(uint32_t ring, ArrayView<const A5xxCommand> commands);
  void drop_newest_commands(uint32_t ring, uint32_t count);
  [[nodiscard]] SubmitStatus submit_copied(const A5xxSubmission& submission, uint64_t* fence);
  uint32_t retire_ring(uint32_t ring, uint32_t completed);
  bool ring_empty(uint32_t ring);
  void set_state(PreemptState state);

  driver::IRegisterSpace& gpu_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  AdrenoA5xxCp& cp_;
  AdrenoA5xxRings& rings_;
  bool where_am_i_;
  adreno_cs::AdrenoCsRingSchedule schedule_;
  // The command buffers of the submits in flight on each ring, oldest submit first (kept for resubmission after a reset); a retired submit's
  // buffers leave from the front.
  List<adreno_cs::SubmitCmd> commands_[kMaxRings];
  Slot slots_[kMaxRings][kMaxInflight];   // indexed by ring and seqno mod 8 (the seqnos in flight on a ring are consecutive)
  driver::FenceTimeline timelines_[kMaxRings];
  PreemptState state_ = PreemptState::None;
  uint32_t next_ring_ = 0;
  uint32_t last_context_[kMaxRings] = {};
  uint64_t watchdog_deadline_us_ = 0;
};

}  // namespace hardware::adreno_a5xx
