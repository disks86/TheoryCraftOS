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

// The GC block of the GC 11 bring-up (Navi3x.md 7.1 step 7) as amd_core::IAmdBlock for AmdCore's sequencer, with everything the GC init
// of 7.3 needs from the rest of the device:
//
//   - sw_init (after GMC's hardware init, so the kernel GTT memory and the hub windows exist): the kernel queue topology of 3 / 16.5; one
//     GTT buffer with the KIQ ring, the kernel gfx and compute rings, a 4 KiB MQD page for the KIQ and each ring, and the 2048-byte EOP
//     buffers of the KIQ and the compute rings (10.3); the clear-state buffer of 11.2 in VRAM (built at once); the GFXHUB; the step plan of
//     7.3 for the PSP load and the objects that run it (AmdNavi3xGcSteps over AmdNavi3xGcHost);
//   - hw_init: the AmdCore rings over that memory with their write-back slots, the KIQ's fence timeline and AmdCoreKiq (AmdCore's teardown
//     releases the write-back page between the hardware and the software fini, so the slots are held from hardware init to hardware fini,
//     as the IH block does); the whole 7.3 list (AmdNavi3xGcInit, each failure undone); then the GFXHUB joins the GART flushes of the GMC
//     block (9.5);
//   - late init: nothing of its own (7.3 step 16 enables the interrupts); clock gating and power gating of 15.3 (AmdNavi3xPower);
//   - suspend: the GFXHUB leaves the GART flushes, then the 7.3 list undone; resume: the clear-state buffer written again (VRAM may have
//     lost it), the list run again, the GFXHUB back in the flushes;
//   - hw_fini: as suspend, then the rings destroyed (their slots given back); sw_fini: the objects destroyed and every buffer given back.
//
// Ring sizes: AmdgpuCore.md 10.1's roundup_pow2(max_dw_per_submission * 4 * hw_submissions) with 1024 dwords per submission (the
// document gives no GC 11 value; status file): 8 KiB for the kernel rings (2 submissions), 1 MiB for the KIQ (256).
//
// Only the PSP load type is offered here (Navi3x.md 7.1 step 4; the backdoor and direct loads are debug paths and need the image buffers
// of AmdNavi3xFirmwareLoad, which this block does not build). The MES KIQ is used when the MES KIQ firmware (`_mes1.bin`) was found and
// the option is on; otherwise the legacy KIQ takes the highest queue of the highest pipe on ME 1, which no kernel compute ring uses
// (kernel_queue_topology fills each pipe from queue 0; the document does not name the KIQ's queue, status file).
//
// Not thread-safe: the device's bring-up thread runs the block (AmdNavi3xGc's rule). The KIQ locks its own ring.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcInit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIhBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSocBlocks.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

enum class GcBlockStatus : uint8_t {
  kOk,
  kBadConfig,     // no chip, firmware, doorbell BAR or NBIO; a load type other than PSP; no MES start address for the MES KIQ
  kTopology,      // kernel_queue_topology refused the options
  kMemory,        // the GTT or VRAM memory could not be allocated (memory_status)
  kNoWriteback,   // no write-back page yet, or no free slot in it for a ring
  kNoObject,      // an object of the block could not be allocated
  kInit,          // the 7.3 list failed (init_result names the step; host_status and step_facts say why)
  kNotReady,      // a stage ran out of order (hw_init before sw_init, resume without a hardware init)
};
const char* gc_block_status_name(GcBlockStatus status);

struct GcBlockConfig {
  const ChipInfo* chip = nullptr;
  IpVersion gc;                                  // the discovery GC version (golden registers)
  const Gc11Firmware* firmware = nullptr;        // the parsed files: CP architecture, RS64 start addresses, MES pipe start addresses
  GcLimits limits;                               // the discovery gc_info table
  amd_core::FirmwareLoadMethod load = amd_core::FirmwareLoadMethod::kPsp;
  uint32_t sdma_instances = 2;                   // the SDMA trap enables of 7.3 step 16 and the CGCG interrupt of 15.3
  uint32_t compute_rings = kMaxKernelComputeRings;
  bool mes_kiq = true;                           // the MES KIQ when its firmware is there
  bool tmz = false;                              // protected content: one gfx ring (3)
  bool kernel_queues_disabled = false;           // 16.5 `amdgpu_user_queue` = 2: one gfx ring, no compute rings
  bool power_management = true;
  bool sriov = false;
  uint64_t ring_test_timeout_us = kUsecTimeoutUs;
  driver::IRegisterSpace* doorbells = nullptr;   // BAR 2
  AmdNavi3xNbio* nbio = nullptr;                 // 7.3 step 11 on NBIO 4.3, and the plan's NBIO model
};

