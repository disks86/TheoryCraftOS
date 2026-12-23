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

// The vendor driver's optional front ends and fences (GCSeries.md section 10 "Front-end commands" (WAIT_FENCE, fence out), "Other front
// ends", section 13 "Vector graphics (PIPE_VG)", section 14):
//
//   64-bit fences (FENCE_64BIT)    a pipe writes a 64-bit value to memory when it reaches the fence-out states (3D: GL_FENCE_OUT_*, BLT:
//                                  BLT_FENCE_OUT_* inside the BLT_ENABLE bracket); WAIT_FENCE makes the FE wait until such a value has
//                                  reached a reference ("greater or equal", the only mode in use).
//   asynchronous BLT FE (ASYNC_BLT) a second, BLT-only command fetcher fed with {start, end} descriptors through FE_DESC_START/END; its events
//                                  arrive in HI_BLT_INTR; FE_DESC_AVAIL counts the free descriptors and is refreshed by that read.
//   multi-channel FE (MCFE)        instead of WAIT/LINK, each channel has a ring of 512 {start, end} descriptors (and channels other than 0 a
//                                  priority ring too) with hardware read and driver write pointers; streams use opcode 0x16 for events and
//                                  semaphores.
//   FE20 (GC355 VG core)           the VG core's own front end: 8-byte commands with the opcode in bits 31:28, started through 0x500/0x504,
//                                  its own reset sequence, VG event sources.
//
// None of these are used by the open drivers; they are documented from galcore only (section 19). Every class here works on registers through
// VivGcHardware and on memory the caller owns; waits go through the ITimeSource. Not synchronized: the owner (the core) serializes all calls,
// and nothing here runs in an interrupt routine except where a comment says so.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::viv_gc {

// --- 64-bit fences (I1) -------------------------------------------------------------------------------------------------------------------

// An 8-byte fence word in memory the GPU writes, seen from the CPU. The device writes it whole; the CPU reads it after invalidating its line.
class VivGcFence64 {
 public:
  // `word` is one 8-byte aligned 64-bit word of DMA memory, reached by the GPU at `gpu_address` (8-byte aligned). False: wrong size or
  // misaligned (nothing changed).
  [[nodiscard]] bool attach(ArrayView<uint64_t> word, uint32_t gpu_address);
  bool attached() const { return !word_.empty(); }
  uint32_t gpu_address() const { return gpu_address_; }
  // The value the GPU wrote last (0 before attach()).
  uint64_t read() const;
  // Sets the value from the CPU (the starting value, or after a reset) and writes it back for the device.
  void reset(uint64_t value);

 private:
  ArrayView<uint64_t> word_;
  uint32_t gpu_address_ = 0;
};

// The 3D (in fact global, GL_*) fence out: GL_FENCE_OUT_ADDRESS, GL_FENCE_OUT_DATA_HIGH, GL_FENCE_OUT_DATA_LOW, the low word last.
// The writer fails for an address that is not 8-byte aligned.
void emit_fence_out(VivGcCommandWriter& writer, uint32_t fence_address, uint64_t value);
// The BLT fence out inside BLT_ENABLE = 1 ... 0: BLT_FENCE_OUT_ADDRESS, _DATA_HIGH, _DATA_LOW.
void emit_blt_fence_out(VivGcCommandWriter& writer, uint32_t fence_address, uint64_t value);
// FE_FENCE_WAIT_DATA_HIGH, FE_FENCE_WAIT_DATA_LOW (the reference), then WAIT_FENCE(wait_cycles, GE, fence_address): the FE goes on once the
// fence holds a value >= `value`. 3 units. The writer fails for a misaligned address or a WAITCOUNT above 0xFFFF.
void emit_wait_fence(VivGcCommandWriter& writer, uint32_t fence_address, uint64_t value, uint32_t wait_cycles);
inline constexpr uint32_t kFenceOutUnits = 3, kBltFenceOutUnits = 5, kWaitFenceUnits = 3;

// --- Asynchronous BLT front end (I2) ------------------------------------------------------------------------------------------------------

enum class FrontEndStatus : uint8_t {
  Done,
  NotSupported,   // the core does not have this front end
  NotReady,       // initialize()/program() was not called (or failed)
  BadBuffer,      // misaligned, empty, or running past 4 GiB
  BadChannel,     // MCFE: no such ring
  Busy,           // no free descriptor within the timeout
};
const char* front_end_status_name(FrontEndStatus status);

