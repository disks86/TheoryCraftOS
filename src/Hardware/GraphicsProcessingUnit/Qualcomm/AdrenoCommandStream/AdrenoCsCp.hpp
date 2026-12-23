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

// Driving the CP (docs/Hardware/Qualcomm/AdrenoCommandStream.md 6, 7, 8.3): the WPTR doorbell with the GMU AHB fence of A6xx and later, the idle
// wait, the secure-mode decision after the zap shader, and the CP bring-up sequence of section 7 (steps 1 to 9; step 10, the preemption start, needs
// the preemption records: CpBringUp::preemption and start_preemption).
//
// What is generation- or chip-specific and lives in other documents comes in through small interfaces the family unit implements: the busy test of
// the idle wait (RBBM and GMU registers), the GMU fence register, the A8xx pipe aperture, the protect table.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"

namespace hardware::adreno_cs {

// --- WPTR doorbell (6) ---
inline constexpr uint64_t kAhbFenceTimeoutUs = 1000, kAhbFenceRetryUs = 10;
inline constexpr uint32_t kAhbFenceWptrDropped = 1u << 0;   // GMU_AHB_FENCE_STATUS bit 0

enum class WptrStatus : uint8_t { Written, Deferred, TimedOut };

class WptrDoorbell {
 public:
  // `fence` / `fence_status` (a byte offset in that space): the GMU AHB fence status register (AdrenoGmu document), or null for chips without a
  // GMU, where the plain write is enough.
  WptrDoorbell(driver::IRegisterSpace& cp, Generation generation, driver::ITimeSource& time, driver::IRegisterSpace* fence = nullptr,
               uint64_t fence_status = 0)
      : cp_(cp), wptr_(reg_byte(cp_registers(generation).rb_wptr)), time_(time), fence_(fence), fence_status_(fence_status) {}

  // Rings the doorbell with `wptr`. Deferred (and remembered) while a preemption is in progress or the ring is not the current one; TimedOut when the
  // GMU fence dropped the write for 2 ms.
  [[nodiscard]] WptrStatus ring(uint32_t wptr, bool preempting = false, bool current = true);
  // Writes a remembered WPTR (after the preemption ends or the ring becomes current). Written when there was nothing to write.
  [[nodiscard]] WptrStatus flush_deferred();
  bool deferred() const { return deferred_; }

 private:
  [[nodiscard]] WptrStatus write_fenced(uint32_t wptr);
  driver::IRegisterSpace& cp_;
  uint64_t wptr_;
  driver::ITimeSource& time_;
  driver::IRegisterSpace* fence_;
  uint64_t fence_status_;
  uint32_t pending_ = 0;
  bool deferred_ = false;
};

// --- Idle wait (6) ---
inline constexpr uint64_t kIdleTimeoutUs = 1'000'000;
// The generation's busy test after the ring has drained (A6xx and later: the GMU reports idle, RBBM_STATUS has no busy bit but CP_AHB_BUSY_CX_MASTER,
// no RBBM_HANG_DETECT). Implemented by the family unit.
class ICpIdleTest {
 public:
  virtual bool idle() = 0;

 protected:
  ~ICpIdleTest() = default;
};
enum class IdleStatus : uint8_t { Idle, RingNotDrained, Busy };
const char* idle_status_name(IdleStatus status);
// Polls until RPTR equals `wptr` (1000 ms), then until the busy test passes (1000 ms).
[[nodiscard]] IdleStatus wait_idle(IRptrReader& rptr, uint32_t wptr, ICpIdleTest& test, driver::ITimeSource& time, uint64_t timeout_us = kIdleTimeoutUs);

// --- Secure mode after the zap shader (7 step 9, 8.3) ---
enum class ZapResult : uint8_t {
  Loaded,          // the zap shader is loaded and authenticated
  NoNode,          // the device tree has no zap-shader node
  PasUnavailable,  // the peripheral-authentication service is not up yet
  Failed,          // loading or authentication failed
};
enum class SecureExit : uint8_t {
  NotNeeded,        // A2xx-A4xx: no secure mode
  SetSecureMode0,   // send CP_SET_SECURE_MODE 0, flush, wait for idle
  TrustCntlZero,    // write 0 to RBBM_SECVID_TRUST_CNTL
  RetryLater,       // PAS not available: try the init again later
  Fail,             // fail the init
};
SecureExit secure_exit(Generation generation, ZapResult zap);

// --- Bring-up (7) ---
// Step 6 (A5xx and later with more than one ring): writes each ring's preemption record (write_preempt_record(), and on A7xx/A8xx the SMMU-info
// block with write_smmu_info()) and the generation's preemption registers (per-generation documents). Implemented by the family unit.
class IPreemptionSetup {
 public:
  [[nodiscard]] virtual bool program() = 0;

