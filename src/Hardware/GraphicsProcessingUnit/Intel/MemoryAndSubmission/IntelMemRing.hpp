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

// Ring-buffer submission (docs/Hardware/Intel/MemoryAndSubmission.md 10.1, 10.2, 10.2.1):
//
//  - IntelMemRing: the software side of one ring: free space ((HEAD - TAIL - 64) mod size), reservations padded to 8 bytes, the wrap with
//    MI_NOOP so that no command straddles the end, and the i830/i845G rule that the last 128 bytes are never used for commands;
//  - IntelMemRingEngine: an engine's bring-up in ring-buffer mode (the nine steps of 10.1 with their timeouts, physical or GGTT status
//    page), the gen 6 video-decode tail handshake, and the semaphore mailbox reset;
//  - the ring-mode request (flush, batch, flush, sequence number, user interrupt), the legacy MI_SET_CONTEXT switch of gen 4 to 7 and its
//    image sizes, and the gen 6/7 inter-engine semaphores.
//
// Execlist engines also start through IntelMemRingEngine's status-page helpers; the execlist parts are in IntelMemExeclist.hpp.
//
// IntelMemRing is not synchronized: the engine's submission path owns it (one writer). IntelMemRingEngine takes the forcewake wells it needs.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;

// ---------------------------------------------------------------- the ring buffer

class IntelMemRing {
 public:
  static constexpr uint32_t kMinSize = 4096;
  static constexpr uint32_t kMaxSize = 2u << 20;
  static constexpr uint32_t kReserve = 64;        // one cache line between TAIL and HEAD
  static constexpr uint32_t kI830Unused = 128;    // i830, i845G: the last two cache lines
  static constexpr uint32_t kHeadMask = 0x001FFFFC;   // RING_HEAD bits 20:2
  static constexpr uint32_t kTailMask = 0x001FFFF8;   // RING_TAIL bits 20:3

  // `memory` is the CPU's view of the ring (`size` bytes: 4 KiB to 2 MiB, a multiple of 4 KiB), `ggtt` its GGTT address (page aligned,
  // below 4 GiB). The ring starts empty at offset 0. `clean_writes`: write the CPU cache lines of each reservation back on commit (memory
  // the GPU does not snoop).
  [[nodiscard]] MemStatus init(ArrayView<uint32_t> memory, uint64_t ggtt, const IntelMemDevice& device, bool clean_writes = true);

  uint32_t size() const { return size_; }
  uint64_t ggtt() const { return ggtt_; }
  uint32_t head() const { return head_; }
  uint32_t tail() const { return tail_; }
  // The last offset at which a command may end (size, or size - 128 on i830/i845G).
  uint32_t usable_end() const { return usable_end_; }
  // RING_CTL's value for this ring: (size - 4096) | 1 (10.1 step 7).
  uint32_t control_value() const { return (size_ - 4096) | 1u; }

  // A new HEAD from the hardware (RING_HEAD; the wrap count in bits 31:21 and bits 1:0 are dropped) or from a retired request's recorded
  // position. BadArgument if it is outside the ring or not 4-byte aligned.
  [[nodiscard]] MemStatus set_head(uint32_t head);
  void set_head_from_register(uint32_t ring_head) { (void)set_head(ring_head & kHeadMask); }
  // Both pointers to `offset` (8-byte aligned): after an engine reset, or when the ring is (re)started.
  [[nodiscard]] MemStatus reset(uint32_t offset = 0);

  // Bytes that may be written before TAIL would come within 64 bytes of HEAD.
  uint32_t space() const;

  // Reserves `dwords` (rounded up to an even count) at TAIL. If they would pass usable_end(), the rest of the ring is filled with MI_NOOP and
  // the reservation starts at 0. NoSpace if HEAD is too close (retire requests and set_head() first; nothing was changed); BadArgument if
  // the request can never fit. `*writer` covers the reservation.
  [[nodiscard]] MemStatus begin(uint32_t dwords, IntelMemCommandWriter* writer);
  // Ends the reservation: the dwords the writer left are filled with MI_NOOP and TAIL moves past it. BadArgument (nothing moves, the
  // reservation is dropped) if the writer overflowed or is not the one begin() gave.
  [[nodiscard]] MemStatus commit(IntelMemCommandWriter& writer);
  // Drops an open reservation (its dwords and a wrap fill stay as MI_NOOP; TAIL does not move past them).
  void abandon();
  bool reserving() const { return reserved_ != 0; }
  // Offset of the reservation that begin() last returned.
  uint32_t reservation_offset() const { return reserved_at_; }

  ArrayView<uint32_t> memory() const { return memory_; }

 private:
  ArrayView<uint32_t> memory_;
  uint64_t ggtt_ = 0;
  uint32_t size_ = 0;
  uint32_t usable_end_ = 0;
  uint32_t head_ = 0;
  uint32_t tail_ = 0;
  uint32_t reserved_ = 0;        // bytes of the open reservation
  uint32_t reserved_at_ = 0;
  bool clean_ = true;
};

