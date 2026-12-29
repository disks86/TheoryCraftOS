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
// The engines of a GFX8 chip brought up together (docs/Hardware/AMD/VolcanicIslandsPolaris.md section 7, in the order of section 18
// items 4 to 17): the memory controller (golden tables, address map, MC firmware), the GART with its table in VRAM, the interrupt ring,
// the SMU firmware load (the SMC's own image first on discrete parts, then the CP, RLC and SDMA images; SMU 8 on the APUs), the graphics
// block (golden tables, constants, RLC with the clear-state and jump-table buffers and the save/restore lists), the command processor
// (KIQ, graphics ring, kernel compute queues, ring tests), the SDMA engines, the IB tests of every ring, the interrupt sources, the late
// steps of 7.4.8 (fault interrupts, the Carrizo GPR initialisation) and the gating of 15.1 to 15.4; the shutdown of 7.6 in reverse; the
// suspend and resume of 15.7 (the MQDs kept and restored verbatim); and the graphics recovery of 15.6 (soft reset, then step 8: the
// graphics bring-up again, the GPR initialisation and the gating).
//
// In an SR-IOV virtual function (13.5, Tonga and Fiji: detected when the engines are made) the bring-up runs inside the init access
// the host grants and is released after it, a stop or suspend inside the fini access; the guest golden tables replace the native ones,
// the MC firmware and all gating are skipped, the MC is given the guest's address map, the SMU table of contents takes the SR-IOV form
// and SDMA polls its write pointers; the mailbox interrupts (sources 135 and 138) are attached with the others.
//
// What is not here: identification, the video BIOS and posting, the reset on init, the common block and ASPM, bus mastering and the
// interrupt line. Those are AmdPolarisDevice's, which owns the PCI function.
//
// Threads. start(), stop(), suspend() and resume() run in one thread (the device's), never at the same time, and never while another
// thread is inside process_interrupts() (the device stops its deferred work first). The rings take submissions from any thread once
// started (see AmdPolarisCp and AmdPolarisSdma). process_interrupts() and recover_graphics() may be called from several threads (the
// deferred work, a wait loop, a caller of poll()): they take `interrupt_mutex_`, so one runs at a time; counters() copies under it. The
// fast routine only asks interrupt_pending(), which is lock-free.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAcp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVirt.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisFirmwareSet.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfxGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSmu7Load.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSmu8Load.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVm.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_polaris {

// Where start() stopped (the device's status names it).
enum class EngineStage : uint8_t {
  None,          // not started
  Memory,        // 7.2 step 2: the address map (the MC did not go idle)
  McFirmware,    // 8.4
  Gart,          // 9.1 / 9.2: no place for the GART, the VRAM window, the table, the dummy page
  Interrupts,    // 14.1
  SmcStart,      // FirmwarePspSmu.md 7.4 (discrete parts)
  FirmwareLoad,  // 8.3
  Graphics,      // 7.4.2 to 7.4.6
  CommandProcessor,  // 7.4.7
  Sdma,          // 13.2
  IbTests,       // 10.8
  LateInit,      // 7.4.8: the Carrizo GPR initialisation
  Running,
};
const char* engine_stage_name(EngineStage stage);

struct EngineConfig {
  // The CPU window of VRAM from VRAM offset 0 (the frame-buffer BAR, or an APU's carve-out), and the VRAM offset where the unit keeps the
  // GART table and the MC scratch page (kernel_vram_bytes() bytes, inside the window, 64 KiB aligned).
  driver::IRegisterSpace* vram = nullptr;
  uint64_t kernel_vram_offset = 0;
  FbRange fb;                           // MC_VM_FB_LOCATION as the BIOS left it (7.2)
  uint64_t ram_bytes = 4ull << 30;      // system memory, for the VM size of 9.1
  GfxConfig gfx;                        // 1.4
  Identity identity;                    // the SMC image name (kicker boards)
  uint32_t rev_id = 0;
  Variants variants;
  uint32_t num_kcq = kDefaultKernelComputeRings;
  bool msi = false;                     // 14.1 RPTR_REARM
  bool gating = true;                   // 15.1 defaults (off: nothing is gated)
  bool sriov_capable_bios = false;      // 8.4: the MC firmware is skipped
  // Test and recovery aids: the IB tests of 10.8 after the ring tests (on by default, as 18 item 11 asks).
  bool ib_tests = true;
  // 13.4: the audio co-processor of Carrizo and Stoney is started after the graphics engines (it needs the SMU for its power
  // messages) and stopped before them. Off: the block is left as the BIOS left it.
  bool acp = true;
  AcpConfig acp_config;
};

// The VRAM the unit keeps (the GART table of the chip's window and one scratch page), rounded to 64 KiB.
uint64_t kernel_vram_bytes(const ChipInfo& info);

