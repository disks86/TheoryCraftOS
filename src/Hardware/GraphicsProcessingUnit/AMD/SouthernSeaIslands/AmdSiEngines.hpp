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

// The engines of one GFX6 / GFX7 GPU brought up in the order of docs/Hardware/AMD/SouthernSeaIslands.md section 7.1 (and the checklist of
// section 18), on the libraries of this unit:
//   3. golden registers (7.2);                    4. memory sizing (9.7; the firmware was loaded by the device before anything is written);
//   5. PCIe link speed and ASPM (7.3);             6. MC address map (7.4) and, on discrete cards, the MC microcode (8.3);
//   7. VM context 0 over the GART and contexts 1 to 15 (7.5);                     8. graphics block configuration (7.6);
//   9. RLC buffers, write-back page, IH ring, CP and DMA rings (15.3, 7.8, 7.10, 14.1);
//  10. interrupts: every source masked, the RLC started (14.1 step 2, 7.7, with the RLC buffers programmed in its gating step), bus
//      mastering, the IH ring, the fence sources; the SRBM read-error self-test of 18.6;
//  11. CP microcode, the CP rings with their ring tests (7.8, 7.11), on GFX7 the MEC and two compute queues with their ring tests (7.9),
//      the DMA / SDMA engines with their ring tests (7.10);
//  14. the indirect-buffer tests of every CP ring and copy engine, each waiting for its fence through the IH (7.11, 10.4).
// Clock and power gating (15.1, 15.2) run in the RLC's gating step of 10, with the flags of the options. Steps 12 (UVD, VCE, display,
// audio) and 13 (power management) are other checklist items (I1, I2, J5) and are not run here.
//
// Every step that fails stops the bring-up, and stop() undoes what was done in the order of 15.7 (interrupts off, engines halted, RLC
// stopped, gating off, VM off, memory back, bus mastering as it was). stop() is also the suspend of 15.7; start() again is the resume (after the caller
// re-posted the card): all state is rebuilt, nothing is kept in video memory.
//
// Interrupts: the device's fast routine calls interrupt(), which only signals the deferred work; its thread runs process_interrupts() (the
// IH ring, VM faults, SRBM read errors, then the fence words of the rings the entries named). Without a thread or without an interrupt
// line, every wait calls process_interrupts() itself. Fence waits block on the timelines when a thread delivers them.
//
// Threads: start(), stop() and the waits run in the device's thread; process_interrupts() may run at the same time in the work thread (the
// IH lets one CPU in; the fence timelines are thread-safe). interrupt() is lock-free.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDispatch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFence.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPageTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPcie.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRlc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRlcBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVram.hpp"