// ---------------------------------------------------------------- engine bring-up (10.1) and tail writes

struct RingStart {
  EngineClass engine_class = EngineClass::Render;
  uint8_t instance = 0;
  uint32_t ring_size = 0;        // bytes
  uint64_t ring_ggtt = 0;        // RING_START
  uint32_t head = 0;             // the offset to start at (10.1 step 6)
  uint32_t tail = 0;             // the real tail (step 9); equal to head for an empty ring
  uint64_t status_page = 0;      // bus address (physical status page) or GGTT address, page aligned
  // Gen 6 and 7 with an aliasing PPGTT: the directory value for RING_PP_DIR_BASE (step 5, 9.3.1 step 3).
  bool load_directory = false;
  uint32_t directory_base = 0;
};

class IntelMemRingEngine {
 public:
  static constexpr uint32_t kStopRing = 1u << 8, kModeIdle = 1u << 9;
  static constexpr uint64_t kIdleTimeoutUs = 1'000;
  static constexpr uint64_t kInstpmTimeoutUs = 2'000;
  static constexpr uint64_t kHeadTimeoutUs = 50'000;
  static constexpr uint64_t kStartTimeoutUs = 5'000;
  static constexpr uint64_t kBsdWakeTimeoutUs = 1'000;
  static constexpr uint64_t kPollUs = 10;
  static constexpr uint32_t kPsmiSleepMessageDisable = 1u << 0, kPsmiSleepIndicator = 1u << 3;
  static constexpr uint32_t kRingWaitSemaphore = 1u << 10;   // RING_CTL: stopped in MI_SEMAPHORE_MBOX

  explicit IntelMemRingEngine(IntelMemUncore& uncore);

  // The register that takes the engine's status page (10.1 step 2, 5.1): HWS_PGA for a physical page, the fixed gen 7 addresses, base +
  // 0x2080 for gen 6 video and blitter, otherwise base + 0x80. False if the engine does not exist.
  [[nodiscard]] bool status_page_register(EngineClass engine_class, uint32_t instance, uint32_t* offset) const;
  // The value for HWS_PGA of a physical status page: the address with bits 35:32 in bits 7:4 from gen 4. False if it does not fit.
  [[nodiscard]] bool physical_status_page_value(uint64_t bus, uint32_t* value) const;

  // Brings one engine up in ring-buffer mode (10.1 steps 1 to 9). Timeout if the engine does not stop (HEAD not 0 after step 1), HEAD does
  // not take its value within 50 ms, the TLB flush does not end within 2 ms, or RING_CTL/RING_START do not read back within 5 ms; Dead if
  // the device answers all-ones; BadArgument for a ring or page the document does not allow; Unsupported for a missing engine.
  [[nodiscard]] MemStatus start(const RingStart& start);
  // Whether the step 1 idle wait ran out during the last start() (the document does not make it fatal; HEAD decides).
  bool last_idle_timeout() const { return idle_timeout_; }

  // Writes RING_TAIL (ring-buffer mode). On Sandy Bridge's video-decode engine with the wake handshake of 10.1 (sleep message disable,
  // RNCID, wait for the sleep indicator up to 1 ms, tail, read back, re-enable). Timeout only for the handshake's wait (the tail is written).
  [[nodiscard]] MemStatus write_tail(EngineClass engine_class, uint32_t instance, uint32_t tail);

  // 10.2.1 step 3: when the sequence numbers restart (start, resume, wrap), RING_SYNC_0..2 of the engine are cleared. Gen 6 and 7 only.
  [[nodiscard]] MemStatus reset_semaphores(EngineClass engine_class, uint32_t instance);
  // RING_CTL bit 10: the engine is stopped in a semaphore wait.
  [[nodiscard]] MemStatus waiting_on_semaphore(EngineClass engine_class, uint32_t instance, bool* waiting);

  // 10.2: the size of the render engine's legacy context image (gen 4 to 7). Unsupported on gen 2/3 (no hardware contexts) and gen 8+.
  [[nodiscard]] MemStatus legacy_context_size(uint32_t* bytes);

 private:
  [[nodiscard]] MemStatus base_of(EngineClass engine_class, uint32_t instance, uint32_t* base) const;

  IntelMemUncore& uncore_;
  bool idle_timeout_ = false;
};

// ---------------------------------------------------------------- ring-mode requests (10.1)

struct RingRequest {
  // The flush/invalidate before the batch and the flush after it, from the per-generation recipe (10.1: MI_FLUSH on gen 2 to 5,
  // PIPE_CONTROL on the render engine and MI_FLUSH_DW on the others from gen 6). May be empty.
  ArrayView<const uint32_t> flush_before;
  ArrayView<const uint32_t> flush_after;
  uint64_t batch = 0;            // the user batch's address
  BatchMode mode = BatchMode::User;
  uint32_t sequence_offset = 0;  // byte offset of the sequence-number slot in the engine's status page
  uint32_t sequence = 0;
  // Gen 6/7 semaphores: written by IntelMemSemaphores::emit_signals before the store (10.2.1 step 1), may be empty.
  ArrayView<const uint32_t> signals;
};