class VivGcAsyncBltFe {
 public:
  static constexpr uint32_t kInterruptEnable = 0x0D8;    // the async FE's interrupt enable (section 5): written 0xFFFFFFFF
  static constexpr uint32_t kPollUs = 10;
  // Units of what emit_event() and emit_fence() write.
  static constexpr uint32_t kEventUnits = 3;

  // Section 10 step 1: reads FE_DESC_AVAIL and enables the interrupts. NotSupported on a core without ASYNC_BLT (nothing written).
  [[nodiscard]] FrontEndStatus initialize(VivGcHardware& hardware);
  bool ready() const { return ready_; }
  // The free descriptors as last read.
  uint32_t available() const { return available_; }
  // Section 10 step 3 / section 14: FE_DESC_AVAIL is re-read after every read of HI_BLT_INTR (which updates it). Call from the deferred half
  // after the interrupt routine read the word.
  void refresh(VivGcHardware& hardware);

  // Section 10 step 2: waits (polling FE_DESC_AVAIL every kPollUs, for at most `timeout_us`) for a free descriptor, then queues
  // [gpu_address, gpu_address + bytes): FE_DESC_START, a barrier, FE_DESC_END. The buffer must already be written back.
  [[nodiscard]] FrontEndStatus submit(VivGcHardware& hardware, driver::ITimeSource& time, uint32_t gpu_address, uint32_t bytes,
                                      uint64_t timeout_us);
  uint64_t submitted() const { return submitted_; }

  // What the end of a buffer for this FE writes: its event (BLT_ENABLE = 1, GL_EVENT EVENT_ID | FROM_BLT, BLT_ENABLE = 0); the writer fails
  // for an event above 30 (HI_BLT_INTR has events 0..30).
  static void emit_event(VivGcCommandWriter& writer, uint32_t event);
  // The BLT fence out the 3D FE waits on with emit_wait_fence() (section 10 step 4).
  static void emit_fence(VivGcCommandWriter& writer, uint32_t fence_address, uint64_t value) { emit_blt_fence_out(writer, fence_address, value); }
  static constexpr uint32_t kMaxEvent = 30;

 private:
  uint32_t available_ = 0;
  uint64_t submitted_ = 0;
  bool ready_ = false;
};

// --- Multi-channel front end (I3) ---------------------------------------------------------------------------------------------------------

class VivGcMcfe {
 public:
  static constexpr uint32_t kDepthExponent = 9;
  static constexpr uint32_t kDescriptors = 1u << kDepthExponent;   // 512
  static constexpr uint32_t kRingBytes = kDescriptors * 8;         // 4 KiB
  static constexpr uint32_t kRingAlignment = 64;
  static constexpr uint32_t kMaxChannels = 64;                     // 0x2400 .. 0x24FC: 64 channels of one register each
  static constexpr uint32_t kPollUs = 10;
  // Register blocks (section 10 "Multi-channel front end"; section 5: 0x2400-0x2BFC), channel i at + 4i.
  static constexpr uint32_t kStandardAddress = 0x2400, kStandardDepth = 0x2500, kStandardWrite = 0x2600, kStandardRead = 0x2700;
  static constexpr uint32_t kPriorityAddress = 0x2800, kPriorityDepth = 0x2900, kPriorityWrite = 0x2A00, kPriorityRead = 0x2B00;
  static constexpr uint32_t kIdleIgnored = 1u << 14;              // HI_IDLE_STATE bit 14 (MC) does not count for the idle test
  static constexpr uint32_t kAllIdle = 0x7FFFFFFF;

  // A ring of one channel: `memory` is the CPU view of kRingBytes (kDescriptors pairs of words), `physical` its bus address (64-byte aligned,
  // below 4 GiB), `gpu_address` where it is reached once the MMU is on. False (nothing changed): a channel above kMaxChannels - 1, a
  // priority ring on channel 0, a ring given twice, a wrong size or alignment.
  [[nodiscard]] bool add_ring(uint32_t channel, bool priority, ArrayView<uint32_t> memory, uint64_t physical, uint32_t gpu_address);
  // Section 10 step 1, for every ring added: the ring address (physical before the MMU is enabled, the GPU address afterwards; galcore
  // programs twice), the depth exponent, the write pointer started at the hardware read pointer. Then HI_INTR_ENBL = 0xFFFFFFFF.
  // NotSupported on a core without MCFE; NotReady when no ring was added.
  [[nodiscard]] FrontEndStatus program(VivGcHardware& hardware, bool mmu_enabled);
  bool ready() const { return ready_; }

