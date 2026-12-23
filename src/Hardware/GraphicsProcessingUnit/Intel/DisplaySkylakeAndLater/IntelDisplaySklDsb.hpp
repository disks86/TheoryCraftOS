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

// The Display State Buffer, version 12+ (docs/Hardware/Intel/DisplaySkylakeAndLater.md 10.1 and 12.16.2):
//
//   DsbBuffer                   builds one instruction buffer in GGTT-mapped memory the caller owns: MMIO writes (with byte enables),
//                               indexed writes (LUT data ports), waits (µs, vblanks, scan-line windows), polls (with the POLLMASK and
//                               POLLFUNC writes and 5 NOOPs before them), the programming interrupt, non-posted sections (DSB_CTRL
//                               NON_POSTED from the buffer and 4 NOOPs), GOSUB on version 30+ (with Wa_16024917128's placement), and the
//                               zero padding to 64 bytes. Every instruction is 8 bytes, little endian. A failed emit (no room, a
//                               register beyond [19:0], a field that does not fit) marks the buffer failed and writes nothing more.
//   IntelDisplaySklDsbEngine    one DSB engine (pipe, id 0-2): the start order of 10.1 (BUSY clear, CTRL, CHICKEN, INTERRUPT, PMCTRL,
//                               HEAD, TAIL), the 1 ms wait with HALT on a time-out, the error bits of DSB_INTERRUPT.
//
// Scan-line values are the hardware scan-line counter's (the PIPEDSL numbering of 12.1.3), not the mode's line numbers.
//
// Not synchronised: a buffer and an engine belong to their pipe's commit.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

inline constexpr uint32_t kDsbEnginesPerPipe = 3;
inline constexpr uint32_t kDsbAlignment = 64;      // head, tail and buffer length (10.1, 12.16.2)
inline constexpr uint32_t kDsbInstructionBytes = 8;
inline constexpr uint32_t kDsbRegisterLimit = 1u << 20;   // dword 1 [19:0]

enum class DsbOpcode : uint8_t {
  Noop = 0x0, Write = 0x1, WaitUsec = 0x2, WaitScanline = 0x3, WaitVblanks = 0x4, WaitDslIn = 0x5, WaitDslOut = 0x6, Interrupt = 0x7,
  IndexedWrite = 0x9, Poll = 0xA, Gosub = 0xC,
};

[[nodiscard]] constexpr bool dsb_supported(const DisplayInfo& info) { return info.version >= 12; }

// The memory of one buffer: a CPU view (write-combined) and the GGTT address the engine fetches it from. The view's length is a
// multiple of 64 bytes and the GGTT address 64-byte aligned (12.16.2); the family unit allocates and maps it.
struct DsbMemory {
  ByteView cpu;
  uint64_t ggtt = 0;
};

enum class DsbError : uint8_t { None, BadMemory, Unsupported, NoRoom, BadRegister, BadArgument, NotFinished };
const char* dsb_error_name(DsbError error);

class DsbBuffer {
 public:
  // `pipe` and `id` name the engine that will run the buffer (its own DSB_CTRL, POLLMASK and POLLFUNC are written from the buffer).
  DsbBuffer(const DisplayInfo& info, uint8_t pipe, uint8_t id, DsbMemory memory);

  // Back to empty (the memory is kept).
  void reset();

  // MMIO write of all four bytes.
  void write(uint32_t reg, uint32_t value) { write_bytes(reg, 0xF, value); }
  // MMIO write of the bytes whose bit is set in `byte_enables` (bit 0 = byte 0).
  void write_bytes(uint32_t reg, uint8_t byte_enables, uint32_t value);
  // Indexed write: `values` one after another to `reg` (a LUT data port). At least one value.
  void indexed_write(uint32_t reg, ArrayView<const uint32_t> values);
  // Waits `us` microseconds (the instruction holds us + 1, 10.1).
  void wait_us(uint32_t us);
  void wait_vblanks(uint32_t count);
  // Waits while the hardware scan line is inside (outside) [lower, upper]; each below 2^20.
  void wait_scanline_in(uint32_t lower, uint32_t upper) { wait_window(DsbOpcode::WaitDslIn, lower, upper); }
  void wait_scanline_out(uint32_t lower, uint32_t upper) { wait_window(DsbOpcode::WaitDslOut, lower, upper); }
  // Raises DSB_PROG_INT_STATUS.
  void interrupt();
  // Polls `reg` until (reg & mask) == value: DSB_POLLMASK = mask and DSB_POLLFUNC = enable | wait | count from the buffer, 5 NOOPs, the
  // poll. `wait` and `count` are the 8-bit DSB_POLLFUNC fields (time between reads, number of reads).
  void poll(uint32_t reg, uint32_t mask, uint32_t value, uint8_t wait, uint8_t count);
  // A section in which each write completes before the next: DSB_CTRL = ENABLE | NON_POSTED, 4 NOOPs ... DSB_CTRL = ENABLE.
  void non_posted_begin();
  void non_posted_end();
  // Version 30+: runs `sub` (a finished buffer of the same engine) and comes back. Wa_16024917128: never in quadword slot 6 or 7 of
  // a 64-byte line (NOOPs up to the next line first), and NOOPs for the rest of its line.
  void gosub(const DsbBuffer& sub);
  void noops(uint32_t count);

