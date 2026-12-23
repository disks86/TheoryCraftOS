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

// The SDMA 5.0 engines of Navi 1x (docs/Hardware/AMD/Navi1x.md 10.8, 5.2 and the SDMA part of 9.5): the register offsets of the second
// instance, the start sequence (the bare-metal pre-steps for every instance, then steps 1-14 per instance, the virtual-function order),
// direct microcode loading, the ring disable and halt, the queue reset (freeze, halt, soft-reset pulse, start again with the saved
// pointers), preemption, the IB test, and the GFXHUB VMID 0 flush that GC 10.1 must run on the SDMA ring (9.5 workaround).
//
// The packets are amd_core's SDMA 5 writer (AmdCoreSdmaWriter); what is Navi 1x's is the VM flush from an SDMA ring, which 10.8 gives as
// register writes of the context base, a register write of the invalidate request and a register poll on the acknowledge (the unit does
// not use the core's VM_INVALIDATION packet: Navi1x.md does not name it for this flush), and the HDP flush with the SDMA bits of 5.3.
//
// Each instance's ring is an amd_core::AmdCoreRing of type kSdma (byte pointers, 64-bit write pointer and doorbell) with its fence
// sequence, attached before start(). The hardware read and write pointers are byte offsets; the doorbell carries the write pointer in bytes
// (the core ring publishes it so).
//
// Locking: start(), stop() and the reset run during bring-up, suspend and recovery and take every attached instance's mutex in turn; ring
// submissions (preempt, the IB test, the GART flush) hold their instance's mutex from the reservation to the end of their wait. Thread
// context only.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kSdmaMaxInstances = 2;
inline constexpr uint32_t kSdmaRegisterStride = 4 * 0x600;    // 5.2: instance 1 at instance 0 + 0x600 dwords
inline constexpr uint32_t kSdmaHypervisorStride = 4 * 0x20;   // 5.2: segment 1 words 0x5880-0x5893, instance 1 at + 0x20 dwords
inline constexpr uint32_t kSdmaHypervisorFirst = 4 * (reg::gc::kSegmentBases[1] + 0x5880);
inline constexpr uint32_t kSdmaHypervisorLast = 4 * (reg::gc::kSegmentBases[1] + 0x5893);
static_assert(kSdmaHypervisorFirst == reg::gc::kSdma0UcodeAddr && kSdmaHypervisorLast == reg::gc::kSdma0VmCntl, "the block of 5.2");
static_assert(reg::gc::kSdma0ChickenBits + kSdmaRegisterStride == reg::gc::kSdma1ChickenBits, "the generated SDMA1 registers");

// The MMIO byte offset of an SDMA0_* register (`instance0`) for `instance` (5.2).
constexpr uint32_t sdma_register(uint32_t instance, uint32_t instance0) {
  const bool hypervisor = instance0 >= kSdmaHypervisorFirst && instance0 <= kSdmaHypervisorLast;
  return instance0 + instance * (hypervisor ? kSdmaHypervisorStride : kSdmaRegisterStride);
}
static_assert(sdma_register(1, reg::gc::kSdma0GfxPreempt) == 0x04C40 + 0x1800, "10.8 preemption: 0x04C40 plus 0x1800 for instance 1");

// The context-switch quantum of 10.8 in thousands of clocks: VALUE with UNIT 0, a request beyond VALUE's 16 bits halved into VALUE with
// UNIT incremented until it fits (UNIT saturates at 15). The register value is VALUE << 8 | UNIT.
uint32_t sdma_quantum(uint32_t thousand_clocks);
inline constexpr uint32_t kSdmaDefaultQuantum = 32;

