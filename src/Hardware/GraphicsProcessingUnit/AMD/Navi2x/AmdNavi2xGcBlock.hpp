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

// The graphics core of GC 10.3 as a block of the device bring-up (docs/Hardware/AMD/Navi2x.md 7.1 step 4 and 18 item 6, after the
// SMU and before SDMA; 7.3 to 7.10, 10.1, 10.2, 15.3, 15.4, 15.7), driven by AmdgpuCore's sequencer (amd_core::AmdCoreBringUp):
//   software init  the clear-state buffer and the cleaner-shader buffer in VRAM (7.6, 7.10), the KIQ ring, two graphics rings and the
//                  compute rings in GTT, one queue page per queue (MQD, its backup copy, the EOP buffer) and the IB-test page;
//   hardware init  7.3 in order: golden registers (not on a VF), the cleaner shader copied when the firmware gate of 7.10 is met, the
//                  GRBM CAM, the constants, the RLC's PSP-loaded bring-up with the clear-state buffer, the command processor (KIQ,
//                  SET_RESOURCES, MAP_QUEUES, clear state, ring tests: AmdNavi2xCp), the Navi 21 binner workaround, the power brake (not
//                  on a VF), the privileged-register / instruction and bad-opcode interrupts; then the IB test of every graphics and
//                  compute ring (10.2, 18 item 8) and the end-of-pipe interrupts of the pipes the rings use (14.4);
//   gating         GFX clock gating (MGCG, CGCG/CGLS, 3D, FGCG per the flags: AmdNavi2xClockGating) and power gating (15.4: the GFXOFF
//                  vote, with the APUs' RLC sequence: AmdNavi2xGfxPower). Requests the flags do not allow are not errors;
//   suspend        S3 / shutdown: interrupts off, the orderly CP stop (Van Gogh: power un-gated first, 7.3). S0ix (15.7): GFXOFF allowed
//                  at once (step 1), nothing else (steps 2, 3: the GFX power domain keeps its state);
//   resume         S3: the hardware init again (the VRAM buffers are written again, the rings start empty). S0ix: the GFXOFF vote of
//                  step 1 is taken back if power gating was not on; the rings resume where they stopped (step 6).
// The firmware itself is loaded by the PSP before this block runs (7.3 step 3 is the direct-loading path, not this one).
//
// Threads: the IAmdBlock calls run one at a time (device start, stop, power transitions). The rings are used from other threads only
// between a successful hardware init and the next suspend or teardown, serialised per ring by the ring's owner (AmdgpuCore's
// scheduler); the KIQ has its own lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClockGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi2x {

// Ring sizes. 7.7 gives 1024 dwords for the kernel rings; a 1024-dword graphics ring cannot take the clear-state stream of 7.7 step 3
// (about 950 words) with the 256-word padding of 10.1, so the graphics rings get 2048 (status file, open gaps).
inline constexpr uint32_t kGcKiqRingWords = kKernelRingWords;
inline constexpr uint32_t kGcGfxRingWords = 2048;
inline constexpr uint32_t kGcComputeRingWords = kKernelRingWords;
// One page set per queue: the MQD (512 words) at 0, its backup copy at 2 KiB (Navi1x.md 10.2), the EOP buffer (kEopBytes, 256-byte
// aligned) at 4 KiB.
inline constexpr uint64_t kGcQueuePageBytes = 8192;
inline constexpr uint64_t kGcMqdOffset = 0, kGcBackupOffset = 2048, kGcEopOffset = 4096;
// The IB-test page: the slot the IB writes at 0, the IB (8 words, 256-byte aligned) at 256.
inline constexpr uint64_t kGcIbPageBytes = 4096;
inline constexpr uint64_t kGcIbOffset = 256;
inline constexpr uint32_t kGcQueues = 1 + kGfxRings + kMaxComputeRings;   // KIQ, graphics, compute
inline constexpr uint64_t kGcIbTestTimeoutUs = 100'000;

