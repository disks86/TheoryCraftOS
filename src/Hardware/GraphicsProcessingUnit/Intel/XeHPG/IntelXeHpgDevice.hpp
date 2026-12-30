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

// One Xe-HPG / Xe-LPG device brought up in the order of docs/Hardware/Intel/XeHPG.md 7.1, taken down, reset (15.4), suspended and
// resumed (15.7). It owns the parts the other files of the unit describe and calls them at their place in the order:
//
//   1  PCI: D0, BARs, memory decoding and bus mastering (enable_pci, 4.3); BAR 0's register half and its GGTT half mapped.
//   2  identify (device ID and revision; GMD_ID of both GTs and of the display on Meteor Lake / Arrow Lake).
//   3  discrete parts: driver FLR (15.4) unless the firmware disabled it.
//   4  discrete parts: the boot firmware (pcode 0x7e, 3 minutes) and LMEM_INIT; the device-level workaround of 16.1 (Wa_22010954014).
//   5  the tile count (one tile).
//   7  each GT (primary, then media): the fuses read with every well the platform can have, forcewake rebuilt for the fused engines
//      (6.2, checked against the document), stale requests dropped, every well taken.
//   8  each GT: IntelMemMcr with the steering targets of 6.3, the DG2 implicit defaults, the cross-check of D5.
//   6  memory (9.1 / 9.2): local memory and its allocator on DG2 / ATS-M, stolen memory on Meteor Lake / Arrow Lake. It runs after 7 and 8
//      because the flat-CCS base is an MCR register and the stolen-memory clip is read on the media GT.
//   9  each GT: the PAT (9.5).
//  10  the GGTT: a zeroed scratch page (local memory on DG2, read through BAR 2; system memory otherwise), every entry on it, flushed with
//      the family's GUC_TLB_INV_CR (9.3).
//  11  each GT: the engine list from the fuses with the CCS-mode plan (10.6).
//  12  each GT: the GT workaround list applied and verified (7.3), kept for a reset or resume.
//  13  each GT: the reference clock (7.4) and the MOCS tables (9.6).
//  14  each engine: a status page in the GGTT and the engine defaults (7.6), the engine workaround list with the whitelist (7.2), the
//      context list kept for the default context.
//  15  firmware: the GuC / HuC are not loaded by this unit yet (status item G4): the engines run on the direct execlist port (10.3), RC6 is
//      the host's (15.1) and the frequency stays where the pcode puts it (15.2 needs the GuC's SLPC).
//  16  the compute engines: RCU_MODE (and CCS_MODE in fixed mode) on the first render / compute engine (7.7, 10.6).
//  17  interrupts (14.1): reset, the hardware errors latched before load collected (14.3), the MSI vector attached, enabled.
//  19  power: power gating with its hysteresis (15.3) and host RC6 (15.1) on each GT; every forcewake well released.
//  20  the display: presence is known from the identity (12); driving it is the display unit's (status item J1).
//
//  18  each GT: the default context image of every engine class (10.2), recorded on the class's first engine through the direct execlist
//      port (10.3) and kept as the template of later contexts (default_context()). The GSC engine (class OTHER) runs only the GSC
//      firmware's commands (13): it gets no template. The templates survive a reset and a suspend (they are copies in system memory).
//
// A failing step undoes everything before it (interrupts reset and the vector detached, RC6 and power gating off, the wells released,
// the memory given back, bus mastering off) and names itself in failed_step(). After a full GT reset (reset_gt) and on resume the
// per-GT steps 7 to 9 and 11 to 17 and 19 run again from the recorded lists (7.1, last paragraph; 15.7).
//
// Threading: start, stop, suspend, resume and the resets take the device's mutex. The interrupt's fast routine (on_interrupt) only runs
// the top half of 14.2 and signals the thread half (DeferredWork); without a thread or a vector poll() runs both.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDefaultContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgLocalMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgWorkarounds.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_mem {
class IntelMemForcewake;
class IntelMemMcr;
class IntelMemTlb;
class IntelMemUncore;
}  // namespace hardware::intel_mem

