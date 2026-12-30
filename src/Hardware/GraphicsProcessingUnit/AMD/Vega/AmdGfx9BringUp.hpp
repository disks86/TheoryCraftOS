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

// The engine bring-up of one GFX9 GPU (docs/Hardware/AMD/Vega.md 18 steps 3-8 and 10, with the orders of 7.1-7.12), on the block
// classes of this unit:
//   3. NBIO common init (AmdGfx9Nbio::hw_init: HDP remap, doorbell aperture, SDMA doorbell ranges);
//   4. GMC hardware init (AmdGfx9Gmc::hw_init: golden, VGA, MMHUB power gating, HDP, fault defaults, VMID 0 flush, UMC, GART on the
//      GFXHUB and then the MMHUB(s)), with the scratch and dummy pages of 9.5;
//   5. IH (AmdGfx9Ih::init: its rings in GPU-visible memory, the NBIO IH doorbell range, the enables);
//   6. microcode: the platform's PSP load (8.2) or the direct load of 7.11 / 13.1 step 1;
//   7. graphics core (7.5): golden registers (not on a VF), constants (GRBM read timeout, the RB mask, the CU discovery, SH_MEM per
//      VMID, GDS clears, SQ configuration), the TCP hash, RLC resume (7.7 with the clear-state buffer of 7.9 and the CP jump-table buffer
//      of 8.4), CP resume (7.8: GUI-idle interrupts off, a direct load if needed, CP halt, the KIQ of 10.6, the graphics ring of 10.3 with
//      the preamble of 7.9, the kernel compute queues of 10.5 mapped through the KIQ, the ring tests, GUI-idle interrupts on), the CP
//      fault interrupts (7.5 step 8);
//   8. SDMA (13.1: every engine's gfx queue and, where 8.3 / 10.12 allow it, its page queue) and the SDMA ring tests;
//  10. clock gating (15.2) of the graphics core, SDMA, NBIO, HDP and MMHUB where the chip's flags have it, then graphics power gating
//      with GFXOFF (15.3, 15.5): where the platform's GFXOFF setup says GFXOFF may be used (Raven family, Renoir family, after the 8.3
//      RLC rule), the GFXOFF power-gating set (GFX PG, CP PG, the RLC-SMU handshake) is part of the RLC resume (7.7 step 6 with the CP
//      jump tables of 8.4) and the run-time gate of 15.3 runs last, which re-allows GFXOFF through the SMU owner's control. GC 9.2.1
//      (Vega 12) only toggles GFXOFF there, when the platform gives a control for it.
// The NBIO self-ring aperture (7.1 step 6) is set at the end (late init). The write-back memory of 10.2 is AmdgpuCore's
// AmdCoreWriteback over one GPU-visible page set; every ring takes its read-pointer, write-pointer, fence and conditional-execute slots
// from it.
//
// Fini (7.12) runs in the order of that section: graphics core (AmdGfx9GfxFini, steps 1-7), SDMA (13.1.3), GMC (GART off, fault
// interrupts off), IH, the common block, then the platform's microcode unload (the PSP's suspend). Suspend is the same fini with the
// suspend reason; resume runs the bring-up again from step 3 with the memory kept (the MQDs are put back from their saved copies,
// 10.5 last paragraph). A failure at any step undoes what the earlier steps enabled, in fini order, and reports the step.
//
// Fini and the unwinding of a failed step ungate first (15.3 runtime step 1: GFXOFF disallowed synchronously), so that every register
// access that follows reaches a powered graphics core; the disallow / allow calls stay paired over init, fini, suspend and resume.
//
// Late init (7.5 step 8, 7.1 step 6, 9.7, 15.8 / 18 step 11): the CP fault interrupts, the self-ring aperture, the VM fault interrupts
// of every hub (their entries go from the IH to the fault path AmdGfx9Faults, 9.7 / 18 step 13), and on the GFX RAS chips at cold boot
// (not on a resume or after a reset) the GDS clear on compute ring 0 and the reset of the GFX counters (Aldebaran: also the MMHUB 1.7
// counters and the error-status registers). Once everything is up the TLB flushes of 9.6 go through the KIQ (AmdGfx9Gmc::attach_kiq).
//
// What is not part of this class: identification, the BAR mapping and the memory placement (18 steps 1-2, AmdGfx9Device), video (step
// 9, I1), the GPR initialisation and fault cleaner of step 11 (G-RASSHADERS), the cleaner shader (10.10: its binary is not in the document, gap G-CLEANERBIN), and the GC
// 9.4.3 bring-up (O2). GC 9.4.2 (Aldebaran) stops at step 4 (gap G-MMHUB17).
//
// Locking: none of its own. init, fini, suspend and resume run from the device's power path one at a time; the rings it exposes are then
// owned by their submitters.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Faults.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9GfxFini.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9GfxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Ih.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Nbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Ras.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Rlc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Sdma.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_gfx9 {