  // Pads with zeros (NOOPs) to a multiple of 64 bytes. After this, tail() is valid and nothing more may be emitted until reset().
  [[nodiscard]] bool finish();

  bool ok() const { return error_ == DsbError::None; }
  DsbError error() const { return error_; }
  bool finished() const { return finished_; }
  uint8_t pipe() const { return pipe_; }
  uint8_t id() const { return id_; }
  uint64_t head() const { return memory_.ggtt; }
  // The GGTT address after the last instruction (64-byte aligned once finished).
  uint64_t tail() const { return memory_.ggtt + position_; }
  uint32_t used_bytes() const { return position_; }
  // The instructions written so far.
  ConstByteView contents() const { return ConstByteView(memory_.cpu.data(), position_); }

 private:
  void emit(uint32_t dword0, uint32_t dword1);
  void emit_raw(uint32_t dword);
  void wait_window(DsbOpcode opcode, uint32_t lower, uint32_t upper);
  [[nodiscard]] bool can_emit(uint64_t bytes);
  [[nodiscard]] bool register_ok(uint32_t reg);
  void fail(DsbError error) {
    if (error_ == DsbError::None) error_ = error;
  }

  DisplayInfo info_;
  uint8_t pipe_, id_;
  DsbMemory memory_;
  uint32_t position_ = 0;
  DsbError error_ = DsbError::None;
  bool finished_ = false;
};

struct DsbStartOptions {
  bool wait_for_vblank = false;   // DSB_CTRL [28]: start at the next vblank
  // DSB_CHICKEN for a pipe whose timing generator is VRR: wait for the safe window and not for vblank, for DSB_CTRL and for the
  // instructions (the four CTRL/INST bits of the companion).
  bool vrr_safe_window = false;
  bool skip_waits = false;        // DSB_CHICKEN [23]
};

enum class [[nodiscard]] DsbStatus : uint8_t {
  Ok, Unsupported, BadEngine, NotFinished, Busy, Timeout, PollError, ResponseTimeout, GttFault, AtsFault, DeviceNotAnswering,
};
const char* dsb_status_name(DsbStatus status);

class IntelDisplaySklDsbEngine {
 public:
  static constexpr uint64_t kWaitTimeoutUs = 1000;   // 10.1 (Linux 1 ms)
  static constexpr uint64_t kPollIntervalUs = 10;

  IntelDisplaySklDsbEngine(driver::IRegisterSpace& registers, const DisplayInfo& info, driver::ITimeSource& time, uint8_t pipe, uint8_t id)
      : r_(registers), info_(info), time_(time), pipe_(pipe), id_(id) {}

  // 10.1 start: the buffer must be finished, belong to this engine and the engine must be idle.
  [[nodiscard]] DsbStatus start(const DsbBuffer& buffer, const DsbStartOptions& options);
  // Waits for BUSY to clear (1 ms; on a time-out ENABLE | HALT), then DSB_CTRL = 0 and the interrupt status cleared. The first error
  // bit found in DSB_INTERRUPT decides the result.
  [[nodiscard]] DsbStatus wait();
  // start() then wait().
  [[nodiscard]] DsbStatus run(const DsbBuffer& buffer, const DsbStartOptions& options);
  [[nodiscard]] bool busy();
  // The interrupt half (DE pipe DSB bit): reads and clears DSB_INTERRUPT's status; the status the bits mean (Ok for programming done
  // alone).
  [[nodiscard]] DsbStatus take_interrupt(bool* programming_done);
  bool running() const { return running_; }

 private:
  [[nodiscard]] bool valid_engine() const;
  [[nodiscard]] static DsbStatus status_of(uint32_t interrupt);

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  driver::ITimeSource& time_;
  uint8_t pipe_, id_;
  bool running_ = false;
};

}  // namespace hardware::intel_display_skl