namespace hardware::intel_xehpg {

// The steps of 7.1 as start() names them (in the order it runs them).
enum class DeviceStep : uint8_t {
  None,
  Pci,                 // 1
  Map,                 // 1: BAR 0 (registers, GGTT) and BAR 2 windows
  Identify,            // 2
  Flr,                 // 3
  BootFirmware,        // 4
  DeviceWorkarounds,   // 4 (16.1)
  Tiles,               // 5
  Forcewake,           // 7
  Steering,            // 8
  Memory,              // 6
  Pat,                 // 9
  Ggtt,                // 10
  Engines,             // 11
  GtWorkarounds,       // 12
  Mocs,                // 13
  EngineSetup,         // 14
  Compute,             // 16
  Interrupts,          // 17
  DefaultContext,      // 18
  Power,               // 19
  Running,
};
const char* device_step_name(DeviceStep step);

struct XeHpgDeviceOptions {
  uint32_t compute_engines = 1;          // CCS engines exposed (10.6: 1 is both Linux drivers' default; 1, 2 or 4)
  bool flr = true;                       // 7.1 step 3 (also at stop, 15.4)
  bool opregion = false;                 // GU_MISC GSE for ACPI opregion requests (14.1 step 4)
  // The local APIC id the MSI message goes to (x86); empty: the boot core's. Tests set it, since the host has no APIC ids.
  Optional<uint64_t> msi_destination;
};

// Engine classes 0 to 5 (render, video, video enhancement, copy, other, compute): the slots of XeHpgGtState::golden.
inline constexpr uint32_t kEngineClassSlots = 6;

// One GT's parts and recorded lists. Large (the per-engine lists): kept behind a UniquePointer.
struct XeHpgGtState {
  GtKind kind = GtKind::Primary;
  FuseRegisters fuses;
  XeHpgTopology topology;
  XeHpgEngineList engines;
  CcsModePlan ccs;
  bool has_ccs = false;                  // the plan applies (the GT has compute engines)
  ReferenceClock clock;
  XeHpgSteeringCheck steering;
  UniquePointer<intel_mem::IntelMemForcewake> forcewake;
  UniquePointer<intel_mem::IntelMemUncore> uncore;
  UniquePointer<intel_mem::IntelMemMcr> mcr;
  UniquePointer<XeHpgGtReset> reset;
  WaRegisterList gt_list;                         // 7.2: lost on a full GT reset
  WaRegisterList engine_lists[kMaxEngines];       // 7.2: lost on an engine reset (also the GuC's save/restore list)
  WaRegisterList context_lists[kMaxEngines];      // 7.2: the default context's (with BLIT_CCTL of 7.6 step 5)
  WaRegisterList ccs_list;                        // 7.7 / 10.6: on the first render / compute engine
  uint64_t status_page_ggtt[kMaxEngines] = {};    // 7.6 step 2
  Optional<intel_mem::IntelMemGoldenContext> golden[kEngineClassSlots];   // 7.1 step 18: per engine class (empty: not recorded)
  bool wells_held = false;
  bool power_gating = false;
  bool rc6 = false;
};

class IntelXeHpgDevice {
 public:
  static constexpr uint64_t kRegisterWindowBytes = kRegisterBytes;   // BAR 0 bytes 0 to 4 MiB
  static constexpr uint64_t kGgttWindowBytes = 8ull << 20;           // 1 Mi entries of 8 bytes: a 4 GiB GGTT (9.3)
  static constexpr uint64_t kStatusPageBytes = 4096;

  IntelXeHpgDevice(const driver::DriverServices& services, const PciDeviceInfo& pci, const XeHpgDeviceOptions& options);
  ~IntelXeHpgDevice();
  IntelXeHpgDevice(const IntelXeHpgDevice&) = delete;
  IntelXeHpgDevice& operator=(const IntelXeHpgDevice&) = delete;

  // 7.1 as described above. Ok and running; otherwise the step that failed is failed_step() with failed_status(), and nothing is left
  // enabled. NotReady without the services it needs (PCI, allocator, time, a register source); Busy when it runs already.
  [[nodiscard]] XeHpgStatus start();
  // 15.4 "at unload": interrupts reset and detached, RC6 and power gating off, the wells released, the driver FLR on the discrete parts,
  // bus mastering off, everything given back. Safe in any state.
  void stop();
  // 15.7 suspend: per GT the wells taken, power gating and RC6 off; interrupts reset (14.1 step 1); the wells released and the forcewake
  // state cleared. NotReady when not running.
  [[nodiscard]] XeHpgStatus suspend();
  // 15.7 resume: the boot firmware waited for (discrete), the device-level workaround again, the GGTT written again from its shadow and
  // the scratch page cleared again, then every GT restarted as after a full reset, interrupts enabled, power management on. NotReady
  // unless suspended; on failure the device is stopped (nothing enabled) and failed_step() names the step.
  [[nodiscard]] XeHpgStatus resume();
  // 15.4 full GT reset of one GT, then its per-GT initialization again (7.1 last paragraph). NotReady when not running; Unsupported for
  // the media GT on DG2 / ATS-M; the reset's status (Timeout, NoWake, Dead) otherwise, after which the device is stopped.
  [[nodiscard]] XeHpgStatus reset_gt(GtKind gt);
  // 15.4 engine reset of one engine, then its engine workaround list again for every engine whose state the reset took.
  // `*affected` (if given) gets the engines the reset took, bit i for engines.engines[i] of the GT (a render reset takes the compute
  // engines with it, 15.4).
  [[nodiscard]] XeHpgStatus reset_engine(GtKind gt, intel_mem::EngineClass engine_class, uint32_t instance, uint32_t* affected = nullptr);