// 10.1: ring sizes are a driver choice (powers of two, at least 4 KiB for the CP).
inline constexpr uint32_t kGfxRingBytes = 64 * 1024;
inline constexpr uint32_t kComputeRingBytes = 64 * 1024;
inline constexpr uint32_t kKiqRingBytes = 16 * 1024;
inline constexpr uint32_t kSdmaRingBytes = 64 * 1024;
inline constexpr uint32_t kMaxSdmaEngines = 8;
inline constexpr uint32_t kBringUpPageBytes = 4096;

// GPU-visible system memory the platform hands out (the device's GTT): zeroed, a CPU view of whole words, its GART (MC) address and
// the bus address of the memory behind it.
struct BringUpBuffer {
  ArrayView<uint32_t> words;
  uint64_t gpu_address = 0;
  uint64_t bus_address = 0;
  uint32_t handle = 0;         // the platform's handle; 0: no buffer
  bool valid() const { return handle != 0; }
};

// What step 6 produced.
struct MicrocodeState {
  bool psp_loaded = true;                    // false: the direct load of 7.11 / 7.7 step 7 / 13.1 step 1 runs here
  CpVersions versions;                       // 8.3 gates
  uint32_t sdma_version = 0;                 // the SDMA firmware version (8.3, 13.1 step 1)
  const RlcFirmware* rlc = nullptr;          // required on bare metal (7.7: v2.1 lists, LBPW, direct load)
  const GfxFirmware* pfp = nullptr;          // direct load (graphics chips) and the CP jump tables
  const GfxFirmware* ce = nullptr;
  const GfxFirmware* me = nullptr;
  const GfxFirmware* mec = nullptr;          // direct load, and with ce/pfp/me the CP jump tables of 8.4 (power-gating chips)
  const GfxFirmware* mec2 = nullptr;         // the MEC2 jump table where MEC2 has its own image (8.4)
  ArrayView<const uint32_t> sdma_microcode[2];   // direct load only: per file (engine 0, engine 1; one file for all on the others)
};

// 15.5 / 8.3: what the platform says about GFXOFF once the microcode is known.
struct GfxoffSetup {
  IGfxoffControl* control = nullptr;   // the SMU owner's GFXOFF control; null where there is none (discrete chips before the SMU start)
  bool enabled = false;                // GFXOFF may be used: the GFXOFF power-gating set of 15.5 is programmed and gated
};

// What the device provides to the bring-up.
class IAmdGfx9BringUpPlatform {
 public:
  // A zeroed buffer of `bytes` (rounded up to 4 KiB) whose GPU address is aligned to `alignment`. False: no memory (nothing kept).
  [[nodiscard]] virtual bool allocate(uint64_t bytes, uint64_t alignment, BringUpBuffer* out) = 0;
  // Gives a buffer back; `buffer` is cleared. An invalid buffer is ignored.
  virtual void release(BringUpBuffer& buffer) = 0;
  // 8.4 / 7.7 step 6: puts the CP jump tables (built in the GTT buffer `table`) where the RLC can reach them and gives their MC address.
  // RLC_JUMP_TABLE_RESTORE holds address >> 8 in 32 bits, so the copy must lie below 1 TiB of the MC space and be 256-byte aligned; the
  // GART sits at the top of the 48-bit space on GFX9 (AmdgpuCore.md 9.2 "best fit"), so the device copies the table into VRAM. Called
  // on every RLC resume (the VRAM copy may have been lost). False: no such memory (the bring-up stops at the RLC step).
  [[nodiscard]] virtual bool place_cp_table(ArrayView<const uint32_t> table, uint64_t* mc_address) = 0;
  // Step 6: start the PSP and load the SMU and engine images (8.2), start the SMU; or provide the images for the direct load. `resume`
  // is set on a resume. False: the microcode is not there (the bring-up stops and undoes steps 3-5).
  [[nodiscard]] virtual bool load_microcode(bool resume, MicrocodeState* out) = 0;
  // The reverse of load_microcode, after the engines are stopped (FirmwarePspSmu's PSP suspend). `suspend` false: unload; true also
  // for the fini before a reset, which needs the PSP afterwards.
  virtual void unload_microcode(bool suspend) = 0;
  virtual IGmcPlatform& gmc_platform() = 0;
  virtual IAmdGfx9IhPlatform& ih_platform() = 0;
  // After every successful load_microcode: whether GFXOFF may be used with these images (15.5 board quirks, the 8.3 RLC rule, the SMU
  // firmware rule of FirmwarePspSmu.md 7.6 step 4) and the control that allows and disallows it. The platform applies the rules to its
  // control before it answers.
  virtual GfxoffSetup gfxoff_setup(const MicrocodeState& microcode) = 0;

