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

// The whole A8xx hardware init (docs/Hardware/Qualcomm/AdrenoA8xx.md section 7 "hw_init", steps 1 to 31), run after every GMU start:
//
//   1       the GMU OOB "GPU set" vote, held to the end (cleared on every path, as Linux does)
//   2-21    the register part (AdrenoA8xxHwInit: aperture, bus-halt release, trap and GMEM bases, counters, UBWC, non-context lists, protection,
//           APRIV and the fault masks, the interrupt masks)
//   22-23   the SQE/AQE instruction bases, ring 0 (CP_RB_BASE, CP_RB_CNTL = 0x20c, the BR and BV read-pointer shadows)
//   24      preemption init: every ring and its read-pointer copies reset, the record headers and SMMU-info blocks, CP_CONTEXT_SWITCH_SMMU_INFO = 0,
//           RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE = 1 through BR
//   25      CP_SQE_CNTL = 1
//   26      CP_THREAD_CONTROL (concurrent binning off) + CP_ME_INIT on ring 0, the fenced WPTR write and the idle wait
//   27      leaving secure mode: CP_SET_SECURE_MODE 0 and the idle wait with a zap shader, RBBM_SECVID_TRUST_CNTL = 0 without one
//   28      RB_GC_GMEM_PROTECT through BR (the value step 14 kept)
//   29      the power-up list filled, the first time only (AdrenoGmuPowerUpList, through the pipes on the first enabled slice)
//   30      hardware clock gating on
//   31      with preemption, ring 0 yields into preemption (CP_SET_PROTECTED_MODE 0, the pseudo registers, the postamble, the yield), flushed and
//           waited for; then the OOB vote cleared and, while system profiling keeps the counters, the OOB "perf counter" vote taken
//
// A failure after step 25 halts the SQE again (CP_SQE_CNTL = 3) before the vote is cleared; the report names the step. The idle waits use
// AdrenoA8xxIdleTest after the ring has drained into the hardware read-pointer shadow (APRIV).
//
// Not locked beyond the aperture: the device runs it from its power-up, resume and recovery paths, which its own lock serializes.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPowerUpList.hpp"

namespace hardware::adreno_a8xx {

inline constexpr uint32_t kSqeCntlRun = 1, kSqeCntlHalt = adreno_cs::kSqeCntlHalt;

enum class CpStartStep : uint8_t {
  None,
  Input,          // the buffers are not allocated or the SQE is not loaded, or a pointer is missing
  OobSet,         // step 1: the GMU did not acknowledge the GPU vote
  HwRegisters,    // steps 2-21 refused the chip's protection table
  Buffers,        // step 24: a record or SMMU-info block could not be written
  Stream,         // a packet sequence did not fit the ring or the writer ran out of memory
  Doorbell,       // the fenced CP_RB_WPTR write was dropped for 2 ms
  CpInitIdle,     // step 26: the CP did not drain the ring and go idle after CP_ME_INIT
  SecureIdle,     // step 27: not idle after CP_SET_SECURE_MODE 0
  ZapFailed,      // step 27: the zap shader failed to load (init fails)
  ZapRetry,       // step 27: the secure world is not up yet (try the init again later)
  PowerUpList,    // step 29: the list could not be filled
  PreemptIdle,    // step 31: not idle after the yield into preemption
};
const char* cp_start_step_name(CpStartStep step);

struct CpStartInput {
  const ChipInfo* chip = nullptr;
  HwInitRegisters values;
  AdrenoA8xxBuffers* buffers = nullptr;                    // allocated, microcode loaded
  adreno_gmu::AdrenoGmuPowerUpList* power_up_list = nullptr;   // allocated
  adreno_cs::ZapResult zap = adreno_cs::ZapResult::NoNode;     // what loading the zap shader gave (AdrenoA8xxZap)
  uint64_t global_ttbr0 = 0;                               // the kernel table, for the SMMU-info blocks
  bool hwcg = true;                                        // step 30
  bool sysprof = false;                                    // step 31: keep IFPC off for system profiling
};

struct CpStartReport {
  CpStartStep failed = CpStartStep::None;
  bool ok() const { return failed == CpStartStep::None; }
  HwInitReport hw{};
  HwInitError hw_error = HwInitError::None;
  adreno_gmu::OobStatus oob = adreno_gmu::OobStatus::Ok;   // the step-1 vote
  adreno_cs::IdleStatus idle = adreno_cs::IdleStatus::Idle;   // the failed wait
  adreno_cs::RingStatus ring = adreno_cs::RingStatus::Ok;
  adreno_gmu::AdrenoGmuPowerUpList::Status power_up_list = adreno_gmu::AdrenoGmuPowerUpList::Status::Ok;
  HwcgResult hwcg = HwcgResult::Done;
  bool sqe_started = false;
  bool sqe_halted = false;          // a failure after step 25 halted it again
  bool secure_mode_packet = false;  // step 27 took the CP_SET_SECURE_MODE path
  bool preemption_started = false;  // step 31 yielded ring 0
  bool perf_counter_vote = false;   // step 31 took the "perf counter" vote
  uint32_t rbbm_status = 0, rbbm_interrupt_status = 0;   // what the idle test read last (section 15, the timeout log)
};

class AdrenoA8xxCp {
 public:
  AdrenoA8xxCp(AdrenoA8xxAperture& aperture, adreno_gmu::AdrenoGmuRegisterMap& gmu, adreno_gmu::AdrenoGmuOob& oob, driver::ITimeSource& time,
               allocators::IAllocator& allocator)
      : aperture_(aperture), gmu_(gmu), oob_(oob), time_(time), allocator_(allocator), idle_(aperture, gmu) {}
  AdrenoA8xxCp(const AdrenoA8xxCp&) = delete;
  AdrenoA8xxCp& operator=(const AdrenoA8xxCp&) = delete;

  [[nodiscard]] CpStartReport start(const CpStartInput& input);

  // Appends `stream` to `ring` (space reserved per packet against the read-pointer shadow), commits it and writes CP_RB_WPTR with a fenced write
  // (mask bit 0). `doorbell` false: committed only (the ring is not the current one, or a preemption is in flight; section 10 step 17).
  enum class FlushStatus : uint8_t { Ok, Delayed, Ring, Lost };
  [[nodiscard]] FlushStatus write_and_flush(adreno_cs::Ring& ring, adreno_cs::Memptrs& memptrs, ArrayView<const uint32_t> stream, bool doorbell,
                                            adreno_cs::RingStatus* ring_status = nullptr);
  // Writes a ring's committed WPTR (a deferred flush after a preemption).
  [[nodiscard]] FlushStatus ring_doorbell(uint32_t wptr);
  // Section 15: the ring drained into its shadow, then the GPU idle test, each for up to 1 s.
  [[nodiscard]] adreno_cs::IdleStatus wait_idle(adreno_cs::Memptrs& memptrs, uint32_t wptr);
  // Recovery step 1 and the failure path: CP_SQE_CNTL = 3 (the caller checks that GX is on).
  void halt_sqe();
  AdrenoA8xxIdleTest& idle_test() { return idle_; }

 private:
  [[nodiscard]] CpStartStep submit_and_wait(AdrenoA8xxBuffers& buffers, ArrayView<const uint32_t> stream, CpStartStep idle_step, CpStartReport* report);

  AdrenoA8xxAperture& aperture_;
  adreno_gmu::AdrenoGmuRegisterMap& gmu_;
  adreno_gmu::AdrenoGmuOob& oob_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  AdrenoA8xxIdleTest idle_;
};

}  // namespace hardware::adreno_a8xx
