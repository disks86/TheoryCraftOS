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

// One Ethos-U NPU as the CPU sees it (docs/Hardware/Arm/EthosU.md): its register block, and the few things done to it directly. Identification (1.3),
// the soft reset and the memory-port configuration that follows it (7.2-7.4), starting one command stream (10.1), the interrupt (14) and the progress
// test of a job that seems hung (15.2). The command stream itself is the NPU's business; which job runs when is the device's (EthosUDevice).
//
// Decisions where the document leaves a choice (listed in docs/Hardware/Status/Arm/EthosU.md):
// - ID and CONFIG are read before the first reset, so the reset is configured for the real device (16: Linux's first reset sees ID = 0).
// - The reset asks for privileged, non-secure (RESET = 3, Arm's Linux driver) and fails when PROT does not show both levels (Arm's rule; Linux warns).
// - CMD keeps the Q-channel enables in every write (7.3, Arm's drivers): clock_q_enable while stopped (7.3 step 2's recommendation), both clear while a
//   stream runs; power_q_enable only for the power-down flow (prepare_power_down()). Linux writes 0 to both with every command (16).
// - U65 and U85 use the Linux memory layout of 7.2 (region 2 on configuration 0, the SRAM port; the rest on configuration 2, the DRAM port), the only
//   layout that has run on an i.MX93, with QCONFIG = 2 because the stream lies in DRAM (16). The U55 uses Arm's layout of 7.4 (every written region
//   on port M0, which alone can write: 11.9).
// - A job fails on any error bit Arm's drivers check (bus, parse, ECC, U55/U65 weight decoder, U85 branch) and on a stop without cmd_end_reached (14).
//
// Concurrency: the calls other than the interrupt routine are serialized by the owner (EthosUDevice holds its mutex around them). The routine takes no
// lock: it reads and writes registers and atomics only, and keeps off the registers while the core is not armed (disarm() waits it out).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUIdentity.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUMemory.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUPmu.hpp"

namespace hardware::ethos_u {

inline constexpr uint32_t kRegionCount = 8;
inline constexpr uint64_t kResetPollUs = 1'000;           // 7.2 step 2: every 1 ms
inline constexpr uint64_t kResetTimeoutUs = 1'000'000;    // ... for at most 1 s
inline constexpr uint64_t kProgressPollUs = 1'000;        // 15.2 step 2: QREAD every 1 ms
inline constexpr uint64_t kProgressWindowUs = 100'000;    // ... for up to 100 ms
inline constexpr uint32_t kMaxStreamBytes = 16u << 20;    // 9.2: QSIZE at most 16 MiB

// The STATUS and CMD bits (the same positions on all three devices; EthosURegisters.hpp has them as fields).
namespace status {
inline constexpr uint32_t kRunning = 1u << 0;
inline constexpr uint32_t kIrqRaised = 1u << 1;
inline constexpr uint32_t kBusError = 1u << 2;
inline constexpr uint32_t kResetting = 1u << 3;
inline constexpr uint32_t kParseError = 1u << 4;
inline constexpr uint32_t kEndReached = 1u << 5;
inline constexpr uint32_t kPmuIrq = 1u << 6;
inline constexpr uint32_t kWeightDecoderFault = 1u << 7;   // U55, U65
inline constexpr uint32_t kEccFault = 1u << 8;
inline constexpr uint32_t kBranchFault = 1u << 9;          // U85
inline constexpr uint32_t kFaultingInterface = 1u << 11;
inline constexpr uint32_t kFaultingChannelShift = 12;
inline constexpr uint32_t kHistoryShift = 16;
}  // namespace status
namespace command {
inline constexpr uint32_t kRun = 1u << 0;
inline constexpr uint32_t kClearIrq = 1u << 1;
inline constexpr uint32_t kClockQ = 1u << 2;
inline constexpr uint32_t kPowerQ = 1u << 3;
inline constexpr uint32_t kQBits = kClockQ | kPowerQ;
inline constexpr uint32_t kHistoryShift = 16;
}  // namespace command

enum class CoreError : uint8_t {
  None,
  NoAnswer,          // ID reads all-ones or 0
  Unidentified,      // identify() refused ID/CONFIG: identify_error()
  ResetTimeout,      // STATUS.reset_status still set after 1 s
  ResetFailed,       // STATUS shows a running stream or an error bit right after the reset
  Protection,        // PROT does not show the levels the reset asked for
  NotReady,          // not identified and reset yet
  Busy,              // a stream is running (STATUS.state = 1)
  BadStream,         // QBASE not 4-byte aligned, QSIZE 0, not a multiple of 4 or above 16 MiB
  BadAddress,        // an address beyond the device's address width (40 bits; 32 on the U55)
  ShortWindow,       // the register window is shorter than the product's register block (register_block_bytes: the U85 PMU lies at +0x1000)
};
const char* core_error_name(CoreError error);

// How a finished (or interrupted) stream ended, from the STATUS word read after the interrupt was acknowledged (14).
enum class JobOutcome : uint8_t {
  Running,       // NPU_OP_IRQ or a PMU overflow: the stream goes on
  Done,          // stopped with cmd_end_reached and no error bit
  Failed,        // an error bit, or stopped without reaching the end
};
[[nodiscard]] JobOutcome judge_status(Product product, uint32_t status);
// The error bits a STATUS word carries for `product` (the set judge_status() fails on, cmd_end_reached aside).
uint32_t error_bits(Product product);
// The REGIONCFG value reset() programs (7.2 Linux layout on U65/U85: 0xaa8a; 7.4 Arm's layout on the U55: 0x5553). Two bits per region: the memory
// configuration, where 2 and 3 are port M1 on U55/U65.
uint32_t region_configuration(Product product);
// The region the SoC SRAM is bound to (9.1).
inline constexpr uint32_t kSramRegion = 2;

// What the interrupt routine saw: the first STATUS read (it carries irq_history_mask before the acknowledge) and the one after.
struct InterruptEvent {
  uint32_t first = 0;
  uint32_t after = 0;
};

struct CoreSettings {
  bool privileged = true;          // RESET.pending_CPL
  bool non_secure = true;          // RESET.pending_CSL
  bool clock_gating_when_idle = true;   // CMD.clock_q_enable while stopped
};

// One job's start (10.1): the stream and the region bases it uses.
struct StreamStart {
  uint64_t stream = 0;              // bus address of the command stream
  uint32_t bytes = 0;               // QSIZE
  uint64_t region_base[kRegionCount] = {};
  uint8_t regions = 0;              // bit n: region n is used (BASEP[n] is written)
};

enum class Progress : uint8_t {
  Stopped,       // STATUS.state = 0 without the interrupt having been taken
  Moving,        // QREAD changed within 100 ms: keep waiting
  Stuck,         // running, QREAD did not change for 100 ms
};

class EthosUCore {
 public:
  EthosUCore(driver::IRegisterSpace& registers, driver::ITimeSource& time, const CoreSettings& settings = CoreSettings());
  EthosUCore(const EthosUCore&) = delete;
  EthosUCore& operator=(const EthosUCore&) = delete;

