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

// One command streamer of a Gen4/G4X/Ironlake device, brought up, stopped and inspected exactly as docs/Hardware/Intel/Gen4Gen5.md 7.3
// and 10.6 say. The software ring (free space, wrap, padding) is the MemoryAndSubmission library's IntelMemRing; this class is the register
// side. Why not IntelMemRingEngine::start: 7.3 differs from the library's generic sequence (HEAD is set to TAIL when stopping, HWSTAM is
// 0xFFFFFFFD on the render ring and not written on the video ring, HEAD is read once before START, only CTL's valid bit is polled, the
// ring stop polls MODE_IDLE 1 ms and then 100 ms and accepts an empty ring, the reset path retries the HEAD clear for 20 ms).
//
// Bring-up (7.3):
//   1  Clear: HEAD = current TAIL, read HEAD; CTL = 0, read CTL; HEAD = 0; TAIL = 0; HEAD bits 20:2 must read 0 (reset path: the
//      clearing is retried for up to 20 ms).
//   2  Status page: 965G/965GM HWS_PGA (0x2080) = phys bits 31:12 | phys bits 35:32 in 7:4; G4X/ILK base + 0x80 = GGTT address, read back.
//   3  Render ring only: HWSTAM (0x2098) = 0xFFFFFFFD.
//   4  Read HEAD (posting).  5  START = ring GGTT address.
//   6  HEAD = start offset, repeated for up to 50 ms until it reads back.  7  TAIL = the same; HEAD != TAIL fails.
//   8  CTL = (bytes - 4096) | 1; poll CTL bit 0 up to 5 ms.  9  MI_MODE masked clear of STOP_RING, posting read.
//   10 TAIL = the real tail if commands were queued.
//
// Not synchronized: the device's submission path owns the engine.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen4 {

using intel_mem::MemStatus;

struct EngineStart {
  uint32_t ring_bytes = 0;       // a power-of-two page count, 4 KiB to 2 MiB
  uint32_t ring_ggtt = 0;        // page aligned
  uint32_t head = 0;             // the offset to resume from (0 on a fresh ring), qword aligned
  uint32_t tail = 0;             // the real tail (equal to head for an empty ring)
  uint64_t status_page = 0;      // 965G/965GM: physical address of a DMA page below 64 GiB; G4X/ILK: GGTT address
  bool reset_path = false;       // step 1 is retried for 20 ms (after a reset, where G45 often fails to clear HEAD at once)
};

// What the registers held when a step failed (7.3 step 8 asks for CTL, HEAD, TAIL and START).
struct EngineDiagnosis {
  uint8_t failed_step = 0;       // 0: none
  uint32_t ctl = 0, head = 0, tail = 0, start = 0;
};

// The registers 10.6 captures before a reset.
struct HangCapture {
  uint32_t ipeir = 0, ipehr = 0, instdone = 0, instdone1 = 0, instps = 0, acthd = 0, bbaddr = 0, eir = 0, pgtbl_er = 0;
  uint32_t head = 0, tail = 0, ctl = 0;
};

class IntelGen4Engine {
 public:
  static constexpr uint64_t kPollUs = 10;
  static constexpr uint64_t kClearRetryUs = 20'000;    // reset path, step 1
  static constexpr uint64_t kHeadRetryUs = 50'000;     // step 6
  static constexpr uint64_t kValidTimeoutUs = 5'000;   // step 8
  static constexpr uint64_t kIdleBusyUs = 1'000;       // stop: "about 1 ms (busy)"
  static constexpr uint64_t kIdleSleepUs = 100'000;    // stop: "then up to 100 ms more"
  static constexpr uint32_t kRenderHwstam = 0xFFFFFFFDu;

  IntelGen4Engine(IntelGen4Mmio& mmio, Group group, Engine engine);

  // False if the engine does not exist on the group (video before G4X).
  bool present() const { return present_; }
  uint32_t base() const { return base_; }
  Engine engine() const { return engine_; }

  // 7.3 steps 1 to 10. BadArgument for a ring or page against the document, Unsupported for a missing engine, Timeout when a step does
  // not take (diagnosis() names it and holds the registers), Dead when the device answers all-ones.
  [[nodiscard]] MemStatus start(const EngineStart& start);
  // Stops a running ring (7.3, last paragraph) and clears it (step 1, `reset_path` as for start). `*idle_timeout` (may be null): the idle
  // bit stayed clear on a ring that was not empty (a hung ring; the clear is still done).
  [[nodiscard]] MemStatus stop(bool reset_path, bool* idle_timeout = nullptr);
  // Step 1 alone.
  [[nodiscard]] MemStatus clear(bool reset_path);
  // Writing TAIL starts execution (10.3). The tail is qword aligned and inside the 2 MiB field.
  [[nodiscard]] MemStatus write_tail(uint32_t tail);

  uint32_t head() { return mmio_.read32(base_ + 0x34) & 0x001FFFFCu; }
  uint32_t acthd() { return mmio_.read32(base_ + 0x74); }
  // RING_CTL bit 11: stuck in MI_WAIT_FOR_EVENT.
  bool ring_wait() { return (mmio_.read32(base_ + 0x3C) & (1u << 11)) != 0; }
  // 10.6: writes CTL back with bit 11 set (the PRM's release of the wait). `*released`: the bit was set and the write was made.
  [[nodiscard]] MemStatus release_ring_wait(bool* released);
  // 10.6: the registers to record before a reset (IPEIR_I965 ... and the ring's HEAD/TAIL/CTL).
  HangCapture capture();

  const EngineDiagnosis& diagnosis() const { return diagnosis_; }

 private:
  [[nodiscard]] MemStatus clear_once(bool* cleared);
  [[nodiscard]] MemStatus fail(uint8_t step, MemStatus status);

  IntelGen4Mmio& mmio_;
  Group group_;
  Engine engine_;
  uint32_t base_ = 0;
  bool present_ = false;
  EngineDiagnosis diagnosis_;
};

}  // namespace hardware::intel_gen4
