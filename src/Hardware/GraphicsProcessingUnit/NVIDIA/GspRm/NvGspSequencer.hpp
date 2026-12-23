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

// The CPU sequencer (docs/Hardware/Nvidia/GspRm.md section 8.10): the register program GSP-RM sends in event GSP_RUN_CPU_SEQUENCER during boot
// and resume (Turing to Ada), run by the host on GSP-RM's behalf. The program is untrusted input: every command is checked against the
// buffer, every register address against BAR0, every save index against the save area, before it is acted on.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFalcon.hpp"

namespace hardware::nv_gsp {

enum class NvGspSeqOpcode : uint32_t {
  RegWrite = 0,
  RegModify = 1,
  RegPoll = 2,
  DelayUs = 3,
  RegStore = 4,
  CoreReset = 5,
  CoreStart = 6,
  CoreWaitForHalt = 7,
  CoreResume = 8,
};

enum class NvGspSequencerStatus : uint8_t {
  Ok,
  Malformed,        // truncated buffer, unknown opcode, register outside BAR0 or unaligned, save index out of range
  PollTimeout,      // REG_POLL ran out; `error` holds the command's error value
  HaltTimeout,      // CORE_WAIT_FOR_HALT: CPUCTL bit 4 within 2 s
  FalconFailed,     // a falcon reset did not complete
  ResumeHandoff,    // CORE_RESUME: NV_PGC6_BSI_SECURE_SCRATCH_14 bit 26 within 2 s
  ResumeBooter,     // CORE_RESUME: SEC2 mailbox0 not 0 (the booter's error code is in `error`)
  ResumeNotActive,  // CORE_RESUME: the GSP RISC-V core is not active
};
[[nodiscard]] const char* nv_gsp_sequencer_status_name(NvGspSequencerStatus status);

struct NvGspSequencerContext {
  NvGspFalcon* gsp = nullptr;
  NvGspFalcon* sec2 = nullptr;
  uint64_t libos_address = 0;   // the libos argument page (CORE_RESUME writes it to GSP MAILBOX0/1)
  uint32_t app_version = 0;     // the GSP bootloader's appVersion (CORE_RESUME writes it to GSP OS)
};

struct NvGspSequencerResult {
  NvGspSequencerStatus status = NvGspSequencerStatus::Ok;
  uint32_t commands = 0;          // commands run (the failing one included)
  uint32_t error = 0;             // REG_POLL's error value, or SEC2 mailbox0 after CORE_RESUME
  uint32_t reg_save_area[8] = {}; // the host copy of regSaveArea, starting from the event's values
};

inline constexpr uint64_t kSequencerPollDefaultUs = 4'000'000;   // REG_POLL timeout 0 (6)
inline constexpr uint64_t kSequencerMaxDelayUs = 4'000'000;    // DELAY_US above this is refused as malformed (the unit's own bound)
inline constexpr uint64_t kSequencerHaltUs = 2'000'000;
inline constexpr uint64_t kSequencerHandoffUs = 2'000'000;
inline constexpr uint64_t kSequencerPollIntervalUs = 10;

// Runs the program in `payload` (rpc_run_cpu_sequencer_v17_00: bufferSizeDWord, cmdIndex, regSaveArea[8], the command buffer). Stops at the
// first failing command.
[[nodiscard]] NvGspSequencerResult nv_gsp_run_sequencer(ConstByteView payload, const NvGspSequencerContext& context, driver::IRegisterSpace& bar0,
                                                        driver::ITimeSource& time);

}  // namespace hardware::nv_gsp