  // The interrupt's fast routine (14.2 steps 1 and 2): true when the interrupt was this device's.
  static bool fast_routine(void* context);
  // Without an interrupt vector or a thread: runs the top half and, if it claimed something, the thread half. True when it did work.
  bool poll();

  bool running() const { return state_ == State::Running; }
  bool suspended() const { return state_ == State::Suspended; }
  DeviceStep failed_step() const { return failed_step_; }
  XeHpgStatus failed_status() const { return failed_status_; }
  const XeHpgIdentity& identity() const { return identity_; }
  const XeHpgBars& bars() const { return bars_; }
  const LocalMemoryLayout& local_memory() const { return local_layout_; }
  const IntegratedStolenLayout& stolen() const { return stolen_layout_; }
  const BootFirmwareStatus& boot_firmware() const { return boot_; }
  const FlrResult& flr() const { return flr_result_; }
  const XeHpgHardwareErrors& latched_errors() const { return latched_errors_; }
  // The GT of a kind; null for the media GT on DG2 / ATS-M or before start().
  const XeHpgGtState* gt(GtKind kind) const;
  XeHpgLocalMemory* local_allocator() { return local_.get(); }
  intel_mem::IntelMemGgtt* ggtt() { return ggtt_.get(); }
  IntelXeHpgInterrupts* interrupts() { return interrupts_.get(); }
  bool interrupt_attached() const { return line_attached_; }
  uint64_t scratch_address() const { return scratch_address_; }
  // Interrupts the thread half handled (the user interrupts of every engine, the hardware errors, ...), for the status and tests.
  uint64_t interrupts_serviced() const { return __atomic_load_n(&serviced_, __ATOMIC_RELAXED); }
  const XeHpgInterruptReport& last_report() const { return last_report_; }
  // The memory the device offers (probe): usable local memory on DG2 / ATS-M, stolen memory otherwise.
  uint64_t vram_bytes() const;
  // 15.6 package temperature on DG2 / ATS-M; -1 where there is none or it cannot be read.
  int32_t temperature_millicelsius();
  XeHpgHwmon* hwmon() { return hwmon_.get(); }
  // 7.1 step 18: the recorded default image of an engine class on a GT (what IntelMemLogicalContext::create_from_golden takes); null for
  // a class the GT does not have, the GSC engine, or before start().
  const intel_mem::IntelMemGoldenContext* default_context(GtKind gt, intel_mem::EngineClass engine_class) const;
  // The CPU view and GGTT address of the global status page of engine `index` of a GT (7.6 step 2). False for an engine the GT does not
  // have or before start().
  [[nodiscard]] bool engine_status_page(GtKind gt, uint32_t index, ArrayView<uint32_t>* view, uint64_t* ggtt);
  // The uncore of a GT (null where there is none).
  intel_mem::IntelMemUncore* uncore(GtKind gt) const;
  intel_mem::IntelMemMcr* mcr(GtKind gt) const;
  // Called by the interrupt's thread half (and poll()) after every interrupt it serviced, with the report, outside the device's locks:
  // the scheduler's completion path (context switches and user interrupts of the engines, 14.2). Null clears it. Set it while no
  // interrupt can run its thread half concurrently with the change (before the scheduler starts, after it stopped).
  using EngineListener = void (*)(void* context, const XeHpgInterruptReport& report);
  void set_engine_listener(EngineListener listener, void* context) {
    __atomic_store_n(&listener_context_, context, __ATOMIC_RELEASE);
    __atomic_store_n(&listener_, listener, __ATOMIC_RELEASE);
  }
  // The software context IDs of the direct port (10.3), shared by every context this device submits.
  XeHpgSoftwareIds& software_ids() { return software_ids_; }
  // 17.1: what user space is told about the running device (make_xe_facts / make_i915_facts take it). `system_memory_bytes` and
  // `system_free_bytes` are the RAM user buffers may use, which the device does not know. The pointers stay valid while the device runs
  // (until stop, suspend or a GT reset). NotReady when not running.
  [[nodiscard]] XeHpgStatus uapi_inputs(uint64_t system_memory_bytes, uint64_t system_free_bytes, XeHpgUapiInputs* out) const;