  // Section 10 step 2: waits for a free descriptor (re-reading the read pointer every kPollUs, at most `timeout_us`), stores
  // {start, start + bytes}, writes it back, advances the write pointer and writes it to the channel's write register.
  [[nodiscard]] FrontEndStatus submit(VivGcHardware& hardware, driver::ITimeSource& time, uint32_t channel, bool priority, uint32_t gpu_address,
                                      uint32_t bytes, uint64_t timeout_us);
  // Section 10 step 4: HI_IDLE_STATE | bit 14 is 0x7FFFFFFF and every ring of the channel has read == write (pointers re-read).
  [[nodiscard]] bool channel_idle(VivGcHardware& hardware, uint32_t channel);
  uint32_t write_pointer(uint32_t channel, bool priority) const;

  // Stream commands of this FE (section 10, opcode 0x16, each with its NOP word): the event, and the semaphores between channels (ids below
  // 0xFFFF; the writer fails otherwise).
  static void emit_event(VivGcCommandWriter& writer, uint32_t event);
  static void emit_send_semaphore(VivGcCommandWriter& writer, uint32_t id);
  static void emit_wait_semaphore(VivGcCommandWriter& writer, uint32_t id);

 private:
  struct Ring {
    ArrayView<uint32_t> memory;
    uint64_t physical = 0;
    uint32_t gpu_address = 0;
    uint32_t write = 0;
    uint32_t read = 0;
    bool present = false;
  };
  Ring& ring(uint32_t channel, bool priority) { return rings_[channel * 2 + (priority ? 1 : 0)]; }
  const Ring& ring(uint32_t channel, bool priority) const { return rings_[channel * 2 + (priority ? 1 : 0)]; }
  static uint32_t register_of(uint32_t standard, uint32_t priority_block, uint32_t channel, bool priority) {
    return (priority ? priority_block : standard) + 4 * channel;
  }

  Ring rings_[kMaxChannels * 2];
  uint32_t ring_count_ = 0;
  bool ready_ = false;
};

// --- GC355 VG core with FE20 (I4) ---------------------------------------------------------------------------------------------------------

namespace fe20 {

enum class Opcode : uint8_t { End = 0x0, State = 0x3, Fetch = 0x5, Call = 0x6, Return = 0x7, Restart = 0x9 };
inline constexpr uint32_t kMaxStateOffset = 0x3FFC;   // the state field holds byte offset / 4 in bits 11:0
inline constexpr uint32_t kMaxStateCount = 0xFFF;
inline constexpr uint32_t kMaxFetchCount = 0x1FFFFF;  // bits 20:0
inline constexpr uint32_t kRestartMark = 1u << 24;
inline constexpr uint32_t kBufferAlignment = 64;      // command buffers are 64-byte aligned
inline constexpr uint32_t kStartAddress = 0x500, kStartCount = 0x504;
inline constexpr uint32_t kMmuFlushAll = 0x1F;        // the value of GL_FLUSH_MMU on the VG core
inline constexpr uint32_t kGlFlushMmuState = 0x3810;  // GL_FLUSH_MMU (reg::kGlFlushMmu)

// VG21 event sources (GL_EVENT SOURCE[12:8]).
enum class EventSource : uint8_t {
  PixelEngine = 0x07,   // the pixel engine and rasteriser
  VgUnit1 = 0x0F, Tessellator1 = 0x10, VgUnit2 = 0x11, Tessellator2 = 0x12, VgUnit3 = 0x13, Tessellator3 = 0x14,
};
// Older VG cores: FROM_FE or FROM_PE.
enum class LegacySource : uint8_t { Fe, Pe };

constexpr uint32_t header(Opcode op) { return uint32_t(op) << 28; }

}  // namespace fe20

// A writer of FE20 streams: every command fills 8 bytes (a STATE with its values is padded to 8). Fails (ok() false) when a command does not
// fit or a field is out of range, like VivGcCommandWriter.
class VivGcFe20Writer {
 public:
  VivGcFe20Writer() = default;
  explicit VivGcFe20Writer(ArrayView<uint32_t> words) : words_(words) {}
  bool ok() const { return ok_; }
  uint32_t position() const { return position_; }
  uint32_t bytes() const { return position_ * 4; }
  ArrayView<uint32_t> written() const { return words_.first(position_); }