namespace hardware::amd_si {

// What failed (or "Running"). The device puts the name in its status text.
enum class EngineStatus : uint8_t {
  Running,
  NotStarted,
  BadOptions,         // a ring or GART size the libraries refuse
  NoVideoMemory,      // the video-memory window holds nothing past the reserved part, or the scratch page did not fit
  NoDisplayStop,      // a chip with a display engine and no IAmdSiDisplayStop (7.4 step 3)
  DisplayStopFailed,
  McBusy,             // 7.4 step 4 / 10
  McNotAnswering,     // MC_SEQ_SUP_CNTL read all ones (8.3)
  NoMemory,           // system memory, video memory or the GART ran out
  GartPlacement,      // no hole of the 40-bit space holds the GART (7.4)
  VmFailed,           // the VM refused its configuration (7.5)
  RlcFailed,          // 7.7: no RLC image, or its buffers (15.3) could not be built
  IhFailed,           // 14.1
  CpLoadFailed,       // 7.8 microcode
  CpRingFailed,       // 7.8 ring start or a ring test (7.11)
  ComputeFailed,      // 7.9 MEC, queues or a compute ring test
  DmaFailed,          // 7.10 or a DMA ring test
  IbTestFailed,       // 7.11 indirect buffer on a CP ring
  DmaIbTestFailed,    // 7.11 indirect buffer on a copy engine
};
const char* engine_status_name(EngineStatus status);

struct EngineOptions {
  bool pcie = true;                                       // 7.1 step 5 on discrete cards
  PcieOptions pcie_options;
  uint32_t vm_size_gib = kDefaultVmSizeGib;               // 9.1
  uint64_t gart_bytes = 0;                                // 0: default_gart_bytes(chip)
  // The start of video memory the firmware's display scans out of and its own reservations: kept out of the allocator (the document does
  // not say where the firmware framebuffer is; status file). Capped at half the window.
  uint64_t reserved_vram_bytes = 64ull << 20;
  uint32_t ih_ring_bytes = AmdSiIh::kDefaultRingBytes;
  bool ih_writeback = true;                               // 14.1 step 5: mirror the write pointer to memory
  uint32_t gfx_ring_bytes = AmdSiCpRing::kDefaultBytes;   // GFX6 ring 0, GFX7 graphics ring
  uint32_t aux_ring_bytes = 256u << 10;                   // GFX6 CP rings 1 and 2
  uint32_t dma_ring_bytes = AmdSiDmaRing::kDefaultBytes;
  uint32_t compute_ring_bytes = 256u << 10;               // GFX7 compute queues
  StartStateStyle start_state = StartStateStyle::Amdgpu;
  bool interrupt_self_test = true;                        // 18.6
  // 15.1 / 15.2: the feature flags of this driver set (gating_features()); off clears them, so every block is put in its ungated state.
  GatingDriver gating_driver = GatingDriver::Radeon;
  bool clock_gating = true;
  bool power_gating = true;
};

// The register 18.6 reads to raise the SRBM read error: the last dword of the SRBM range (0x0E00 - 0x0EFF of 5.1), which the Registers
// companion lists for neither generation. (The document says "a non-existent register" without naming one: status file.)
inline constexpr uint32_t kMissingSrbmRegister = 0xEFC;
// 18.6: how long the self-test waits for its IH entry.
inline constexpr uint64_t kInterruptTestTimeoutUs = 100000;
// GFX7: the compute queues the bring-up makes (MEC 1, pipe 0, queues 0 and 1: FenceRing Compute0 and Compute1) and their doorbells (6.5).
inline constexpr uint32_t kComputeQueues = 2;
// The doorbell window the device maps (6.5: compute 0x10 + n, the SDMA slots 0x1E0 / 0x1E1).
inline constexpr uint64_t kDoorbellWindowBytes = 0x1000;

// What start() found and did, for the status file's "what to look at first", user space (17) and the tests.
struct EngineReport {
  McLoadResult mc;
  PcieSpeedResult pcie_speed;
  PcieAspmResult pcie_aspm;
  uint64_t gart_start = 0, gart_bytes = 0;
  uint32_t mc_arb_ramcfg = 0, mc_shared_chmap = 0;
  RlcStartResult rlc;
  GatingFeatures gating;   // the flags the RLC's gating step used (15.2)
  CpLoadResult cp;
  CpStartResult cp_rings;
  DmaStartResult dma;
  RingTestStatus compute_ring_test[kComputeQueues] = {RingTestStatus::Passed, RingTestStatus::Passed};
  RingTestStatus ib_test[3] = {RingTestStatus::Passed, RingTestStatus::Passed, RingTestStatus::Passed};
  RingTestStatus dma_ib_test[kDmaEngineCount] = {RingTestStatus::Passed, RingTestStatus::Passed};
  bool interrupt_test_run = false;
  bool interrupt_test_passed = false;   // 18.6: the SRBM read error came through the IH
};

// Where the engines find the device (everything the device mapped and decided).
struct EngineContext {
  AmdSiRegisterAccess* access = nullptr;
  Identity identity;
  MemoryInfo memory;
  uint32_t mc_seq_misc0 = 0;
  uint64_t vram_bytes = 0;
  FbRange fb;                                   // MC_VM_FB_LOCATION as the firmware left it (7.4 last paragraph)
  driver::IRegisterSpace* vram_window = nullptr;   // BAR 0 (or the APU carve-out) from the first byte of video memory
  driver::IRegisterSpace* doorbells = nullptr;     // GFX7 doorbell BAR (6.5)
  const IPciBus* pci = nullptr;
  PciAddress address = {};
  const AmdSiFirmware* firmware = nullptr;
  IAmdSiDisplayStop* display = nullptr;
  AmdSiDisplay* display_engine = nullptr;          // the display sources of 14.2 (vertical blank / line, page flip, HPD) go here
};

// The video engines' half of 14.2 sources 124 (UVD) and 167 (VCE, source data = ring): AmdSiVideo. Called from process_interrupts(), in the
// deferred work's thread or in a waiter; it must not block.
class IAmdSiVideoInterrupts {
 public:
  virtual void video_interrupt(IhSource source, uint32_t source_data) = 0;