 private:
  enum class State : uint8_t { Stopped, Running, Suspended };

  [[nodiscard]] XeHpgStatus bring_up();
  [[nodiscard]] XeHpgStatus map_windows();
  [[nodiscard]] XeHpgStatus discrete_start(bool resume);
  [[nodiscard]] XeHpgStatus build_gt(GtKind kind, UniquePointer<XeHpgGtState>& slot);
  [[nodiscard]] XeHpgStatus start_forcewake(XeHpgGtState& gt);
  [[nodiscard]] XeHpgStatus start_steering(XeHpgGtState& gt);
  [[nodiscard]] XeHpgStatus probe_memory();
  [[nodiscard]] XeHpgStatus setup_ggtt();
  [[nodiscard]] XeHpgStatus clear_scratch();
  [[nodiscard]] XeHpgStatus plan_engines(XeHpgGtState& gt);
  [[nodiscard]] XeHpgStatus build_lists(XeHpgGtState& gt);
  [[nodiscard]] XeHpgStatus bind_status_pages();
  [[nodiscard]] XeHpgStatus program_gt(XeHpgGtState& gt, DeviceStep* step);
  [[nodiscard]] XeHpgStatus program_engines(XeHpgGtState& gt);
  [[nodiscard]] XeHpgStatus start_interrupts();
  [[nodiscard]] XeHpgStatus start_power(XeHpgGtState& gt);
  [[nodiscard]] XeHpgStatus record_default_contexts();
  [[nodiscard]] XeHpgStatus record_default_context(XeHpgGtState& gt, uint32_t index);
  void attach_interrupt();
  void detach_interrupt();
  void quiesce();
  void release_wells(XeHpgGtState& gt);
  void release_all();
  [[nodiscard]] XeHpgStatus fail(DeviceStep step, XeHpgStatus status);
  [[nodiscard]] XeHpgStatus restart_gt(XeHpgGtState& gt);
  XeHpgGtState* gt_mut(GtKind kind);
  void service_pending();
  static void deferred_routine(void* context);

  driver::DriverServices services_;
  PciDeviceInfo pci_;
  XeHpgDeviceOptions options_;
  kernel::Mutex mutex_;
  State state_ = State::Stopped;
  DeviceStep failed_step_ = DeviceStep::None;
  XeHpgStatus failed_status_ = XeHpgStatus::Ok;

  XeHpgIdentity identity_;
  XeHpgBars bars_;
  bool pci_enabled_ = false;
  driver::MmioRegisterSpace register_storage_, ggtt_storage_, scratch_storage_;
  driver::IRegisterSpace* bar0_ = nullptr;
  driver::IRegisterSpace* ggtt_window_ = nullptr;
  FlrResult flr_result_;
  BootFirmwareStatus boot_;
  UniquePointer<intel_mem::IntelMemPcode> pcode_;
  UniquePointer<XeHpgGtState> primary_, media_;
  LocalMemoryLayout local_layout_;
  IntegratedStolenLayout stolen_layout_;
  UniquePointer<XeHpgLocalMemory> local_;
  LocalAllocation scratch_local_;
  driver::DmaBuffer scratch_system_;
  uint64_t scratch_address_ = 0;
  UniquePointer<intel_mem::IntelMemTlb> tlb_;
  UniquePointer<intel_mem::IntelMemGgtt> ggtt_;
  driver::DmaBuffer status_pages_;
  uint64_t status_pages_ggtt_ = 0;
  XeHpgSoftwareIds software_ids_;
  UniquePointer<IntelXeHpgInterrupts> interrupts_;
  XeHpgHardwareErrors latched_errors_;
  UniquePointer<XeHpgHwmon> hwmon_;
  Optional<PciMsi> msi_;
  uint32_t line_ = 0;
  bool line_attached_ = false;
  driver::DeferredWork work_;
  uint32_t pending_master_ = 0;          // GFX_MSTR_IRQ values the top half handed to the thread half (ORed)
  uint64_t serviced_ = 0;
  XeHpgInterruptReport last_report_;
  kernel::Mutex service_mutex_;          // the thread half and poll() take turns
  EngineListener listener_ = nullptr;
  void* listener_context_ = nullptr;
};

}  // namespace hardware::intel_xehpg