  // END raising interrupt `interrupt_id` (0..31) when the FE stops.
  void end(uint32_t interrupt_id);
  // STATE: `values` to consecutive states from `state_offset` (byte offset, 4-aligned, at most kMaxStateOffset) on `pipe` (0..3).
  void states(uint32_t state_offset, uint32_t pipe, ArrayView<const uint32_t> values);
  void state(uint32_t state_offset, uint32_t value) { states(state_offset, 0, ArrayView<const uint32_t>(&value, 1)); }
  // FETCH: continue at `address` (8-byte aligned) with `count` 64-bit commands there.
  void fetch(uint32_t count, uint32_t address) { jump(fe20::Opcode::Fetch, count, address); }
  void call(uint32_t count, uint32_t address) { jump(fe20::Opcode::Call, count, address); }
  void ret();
  // RESTART: bit 24 is set when `count` is 0 (the begin/end mark).
  void restart(uint32_t count, uint32_t address);

  // The VG events (section 13): GL_EVENT on pipe 0; VG21 cores EVENT_ID | SOURCE, older ones FROM_FE or FROM_PE.
  void event_vg21(uint32_t event, fe20::EventSource source);
  void event_legacy(uint32_t event, fe20::LegacySource source);
  // The TLB flush of the VG core: STATE GL_FLUSH_MMU = 0x1F.
  void flush_mmu() { state(fe20::kGlFlushMmuState, fe20::kMmuFlushAll); }

 private:
  ArrayView<uint32_t> reserve(uint32_t words);
  void jump(fe20::Opcode op, uint32_t count, uint32_t address);

  ArrayView<uint32_t> words_;
  uint32_t position_ = 0;
  bool ok_ = true;
};

// The check of a user VG stream (section 13) before VivGcGpu copies it between its TLB flush and its event and END: STATE commands only, each
// with at least one value and inside the stream (padded to 8 bytes); END, FETCH, CALL, RETURN, RESTART and unknown opcodes are refused
// (ForbiddenCommand: the end of a job and every jump are the kernel's), and so is a STATE on pipe 0 that covers GL_EVENT or GL_FLUSH_MMU
// (KernelState: the kernel's events and TLB flush). The stream must be a whole number of 8-byte commands (Misaligned).
[[nodiscard]] StreamCheck check_fe20_stream(ArrayView<const uint32_t> stream);

// The VG core's host side (section 13): its reset, its FE start, its MMU (the MMUv1 page-table registers). Cores without FE20 use the 3D FE
// (VivGcHardware::start_fe) and are not handled here.
class VivGcVgCore {
 public:
  static constexpr uint64_t kResetTimeoutUs = 1'000'000;   // as the 3D reset (section 7)
  static constexpr uint64_t kResetStepUs = 1'000;          // the 1 ms waits of the VG sequence

  explicit VivGcVgCore(VivGcHardware& hardware, driver::ITimeSource& time) : hardware_(hardware), time_(time) {}

  // Whether the identity is a VG core with FE20 (PIPE_VG and FE20), and with VG21 events.
  static bool has_fe20(const VivGcIdentity& identity);
  static bool vg21(const VivGcIdentity& identity);

  // PM_MODULE_CONTROLS = 0, 1 ms, ISOLATE_GPU, SOFT_RESET for 1 ms, ISOLATE_GPU cleared, then HI_IDLE_STATE bit 0 and HI_CLOCK_CONTROL
  // IDLE_3D and IDLE_2D must hold; repeated for at most kResetTimeoutUs. False: the core stayed busy.
  [[nodiscard]] bool soft_reset();
  uint32_t reset_attempts() const { return attempts_; }
  // Writes the MMUv1 page table to the five table registers (0x400-0x410).
  void write_page_table(uint32_t table_physical);
  // Enables the events in `mask` (HI_INTR_ENBL).
  void enable_events(uint32_t mask);
  // Starts FE20 at `address` (64-byte aligned) with `count` 64-bit commands (1 .. kMaxFetchCount): 0x500 = address, 0x504 = count.
  [[nodiscard]] bool start(uint32_t address, uint32_t count);

 private:
  VivGcHardware& hardware_;
  driver::ITimeSource& time_;
  uint32_t attempts_ = 0;
};

}  // namespace hardware::viv_gc
