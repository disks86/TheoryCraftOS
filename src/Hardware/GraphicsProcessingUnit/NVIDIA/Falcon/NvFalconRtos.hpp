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

// The host side of NVIDIA's LS RTOS firmware (docs/Hardware/Nvidia/Falcon.md 7.9, 8.7, 8.8): the init message, the DMEM command and
// message queues with their sequence numbers, the PMU and SEC2 ACR commands, and the SEC2 RTOS bring-up and teardown (the Tegra PMU's
// start with its nv_pmu_args too).
//
// Threads: one NvFalconRtos may be used by several threads at once. send() from any thread; receive() from the falcon's interrupt thread
// half (on SWGEN0) or from nobody: a sender waiting for its reply drains the message queue itself, so the protocol also works with no
// interrupt delivered. One kernel::Mutex covers the queues, the falcon's DMEM port 0 as the queues use it, and the sequence table; it is
// never held while waiting.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::nv_falcon {

inline constexpr uint32_t kRtosMessageMax = 128;      // a command or message is at most 128 bytes (8.7)
inline constexpr uint32_t kRtosHeaderBytes = 4;
inline constexpr uint32_t kRtosSequences = 16;        // sequence numbers per falcon
inline constexpr uint8_t kRtosUnitRewind = 0x00;
inline constexpr uint8_t kRtosCtrlStatus = 0x1, kRtosCtrlIntr = 0x2;
inline constexpr uint64_t kRtosInitTimeoutUs = 1'000'000;    // commands wait this long for the init message (7.9)
inline constexpr uint64_t kRtosQueueSpaceTimeoutUs = 2'000'000;
inline constexpr uint64_t kRtosAcrTimeoutUs = 1'000'000;     // ACR bootstrap and unload replies (8.7 step 6)
inline constexpr uint64_t kRtosPollUs = 100;

// Unit IDs (8.7, 8.8).
inline constexpr uint8_t kPmuUnitInit = 0x07, kPmuUnitAcr = 0x0a;
inline constexpr uint8_t kSec2UnitInit = 0x01;

// The queue registers (Falcon.Registers.md "Firmware queue head/tail registers"), offsets from the falcon base, by falcon and chip.
struct NvFalconQueueRegisters {
  uint32_t command_head = 0, command_tail = 0, command_stride = 0;
  uint32_t message_head = 0, message_tail = 0, message_stride = 0;
};
// The LS RTOS falcons this unit talks to: the Tegra PMU (GM20B, GP10B) and SEC2 (GP102..GA10x). Unsupported for anything else.
[[nodiscard]] NvFalconStatus nv_falcon_queue_registers(const NvFalconChip& chip, NvFalconEngine engine, NvFalconQueueRegisters* out);

// Which command queue (the PMU has two; SEC2 one).
enum class NvFalconRtosQueue : uint8_t { High = 0, Low = 1 };

class NvFalconRtos {
 public:
  NvFalconRtos(NvFalcon& falcon, const NvFalconChip& chip) : falcon_(falcon), chip_(chip) {}
  NvFalconRtos(const NvFalconRtos&) = delete;
  NvFalconRtos& operator=(const NvFalconRtos&) = delete;

  // Takes the register layout and init message form of the falcon's chip. Unsupported for a falcon without an LS RTOS of 8.7.
  [[nodiscard]] NvFalconStatus configure();

  // For the SWGEN0 interrupt: clears IRQSTAT bit 6 (before reading, so a message posted meanwhile raises it again) and drains the message
  // queue (8.7 "Receiving messages"); while the init message has not been processed, processes it instead (8.7
  // "Init message": read at the tail of message queue 0, size and unit checked, queues set up). Protocol for a message that breaks the
  // rules (an init message of the wrong size or unit, a message larger than 128 bytes or than what the queue holds, queue records outside
  // the falcon's memory); the queue is then resynchronised to the head.
  [[nodiscard]] NvFalconStatus receive();
  bool initialized();
  // Waits (draining) until the init message has been processed.
  [[nodiscard]] NvFalconStatus wait_initialized(uint64_t timeout_us = kRtosInitTimeoutUs);

  // 8.7 "Sending a command": `command` holds the header (unit_id, size = command.size()) and body; seq_id and ctrl_flags (STATUS | INTR)
  // are set here. Waits up to 1 s for the init message, 2 s for room in the queue, then `timeout_us` for the reply with the same sequence
  // number, which is copied into `reply` (at most kRtosMessageMax bytes; `reply_bytes` gets its size). BadArgument for a malformed command,
  // Timeout when the RTOS is not up or does not answer, QueueFull when no sequence number or no room is free.
  [[nodiscard]] NvFalconStatus send(ConstByteView command, ByteView reply, uint32_t* reply_bytes, uint64_t timeout_us,
                                    NvFalconRtosQueue queue = NvFalconRtosQueue::High);

  // Forgets the queues and the sequences (the falcon was stopped or reset): the next init message sets them up again.
  void reset();

  NvFalcon& falcon() { return falcon_; }
  const NvFalconChip& chip() const { return chip_; }
  // Messages that answered no waiting command (an unknown or released sequence number); they are dropped.
  uint32_t unsolicited();

