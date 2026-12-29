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

// Hang detection and recovery (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15 "Reset", the hang policy items 1 to 6). The
// hardware raises no hang interrupt, so the driver watches each engine:
//
//  1. Heartbeat. While an engine has requests that have not completed, a minimum-priority request with no batch (from the kernel's
//     own context) is submitted every heartbeat interval (2500 ms by default; 0 turns detection off for the engine).
//  2. Declaring a hang. If the previous heartbeat has not completed when the next interval expires, the engine is hung. An engine
//     waiting with RING_CTL bit 11 (RING_WAIT) set is first kicked by writing RING_CTL back with the bit set, and given one more
//     interval. If the heartbeat could not be submitted twice in a row (the submission lock or the ring was not available: "no
//     heartbeat"), the engine is treated as hung too.
//  3. Reset. A single-engine reset first (stop timeout 100 ms); a full GT reset if that fails. The state a reset loses is put back
//     through IntelGen7Reset::recover_engines / recover_full.
//  4. Blame. The first request on the hung engine that has not completed is guilty: its fence fails, its payload in the ring is
//     overwritten with MI_NOOP (its breadcrumb stays, so it still signals), and the ring restarts at its first byte. Every later request
//     is innocent and is replayed unchanged; after a full reset the other engines restart at their first incomplete request.
//  5. Banning. A guilty context is banned when it is not recoverable, or when this is its third hang within 120 s (the times of its two
//     previous hangs are kept); a context created as not bannable is exempt. A ban counts against the context's client.
//  6. Capture. One report per reset (the registers of section 14 and copies of the guilty batch, the ring and the render context
//     image), kept until it is read and cleared; reports of later resets are counted as dropped meanwhile.
//
// A device that answers all-ones during recovery is lost: every fence that has not completed fails and Dead is returned.
//
// Synchronization: the object belongs to the device's submission path. track(), tick() and the recovery run with the submission lock
// held (they read and write the rings). Only note_missed_tick() may be called without it: the device's timer calls it when it could
// not take that lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Completion.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7ErrorState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Requests.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Reset.hpp"
#include "Allocators/IAllocator.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen7 {

inline constexpr uint64_t kDefaultHeartbeatMs = 2'500;          // section 15 hang policy item 1
inline constexpr uint64_t kBanWindowUs = 120'000'000;           // item 5: the third hang within 120 s
inline constexpr uint32_t kRingCtlWait = 1u << 11;              // RING_CTL bit 11 (RING_WAIT)
inline constexpr uint32_t kMaxTrackedRequests = 256;            // per engine
inline constexpr uint32_t kMaxReportCopyBytes = 4u << 20;       // a hang report copies at most this much of one object

// The client (file descriptor) a context belongs to: repeated bans count against it (item 5).
struct Gen7ClientHangState {
  uint32_t bans = 0;
};

// Hang accounting of one context (item 5).
struct Gen7ContextHangState {
  bool bannable = true;                  // false: created as not bannable, never banned
  bool recoverable = true;               // false: banned at its first hang
  bool banned = false;                   // every later submission of the context fails
  uint32_t hangs = 0;                    // guilty hangs in all
  uint64_t previous_hang_us[2] = {};     // the times of the two previous hangs, older first
  uint32_t previous_count = 0;           // how many of them are valid (0 to 2)
  Gen7ClientHangState* client = nullptr;
};

// Records a guilty hang at `now_us` and returns whether the context is banned now (it stays banned).
bool record_guilty_hang(Gen7ContextHangState& state, uint64_t now_us);
// Whether a submission of the context is still accepted.
inline bool admit(const Gen7ContextHangState& state) { return !state.banned; }

// A request in an engine's ring, as the hang recovery needs it.
struct Gen7TrackedRequest {
  uint64_t fence = 0;                        // IntelGen7Completion fence of the request
  Gen7RequestSpan span;                      // where it is in the ring
  Gen7ContextHangState* context = nullptr;   // null: the kernel's own request (a heartbeat, a driver batch): never blamed
  uint32_t batch = 0, batch_bytes = 0;       // the user batch to copy into a hang report (0 bytes: none)
  uint32_t context_image = 0, context_image_bytes = 0;   // render: the context image to copy (0 bytes: none)
};

