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

// Submits (Agx.md 10.2, 10.10, 10.12, 14.4, 17.4).
//
// agx_parse_submit() reads a SUBMIT command buffer: 8-byte drm_asahi_cmd_header {cmd_type, size, vdm_barrier, cdm_barrier} then the payload,
// for RENDER, COMPUTE and the three SET_*_ATTACHMENTS commands. It applies every check of 17.4 before anything is built: a truncated header
// or payload, an unknown type, 0 or more than 64 render and compute commands, attachment commands with more than 16 entries, nonzero pad or
// flags, or a barrier other than 0xFFFF, barrier indices beyond the commands of that subqueue seen so far, and the per-command checks of 10.14
// and 10.15. The plan it gives lists the hardware commands in order with their payloads, the attachments in force for them (an attachment
// command applies to every later command of its kind), their index within the subqueue and whether each is the last of its kind (JobMeta
// flush_stamps, 10.12).
//
// AgxSubmitEvents resolves the user barriers (10.10): index 0 is the subqueue's last event before this submit (none when it has no work), index
// k the completion of the k-th render (its fragment pass) or compute command of this submit. A resolved barrier becomes a workqueue::Barrier
// (uuid 0xffff_bbbb, type 1) on the vertex work queue (render) or the compute work queue (compute) ahead of the command.
//
// agx_split_submit() applies the splitting rules of 10.2 for a command list longer than one submit may carry.
//
// AgxSubmitTracker is the submit's fence (10.12, 14.4): each render counts two completions (vertex and fragment pass), each compute command
// one; when the last arrives the listener gets the first error any of them reported (Ok when none did).
#pragma once
#include <stdint.h>
#include "AgxJob.hpp"
#include "AgxMicrosequence.hpp"
#include "AgxStatus.hpp"
#include "AgxWorkQueue.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

namespace submit {
inline constexpr uint32_t kHeaderBytes = 8;
inline constexpr uint16_t kRender = 0, kCompute = 1, kSetVertexAttachments = 2, kSetFragmentAttachments = 3, kSetComputeAttachments = 4;
inline constexpr uint16_t kNoBarrier = 0xFFFF;
inline constexpr uint32_t kMaxCommands = 64;           // max_commands_per_submission (17.4)
inline constexpr uint32_t kSubqueueRender = 0, kSubqueueCompute = 1, kSubqueues = 2;
inline constexpr uint32_t kUserBarrierUuid = 0xffffbbbb, kUserBarrierType = 1;
inline constexpr uint32_t kSyncBytes = 16;             // drm_asahi_sync
inline constexpr uint32_t kSyncBinary = 0, kSyncTimeline = 1;
}  // namespace submit

struct AgxCommandHeader {
  uint16_t type = 0, size = 0, vdm_barrier = submit::kNoBarrier, cdm_barrier = submit::kNoBarrier;
  uint16_t barrier(uint32_t subqueue) const { return subqueue == submit::kSubqueueRender ? vdm_barrier : cdm_barrier; }
};

// One render or compute command of a parsed submit.
struct AgxSubmitEntry {
  AgxCommandHeader header;
  ConstByteView payload;
  // The payloads of the SET_*_ATTACHMENTS commands in force (empty: none): vertex and fragment for a render, compute for a compute command.
  ConstByteView vertex_attachments, fragment_attachments, compute_attachments;
  uint32_t subqueue = submit::kSubqueueRender;
  uint32_t index = 0;          // 1-based position within its subqueue in this submit (the barrier index that names it)
  bool last_of_kind = false;   // flush_stamps
};

// Per-chip facts the per-command checks need.
struct AgxSubmitLimits {
  uint32_t chip_clusters = 1;
  bool g14x = false;
};

struct AgxSubmitPlanAccess;

class AgxSubmitPlan {
 public:
  uint32_t count() const { return count_; }
  uint32_t renders() const { return renders_; }
  uint32_t computes() const { return computes_; }
  const AgxSubmitEntry& operator[](uint32_t i) const { return entries_[i < count_ ? i : 0]; }
  // 10.10: the Threshold grows by 2 x renders + computes; the fence counts the same number of completions.
  uint32_t completions() const { return 2 * renders_ + computes_; }

 private:
  friend struct AgxSubmitPlanAccess;
  AgxSubmitEntry entries_[submit::kMaxCommands];
  uint32_t count_ = 0, renders_ = 0, computes_ = 0;
};

// Invalid for any check of 17.4 above. The plan refers into `cmdbuf`, which must outlive it.
[[nodiscard]] Status agx_parse_submit(ConstByteView cmdbuf, const AgxSubmitLimits& limits, AgxSubmitPlan* plan);