 private:
  struct Queue {
    uint32_t head = 0, tail = 0;   // register offsets
    uint32_t offset = 0, size = 0;
    bool valid = false;
  };
  enum class Slot : uint8_t { Free, Waiting, Done, Cancelled };
  struct Sequence {
    Slot state = Slot::Free;
    uint32_t size = 0;
    uint8_t reply[kRtosMessageMax] = {};
  };

  // (mutex_ held)
  [[nodiscard]] NvFalconStatus receive_locked();
  [[nodiscard]] NvFalconStatus process_init_locked();
  [[nodiscard]] NvFalconStatus drain_locked();
  [[nodiscard]] NvFalconStatus set_queue(Queue& queue, uint32_t index, bool command, uint32_t offset, uint32_t size);
  void dispatch(ConstByteView message);
  // Room for `bytes` at the command queue's head: Ok with the current head, the write position and whether a rewind comes first, QueueFull
  // when not now.
  [[nodiscard]] NvFalconStatus reserve(const Queue& queue, uint32_t bytes, uint32_t* current, uint32_t* head, bool* rewind);
  [[nodiscard]] NvFalconStatus push(const Queue& queue, ConstByteView command, uint8_t sequence);

  NvFalcon& falcon_;
  NvFalconChip chip_;
  NvFalconQueueRegisters registers_;
  bool configured_ = false;
  uint32_t init_bytes_ = 0;      // the init message's size by chip
  uint8_t init_unit_ = 0;

  kernel::Mutex mutex_;
  bool initialized_ = false;
  Queue commands_[2];
  Queue messages_;
  Sequence sequences_[kRtosSequences];
  uint32_t next_sequence_ = 0;
  uint32_t unsolicited_ = 0;
};

// --- ACR commands (8.8) ---------------------------------------------------------------------------------------------------------------

// PMU (Tegra LS RTOS), unit 0x0a: INIT_WPR_REGION (region 1, offset 0; the reply's error_code must be 0), BOOTSTRAP_FALCON (`reset`: flags
// 0, the falcon is reset first; the reply must name the same falcon), BOOTSTRAP_MULTIPLE_FALCONS (the reply's mask must equal the request).
// The PMU bootstraps PMU, FECS and GPCCS (BadArgument for others). FirmwareError for a failure reply, Protocol for a reply of the wrong unit
// or size.
[[nodiscard]] NvFalconStatus nv_falcon_pmu_acr_init_wpr_region(NvFalconRtos& pmu);
[[nodiscard]] NvFalconStatus nv_falcon_pmu_acr_bootstrap_falcon(NvFalconRtos& pmu, uint32_t falcon_id, bool reset);
[[nodiscard]] NvFalconStatus nv_falcon_pmu_acr_bootstrap_falcons(NvFalconRtos& pmu, uint32_t falcon_mask, uint32_t use_va_mask, uint64_t wpr_address,
                                                                 bool reset);

// SEC2: BOOTSTRAP_FALCON on unit 0x08 (GP102..GV100) or 0x07 (TU102+), the GA102 form with its two extra words; success is error_code 0
// and the same falcon ID. SEC2 bootstraps FECS, GPCCS and itself.
[[nodiscard]] NvFalconStatus nv_falcon_sec2_acr_bootstrap_falcon(NvFalconRtos& sec2, uint32_t falcon_id, bool reset);
// UNLOAD: the header alone on unit 0x06 (GP102..GV100) or 0x05 (TU102+); any reply counts.
[[nodiscard]] NvFalconStatus nv_falcon_sec2_acr_unload(NvFalconRtos& sec2);
// The unit numbers by chip.
uint8_t nv_falcon_sec2_acr_unit(const NvFalconChip& chip);
uint8_t nv_falcon_sec2_unload_unit(const NvFalconChip& chip);

// --- Bring-up and teardown (7.9, 8.8) -----------------------------------------------------------------------------------------------

// SEC2 (7.9 steps 2 and 3): the LS image is in WPR and the HS ACR has run. Optionally resets SEC2 first (`reset`; otherwise the ACR did
// it), masks every interrupt (IRQMCLR = 0xffffffff), starts the CPU (CPUCTL, or CPUCTL_ALIAS when CPUCTL bit 6 is set) and waits up to
// `timeout_us` for the init message (0: does not wait; send() waits for it).
[[nodiscard]] NvFalconStatus nv_falcon_sec2_rtos_start(NvFalconRtos& sec2, bool reset, uint64_t timeout_us = kRtosInitTimeoutUs);
// 7.9 step 5, also for suspend: if the init message was received, UNLOAD (1 s) and a 2 s wait for the halt; then the falcon is disabled
// (7.1) and the queues forgotten. The disable runs even when the unload fails; the first failure is returned. On resume the whole chain runs
// again (HS ACR load, then nv_falcon_sec2_rtos_start).
[[nodiscard]] NvFalconStatus nv_falcon_sec2_rtos_stop(NvFalconRtos& sec2);

// The Tegra PMU (8.8): nv_pmu_args with secure_mode = 1 at the top of DMEM (DMEM size - 44), then the CPU start, and the wait for the init
// message as above.
[[nodiscard]] NvFalconStatus nv_falcon_pmu_rtos_start(NvFalconRtos& pmu, uint64_t timeout_us = kRtosInitTimeoutUs);

}  // namespace hardware::nv_falcon