 protected:
  ~IPreemptionSetup() = default;
};

enum class BringUpError : uint8_t {
  None,
  Protect,       // the protect table does not fit, or the A8xx pipe aperture is missing
  Firmware,      // an image is missing or a load step failed
  Ring,          // the ring or memptrs are not attached, or the ring address does not fit the generation
  OutOfMemory,
  Stream,        // the packets did not fit the ring
  Doorbell,      // the WPTR write timed out at the GMU fence
  NotIdle,       // the CP did not go idle after CP_ME_INIT or CP_SET_SECURE_MODE: firmware wrong or not running
  ZapFailed,
  ZapRetry,      // the peripheral-authentication service is not up: retry later
  Preemption,    // step 6 failed (records or registers), or the preemption-start stream of step 10 could not be built
};
const char* bring_up_error_name(BringUpError error);

struct CpBringUp {
  Generation generation = Generation::A6xx;
  bool has_apriv = false;
  // Step 1: halt the ME first on A2xx-A4xx (a CP that may be running).
  bool halt_first = true;
  // Step 2.
  ArrayView<const uint32_t> protect_table;
  IPipeAperture* pipes = nullptr;               // A8xx
  ArrayView<const CpPipe> apriv_pipes;          // A8xx: pipes other than BR that get APRIV 0x0f
  // Step 3.
  Ring* ring = nullptr;
  Memptrs* memptrs = nullptr;
  uint32_t last_fence_issued = 0;
  uint32_t last_fence_completed = 0;
  // Step 4. A2xx-A4xx: the images (uploaded through the ports); A5xx and later: the addresses of the loaded buffers (copy_to_buffer).
  const FirmwareImage* pm4 = nullptr;
  const FirmwareImage* pfp = nullptr;
  uint64_t pm4_or_sqe_address = 0, pfp_address = 0, aqe_address = 0;
  bool aqe_lpac = false;   // LPAC enabled: AQE1 gets the image too (13)
  uint32_t queue_thresholds = 0;                // A2xx/A3xx: CP_QUEUE_THRESHOLDS (0: not written)
  // Step 5.
  RptrPolicy rptr;
  uint32_t rptr_block_bytes = kRptrBlockBytes;
  // Step 8.
  MeInitParams me_init;
  // Step 9.
  ZapResult zap = ZapResult::NoNode;
  uint32_t secvid_trust_cntl = kNoRegister;     // RBBM_SECVID_TRUST_CNTL (dword offset, per-generation document)
  // Step 6: null with one ring.
  IPreemptionSetup* preemption = nullptr;
  // Step 10: A6xx and later with more than one ring, not on GMU-less parts. The stream is built with emit_preemption_start().
  bool start_preemption = false;
  PreemptStart preempt_start;
};

// CP_SQE_CNTL value that halts the SQE (5.3: Linux writes 3 before a crash dump and in recovery).
inline constexpr uint32_t kSqeCntlHalt = 3;

// Halts the CP: A2xx-A4xx CP_ME_CNTL = HALT (bit 28), A6xx and later CP_SQE_CNTL = 3. False on A5xx, where the document gives no halt value
// for CP_PFP_ME_CNTL (the family unit power-cycles the GPU instead).
[[nodiscard]] bool halt_cp(driver::IRegisterSpace& registers, Generation generation);

// Runs steps 1 to 10 of section 7 for one (the first) ring. `doorbell` writes WPTR, `idle` is the generation's busy test, `rptr` reads RPTR per the
// policy (MmioRptrReader or ShadowRptrReader over the same memptrs). A failure after step 7 halts the CP again (halt_cp) before returning.
[[nodiscard]] BringUpError bring_up_cp(driver::IRegisterSpace& registers, allocators::IAllocator& allocator, const CpBringUp& params,
                                       WptrDoorbell& doorbell, IRptrReader& rptr, ICpIdleTest& idle, driver::ITimeSource& time);

// Appends `stream` to the ring, then (when the policy reads RPTR that way and `where_am_i_allowed`) a CP_WHERE_AM_I to the RPTR shadow, commits it
// and rings the doorbell (6: one CP_WHERE_AM_I before every WPTR flush, except right after an A5xx CP_CONTEXT_SWITCH_YIELD).
[[nodiscard]] BringUpError submit_to_ring(Ring& ring, const Memptrs& memptrs, Generation generation, const RptrPolicy& policy,
                                          allocators::IAllocator& allocator, ArrayView<const uint32_t> stream, WptrDoorbell& doorbell, IRptrReader& rptr,
                                          driver::ITimeSource& time, bool where_am_i_allowed = true);

}  // namespace hardware::adreno_cs