 protected:
  constexpr IAmdGfx9BringUpPlatform() = default;
  ~IAmdGfx9BringUpPlatform() = default;
};

struct BringUpParams {
  Identity identity;
  bool virtual_function = false;
  GcConfig gc_config;                        // the shader engine / SH / CU / RB maxima (AmdGfx9Device: gc_config_for)
  ArrayView<const uint32_t> cu_disable_masks;   // the user's CU disable mask per SE/SH (11.8), may be empty
  amd_core::McLayout layout;                 // from AmdGfx9Gmc::place_windows
  uint64_t gart_pde = 0;                     // AmdGfx9Gart::pde()
  uint64_t doorbell_bus_address = 0;         // BAR 2's bus address (7.1 step 6)
  uint64_t doorbell_aperture_bytes = 0;      // BAR 2's size (10.6 step 3.5, the enlarged range)
  uint32_t cpu_page_bytes = 4096;            // 7.1 step 2
  uint32_t compute_rings = kMaxKernelComputeRings;   // 10.1: 1 to 8 kernel compute rings
  bool retry_faults = false;                 // 9.7 / AmdgpuCore.md 9.10 (off by default; the fault path handles them, AmdGfx9Faults)
  bool gfx_ras = false;                      // 15.8: RAS on the GFX block (Vega 20, Arcturus, Aldebaran): the step 11 late init
  bool tcp_hash_64k = false, tcp_hash_2m = false, tcp_hash_1g = false;   // 7.5 step 4 (DF settings; GC 9.4.1 / 9.4.2)
  bool compiler_inserts_barrier_wait = true; // 7.5 step 3.9 (GC 9.4.1)
  bool clock_gating = true;                  // step 10
  bool power_gating = true;                  // step 10: the run-time graphics power gating of 15.3 with GFXOFF (where the setup allows it)
  LbpwOption lbpw = LbpwOption::kDefault;
  bool debug_rlc = false;                    // 16: the debug RLC microcode settings (a driver debug option, off by default)
  uint32_t die_id = 0;                       // Aldebaran's golden die table (6.5)
};

// Where a bring-up stopped.
enum class BringUpStage : uint8_t {
  kNone,
  kArguments,       // a parameter the bring-up refuses (no doorbells, a ring count outside 1-8, a second init)
  kMemory,          // the platform could not give a buffer
  kNbio,            // 7.1
  kGmc,             // 7.2
  kIh,              // 14.2
  kMicrocode,       // 8.2 / 7.11
  kGraphicsCore,    // 7.5 steps 2-4 (golden, constants, TCP hash)
  kRlc,             // 7.7
  kKiq,             // 10.6 KIQ init, its ring test, the queue mapping
  kGfxRing,         // 10.3, the preamble of 7.9, the graphics ring test (required, 7.8 step 7)
  kComputeQueues,   // 10.5 MQDs
  kSdma,            // 13.1, the SDMA ring tests
  kLateInit,        // 7.5 step 8, 7.1 step 6
};
const char* bring_up_stage_name(BringUpStage stage);

