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

// Flip queues of the pipe DMC, version 20+ (docs/Hardware/Intel/DisplaySkylakeAndLater.md 10.2): the pipe DMC runs DSB buffers
// (IntelDisplaySklDsb.hpp) at presentation time stamps.
//
//   flip_queue_usable        when the queues may be used (version 20, or 30+ with the VRR timing generator always on; DMC loaded)
//   flip_queue_timing        the execution time and trigger line of the enable step
//   IntelDisplaySklFlipQueue one pipe's five queues (plane 1-3, general, fast) in pipe DMC memory: reset, enable (scan-line compare,
//                            the version 30+ firmware variables, the pipe DMC event), queueing an entry (full check, time stamp,
//                            preempt, the entry dwords per version, the atomic tails, the DMC wake), disable, interrupts
//   flip_queue_dsb_prologue / _epilogue   Wa_18034343758 in the DSB buffers a queue runs
//
// Not synchronised: a pipe's queues belong to its commits.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDmc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

enum class FlipQueueId : uint8_t { Plane1, Plane2, Plane3, General, Fast, Count };

// Where a queue lives and how its entries look (10.2).
struct FlipQueueLayout {
  uint32_t memory_offset;    // from the pipe DMC payload's load address
  uint8_t entries;           // 16 (plane queues) or 8
  uint8_t entry_dwords;      // 4 or 6
  uint32_t hp, tp, chp;      // pipe A registers (+ 0x400 per pipe)
};
[[nodiscard]] const FlipQueueLayout& flip_queue_layout(FlipQueueId queue);

// Pipe DMC events that wake the queue (8.4 / 10.2).
inline constexpr uint32_t kPipeDmcEventScanlineInRange = 0x2D;   // version 20
inline constexpr uint32_t kPipeDmcEventFullFlipQueueWake = 0x2B; // version 30+
// Firmware variables in pipe DMC memory (version 30+).
inline constexpr uint32_t kFlipQueueVarLinesOffset = 0x6B8;
inline constexpr uint32_t kFlipQueueVarDsbTimeOffset = 0x6C0;
inline constexpr uint32_t kFlipQueueDsbExecutionUs = 100;

[[nodiscard]] bool flip_queue_usable(const DisplayInfo& info, bool dmc_loaded, bool vrr_timing_generator_always);

struct FlipQueueTimingInput {
  uint32_t cdclk_khz = 0;
  uint32_t sagv_block_us = 0;      // SAGV block time (12.9.4), 0 without SAGV
  uint32_t pixel_clock_khz = 0;    // the pipe's mode
  uint32_t htotal = 0;
  uint32_t vblank_start = 0;       // hardware scan line of the vertical blank start
};
struct FlipQueueTiming {
  uint32_t execution_us = 0;       // 100 + ceil(cdclk x f / 540000) + SAGV block
  uint32_t lines = 0;              // execution_us in scan lines (rounded up)
  uint32_t trigger_line = 0;       // vblank start - lines
};
// False when the mode cannot fit the execution time before vblank (or an input is 0).
[[nodiscard]] bool flip_queue_timing(const DisplayInfo& info, const FlipQueueTimingInput& input, FlipQueueTiming* out);

// One DSB buffer a queue entry runs.
struct FlipQueueDsb {
  uint32_t head = 0;               // GGTT address
  uint32_t size_bytes = 0;         // 0 = none (the second buffer of a general/fast entry)
  uint8_t engine = 0;              // DSB id
};
// The buffer of a finished DsbBuffer.
[[nodiscard]] bool flip_queue_dsb_of(const DsbBuffer& buffer, FlipQueueDsb* out);

struct FlipQueueEntry {
  uint32_t delay = 0;              // presentation time relative to the current FPQ_TS
  FlipQueueDsb first;
  FlipQueueDsb second;             // general and fast queues only
  bool interrupt = false;          // interrupt when executed
  bool need_push = false, block_push = false;   // version 30+
};

enum class [[nodiscard]] FlipQueueStatus : uint8_t { Ok, Unsupported, NotEnabled, BadTiming, Full, BadEntry, PreemptTimeout, NoDmc, DeviceNotAnswering };
const char* flip_queue_status_name(FlipQueueStatus status);

struct FlipQueueInterrupt {
  bool programming_done = false, error = false, gtt_fault = false, ats_fault = false;
};

class IntelDisplaySklFlipQueue {
 public:
  static constexpr uint64_t kPreemptIntervalUs = 10;

  // `load_address` is the pipe DMC program's start (DmcProgram::start); `events` enables the pipe DMC event (the DMC loader).
  IntelDisplaySklFlipQueue(driver::IRegisterSpace& registers, const DisplayInfo& info, driver::ITimeSource& time, IDmcEventControl& events,
                           uint8_t pipe, uint32_t load_address)
      : r_(registers), info_(info), time_(time), events_(events), pipe_(pipe), load_(load_address) {}

  // 10.2 reset, with the pipe disabled.
  [[nodiscard]] FlipQueueStatus reset();
  [[nodiscard]] FlipQueueStatus enable(const FlipQueueTimingInput& input);
  [[nodiscard]] FlipQueueStatus queue(FlipQueueId queue, const FlipQueueEntry& entry);
  [[nodiscard]] FlipQueueStatus disable();
  // Reads and clears PIPEDMC_INTERRUPT.
  [[nodiscard]] bool take_interrupt(FlipQueueInterrupt* out);
  bool enabled() const { return enabled_; }
  const FlipQueueTiming& timing() const { return timing_; }
  uint8_t tail(FlipQueueId queue) const { return queue < FlipQueueId::Count ? tails_[uint32_t(queue)] : 0; }

 private:
  [[nodiscard]] bool valid() const;
  [[nodiscard]] FlipQueueStatus preempt();
  void write_tails();
  uint32_t pipe_reg(uint32_t pipe_a) const { return pipe_a + 0x400u * pipe_; }
  uint32_t event_id() const { return info_.version >= 30 ? kPipeDmcEventFullFlipQueueWake : kPipeDmcEventScanlineInRange; }

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  driver::ITimeSource& time_;
  IDmcEventControl& events_;
  uint8_t pipe_;
  uint32_t load_;
  bool enabled_ = false;
  FlipQueueTiming timing_;
  uint8_t tails_[uint32_t(FlipQueueId::Count)] = {};
};

// Wa_18034343758 (16.2): the buffers a queue runs wait 2 µs before their writes and end by writing 0 to PIPEDMC_CTL. Nothing where the
// workaround does not apply.
void flip_queue_dsb_prologue(const DisplayInfo& info, DsbBuffer& buffer);
void flip_queue_dsb_epilogue(const DisplayInfo& info, DsbBuffer& buffer);

}  // namespace hardware::intel_display_skl