// What the engines report for the status and the tests.
struct EngineCounters {
  uint64_t interrupts = 0, vm_faults = 0, recoveries = 0;
  VmFault last_fault;
  // Gating steps (15.2 to 15.4) that did not finish as asked: the block stays as it was left and the chip runs on (not fatal). The
  // last failure is kept with the step that reported it.
  uint64_t gating_failures = 0;
  GatingStatus last_gating_status = GatingStatus::Done;
  const char* last_gating_step = nullptr;
  // 13.4: the last result of the ACP's start, stop, suspend or resume (NotPresent: no ACP, a virtual function, or switched off). An
  // ACP failure does not fail the bring-up: the GPU runs without the audio co-processor.
  AcpStatus acp_status = AcpStatus::NotPresent;
  uint64_t acp_interrupts = 0;
  // 12: display interrupts routed to the listener (sources 7 to 24 and 42), and display-source entries whose source data the
  // KernelRegisters companion does not list (dropped).
  uint64_t display_interrupts = 0, display_unrecognised = 0;
};

class AmdPolarisEngines {
 public:
  // `doorbells`: the doorbell BAR (null only on Topaz, whose rings publish through registers; the KIQ and compute queues need it).
  AmdPolarisEngines(allocators::IAllocator& allocator, AmdPolarisAccess& access, driver::IRegisterSpace* doorbells,
                    driver::IFirmwareSource* firmware);
  ~AmdPolarisEngines() { stop(); }
  AmdPolarisEngines(const AmdPolarisEngines&) = delete;
  AmdPolarisEngines& operator=(const AmdPolarisEngines&) = delete;

  // Reads the firmware (8.1). Done, or the image that is missing or bad (firmware().failed_name()).
  [[nodiscard]] FirmwareSetStatus load_firmware(const Variants& variants);
  // Sections 7.2 to 7.4.8 and 13.2 in order. False with stage() naming the step; everything is undone (stop()).
  [[nodiscard]] bool start(const EngineConfig& config);
  // 7.6 in reverse bring-up order: gating off, the graphics block, SDMA, the interrupt ring, the GART and VM. Everything allocated is
  // freed. Safe when nothing runs.
  void stop();
  // 15.7: the MQDs stay kept, every block is shut down (7.6), the memory stays allocated for the resume.
  void suspend();
  // 15.7: the whole of section 7 again with the kept memory, the MQDs restored verbatim. False as start() is.
  [[nodiscard]] bool resume();
  // 15.6 graphics soft reset (steps 1 to 7) and step 8: the graphics bring-up of 7.4, the GPR initialisation, the gating. Every fence
  // of the graphics and compute rings that was pending is abandoned (the rings start again at their next sequence).
  [[nodiscard]] bool recover_graphics();

  bool running() const { return stage_ == EngineStage::Running; }
  EngineStage stage() const { return stage_; }
  const char* detail() const { return detail_; }

  // The fast routine's question (lock-free) and the thread half: every IH entry to its handler; then a privileged fault (14.3) runs
  // the recovery. Returns the number of entries.
  bool interrupt_pending() const { return ih_ready_ && ih_.pending(); }
  uint32_t process_interrupts();
  EngineCounters counters() const {
    kernel::ScopedMutex guard(interrupt_mutex_);
    EngineCounters copy = counters_;
    kernel::ScopedMutex gating_guard(gating_mutex_);   // order: interrupt_mutex_, then gating_mutex_
    copy.gating_failures = gating_record_.gating_failures;
    copy.last_gating_status = gating_record_.last_gating_status;
    copy.last_gating_step = gating_record_.last_gating_step;
    copy.acp_status = gating_record_.acp_status;
    return copy;
  }

  AmdPolarisFirmwareSet& firmware() { return firmware_; }
  AmdPolarisCp& cp() { return cp_; }
  AmdPolarisSdma& sdma() { return sdma_; }
  AmdPolarisIh& ih() { return ih_; }
  AmdPolarisGart* gart() { return gart_.has_value() ? &gart_.value() : nullptr; }
  AmdPolarisVirt& virt() { return virt_; }
  // 13.4: the audio co-processor (streams are configured by the audio side through it) and the routine that receives each of its
  // interrupts (source 162), called from process_interrupts() after the ACP acknowledged them. Set it before start().
  AmdPolarisAcp& acp() { return acp_; }
  void set_acp_listener(void (*routine)(void* context, const AcpInterrupt& interrupt), void* context) {
    acp_listener_ = routine;
    acp_listener_context_ = context;
  }
  // 12: the routine that receives every display interrupt (V-update, page flip, vertical, external timing, hot-plug, HPD RX), called from
  // process_interrupts(). The display driver acknowledges each one in the DCE. The sources are attached on chips with display
  // controllers (not Topaz) outside a virtual function, while a listener is set or not (an entry without a listener is counted only).
  // Set it before start().
  void set_display_listener(void (*routine)(void* context, const DisplayInterrupt& interrupt), void* context) {
    display_listener_ = routine;
    display_listener_context_ = context;
  }
  bool virtual_function() const { return virt_.active(); }
  const GfxConstants& constants() const { return constants_; }
  const GatingContext& gating() const { return gating_; }
  const GartPlacement& gart_placement() const { return placement_; }