struct BringUpReport {
  BringUpStage failed = BringUpStage::kNone;
  uint32_t detail = 0;                       // the failing block's own status code (its enum value)
  bool serdes_timeout = false;               // 7.7 step 2 (logged, not fatal)
  bool debug_rlc_build = false;              // 16: a debug RLC build was found (BringUpParams::debug_rlc)
  bool firmware_old = false;                 // 8.3 "warning" row
  amd_core::RingTestResult kiq_test = amd_core::RingTestResult::kNotReady;
  amd_core::RingTestResult gfx_test = amd_core::RingTestResult::kNotReady;
  amd_core::RingTestResult compute_test[kMaxKernelComputeRings] = {};
  amd_core::RingTestResult sdma_test[kMaxSdmaEngines][2] = {};   // [engine][kGfx / kPage]
  uint32_t compute_rings_ready = 0;          // compute rings whose test passed (a failed one is marked not ready, 7.8 step 7)
  uint32_t clock_gating_absent = 0;          // clock-gating kinds the flags name but no sequence exists for (gaps G-BIFCG, G-DAGBRV, ...)
  uint32_t pg_flags = 0;                     // the power-gating set the RLC resume and the gate used (power_gating_flags)
  bool gfxoff_enabled = false;               // the GFXOFF setup allowed GFXOFF (15.5)
  bool power_gated = false;                  // the 15.3 gate ran (GFXOFF re-allowed through the control)
  bool ras_gds_cleared = false;              // 15.8: the GDS clear ran on compute ring 0 (cold boot of a GFX RAS chip with GDS)
  bool ras_gds_skipped = false;              // 15.8: compute ring 0 was not ready, so the GDS clear did not run
  bool ras_counters_reset = false;           // 15.8 / 18 step 11: the GFX (and Aldebaran MMHUB) counters were reset
};

class AmdGfx9BringUp {
 public:
  AmdGfx9BringUp(allocators::IAllocator& allocator, amd_core::AmdCoreMmio& mmio, AmdGfx9Gc& gc, AmdGfx9Nbio& nbio, AmdGfx9Gmc& gmc,
                 driver::IRegisterSpace* doorbells, IAmdGfx9BringUpPlatform& platform, ISdmaPowerControl* sdma_power = nullptr,
                 IAmdGfx9VmOwner* vm_owner = nullptr);
  ~AmdGfx9BringUp();
  AmdGfx9BringUp(const AmdGfx9BringUp&) = delete;
  AmdGfx9BringUp& operator=(const AmdGfx9BringUp&) = delete;

  // Section 18 steps 3-8 and 10. False: `report` says where it stopped; everything the earlier steps enabled is off again and the
  // buffers of a first bring-up are given back.
  [[nodiscard]] bool init(const BringUpParams& params, BringUpReport* report);
  // 7.12 in order. False when a block reported a failure on the way (the rest still ran); nothing is left enabled.
  [[nodiscard]] bool fini(GfxFiniReason reason, GfxFiniResult* gfx_result = nullptr);
  // Fini with the suspend reason; the buffers and the saved MQDs stay.
  [[nodiscard]] bool suspend() { return fini(GfxFiniReason::kSuspend); }
  // The GART is on (between the GMC step and the fini): a GART change then needs a TLB flush (9.6).
  bool gart_enabled() const { return on_.gmc; }
  // The bring-up again with the parameters of the last init (the MQDs restored).
  [[nodiscard]] bool resume(BringUpReport* report);

  bool running() const { return running_; }
  const BringUpParams& params() const { return params_; }
  const MicrocodeState& microcode() const { return microcode_; }
  // The power-gating set of the running bring-up and whether its 15.3 gate is on.
  uint32_t pg_flags() const { return pg_flags_; }
  bool power_gated() const { return on_.power_gating; }
  // 8.4: the CP jump-table buffer (valid on the chips that may use GFXOFF).
  const BringUpBuffer& cp_table_buffer() const { return buffers_.cp_table; }

  // The rings (null where the chip or the configuration has none, or before init).
  amd_core::AmdCoreRing* gfx_ring() { return gfx_ring_.get(); }
  amd_core::AmdCoreRing* kiq_ring() { return kiq_ring_.get(); }
  amd_core::AmdCoreRing* compute_ring(uint32_t i) { return i < kMaxKernelComputeRings ? compute_ring_[i].get() : nullptr; }
  amd_core::AmdCoreRing* sdma_ring(uint32_t engine, SdmaQueue queue) {
    return engine < kMaxSdmaEngines ? (queue == SdmaQueue::kGfx ? sdma_ring_[engine][0].get() : sdma_ring_[engine][1].get()) : nullptr;
  }
  amd_core::AmdCoreKiq* kiq() { return kiq_.get(); }
  amd_core::AmdCoreWriteback* writeback() { return writeback_.get(); }
  AmdGfx9Ih* ih() { return ih_.get(); }
  AmdGfx9Sdma& sdma() { return sdma_; }
  AmdGfx9Cp& cp() { return cp_; }
  // 9.7: the fault path the IH hands its VM fault entries to (the owner's soft-ring worker runs faults().drain()).
  AmdGfx9Faults& faults() { return faults_; }
  AmdGfx9Ras& ras() { return ras_; }
  AmdGfx9GfxPower& power() { return power_; }
  ArrayView<const KernelQueue> kernel_queues() const { return ArrayView<const KernelQueue>(queues_, queue_count_); }
  // 10.2: the buffers (for the device's own use and for tests).
  const BringUpBuffer& writeback_buffer() const { return buffers_.writeback; }