// The dwords a ring-mode request takes (8-byte padded).
uint32_t ring_request_dwords(const IntelMemDevice& device, const RingRequest& request);
// Emits one request (10.1): flush, MI_BATCH_BUFFER_START, flush, the semaphore signals, MI_STORE_DWORD_INDEX of the sequence number,
// MI_USER_INTERRUPT, padded to an even dword count. A context switch (10.2) goes before it.
[[nodiscard]] MemStatus emit_ring_request(const IntelMemDevice& device, const RingRequest& request, IntelMemCommandWriter& w);

// Whether sequence number `seen` (read from the status page) has reached `wanted`, across the 32-bit wrap.
inline bool sequence_passed(uint32_t seen, uint32_t wanted) { return static_cast<int32_t>(seen - wanted) >= 0; }

// ---------------------------------------------------------------- legacy hardware contexts (10.2)

struct LegacyContextSwitch {
  uint64_t image = 0;              // GGTT address of the new context's image (page aligned)
  bool restore_inhibit = false;    // first use: start from the current state
  bool force_restore = false;
  bool save_extended = false;      // bit 3 (Haswell: resource-streamer state)
  bool restore_extended = false;   // bit 2
  // 10.2 step 2: reload the aliasing PPGTT's directory.
  bool reload_directory = false;
  uint32_t directory_base = 0;
  // A GGTT address the switch may write a dword to (step 2 and Haswell step 5).
  uint64_t scratch = 0;
  // Step 1 (render flush) and the invalidating flush after a directory reload: per-generation recipes, may be empty.
  ArrayView<const uint32_t> flush;
  ArrayView<const uint32_t> invalidate;
  // Haswell: the bases of every engine other than render, for the RING_PSMI_CTL writes of steps 3 and 5.
  ArrayView<const uint32_t> other_engines;
};

// Emits the switch sequence of 10.2 for the render engine (gen 4 to 7). Unsupported elsewhere; BadArgument for a missing scratch address.
[[nodiscard]] MemStatus emit_legacy_context_switch(const IntelMemDevice& device, const LegacyContextSwitch& sw, IntelMemCommandWriter& w);
uint32_t legacy_context_switch_dwords(const IntelMemDevice& device, const LegacyContextSwitch& sw);
// The image size from CXT_SIZE (gen 4/5), its fields (gen 6), GEN7_CXT_SIZE (Ivy Bridge, Valleyview); Haswell is fixed at 17 pages.
// Returns 0 on gen 2/3 and gen 8+.
uint32_t legacy_context_size_from(const IntelMemDevice& device, uint32_t register_value);

// ---------------------------------------------------------------- inter-engine semaphores (10.2.1)

enum class SemaphoreEngine : uint8_t { Render = 0, Video = 1, Blitter = 2, VideoEnhance = 3 };
inline constexpr uint32_t kSemaphoreEngines = 4;

class IntelMemSemaphores {
 public:
  explicit IntelMemSemaphores(const IntelMemDevice& device) : device_(device) {}

  // Whether the engine takes part on this platform (render, video, blitter on gen 6 and 7; video enhance on Haswell).
  bool present(SemaphoreEngine engine) const;
  // The MMIO address of the mailbox register of `waiter` that `signaller` writes (the RING_SYNC_n table). False if either is missing.
  [[nodiscard]] bool mailbox(SemaphoreEngine waiter, SemaphoreEngine signaller, uint32_t* offset) const;
  // The register-select value of MI_SEMAPHORE_MBOX for `waiter` waiting on `signaller` (the select table). False if missing (Sandy Bridge
  // render has no video-enhance select).
  [[nodiscard]] bool select(SemaphoreEngine waiter, SemaphoreEngine signaller, uint32_t* value) const;

  // Step 1: for every other present engine, MI_LOAD_REGISTER_IMM of its mailbox for `signaller` with `sequence`.
  [[nodiscard]] MemStatus emit_signals(SemaphoreEngine signaller, uint32_t sequence, IntelMemCommandWriter& w) const;
  uint32_t signal_dwords(SemaphoreEngine signaller) const;
  // Step 2: `waiter` waits until `signaller`'s mailbox passes `sequence` - 1, then MI_NOOP (4 dwords). `wrapped`: the sequence numbers wrapped
  // since, so the wait is replaced by four MI_NOOP and the caller waits on the CPU.
  [[nodiscard]] MemStatus emit_wait(SemaphoreEngine waiter, SemaphoreEngine signaller, uint32_t sequence, bool wrapped, IntelMemCommandWriter& w) const;
  static constexpr uint32_t kWaitDwords = 4;

  static uint32_t base_of(SemaphoreEngine engine);

 private:
  IntelMemDevice device_;
};

}  // namespace hardware::intel_mem