enum class GcBlockStep : uint8_t {
  kNone,
  kNotReady,    // hardware init before software init, or software init without the write-back page or the doorbell BAR
  kMemory,      // a buffer could not be allocated, or its CPU view is not word-aligned
  kGolden,      // 7.4 (gfx_status() says why)
  kCam,         // 6.1
  kConstants,   // 7.5
  kRlc,         // 7.6: the autoload never completed, or the clear-state buffer pointer was refused
  kRings,       // the ring, fence or KIQ objects could not be created (no memory or no write-back slot)
  kCp,          // 7.7 refused or failed before the ring tests (cp_status() says why)
  kRingTest,    // 10.2: a ring's test failed (failed_ring())
  kBinner,      // 7.8
  kIbTest,      // 10.2: an IB test failed (failed_ring(), cp_status())
  kInterrupts,  // 14.4: an end-of-pipe enable was refused
};
const char* gc_block_step_name(GcBlockStep step);

// Ring numbering of failed_ring() and fences(): 0 the KIQ, 1-2 the graphics rings, 3-10 the compute rings.
inline constexpr uint32_t kGcRingKiq = 0, kGcRingGfx0 = 1, kGcRingCompute0 = 1 + kGfxRings;

struct GcBlockConfig {
  bool virtual_function = false;
  uint32_t cg_flags = 0;                 // effective_cg_flags() of the function (15.3)
  CpFirmwareVersions firmware;           // the ME / PFP / MEC versions the PSP loaded (the cleaner-shader gate of 7.10)
  GfxTopologyInput topology;             // the discovery table's GC record (7.5)
  uint32_t compute_rings = kMaxComputeRings;   // 17: up to 8 (1-8)
  bool legacy_gfx = false;               // CP_RB0 / CP_RB1 instead of mapped graphics MQDs (7.7 step 3)
  IGfxoffControl* gfxoff = nullptr;      // the SMU's GFXOFF vote; null: GFXOFF is not used (7.6: the RLC-SMU handshake is turned off)
};

class AmdNavi2xGcBlock final : public amd_core::IAmdBlock, private ICpShutdownHooks {
 public:
  // `gfx` the GC registers, `memory` VRAM and GTT (the bring-up's AmdNavi2xGpuMemory), `allocator` for the ring objects, `doorbells`
  // BAR 2. All outlive the block.
  AmdNavi2xGcBlock(AmdNavi2xGfx& gfx, IFwMemory& memory, allocators::IAllocator& allocator, driver::IRegisterSpace* doorbells,
                   const GcBlockConfig& config);
  AmdNavi2xGcBlock(const AmdNavi2xGcBlock&) = delete;
  AmdNavi2xGcBlock& operator=(const AmdNavi2xGcBlock&) = delete;
  ~AmdNavi2xGcBlock() {
    hw_fini();
    sw_fini();
  }

  // The write-back page the rings take their slots from (AmdgpuCore.md 10.2). The bring-up attaches its own after the GMC's hardware
  // init; it must outlive the block's software teardown.
  void attach_writeback(amd_core::AmdCoreWriteback* writeback) { writeback_ = writeback; }
  // The CP firmware versions the PSP read (its software init runs before this block's hardware init): the cleaner-shader gate of 7.10.
  void set_firmware(const CpFirmwareVersions& versions) { config_.firmware = versions; }
  const CpFirmwareVersions& firmware() const { return config_.firmware; }
  // The reason of the next suspend and resume (15.7). Set by the bring-up before it calls the sequencer.
  void set_s0ix(bool s0ix) { s0ix_ = s0ix; }

  // --- IAmdBlock
  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kGc; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override { return true; }
  void set_clock_gating(bool enable) override;
  void set_power_gating(bool enable) override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override;
  void sw_fini() override;

  bool running() const { return running_; }
  bool allocated() const { return allocated_; }
  GcBlockStep step() const { return step_; }
  CpStatus cp_status() const { return cp_status_; }
  GfxStatus gfx_status() const { return gfx_status_; }
  uint32_t failed_ring() const { return failed_ring_; }
  // The status of the last CP stop (suspend, teardown); kOk when every unmap was acknowledged.
  CpStatus stop_status() const { return stop_status_; }
  // Gating requests that could not be carried out (reported, not fatal: the clocks stay ungated).
  uint32_t gating_failures() const { return gating_failures_; }
  bool clock_gated() const { return gating_.gfx_enabled(); }
  bool power_gated() const { return power_.gated(); }