inline constexpr uint32_t kSdmaDoorbellRangeSize = 20;        // 10.8 step 7: BIF_SDMAn_DOORBELL_RANGE.SIZE
inline constexpr uint32_t kSdmaUtcl1RespMode = 3, kSdmaUtcl1RedoDelay = 9;   // step 9
inline constexpr uint32_t kSdmaUtcl1PageKeep = 0x00FF0FFFu, kSdmaUtcl1PagePolicy = 0xE000u;   // step 10
inline constexpr uint32_t kSdmaStatus1Idle = 0x3FFu;          // the freeze fallback: SDMA0_STATUS1_REG & 0x3FF == 0x3FF
inline constexpr uint32_t kSdmaSoftResetUs = 50;
// Not given by 10.8 (see the status file): the freeze and the preemption fence are polled every microsecond for 100 ms, the limit 7.6 and
// 9.5 use for the same kind of hand-shake.
inline constexpr uint32_t kSdmaWaitUs = 100'000;
// The engine's bit in BIF_BX_PF_GPU_HDP_FLUSH_REQ/_DONE (5.3): SDMA0 [10], SDMA1 [11].
constexpr uint32_t sdma_hdp_bit(uint32_t instance) { return 1u << (10 + instance); }

enum class SdmaStatus : uint8_t {
  kOk,
  kBadArgument,       // an instance that does not exist or has no ring, a ring that is not an SDMA ring with 64-bit pointers
  kBadImage,          // a microcode image that is empty or not whole dwords: nothing was written
  kRingTestFailed,    // the ring test of step 14 failed: the ring is marked not ready
  kFreezeTimeout,     // the reset: FROZEN (or the STATUS1 fallback) never came; FREEZE was cleared again, the ring stays disabled
  kPreemptTimeout,    // the trailing fence did not land; SDMA0_GFX_PREEMPT was written back to 0
  kNoRoom,            // no room on the ring or no free fence slot
  kFenceTimeout,      // the job's fence did not land in time
  kNotRunning,        // the instance was not started (or a ring test or reset failed)
};

// Direct microcode of one instance (emulation only, 10.8): the image's code as little-endian dwords and its firmware version. An empty
// view means the PSP loaded the engine.
struct SdmaMicrocode {
  ConstByteView code;
  uint32_t version = 0;
};

// 10.8 / 9.5: the VM flush from an SDMA ring (GFXHUB; SDMA sits in the graphics core): SRBM_WRITE of CONTEXTn_PAGE_TABLE_BASE_ADDR_LO32
// and _HI32 with `pde`, SRBM_WRITE of the invalidate request to INVALIDATE_ENG<engine>_REQ, POLL_REGMEM on INVALIDATE_ENG<engine>_ACK for
// bit `vmid` (the register-wait form of 10.8: interval 10, retry 0xFFF). The writer is refused for an engine above 16 or a VMID above 15.
void emit_sdma_vm_flush(amd_core::AmdCoreSdmaWriter& writer, uint32_t engine, uint32_t vmid, uint64_t pde, uint32_t flush_type = 0);
inline constexpr uint32_t kSdmaVmFlushWords = 3 + 3 + 3 + 6;
// 10.8 HDP flush of `instance`: POLL_REGMEM with HDP_FLUSH between GPU_HDP_FLUSH_DONE and _REQ, reference = mask = the engine's bit.
void emit_sdma_hdp_flush(amd_core::AmdCoreSdmaWriter& writer, uint32_t instance);
inline constexpr uint32_t kSdmaHdpFlushWords = 6;

class AmdNavi1xSdma {
 public:
  // `instances` is the chip's SDMA count (two on every Navi 1x, 1.3).
  AmdNavi1xSdma(AmdNavi1xGc& gc, uint32_t instances = kSdmaMaxInstances);
  AmdNavi1xSdma(const AmdNavi1xSdma&) = delete;
  AmdNavi1xSdma& operator=(const AmdNavi1xSdma&) = delete;

  uint32_t instances() const { return count_; }
  // The kernel ring of an instance and its fence sequence. The ring must be initialized, of type kSdma, with a 64-bit write pointer, and
  // with a 64-bit doorbell when it uses one; kBadArgument otherwise.
  [[nodiscard]] SdmaStatus attach(uint32_t instance, amd_core::AmdCoreRing& ring, amd_core::AmdCoreFences& fences);

  // 10.8 "Start" for every attached instance, then the ring test (step 14) of each. `microcode` (null, or one entry per instance) holds
  // the images for direct loading. On a failure the instances already started stay running; the failed one is stopped.
  [[nodiscard]] SdmaStatus start(const SdmaMicrocode* microcode = nullptr, uint32_t quantum = kSdmaDefaultQuantum);
  // Disables every ring (RB_ENABLE, IB_ENABLE), halts the engines and turns automatic context switching off (suspend and teardown).
  void stop();
  bool running(uint32_t instance) const { return instance < count_ && slots_[instance].running; }