// 10.1 with 1024 dwords per submission (header).
inline constexpr uint32_t kMaxDwordsPerSubmission = 1024;
inline constexpr uint32_t kMqdPageBytes = 4096;

class AmdNavi3xGcBlock final : public amd_core::IAmdBlock {
 public:
  static constexpr uint32_t kMaxRings = AmdNavi3xGcHost::kMaxRings;

  // `registers` the register BAR (GC and GFXHUB registers), `mmio` AmdCore's access over it, `gmc` the GMC block whose memory windows the
  // GFXHUB takes and whose GART flushes it joins; all outlive this object.
  AmdNavi3xGcBlock(driver::IRegisterSpace& registers, amd_core::AmdCoreMmio& mmio, AmdNavi3xMemory& memory, AmdNavi3xGmcBlock& gmc,
                   IIhWritebackSource& writeback, IHdpFlush& hdp, driver::ITimeSource& time, allocators::IAllocator& allocator,
                   const GcBlockConfig& config);
  ~AmdNavi3xGcBlock();
  AmdNavi3xGcBlock(const AmdNavi3xGcBlock&) = delete;
  AmdNavi3xGcBlock& operator=(const AmdNavi3xGcBlock&) = delete;

  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kGc; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override { return true; }   // 7.3 step 16 already enabled the interrupts
  void set_clock_gating(bool enable) override;
  void set_power_gating(bool enable) override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override;
  void sw_fini() override;

  GcBlockStatus status() const { return status_; }
  MemoryStatus memory_status() const { return memory_status_; }
  PowerStatus power_status() const { return power_status_; }
  GcInitResult init_result() const { return init_result_; }
  GcHostStatus host_status() const { return host_ ? host_->status() : GcHostStatus::kOk; }
  const GcStepFacts* step_facts() const { return steps_ ? &steps_->facts() : nullptr; }
  bool running() const { return running_; }
  bool mes_kiq() const { return host_config_.mes_kiq; }

  // What sw_init built (null / empty before it and after sw_fini).
  const KernelQueueTopology& topology() const { return topology_; }
  const GcStepPlan* plan() const { return init_ ? &init_->plan() : nullptr; }
  AmdNavi3xGc& gc() { return gc_; }
  AmdNavi3xHub* gfxhub() { return gfxhub_.get(); }
  amd_core::AmdCoreRing* kiq_ring() { return kiq_ring_.get(); }
  amd_core::AmdCoreKiq* kiq() { return kiq_.get(); }
  uint32_t ring_count() const { return ring_count_; }
  // Kernel ring i: the gfx rings first, then the compute rings (the order of the GcHostRing list).
  amd_core::AmdCoreRing* ring(uint32_t i) { return i < ring_count_ ? rings_[i].get() : nullptr; }
  const GcHostRing* host_ring(uint32_t i) const { return i < ring_count_ ? &host_rings_[i] : nullptr; }
  const GcHostKiq& host_kiq() const { return host_config_.kiq; }
  const GttBuffer& queue_memory() const { return queue_memory_; }
  // The CPU words of the KIQ ring and of kernel ring i inside the queue memory (from sw_init on; the ring objects exist from hw_init on),
  // and the 32-bit doorbell slot the KIQ rings.
  ArrayView<uint32_t> kiq_ring_memory() const;
  ArrayView<uint32_t> ring_memory(uint32_t i) const;
  uint32_t kiq_doorbell_slot() const { return doorbell::slot(host_config_.mes_kiq ? doorbell::kMesKiq : doorbell::kKiq); }
  const VramBuffer& clear_state_buffer() const { return csb_; }
  // The MES event log of 7.5 step 2.1 (the MES block's buffer) for the pipe enable of the MES KIQ start: set after this block's software
  // init and before its hardware init (sw_init clears it); null for none. The log must outlive the hardware init that uses it.
  void set_mes_event_log(const MesEventLog* log) { host_config_.kiq.event_log = log; }