  // ID and CONFIG (C1); once per power-on is enough, but repeating it is harmless.
  [[nodiscard]] CoreError identify();
  const Identity& identity() const { return identity_; }
  IdentifyError identify_error() const { return identify_error_; }
  bool identified() const { return identified_; }

  // 7.3 steps 2-4 (7.2 for the values): CMD, RESET, the poll, CMD again, PROT, the memory configuration, U85 POWER_CTRL, the SRAM zeroed (7.2 step 6),
  // then PMCR.NUM_EVENT_CNT and the PMU set restored. Identifies first if that has not happened. Leaves the core disarmed: arm() before a stream may start.
  [[nodiscard]] CoreError reset();
  // C7: the SoC SRAM the NPU owns, zeroed by every later reset (7.2 step 6) after the memory configuration. nullptr: none.
  void set_sram(EthosUSram* sram) { sram_ = sram; }
  bool ready() const { return ready_; }
  uint32_t pmu_counters() const { return pmu_counters_; }
  EthosUPmu& pmu() { return pmu_; }
  uint32_t reset_count() const { return resets_; }

  // The interrupt routine may touch the registers (after reset(), with power on), or not (before power goes: disarm() waits until no core is inside
  // the routine).
  void arm();
  void disarm();

  // 10.1 steps 2-5. Busy when STATUS.state = 1; nothing is written on a refusal.
  [[nodiscard]] CoreError start(const StreamStart& job);
  // STATUS.state = 1.
  bool running();
  uint32_t read_status();
  uint32_t qread();

  // --- interrupt (no lock)
  // 14 steps 1-3: STATUS; not ours unless irq_raised; CMD = Q-channel bits | clear_irq | clear_irq_history for the history bits seen; STATUS again. The
  // event is kept for take_event() and `completion` is signalled. Also what polling calls when no line is attached.
  bool handle_interrupt();
  static bool interrupt_routine(void* context) { return static_cast<EthosUCore*>(context)->handle_interrupt(); }
  void set_completion(driver::DeferredWork* completion) { completion_ = completion; }
  // The last event since the previous call, if there was one. `history` gets the OR of every history mask seen since then.
  [[nodiscard]] bool take_event(InterruptEvent* event, uint32_t* history = nullptr);
  uint32_t interrupts_taken() const { return __atomic_load_n(&interrupts_, __ATOMIC_RELAXED); }

  // 15.2 steps 1-2.
  [[nodiscard]] Progress progress(uint32_t* qread_seen = nullptr);

  // 7.3 power down: every pending interrupt acknowledged, then CMD with power_q_enable = 1, so the NPU may hand over to a power controller. Disarms.
  void prepare_power_down();

  // The Q-channel bits CMD carries now.
  uint32_t q_bits() const { return __atomic_load_n(&q_bits_, __ATOMIC_RELAXED); }

 private:
  void configure_memory();
  uint32_t idle_q_bits() const { return settings_.clock_gating_when_idle ? command::kClockQ : 0u; }

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  CoreSettings settings_;
  Identity identity_;
  IdentifyError identify_error_ = IdentifyError::None;
  EthosUPmu pmu_;
  driver::DeferredWork* completion_ = nullptr;
  EthosUSram* sram_ = nullptr;
  bool identified_ = false;
  bool ready_ = false;
  uint32_t pmu_counters_ = 0;
  uint32_t resets_ = 0;
  // Shared with the interrupt routine.
  uint32_t q_bits_ = command::kQBits;   // CMD's reset value has both enables set (5.1)
  bool armed_ = false;
  uint32_t in_routine_ = 0;
  uint64_t event_ = 0;            // first << 32 | after; never 0 while pending (first has irq_raised set)
  uint32_t history_ = 0;
  uint32_t interrupts_ = 0;
};

}  // namespace hardware::ethos_u