  // What hardware init found and did.
  const GfxTopology& topology() const { return topology_; }
  bool cam_programmed() const { return cam_programmed_; }
  bool binner_applied() const { return binner_applied_; }
  bool cleaner_shader_used() const { return cleaner_used_; }
  uint64_t cleaner_shader_gpu() const { return cleaner_used_ ? cleaner_buffer_.gpu_address : 0; }
  uint64_t clear_state_gpu() const { return csb_buffer_.gpu_address; }
  uint32_t clear_state_bytes() const;
  uint32_t compute_rings() const { return compute_rings_; }

  // The engines (null outside a successful hardware init).
  AmdNavi2xCp* cp() { return running_ ? cp_.get() : nullptr; }
  amd_core::AmdCoreKiq* kiq() { return running_ ? kiq_.get() : nullptr; }
  amd_core::AmdCoreRing* ring(uint32_t index);
  amd_core::AmdCoreFences* fences(uint32_t index);

 private:
  [[nodiscard]] bool fail(GcBlockStep step) {
    step_ = step;
    return false;
  }
  [[nodiscard]] bool allocate(uint64_t bytes, amd_fw::Placement placement, amd_fw::GpuBuffer* out);
  [[nodiscard]] bool make_rings();
  [[nodiscard]] bool run_ib_tests();
  [[nodiscard]] bool set_end_of_pipe_interrupts(bool enable);
  CpConfig cp_config();
  void stop_engines();
  void destroy_rings();
  amd_core::AmdCoreRing* ring_slot(uint32_t index) const;
  // ICpShutdownHooks: Van Gogh's un-gate before the queues are disabled (7.3). Nothing to undo when power gating is off.
  [[nodiscard]] bool ungate_power() override;

  // GFXOFF is not used: no vote can be taken (power gating stays off).
  class NoGfxoff final : public IGfxoffControl {
   public:
    [[nodiscard]] bool set_gfxoff_allowed(bool allow) override {
      (void)allow;
      return false;
    }
  };

  AmdNavi2xGfx& gfx_;
  IFwMemory& memory_;
  allocators::IAllocator& allocator_;
  driver::IRegisterSpace* doorbells_;
  GcBlockConfig config_;
  uint32_t compute_rings_;
  NoGfxoff no_gfxoff_;
  AmdNavi2xClockGating gating_;
  AmdNavi2xGfxPower power_;
  amd_core::AmdCoreWriteback* writeback_ = nullptr;

  // Software init.
  amd_fw::GpuBuffer csb_buffer_;       // VRAM, the 7.6 stream
  amd_fw::GpuBuffer cleaner_buffer_;   // VRAM, 256-byte aligned (7.10)
  amd_fw::GpuBuffer ring_buffers_[kGcQueues];
  amd_fw::GpuBuffer queue_pages_[kGcQueues];
  amd_fw::GpuBuffer ib_page_;

  // Hardware init.
  UniquePointer<amd_core::AmdCoreRing> kiq_ring_;
  UniquePointer<amd_core::AmdCoreRing> gfx_rings_[kGfxRings];
  UniquePointer<amd_core::AmdCoreRing> compute_rings_objects_[kMaxComputeRings];
  UniquePointer<amd_core::AmdCoreFences> fences_[kGcQueues];
  UniquePointer<amd_core::AmdCoreKiq> kiq_;
  UniquePointer<AmdNavi2xCp> cp_;
  GfxTopology topology_;

  GcBlockStep step_ = GcBlockStep::kNone;
  CpStatus cp_status_ = CpStatus::kOk;
  CpStatus stop_status_ = CpStatus::kOk;
  GfxStatus gfx_status_ = GfxStatus::kOk;
  uint32_t failed_ring_ = 0;
  uint32_t gating_failures_ = 0;
  bool allocated_ = false;
  bool running_ = false;
  bool interrupts_on_ = false;
  bool cam_programmed_ = false;
  bool binner_applied_ = false;
  bool cleaner_used_ = false;
  bool s0ix_ = false;
  bool held_in_s0ix_ = false;      // suspended in S0ix: the engines kept their state and resume does nothing to them
  bool s0ix_gfxoff_vote_ = false;  // step 1 allowed GFXOFF while power gating was off: resume takes the vote back
};

}  // namespace hardware::amd_navi2x