enum class Gen7HangReason : uint8_t { None, Heartbeat, NoHeartbeat, Forced };
enum class Gen7ResetKind : uint8_t { None, Engine, Full };

// What the hang recovery needs from the device.
class IIntelGen7HangHooks {
 public:
  // The ring of an engine (null for an engine the chip lacks).
  virtual intel_mem::IntelMemRing* ring(Engine engine) = 0;
  // Submits a heartbeat on the engine: a request with no batch, from the kernel's context, at minimum priority; fills `out` (fence and
  // span; it is tracked by the caller, the hook must not call track()). Busy or NoSpace when it cannot be submitted now (counted
  // towards "no heartbeat"); another failure is passed up.
  [[nodiscard]] virtual intel_mem::MemStatus submit_heartbeat(Engine engine, Gen7TrackedRequest* out) = 0;
  // Appends `bytes` of GPU memory at GGTT address `ggtt` to `out` (a hang report's copy). False if it cannot (not mapped, no memory).
  [[nodiscard]] virtual bool copy_gpu_memory(uint32_t ggtt, uint32_t bytes, ByteBuffer& out) = 0;

 protected:
  ~IIntelGen7HangHooks() = default;
};

// One hang report (item 6).
struct Gen7HangReport {
  explicit Gen7HangReport(allocators::IAllocator& allocator) : batch(allocator), ring(allocator), context_image(allocator) {}
  Engine engine = Engine::Render;
  Gen7HangReason reason = Gen7HangReason::None;
  Gen7ResetKind reset = Gen7ResetKind::None;
  intel_mem::MemStatus reset_status = intel_mem::MemStatus::Ok;   // of the reset and the recovery
  uint64_t time_us = 0;
  bool registers_valid = false;          // capture_error_state succeeded
  Gen7ErrorState registers;
  bool guilty = false;                   // a guilty request was found
  uint64_t guilty_fence = 0;
  bool guilty_kernel = false;            // it was the kernel's own request
  bool banned = false;                   // its context was banned by this hang
  uint32_t ring_head = 0;                // where the hung ring restarts
  ByteBuffer batch;                      // copies (empty when there was nothing or the copy failed)
  ByteBuffer ring;
  ByteBuffer context_image;
  bool copies_complete = true;           // false if a copy failed or was cut at kMaxReportCopyBytes
  bool registers_cleared = false;        // clear_error_registers succeeded
};

struct Gen7HangCounters {
  uint32_t hangs = 0;                    // hangs declared
  uint32_t kicks = 0;                    // RING_WAIT kicks
  uint32_t engine_resets = 0;            // successful single-engine resets
  uint32_t full_resets = 0;              // successful full resets
  uint32_t failed_resets = 0;            // engine resets that failed (a full reset followed)
  uint32_t dropped_reports = 0;          // reports not kept because one was already kept
  uint32_t unrecorded_reports = 0;       // reports not kept because there was no memory for one
  uint32_t heartbeats = 0;               // heartbeats submitted
  uint32_t missed_heartbeats = 0;        // heartbeats that could not be submitted
};

class IntelGen7Hang {
 public:
  IntelGen7Hang(allocators::IAllocator& allocator, IIntelGen7Mmio& mmio, driver::ITimeSource& time, const Gen7Variant& variant,
                IntelGen7Completion& completion, IntelGen7Reset& reset, IIntelGen7ResetHooks& reset_hooks, IIntelGen7HangHooks& hooks);
  IntelGen7Hang(const IntelGen7Hang&) = delete;
  IntelGen7Hang& operator=(const IntelGen7Hang&) = delete;