 private:
  [[nodiscard]] bool fail(EngineStage stage, const char* detail);
  [[nodiscard]] bool bring_up(bool resume);
  [[nodiscard]] bool start_memory(bool resume);
  [[nodiscard]] bool start_interrupts(bool resume);
  [[nodiscard]] bool start_firmware(bool resume);
  [[nodiscard]] bool start_smc();
  [[nodiscard]] bool start_graphics(bool restore_mqds);
  [[nodiscard]] bool start_sdma(bool resume);
  [[nodiscard]] bool run_ib_tests();
  [[nodiscard]] bool late_init();
  void apply_gating(bool gate);
  void shutdown_blocks();
  void release_memory();
  void save_gart_table();
  [[nodiscard]] bool recover_virtual_locked(bool host);
  static void on_vm_fault(void* context, const IhEntry& entry);
  static void on_acp(void* context, const IhEntry& entry);
  static void on_display(void* context, const IhEntry& entry);
  bool display_wanted() const;
  [[nodiscard]] bool attach_display_sources();
  void detach_display_sources();
  bool acp_wanted() const;
  void start_acp(bool resume);
  void record_acp(AcpStatus status);

  allocators::IAllocator& allocator_;
  AmdPolarisAccess& access_;
  driver::IRegisterSpace* doorbells_;
  driver::IFirmwareSource* firmware_source_;
  AmdPolarisFirmwareSet firmware_;
  EngineConfig config_;
  EngineStage stage_ = EngineStage::None;
  const char* detail_ = "";
  bool suspended_ = false;

  // Memory (9).
  GartPlacement placement_;
  VmLayout vm_;
  driver::DmaBuffer dummy_page_;
  Optional<driver::RegisterWindow> table_window_;
  Optional<AmdPolarisGart> gart_;
  bool gart_enabled_ = false;
  ByteBuffer saved_table_;              // 15.7: the GART table across a suspend (VRAM may lose power)

  // SR-IOV guest (13.5).
  AmdPolarisVirt virt_;
  bool virt_attached_ = false;

  // Interrupts (14).
  AmdPolarisIhMemory ih_memory_;
  AmdPolarisIh ih_;
  AmdPolarisIhSources sources_;
  IhHandler vm_fault_handler_{&AmdPolarisEngines::on_vm_fault, this};
  bool ih_ready_ = false;
  bool sources_attached_ = false;

  // Firmware load (8.3).
  AmdPolarisSmu7Loader smu7_;
  AmdPolarisSmu8Loader smu8_;

  // Graphics (7.4).
  GfxConstants constants_;
  AmdPolarisGartBuffer clear_state_, jump_table_, ib_page_;
  uint32_t staging_[2048] = {};
  List<uint32_t> rlc_format_;
  RlcListLayout rlc_layout_;
  AmdPolarisCp cp_;
  AmdPolarisCpRingMemory graphics_memory_, kiq_memory_, compute_memory_[kMaxKernelComputeRings];
  bool cp_started_ = false;

  // SDMA (13.2).
  AmdPolarisSdma sdma_;
  AmdPolarisSdmaRingMemory sdma_memory_[kSdmaMaxEngines];
  bool sdma_started_ = false;

  // Audio co-processor (13.4).
  AmdPolarisAcp acp_;
  IhHandler acp_handler_{&AmdPolarisEngines::on_acp, this};
  bool acp_attached_ = false;
  bool acp_suspended_ = false;
  void (*acp_listener_)(void*, const AcpInterrupt&) = nullptr;
  void* acp_listener_context_ = nullptr;

  // Display interrupts (12).
  IhHandler display_handler_{&AmdPolarisEngines::on_display, this};
  bool display_attached_ = false;
  void (*display_listener_)(void*, const DisplayInterrupt&) = nullptr;
  void* display_listener_context_ = nullptr;

  // Power (15).
  GatingContext gating_;
  bool gated_ = false;
  // Gating results: apply_gating() runs with and without interrupt_mutex_ held (the recovery holds it), so they have their own lock,
  // always taken last.
  void record_gating(const char* step, GatingStatus status);
  mutable kernel::Mutex gating_mutex_;
  EngineCounters gating_record_;

  // Serialises process_interrupts() and recover_graphics(); guards counters_ and faults_seen_.
  mutable kernel::Mutex interrupt_mutex_;
  EngineCounters counters_;
  uint64_t faults_seen_ = 0;
  [[nodiscard]] bool recover_graphics_locked();
};

}  // namespace hardware::amd_polaris