// What a barrier waits for: a firmware stamp reaching a value.
struct AgxBarrierWait {
  uint64_t fw_stamp_gpu = 0;
  uint32_t value = 0;
  uint32_t slot = event::kNoSlot;
};

class AgxSubmitEvents {
 public:
  // The subqueues' last events before this submit (nullptr: that subqueue has no work yet).
  AgxSubmitEvents(const AgxBarrierWait* previous_render, const AgxBarrierWait* previous_compute);
  // Records the completion of the next command of `subqueue` (its fragment pass for a render). Invalid past 64 or for a bad subqueue.
  [[nodiscard]] Status push(uint32_t subqueue, const AgxBarrierWait& completion);
  // Resolves barrier `index` of `subqueue`: `*wait` false for 0xFFFF and for index 0 on a subqueue without work. Invalid for an index past the
  // commands pushed so far.
  [[nodiscard]] Status resolve(uint32_t subqueue, uint16_t index, bool* wait, AgxBarrierWait* out) const;
  uint32_t pushed(uint32_t subqueue) const { return subqueue < submit::kSubqueues ? count_[subqueue] : 0; }

 private:
  AgxBarrierWait events_[submit::kSubqueues][submit::kMaxCommands + 1];   // [0]: before the submit
  bool has_previous_[submit::kSubqueues] = {};
  uint32_t count_[submit::kSubqueues] = {};
};

// The user barrier for `wait`, ahead of a command that completes with `stamp_self` (Agx.Firmware.md 13.1).
[[nodiscard]] Status agx_write_user_barrier(AgxFwView& barrier, const AgxBarrierWait& wait, uint32_t stamp_self);

// --- Splitting (10.2)

struct AgxSubmitChunk {
  uint32_t first = 0, count = 0;   // command headers [first, first + count)
  bool in_syncs = false, out_syncs = false;
};
// Splits `headers` (a whole command list, attachment commands included) into chunks of at most `chunk_size` render and compute commands.
// An attachment command goes with the next render or compute command (attachments are hints, 10.2: those set in an earlier chunk are not
// repeated). `rewritten` receives the headers with each chunk's barriers renumbered: an index counts only the chunk's commands of its
// subqueue, 0xFFFF stays, and in the last chunk (when it is not also the first) its first render or compute command's 0xFFFF barriers become 0.
// In-syncs go with the first chunk, out-syncs with the last. Invalid for a chunk size of 0, output arrays too small, a list without render or
// compute commands, or a barrier below the commands of its subqueue in earlier chunks (or beyond those seen).
[[nodiscard]] Status agx_split_submit(ArrayView<const AgxCommandHeader> headers, uint32_t chunk_size, ArrayView<AgxCommandHeader> rewritten,
                                      ArrayView<AgxSubmitChunk> chunks, uint32_t* chunk_count);

// --- The submit's fence (10.12, 14.4)

class IAgxSubmitListener {
 public:
  // Every command of the submit finished; `error` the first error one of them reported, Ok when all completed.
  virtual void finished(uint64_t submit_id, Status error) = 0;

 protected:
  constexpr IAgxSubmitListener() = default;
  ~IAgxSubmitListener() = default;
};

class AgxSubmitTracker final : public IAgxCompletionSink {
 public:
  static constexpr uint32_t kSubmits = 256;   // submits in flight at once
  explicit AgxSubmitTracker(IAgxSubmitListener& listener) : listener_(listener) {}

  // A submit with `completions` completions to wait for (AgxSubmitPlan::completions()). Busy when kSubmits are in flight, Invalid for 0.
  [[nodiscard]] Status open(uint64_t submit_id, uint32_t completions, uint64_t* cookie);
  // Completions that will never arrive (the commands could not be queued): each counts as one finished with `error`.
  void abandon(uint64_t cookie, uint32_t completions, Status error);
  // IAgxCompletionSink: one completion of the submit `cookie` names (from open()). Stale or unknown cookies are counted and ignored.
  void completed(uint64_t cookie, Status error) override;

  uint32_t in_flight() const;
  uint64_t stale() const { return __atomic_load_n(&stale_, __ATOMIC_RELAXED); }

 private:
  struct Entry {
    uint64_t submit_id = 0;
    uint32_t remaining = 0;     // 0: free
    uint32_t generation = 0;
    Status error = Status::Ok;
  };
  void finish_locked(uint32_t index, uint32_t completions, Status error, bool* done, uint64_t* id, Status* result);

  IAgxSubmitListener& listener_;
  mutable kernel::Mutex lock_;
  Entry entries_[kSubmits];
  uint32_t next_ = 0, in_flight_ = 0;
  uint64_t stale_ = 0;
};

}  // namespace hardware::agx