 protected:
  IAmdSiVideoInterrupts() = default;
  ~IAmdSiVideoInterrupts() = default;
};

class AmdSiEngines {
 public:
  AmdSiEngines(allocators::IAllocator& allocator, const EngineContext& context);
  ~AmdSiEngines() { stop(); }
  AmdSiEngines(const AmdSiEngines&) = delete;
  AmdSiEngines& operator=(const AmdSiEngines&) = delete;

  // Steps 3 to 14 of 7.1. `message_interrupt`: the device attached an MSI line (sets IH_CNTL.RPTR_REARM, 14.1 step 7). On failure everything
  // done is undone (stop()) and the step that failed is returned.
  [[nodiscard]] EngineStatus start(const EngineOptions& options, bool message_interrupt);
  // 15.7: fences abandoned as failed, interrupts and the IH off, CP / MEC / DMA halted, RLC stopped, VM off, memory given back, bus
  // mastering as it was. Safe at any point of start() and when nothing was started.
  void stop();
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  EngineStatus status() const { return status_; }

  // --- interrupts
  // The fast routine's half (any context, lock-free): true when the IH is live and the deferred work was signalled.
  bool interrupt();
  // The thread half: the IH entries handled, then the fences of the rings they named. Returns the number of entries.
  uint32_t process_interrupts();
  bool interrupts_threaded() const { return work_.threaded(); }
  // Whether the device's line delivers interrupts (set by the device before start(); without it every wait polls).
  void set_line_attached(bool attached) { __atomic_store_n(&line_attached_, attached, __ATOMIC_RELEASE); }
  // Where sources 124 and 167 go (nullptr: counted only). The sink must outlive the engines' interrupt processing: the device clears it only
  // after stop().
  void set_video_interrupts(IAmdSiVideoInterrupts* sink) { __atomic_store_n(&video_sink_, sink, __ATOMIC_RELEASE); }

  // --- fences (10.4)
  AmdSiFences& fences() { return fences_; }
  // Waits for `fence` of `ring` up to `timeout_us`: by blocking on the timeline when a thread delivers the interrupts, else by processing
  // the IH itself every 100 us of the device's clock. True when it finished (not failed).
  [[nodiscard]] bool wait_fence(FenceRing ring, uint64_t fence, uint64_t timeout_us);

  // --- compute (11.5)
  // Runs `request` on `ring` (GFX6 Cp0 - Cp2, GFX7 Cp0, Compute0, Compute1) in VMID 0 (the kernel's GART space): the HDP flush and the
  // shader-cache invalidate, the preamble, the program and grid, the dispatch and a fence with its interrupt, as one submission. `fence`
  // gets the fence to wait for (wait_fence). Nothing is submitted unless all of it is accepted; RingFull when the ring has not room yet.
  // Submissions on one ring are serialised, so fences are written in the order they are created.
  [[nodiscard]] DispatchStatus dispatch(FenceRing ring, const ComputeDispatch& request, uint64_t* fence);

  // --- what the bring-up built (valid while running)
  const EngineReport& report() const { return report_; }
  const GfxConfig& gfx_config() const { return gfx_config_; }
  AmdSiGart& gart() { return gart_; }
  AmdSiVram& vram() { return vram_; }
  AmdSiVm& vm() { return vm_; }
  AmdSiIh& ih() { return ih_; }
  AmdSiWriteback& writeback() { return writeback_; }
  AmdSiCpRing& cp_ring(uint32_t index) { return cp_rings_[index < 3 ? index : 0]; }
  AmdSiDmaRing& dma_ring(uint32_t engine) { return dma_rings_[engine < kDmaEngineCount ? engine : 0]; }
  AmdSiComputeQueue& compute_queue(uint32_t index) { return compute_[index < kComputeQueues ? index : 0]; }
  AmdSiRlc& rlc() { return rlc_; }
  AmdSiCp& cp() { return cp_; }
  // 15.1 / 15.2 gating (also the reset hook of 15.6).
  AmdSiGating& gating() { return gating_; }