  // The heartbeat interval of an engine in milliseconds (0: hang detection off). BadArgument for an engine the chip lacks.
  [[nodiscard]] intel_mem::MemStatus set_heartbeat_interval_ms(Engine engine, uint64_t ms);
  uint64_t heartbeat_interval_ms(Engine engine) const;

  // A request just written to the engine's ring (in ring order). NoSpace if kMaxTrackedRequests are in flight (retire first: the
  // request is then not watched, and must not be submitted); BadArgument for an engine the chip lacks or a fence not after the last.
  [[nodiscard]] intel_mem::MemStatus track(Engine engine, const Gen7TrackedRequest& request);
  // Drops the completed requests of every engine (reads the status pages).
  void retire();
  uint32_t in_flight(Engine engine) const;

  // The timer: retires, sends heartbeats and declares hangs. Ok, or the status of a recovery that failed (Dead: the device is lost).
  // Times are the time source's.
  [[nodiscard]] intel_mem::MemStatus tick();
  // The timer could not take the submission lock (safe without that lock). It counts as a heartbeat that could not be
  // submitted only when one was due, and at most once per interval, so a busy submission path is not mistaken for a hang.
  void note_missed_tick(Engine engine);
  // Declares the engine hung now (the "reset engine" request of a debugger or of user space) and recovers.
  [[nodiscard]] intel_mem::MemStatus force_reset(Engine engine);

  // The kept report (null if none) and its release (item 6: read and cleared by user space).
  const Gen7HangReport* report() const { return report_.get(); }
  void clear_report();
  Gen7HangCounters counters() const { return counters_; }
  bool lost() const { return lost_; }

 private:
  struct EngineState {
    Gen7TrackedRequest requests[kMaxTrackedRequests];
    uint32_t first = 0, count = 0;
    uint64_t interval_us = kDefaultHeartbeatMs * 1000;   // written atomically (note_missed_tick() reads it without the lock)
    bool beat_pending = false;
    uint64_t beat_fence = 0;
    uint64_t beat_sent_us = 0;           // when the pending heartbeat was sent (or the engine was kicked)
    uint64_t beat_from_us = 0;           // the next heartbeat is due one interval after this (idle, last heartbeat back, a miss)
    bool kicked = false;
    uint32_t failed_beats = 0;           // heartbeats in a row that could not be submitted
    uint64_t next_due_us = UINT64_MAX;   // atomic: when the next heartbeat (or the hang check) is due, for note_missed_tick()
    uint32_t missed_ticks = 0;           // atomic: misses counted by note_missed_tick()
  };

  [[nodiscard]] bool valid(Engine engine) const;
  EngineState& state(Engine engine) { return engines_[static_cast<uint32_t>(engine)]; }
  const Gen7TrackedRequest* first_incomplete(Engine engine);
  void retire(Engine engine);
  [[nodiscard]] intel_mem::MemStatus check_engine(Engine engine, uint64_t now_us);
  [[nodiscard]] intel_mem::MemStatus recover(Engine engine, Gen7HangReason reason, uint64_t now_us);
  // Returns whether a new report was kept.
  bool capture(Engine engine, Gen7HangReason reason, uint64_t now_us, const Gen7TrackedRequest* guilty);
  void read_and_clear_registers();
  uint32_t restart_head(Engine engine);
  void lose_device();
  void publish_due(EngineState& s, uint64_t due);

  allocators::IAllocator& allocator_;
  IIntelGen7Mmio& mmio_;
  driver::ITimeSource& time_;
  Gen7Variant variant_;
  IntelGen7Completion& completion_;
  IntelGen7Reset& reset_;
  IIntelGen7ResetHooks& reset_hooks_;
  IIntelGen7HangHooks& hooks_;
  EngineState engines_[kEngineCount];
  UniquePointer<Gen7HangReport> report_;   // the kept report (item 6), freed by clear_report()
  Gen7ErrorState scratch_;               // a capture that is not kept (still needed for the clearing)
  Gen7HangCounters counters_;
  bool lost_ = false;
};

}  // namespace hardware::intel_gen7