  // 10.8 "Direct firmware load" of one instance: halt, SDMA0_UCODE_ADDR = 0, the dwords to SDMA0_UCODE_DATA, SDMA0_UCODE_ADDR = version.
  [[nodiscard]] SdmaStatus load_microcode(uint32_t instance, const SdmaMicrocode& microcode);
  // 10.8 "Stopping and resetting a queue": ring disabled, FREEZE, FROZEN (or the STATUS1 fallback), HALT, UTC_L1 off, the soft-reset pulse
  // of the instance, FREEZE cleared, then the start again with the read pointer saved before the reset and the ring's write pointer.
  [[nodiscard]] SdmaStatus reset_instance(uint32_t instance, uint32_t quantum = kSdmaDefaultQuantum);
  // 10.8 "Preemption": a fence of `value` to the ring's trailing-fence slot, SDMA0_GFX_PREEMPT = 1, the slot polled, PREEMPT = 0.
  [[nodiscard]] SdmaStatus preempt(uint32_t instance, uint32_t value);
  // The IB test of 10.6/10.8 (amd_core's SDMA form: a WRITE of 0xDEADBEEF in the IB, the INDIRECT, the fence and trap).
  [[nodiscard]] SdmaStatus ib_test(uint32_t instance, ArrayView<uint32_t> ib, uint64_t ib_address, uint32_t timeout_ms);
  // 9.5 workaround: an otherwise empty job whose VM-flush preamble binds the GART root (`gart_pde`, VALID set) to VMID 0 through
  // invalidation engine `engine` and invalidates, then the fence; waits for it.
  [[nodiscard]] SdmaStatus flush_gart(uint32_t instance, uint32_t engine, uint64_t gart_pde, uint32_t timeout_ms);

  static constexpr uint32_t kFenceWords = 4 + 2;   // FENCE and TRAP

 private:
  struct Slot {
    amd_core::AmdCoreRing* ring = nullptr;
    amd_core::AmdCoreFences* fences = nullptr;
    bool running = false;
  };
  uint32_t r(uint32_t instance, uint32_t instance0) const { return sdma_register(instance, instance0); }
  void pre_start(uint32_t instance, uint32_t quantum);
  [[nodiscard]] SdmaStatus start_ring(uint32_t instance, uint64_t rptr_bytes);
  void disable_ring(uint32_t instance);
  void halt(uint32_t instance, bool halt);
  void context_switch(uint32_t instance, bool enable);
  [[nodiscard]] bool load_locked(uint32_t instance, const SdmaMicrocode& microcode);
  [[nodiscard]] SdmaStatus fence_and_wait(Slot& slot, amd_core::AmdCoreSdmaWriter& writer, uint64_t sequence, uint32_t timeout_ms);

  AmdNavi1xGc& gc_;
  uint32_t count_;
  bool virtual_function_;
  Slot slots_[kSdmaMaxInstances];
  kernel::Mutex locks_[kSdmaMaxInstances];
};

// The SDMA route of the GC 10.1 GART flush (9.5) for AmdNavi1xGmc::set_gart_flush(): flushes VMID 0 of the GFXHUB from the kernel's SDMA
// ring through the ring's invalidation engine.
class AmdNavi1xSdmaGartFlush final : public IAmdNavi1xGartFlush {
 public:
  AmdNavi1xSdmaGartFlush(AmdNavi1xSdma& sdma, uint32_t instance, uint32_t engine, uint64_t gart_pde,
                         uint32_t timeout_ms = amd_core::kDefaultJobTimeoutMs)
      : sdma_(sdma), instance_(instance), engine_(engine), pde_(gart_pde), timeout_ms_(timeout_ms) {}
  bool gart_flush_ready() const override { return sdma_.running(instance_); }
  [[nodiscard]] bool flush_gart() override { return sdma_.flush_gart(instance_, engine_, pde_, timeout_ms_) == SdmaStatus::kOk; }

 private:
  AmdNavi1xSdma& sdma_;
  uint32_t instance_, engine_;
  uint64_t pde_;
  uint32_t timeout_ms_;
};

}  // namespace hardware::amd_navi1x