  // Interrupt statistics (atomics, any thread).
  uint64_t srbm_read_errors() const { return __atomic_load_n(&srbm_read_errors_, __ATOMIC_ACQUIRE); }
  uint64_t vm_faults() const { return __atomic_load_n(&vm_faults_, __ATOMIC_ACQUIRE); }
  uint64_t interrupt_entries() const { return __atomic_load_n(&entries_, __ATOMIC_ACQUIRE); }
  // 14.2 sources 184 / 185 (privileged register access or instruction in an IB) and, on GFX7, 241 / 247 (SDMA privileged or illegal
  // instruction): counted here, the offending engine kept. No kernel ring raises them; resetting the user context that did is the user
  // submission path's (status file H4b2).
  uint64_t privileged_faults() const { return __atomic_load_n(&privileged_faults_, __ATOMIC_ACQUIRE); }
  uint64_t sdma_illegal_faults() const { return __atomic_load_n(&sdma_illegal_faults_, __ATOMIC_ACQUIRE); }
  // 14.2 sources 230 / 231 (the thermal directions), counted; the response is the DPM's (status file J5f).
  uint64_t thermal_events() const { return __atomic_load_n(&thermal_events_, __ATOMIC_ACQUIRE); }
  // The last of those events decoded (source, engine, pipe, queue); valid when one of the three counters is above 0.
  IhEvent last_error_event() const;
  // The last VM fault decoded (9.5); valid when vm_faults() > 0.
  VmFault last_vm_fault() const;

 private:
  class RlcSetup;
  [[nodiscard]] EngineStatus bring_up(const EngineOptions& options, bool message_interrupt);
  [[nodiscard]] EngineStatus map_memory(const EngineOptions& options);
  [[nodiscard]] EngineStatus enable_vm(const EngineOptions& options);
  [[nodiscard]] EngineStatus allocate_rings(const EngineOptions& options);
  [[nodiscard]] EngineStatus start_interrupts(const EngineOptions& options, bool message_interrupt);
  [[nodiscard]] EngineStatus start_rings(const EngineOptions& options);
  [[nodiscard]] EngineStatus run_ib_tests();
  void interrupt_self_test();
  void set_bus_master(bool on);
  [[nodiscard]] bool wait_timeline(driver::FenceTimeline* timeline, FenceRing ring, uint64_t fence, uint64_t timeout_us);
  bool delivered_by_thread() const;
  static void on_event(void* context, const IhEvent& event);
  static void on_work(void* context);
  static bool wait_ib_fence(void* context, uint64_t timeout_us);

  allocators::IAllocator& allocator_;
  EngineContext context_;
  AmdSiRegisterAccess& access_;
  const ChipInfo& info_;
  EngineStatus status_ = EngineStatus::NotStarted;
  EngineReport report_;

  IAmdSiVideoInterrupts* video_sink_ = nullptr;
  AmdSiVram vram_;
  AmdSiVm vm_;
  AmdSiGart gart_;
  driver::DmaBuffer dummy_page_;
  uint64_t scratch_page_ = 0;
  AmdSiIh ih_;
  AmdSiWriteback writeback_;
  AmdSiFences fences_;
  AmdSiRlc rlc_;
  AmdSiRlcBuffers rlc_buffers_;
  AmdSiGating gating_;
  AmdSiCp cp_;
  AmdSiGfx gfx_;
  GfxConfig gfx_config_;
  AmdSiCpRing cp_rings_[3];
  AmdSiDmaRing dma_rings_[kDmaEngineCount];
  AmdSiMec mec_;
  AmdSiComputeQueue compute_[kComputeQueues];
  driver::DeferredWork work_;
  driver::FenceTimeline srbm_timeline_;
  kernel::Mutex submit_mutex_[kFenceRingCount];   // dispatch(): one submitter per ring between next() and the ring write   // one number per self-test read; signalled when source 96 arrives

  // What stop() has to undo.
  bool vm_enabled_ = false;
  bool rlc_started_ = false;
  bool gating_set_ = false;   // the RLC's gating step ran: stop() turns gating off again
  bool ih_enabled_ = false;
  bool cp_loaded_ = false;
  bool dma_started_ = false;
  bool bus_master_changed_ = false;
  uint32_t saved_command_ = 0;

  // Shared with the interrupt paths.
  bool running_ = false;
  bool live_ = false;              // the IH is enabled and the work may process it
  bool line_attached_ = false;
  uint64_t srbm_read_errors_ = 0, vm_faults_ = 0, entries_ = 0;
  uint64_t privileged_faults_ = 0, sdma_illegal_faults_ = 0, thermal_events_ = 0;
  mutable kernel::Mutex fault_mutex_;
  VmFault last_fault_;
  IhEvent last_error_event_;   // under fault_mutex_
};

}  // namespace hardware::amd_si