 private:
  struct Buffers {
    BringUpBuffer writeback, scratch, dummy, ih[kIhRingCount], csb, cp_table, mec_image;
    BringUpBuffer gfx_ring, kiq_ring, kiq_mqd, kiq_backup, kiq_eop;
    BringUpBuffer compute_ring[kMaxKernelComputeRings], compute_mqd[kMaxKernelComputeRings], compute_backup[kMaxKernelComputeRings];
    BringUpBuffer eop;
    BringUpBuffer sdma_ring[kMaxSdmaEngines][2];
  };
  // Which blocks are on, for the unwinding of a failed step and for fini.
  struct Enabled {
    bool nbio = false, gmc = false, ih = false, microcode = false, gfx = false, sdma = false, power_gating = false;
  };

  [[nodiscard]] bool fail(BringUpReport* report, BringUpStage stage, uint32_t detail);
  [[nodiscard]] bool get(BringUpBuffer& buffer, uint64_t bytes, uint64_t alignment);
  [[nodiscard]] bool allocate_buffers();
  void release_buffers();
  void drop_rings();
  [[nodiscard]] bool step_ih(BringUpReport* report);
  [[nodiscard]] bool step_graphics_core(BringUpReport* report);
  [[nodiscard]] bool step_rlc(BringUpReport* report);
  [[nodiscard]] bool step_cp(BringUpReport* report);
  [[nodiscard]] bool step_sdma(BringUpReport* report);
  void step_clock_gating(BringUpReport* report);
  [[nodiscard]] bool step_power_gating(BringUpReport* report);
  [[nodiscard]] bool step_ras_late_init(BringUpReport* report);
  [[nodiscard]] bool gating_used() const;
  [[nodiscard]] GcStatus ungate();
  [[nodiscard]] uint32_t scratch_register() const;
  [[nodiscard]] MqdParams mqd_params(uint32_t ring) const;
  [[nodiscard]] bool run_bring_up(BringUpReport* report);
  void undo();

  allocators::IAllocator& allocator_;
  amd_core::AmdCoreMmio& mmio_;
  AmdGfx9Gc& gc_;
  AmdGfx9Nbio& nbio_;
  AmdGfx9Gmc& gmc_;
  driver::IRegisterSpace* doorbells_;
  IAmdGfx9BringUpPlatform& platform_;
  Chip chip_;
  AmdGfx9Cp cp_;
  AmdGfx9GfxPower power_;
  AmdGfx9Rlc rlc_;
  AmdGfx9Sdma sdma_;
  AmdGfx9GfxFini gfx_fini_;
  AmdGfx9Ras ras_;
  AmdGfx9Faults faults_;

  BringUpParams params_;
  MicrocodeState microcode_;
  GfxoffSetup gfxoff_;
  uint32_t pg_flags_ = 0;
  CuInfo cus_;
  Buffers buffers_;
  bool buffers_ready_ = false;
  bool resuming_ = false;
  bool running_ = false;
  bool page_queues_ = false;
  bool mqd_saved_ = false;
  Enabled on_;
  UniquePointer<amd_core::AmdCoreWriteback> writeback_;
  UniquePointer<AmdGfx9Ih> ih_;
  UniquePointer<amd_core::AmdCoreRing> gfx_ring_, kiq_ring_;
  UniquePointer<amd_core::AmdCoreRing> compute_ring_[kMaxKernelComputeRings];
  UniquePointer<amd_core::AmdCoreRing> sdma_ring_[kMaxSdmaEngines][2];
  UniquePointer<amd_core::AmdCoreFences> kiq_fences_;
  UniquePointer<amd_core::AmdCoreKiq> kiq_;
  KernelQueue queues_[kMaxKernelComputeRings];
  uint32_t queue_count_ = 0;
};

}  // namespace hardware::amd_gfx9