  // --- Recovery (15.4), on the recovery thread with the kernel ring schedulers stopped.
  // The per-queue reset of kernel ring i (AmdNavi3xGcHost::reset_ring; `*affected` the rings programmed again). kNotReady when the block
  // does not run, kInit when the reset failed (host_status() says why).
  [[nodiscard]] bool reset_ring(uint32_t i, uint32_t* affected);
  // The GFX soft reset of 15.4 steps 1 to 10 without its MES RESUME (the MES block's): steps 1 to 9 (gfx_soft_reset over every gfx pipe),
  // then the CP restarted: the host forgets the queues the reset took down and the 7.3 list runs again from step 14.1 (doorbell ranges,
  // un-halt, KIQ, kernel queues mapped, ring tests, interrupts). Every kernel ring is programmed again. kInit (init_result() names the
  // step) or kNotReady on failure; a reset that timed out (power_status() kTimeout) still restarts the CP, and fails if the restart does.
  [[nodiscard]] bool soft_reset();

 private:
  struct Layout {
    uint64_t kiq_ring = 0, kiq_ring_bytes = 0;
    uint64_t ring[kMaxRings] = {};
    uint64_t ring_bytes[kMaxRings] = {};
    uint64_t kiq_mqd = 0, mqd[kMaxRings] = {};
    uint64_t kiq_eop = 0, eop[kMaxRings] = {};
    uint64_t total = 0;
  };

  [[nodiscard]] bool fail(GcBlockStatus status) {
    status_ = status;
    return false;
  }
  [[nodiscard]] bool fail_memory(MemoryStatus status) {
    memory_status_ = status;
    return fail(GcBlockStatus::kMemory);
  }
  [[nodiscard]] bool check_config() const;
  [[nodiscard]] bool plan_layout(Layout* out) const;
  [[nodiscard]] bool map_queue_views();
  [[nodiscard]] bool ring_words(uint64_t offset, uint64_t bytes, ArrayView<uint32_t>* out) const;
  [[nodiscard]] bool build_rings(amd_core::AmdCoreWriteback& wb);
  void destroy_rings();
  [[nodiscard]] bool build_clear_state_buffer();
  [[nodiscard]] bool write_clear_state();
  void fill_step_inputs();
  [[nodiscard]] bool run_init(bool resume);
  void leave_gart_flushes();
  void destroy();

  driver::IRegisterSpace& registers_;
  amd_core::AmdCoreMmio& mmio_;
  AmdNavi3xMemory& memory_;
  AmdNavi3xGmcBlock& gmc_;
  IIhWritebackSource& writeback_;
  IHdpFlush& hdp_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  const GcBlockConfig& config_;
  AmdNavi3xGc gc_;

  KernelQueueTopology topology_;
  Layout layout_;
  GttBuffer queue_memory_;
  VramBuffer csb_;
  UniquePointer<AmdNavi3xHub> gfxhub_;
  UniquePointer<amd_core::AmdCoreRing> kiq_ring_;
  UniquePointer<amd_core::AmdCoreFences> kiq_fences_;
  UniquePointer<amd_core::AmdCoreKiq> kiq_;
  UniquePointer<amd_core::AmdCoreRing> rings_[kMaxRings];
  GcHostRing host_rings_[kMaxRings];
  uint32_t ring_count_ = 0;
  GcHostConfig host_config_;
  GcStepInputs inputs_;
  UniquePointer<AmdNavi3xGcHost> host_;
  UniquePointer<AmdNavi3xGcSteps> steps_;
  UniquePointer<AmdNavi3xGcInit> init_;
  GcInitResult init_result_;
  bool sw_done_ = false;
  bool hw_done_ = false;
  bool running_ = false;
  GcBlockStatus status_ = GcBlockStatus::kOk;
  MemoryStatus memory_status_ = MemoryStatus::kOk;
  PowerStatus power_status_ = PowerStatus::kOk;
};

}  // namespace hardware::amd_navi3x
