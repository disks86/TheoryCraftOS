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

// SDMA 6 on GC 11 (Navi3x.md 10.7, 15.4): the start of an instance's kernel queue (steps 2 to 10; step 1, the direct firmware load, is
// direct_load_sdma() of AmdNavi3xFirmwareLoad, and the NBIO doorbell route of instance 0 is AmdNavi3xNbio::route_sdma()), the stop and the
// idle check, the ring test (step 11), the preemption of the kernel queue, the per-queue reset by SDMAn_QUEUE_RESET_REQ, the engine soft
// reset, and the SDMA MQD of MES-mapped queues (v11_sdma_mqd).
//
// Registers: queue q of instance i is SDMA0_QUEUE0_* + q x (SDMA0_QUEUE1_RB_CNTL - SDMA0_QUEUE0_RB_CNTL), moved to the instance by
// sdma_register(). Ring pointers are in bytes and 64 bits wide.
//
// Locking: the start, stop and reset calls run on the device's bring-up or recovery thread with the GC lock held (they go through
// AmdNavi3xGc). The ring test and the preemption write the kernel ring and so are serialized by the ring's owner (AmdCoreRing's rule).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMqd.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

enum class SdmaStatus : uint8_t {
  kOk,
  kBadConfig,       // an instance or queue out of range, a ring that is not a power of two, a misaligned address
  kNotApplicable,   // under SR-IOV the host starts SDMA (10.7 "not SR-IOV")
  kTimeout,         // the ring test, the reset request or the preemption fence did not complete
  kUnreachable,     // a register past the register BAR
  kRingError,       // the ring could not take the packets
};
const char* sdma_status_name(SdmaStatus status);

inline constexpr uint32_t kSdmaQueuesPerInstance = 8;
inline constexpr uint32_t kSdmaTestPattern = 0xDEADBEEF, kSdmaTestPreset = 0xCAFEDEAD;
// The register of queue `queue` of SDMA instance `instance` (queue-0 register of the instance-0 header in hand).
reg::Reg sdma_queue_register(reg::Reg queue0_instance0, uint32_t instance, uint32_t queue);

struct SdmaRingSetup {
  uint64_t ring_gpu = 0;            // 256-byte aligned
  uint32_t ring_bytes = 0;          // power of two, 1 KiB to 2^31 bytes (RB_SIZE is log2(bytes / 4) in 5 bits)
  uint64_t rptr_report_gpu = 0;     // 4-byte aligned
  uint64_t wptr_poll_gpu = 0;       // the write-pointer shadow, 4-byte aligned
  uint32_t doorbell_slot = 0;       // 32-bit slot index (fits OFFSET [27:2])
  uint64_t restore_wptr_dwords = 0; // after a reset: the ring's current write pointer (in dwords); 0 at first start
  bool restore = false;
  bool sriov = false;
  uint64_t usec_timeout_us = 100'000;   // the driver-wide timeout: QUEUE_HANG_COUNT = max(timeout / 100000, 1)
};
// 10.7 steps 2 to 10 for queue 0 (the kernel's) of `instance`. Nothing is written for a refused configuration.
[[nodiscard]] SdmaStatus sdma_start(AmdNavi3xGc& gc, uint32_t instance, const SdmaRingSetup& setup);
// Stop: RB_ENABLE and IB_ENABLE of queue 0 cleared, HALT set, on instances 0 .. instances - 1.
[[nodiscard]] SdmaStatus sdma_stop(AmdNavi3xGc& gc, uint32_t instances);
// Idle: SDMAn_STATUS_REG.IDLE of every instance.
[[nodiscard]] bool sdma_idle(AmdNavi3xGc& gc, uint32_t instances);

// 10.7 step 11: preset the ring's fence slot to 0xCAFEDEAD, a linear WRITE of 0xDEADBEEF to it, commit, poll every microsecond up to the
// timeout. A failure marks the ring not ready. The ring is an SDMA-type AmdCoreRing that init() set up.
[[nodiscard]] SdmaStatus sdma_ring_test(amd_core::AmdCoreRing& ring, driver::ITimeSource& time, uint64_t timeout_us = 100'000);

// 10.7 last paragraph: a fence of `trail` to the ring's trailing-fence slot, SDMAn_QUEUE0_PREEMPT = 1, poll the slot for `trail`, write
// PREEMPT = 0 (also on a timeout).
[[nodiscard]] SdmaStatus sdma_preempt(AmdNavi3xGc& gc, amd_core::AmdCoreRing& ring, uint32_t instance, uint32_t trail,
                                      driver::ITimeSource& time, uint64_t timeout_us = 100'000);

// 15.4 per-queue reset: SDMAn_QUEUE_RESET_REQ = 1 << queue, poll until it reads 0. The caller then starts the queue's ring again
// (sdma_start with `restore`).
[[nodiscard]] SdmaStatus sdma_queue_reset(AmdNavi3xGc& gc, uint32_t instance, uint32_t queue, driver::ITimeSource& time,
                                          uint64_t timeout_us = 100'000);
// 15.4 SDMA engine soft reset of `instance`: queue 0 stopped; FREEZE set; HALT and TH1_RESET set; QUEUE0_PREEMPT = 0; 100 us;
// GRBM_SOFT_RESET = SOFT_RESET_SDMA0 << instance, read back, 100 us, 0, read back, 100 us. SDMA must be started again afterwards.
[[nodiscard]] SdmaStatus sdma_soft_reset(AmdNavi3xGc& gc, uint32_t instance, driver::ITimeSource& time);

// 10.7 "SDMA MQD" for a queue the MES maps.
struct SdmaQueueSpec {
  uint64_t ring_gpu = 0;            // 256-byte aligned
  uint32_t ring_bytes = 0;          // power of two, 1 KiB and up
  uint64_t rptr_report_gpu = 0;     // 4-byte aligned
  uint64_t wptr_poll_gpu = 0;       // 4-byte aligned
  uint32_t doorbell_slot = 0;
  uint64_t csa_gpu = 0;             // kSdmaCsaBytes, kSdmaCsaAlign
  uint64_t fence_gpu = 0;           // 4-byte aligned (sdmax_rlcx_f32_dbg0/1)
  uint32_t ib_cntl = 0;             // the current SDMA0_QUEUE0_IB_CNTL of instance 0 (read_sdma_ib_cntl)
};
uint32_t read_sdma_ib_cntl(AmdNavi3xGc& gc);
// Zeroes the 128 dwords of `mqd` and fills the fields of 10.7.
[[nodiscard]] MqdError build_sdma_mqd(ArrayView<uint32_t> mqd, const SdmaQueueSpec& spec);
inline constexpr uint32_t kSdmaRbAqlCntlDefault = 0x00004000, kSdmaDummyRegDefault = 0x0000000F;

}  // namespace hardware::amd_navi3x
