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

// One Kepler GPU brought up in the order of docs/Hardware/Nvidia/NVE0Kepler.md 7 and 18 (checklist items 1 and 3-7, 11, 15), from the
// parts of this unit:
//
//    1. identify (7.1: BOOT_1, BOOT_0, crystal); the VBIOS and devinit (7.2; see below);
//    2. PRIV ring timing, PCIe speed and extended tags (7.3 steps 1-3); PTOP engines (5.3); PMC_ENABLE and the per-source enables of the
//       units this device handles (7.3 step 4); PTIMER loaded with the host time (7.4 step 1); the PBUS enables (14.2);
//    3. VRAM size (7.4 step 2), the FB init with a 4 KiB system flush page (7.4 step 3.2-3.4), the LTC counts, the tag RAM below the
//       instance heap, the LTC init and the tag pool with its CBC clears (7.4 step 4, 9.7);
//    4. instance memory with BAR1 and BAR2 (7.4 step 5); PFIFO and the empty runlists (7.8);
//    5. PGOB off (15.4), PGRAPH discovery and init (7.5 steps 1-23) with the MMU scratch pages; with NVIDIA's FECS/GPCCS images the
//       context-switch falcons and the golden context (7.5 step 24, 11.5); without them PGRAPH stays initialised but has no contexts,
//       and status() names the missing image;
//    6. with clock gating, ELCG on every engine PTOP lists (15.5 steps 2-4; undone at stop, 15.8 step 5); the temperature sensor (15.2).
//
// A failure at any step undoes every earlier one: what was allocated is given back, both PMC leaves are disarmed and PMC_ENABLE gets the
// value it had before start(). stop() does the same for a running device. suspend() and resume() (15.8) keep every software object
// (channels, VMs, contexts, the golden image) across a power loss: see their comments and NvKeplerSuspend.cpp.
//
// 7.2 runs between steps 1 and 2 through NvKeplerVbios (the VideoBios unit): the image is shadowed and parsed, then the posted test
// (0x02240c bit 1, and when it is clear the VGA CRTC registers 0x00 and 0x1a when a display engine exists) decides whether the boot
// scripts run (devinit). A board that needs posting and has no usable image is refused (NoFirmware): running scripts twice, or from a
// wrong image, can harm a board, so nothing is guessed. With an image, 7.4 step 3.1 (the gk104 rammap scripts and, on GDDR5, the training
// upload) runs before the FB init. A posted board without any image is still driven: its firmware did devinit and the RAM init, and
// vbios_loaded() says the tables of 7.2 step 3 are missing. `resumed` (15.8: resume after suspend) forces the boot scripts when an image
// is there, as VideoBios section 15 says every NV04 - GV100 board needs (`resume_action` Post).
//
// Interrupts are serviced by poll() (the PMC dispatch of 14.1 with the handlers of 14.2-14.4 and 14.6); attaching it to the PCI
// interrupt line is the registration's job. The recovery of 15.7 runs in poll() after the PFIFO pass that reported the fault (a fatal
// PBDMA error, an MMU fault with a channel, a context-switch timeout), with the BAR rebind of 14.3: the faulting channel (its TSG) is
// taken off its runlist for good, the engines holding it are reset, and PGRAPH, when reset, is initialised again (7.5 steps 1-23)
// and its context firmware restarted with the golden image kept. The channel's owner then destroys it (submit() refuses it). Not synchronized: the owner serializes start, stop, poll and the accessors.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerClock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVolt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrIntr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVm.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_kepler {

inline constexpr uint64_t kNvKeplerBar0Bytes = 0x1000000;            // section 4
inline constexpr uint64_t kNvKeplerMaxInstanceHeap = 32ull << 20;    // the instance heap this device takes at most (BAR2 limits it too)
inline constexpr uint64_t kNvKeplerMinInstanceHeap = 4ull << 20;
inline constexpr uint32_t kNvKeplerPostedRegister = 0x02240c;        // 7.2: bit 1 set by the VBIOS when it posted the board
// The PMC units this device has a handler for (14.1: only those stay enabled).
inline constexpr uint32_t kNvKeplerHandledUnits =
    nvk_pmc_unit_bit(NvKeplerPmcUnit::Pfifo) | nvk_pmc_unit_bit(NvKeplerPmcUnit::Pgraph) | nvk_pmc_unit_bit(NvKeplerPmcUnit::Ptimer) |
    nvk_pmc_unit_bit(NvKeplerPmcUnit::Ltc) | nvk_pmc_unit_bit(NvKeplerPmcUnit::Pbus) | nvk_pmc_unit_bit(NvKeplerPmcUnit::PrivRing) |
    nvk_pmc_unit_bit(NvKeplerPmcUnit::Ce0) | nvk_pmc_unit_bit(NvKeplerPmcUnit::Ce1) | nvk_pmc_unit_bit(NvKeplerPmcUnit::Ce2) |
    nvk_pmc_unit_bit(NvKeplerPmcUnit::Gpio);
// Not handled, so masked (14.1): PFB (nouveau only reports it and no source names its status registers) and PTHERM (polled, 14.5). The
// PMU (bit 24), the video engines (their PTOP bits) and PDISP (bit 26, the display of section 12) are enabled once each has started (8.3,
// 8.4, 12), so only sources with a running handler are on.

struct NvKeplerDeviceConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;        // the 16 MiB register window
  driver::ITimeSource* time = nullptr;
  INvKeplerVramWindows* windows = nullptr;       // PRAMIN, BAR1 and BAR2 as CPU views
  driver::IFirmwareSource* firmware = nullptr;   // NVIDIA's FECS/GPCCS images (8.1); null: PGRAPH without contexts
  uint64_t bar1_bytes = 0;                       // PCI sizes of the BAR1 and BAR2 apertures
  uint64_t bar2_bytes = 0;
  uint16_t pci_device = 0, subsystem_vendor = 0, subsystem_device = 0;
  bool clock_gating = true;                      // FB and PGRAPH BLCG (15.5)
  bool msi = false;                              // the function uses MSI: poll() re-arms it (14.1)
  NvKeplerVbiosSources vbios;                    // copies of the VBIOS other layers have (PRAMIN and PROM are read through BAR0)
  bool resumed = false;                          // a start after suspend (15.8): devinit is forced when an image is there
  // A PMU program speaking 8.3's protocol (IMEM and DMEM images), kept valid by the owner for the device's life. Empty: no PMU (no
  // such program exists for Kepler today, status file F1), so no MEMX and the memory clock stays at its boot value.
  ConstByteView pmu_code, pmu_data;
  // Section 12: bring the display up (NvKeplerDisplay) after the rest of the GPU when the VBIOS describes outputs (its DCB). Off: the
  // display is left as the firmware set it up (a GPU used for compute only, or tests of the other parts).
  bool display = false;
};

// What a suspend did (15.8).
struct NvKeplerSuspendReport {
  NvKeplerFifoSuspend fifo;      // the channels taken off and unbound
  uint64_t saved_bytes = 0;      // instance memory copied to system memory
  uint32_t discarded = 0;        // objects whose contents may be lost (the PGRAPH global buffers, 11.2)
};

// What poll() saw, summed over the device's life.
struct NvKeplerDeviceCounters {
  uint32_t passes = 0;                           // poll() calls that found something pending
  uint32_t by_unit[kNvKeplerPmcUnits] = {};      // handler calls per unit
  uint32_t mmu_faults = 0, pbdma_errors = 0, fatal_pbdma_errors = 0, ctxsw_timeouts = 0, bar_rebinds = 0, non_stall = 0, runlist_events = 0;
  uint32_t gr_events = 0, ltc_events = 0, priv_faults = 0, pbus_faults = 0, ce_launch_errors = 0;
  uint32_t errors = 0;                           // handler calls that returned a failure status
  // Recovery (15.7, after the PFIFO pass that reported the fault).
  uint32_t recoveries = 0;                       // channels (or TSGs) recovered
  uint32_t recovery_failures = 0;                // recover_channel or the ctxsw trigger failed (the channel stays blocked)
  uint32_t recoveries_dropped = 0;               // more faulting channels in one pass than the queue holds
  uint32_t engine_resets = 0;                    // engines reset through PMC_ENABLE by a recovery
  uint32_t gr_restarts = 0;                      // PGRAPH initialised again (and FECS restarted) after its reset
  uint32_t ctxsw_recoveries = 0;                 // context-switch timeouts turned into triggered MMU faults
  uint32_t triggered_faults = 0;                 // MMU faults that recovery raised on purpose
  uint32_t bar_rebind_failures = 0;
  uint32_t gpio_events = 0, aux_events = 0;       // GPIO edges and AUX bits acknowledged (14.5)
  uint32_t video_interrupts[kNvKeplerVideoEngines] = {};   // 8.4 interrupt passes with a routed bit, per engine
  uint32_t video_halts = 0;                       // bit 4 "ucode halted" seen on any video falcon
  uint32_t display_interrupts = 0;                // PDISP passes (section 12)
};

// One performance-level change (15.1: raise the voltage if needed, memory reclock, domain clocks, lower the voltage if possible; 15.1a:
// the level's PCIe speed).
struct NvKeplerLevelChange {
  uint32_t perf_index = 0;
  uint8_t pstate = 0;
  uint32_t khz[kNvKeplerClockIndices] = {};   // the level's targets by register index
  NvKeplerClockLevel level;                   // the settings programmed
  bool voltage = false;                       // the level names a voltage
  uint32_t voltage_uv = 0, voltage_before_uv = 0, voltage_set_uv = 0;
  // Memory reclock needs a PMU program (status file K3): the memory clock stays where it is.
  uint32_t memory_wanted_khz = 0, memory_khz = 0;
  bool memory_kept = true;
  bool pcie = false;                          // the level names a PCIe speed and the link was asked for it
  NvKeplerPcieSpeedChange pcie_change;
};

class NvKeplerDevice final : private INvKeplerPmcHandlers, private INvKeplerFifoEvents {
 public:
  explicit NvKeplerDevice(const NvKeplerDeviceConfig& config);
  ~NvKeplerDevice() { stop(); }
  NvKeplerDevice(const NvKeplerDevice&) = delete;
  NvKeplerDevice& operator=(const NvKeplerDevice&) = delete;

  // The bring-up above. On failure status() names the step and everything is undone.
  [[nodiscard]] NvKeplerStatus start();
  void stop();
  bool running() const { return running_; }

  // 15.8. suspend(): BadState unless running. Every engine idle (ENGINE_STATUS of each PTOP engine and the PGRAPH idle wait of 7.7, 2 s);
  // both MC leaves disarmed so no handler runs; the FIFO's channels disabled, preempted, taken off their runlists and unbound; PGRAPH's
  // falcons released; PMU interrupts masked (0x10a014 = 0x60) and the PTHERM shutdown writes of 15.2; the instance memory saved (the
  // PGRAPH global buffers left out), BAR2 and BAR1 unbound; devinit marked as needed for the next start; ELCG back to RUN; the leaves
  // disarmed again. Every software object (channels, VMs, contexts, the golden image, the VBIOS image) is kept. When a step fails the
  // units already stopped are started again, the device keeps running and the step's status is returned (status() names it).
  [[nodiscard]] NvKeplerStatus suspend(NvKeplerSuspendReport* out = nullptr);
  // The init of section 7 again from 7.2 with devinit forced when the image says so, on the objects kept: the same chip, VRAM size and
  // PGRAPH units are required (BadState otherwise), the RAM and FB init redone, the LTC set up with the same tag RAM and every tag
  // cleared (their contents were lost), the instance memory restored, PFIFO initialised with every channel bound and listed again,
  // PGRAPH initialised in full and its firmware restarted with the golden image kept. BadState unless suspended. On a failure the
  // device is stopped as stop() does and status() names the step.
  [[nodiscard]] NvKeplerStatus resume();
  bool suspended() const { return suspended_; }
  // One pass of the interrupt dispatch; DeviceLost for a device that has fallen off the bus.
  [[nodiscard]] NvKeplerStatus poll();
  // Whether poll() ends with the MSI re-arm (14.1): set once the function's MSI is programmed, cleared before it is switched off.
  void set_msi(bool msi) { config_.msi = msi; }
  bool msi() const { return config_.msi; }
  // Called first thing whenever the device tears down (stop(), and a start or resume that fails), while the FIFO, the instance memory
  // and PGRAPH still exist: the owner drops what it built on them (NvKeplerGraphicsDevice's channels, VM and context). One hook; null
  // clears it.
  void set_teardown_hook(void (*hook)(void*), void* context) {
    teardown_hook_ = hook;
    teardown_context_ = context;
  }
  // Destroys a channel of this device's FIFO (10.1). When its preempt or runlist update does not finish (an engine that hangs on it), the
  // channel is recovered first (15.7: disabled, taken off its runlist, the engines that hold it reset, PGRAPH started again after its
  // reset) and destroyed once more, so the owner can give back the memory the channel used. Ok once the channel is gone; otherwise the
  // status of the last destroy (BadState while the FIFO is suspended: the channel stays with the FIFO). With the owner's lock taken.
  [[nodiscard]] NvKeplerStatus retire_channel(NvKeplerChannel& channel);

  // For the boot log: "running", "running, PGRAPH without contexts: no firmware nouveau/fuc409c", "<step>: <status>".
  const char* status() const { return status_; }
  // "NVIDIA GeForce GTX 680 (GK104, Kepler)" once identified; "NVIDIA Kepler GPU" before.
  const char* name() const { return name_; }
  const NvKeplerChip& chip() const { return identity_.chip; }
  uint64_t vram_bytes() const { return vram_.size; }
  const nv_memfifo::NvMemFifoVram& vram() const { return vram_; }
  // Degrees Celsius x 1000; -1 when the sensor is not set up or reads nothing.
  int32_t temperature_millicelsius();
  bool graphics_contexts() const { return gr_ && gr_->ready(); }
  const NvKeplerDeviceCounters& counters() const { return counters_; }
  // The GPIO edges (bit n = line n) and AUX bits seen since the last call, for the display side (hot-plug); cleared by the call.
  NvKeplerGpioIntr take_gpio_events() {
    const NvKeplerGpioIntr events = gpio_seen_;
    gpio_seen_ = NvKeplerGpioIntr{};
    return events;
  }
  const NvKeplerEngines& engines() const { return engines_; }
  const NvKeplerGrTopology& topology() const { return topology_; }
  NvKeplerInstmem* instmem() { return instmem_.get(); }
  NvKeplerFifoManager* fifo() { return fifo_.get(); }
  NvKeplerGrEngine* gr() { return gr_.get(); }
  NvKeplerTagPool& tags() { return tags_; }
  // 7.2 and 7.4 step 3.1, as the last start() left them (the image itself is given back at stop()).
  bool vbios_loaded() const { return vbios_status_ == NvKeplerStatus::Ok; }
  NvKeplerStatus vbios_status() const { return vbios_status_; }
  nv_vbios::NvVbiosShadowKind vbios_source() const { return vbios_source_; }
  const NvKeplerDevinitReport& devinit() const { return devinit_; }
  const NvKeplerRamInitReport& ram_init() const { return ram_init_; }
  NvKeplerMemoryType memory_type() const { return memory_type_; }

  // 15.1 and 15.2: the clock of a domain now, and the regulator found in the VBIOS (Unsupported, mode None, without one).
  [[nodiscard]] NvKeplerStatus clock_khz(NvKeplerClockDomain domain, uint32_t* khz);
  NvKeplerVoltMode voltage_mode() const { return volt_ ? volt_->mode() : NvKeplerVoltMode::None; }
  [[nodiscard]] NvKeplerStatus voltage_uv(uint32_t* uv);
  // The VBIOS performance level `perf_index` (its entry in the performance table): the voltage raised first when the level needs more,
  // the domain clocks of 15.1, the voltage lowered after when it needs less, then the level's PCIe speed. BadState when not running;
  // NoFirmware without an image or a performance table; BadArgument for an unused or missing entry; Unsupported when the level names a
  // voltage and the board has no regulator this unit can set (nothing is changed then). The memory clock is kept (K3).
  [[nodiscard]] NvKeplerStatus set_performance_level(uint32_t perf_index, NvKeplerLevelChange* out = nullptr);
  uint64_t instance_heap() const { return heap_address_; }
  uint64_t instance_heap_bytes() const { return heap_bytes_; }
  uint16_t pci_device() const { return config_.pci_device; }
  uint64_t bar1_bytes() const { return config_.bar1_bytes; }
  // The VRAM the device holds while running: the compression tag RAM and the instance heap above it (BAR page tables, channels,
  // contexts and every other object live in the heap). 0 when not running.
  uint64_t vram_in_use() const { return running_ ? heap_address_ + heap_bytes_ - tag_address_ : 0; }
  // PTIMER in nanoseconds (7.4 step 1); empty when not running or on an all-ones read.
  Optional<uint64_t> gpu_time_ns();
  uint64_t tag_ram() const { return tag_address_; }

  // 8.3: the PMU, running when the configuration gave a program and its boot succeeded (null otherwise); pmu_status() says why not
  // (NoFirmware without a program). Its interrupt is serviced by poll(); MEMX scripts go through pmu()->memx_run().
  NvKeplerPmuEngine* pmu() { return pmu_ && pmu_->started() ? pmu_.get() : nullptr; }
  NvKeplerStatus pmu_status() const { return pmu_status_; }
  // Section 12: the display device (connectors, modes, the scanout), null when the display is not running; display_status() says why
  // not (Unsupported when switched off or the VBIOS lists no outputs, NoFirmware without a VBIOS image, the bring-up's status otherwise,
  // with display_step() naming the step).
  nv_evo::NvEvoDisplayDevice* display_device() { return display_ && display_->running() ? display_->display() : nullptr; }
  NvKeplerDisplay* display() { return display_ && display_->running() ? display_.get() : nullptr; }
  NvKeplerStatus display_status() const { return display_status_; }
  NvKeplerDisplayStep display_step() const { return display_step_; }

  // 8.4: a video falcon, running when PTOP lists the engine and NVIDIA's firmware was found (null otherwise); video_status() says why
  // not (NoFirmware with video_missing() naming the file, Unsupported when PTOP has no such engine).
  NvKeplerVideo* video(NvKeplerVideoEngine engine) {
    const uint32_t i = static_cast<uint32_t>(engine);
    return i < kNvKeplerVideoEngines && video_[i] && video_[i]->started() ? video_[i].get() : nullptr;
  }
  NvKeplerStatus video_status(NvKeplerVideoEngine engine) const {
    const uint32_t i = static_cast<uint32_t>(engine);
    return i < kNvKeplerVideoEngines ? video_status_[i] : NvKeplerStatus::BadArgument;
  }
  const char* video_missing(NvKeplerVideoEngine engine) const {
    const uint32_t i = static_cast<uint32_t>(engine);
    return i < kNvKeplerVideoEngines ? video_missing_[i] : "";
  }

 private:
  [[nodiscard]] NvKeplerStatus fail(const char* step, NvKeplerStatus status);
  [[nodiscard]] NvKeplerStatus bring_up();
  [[nodiscard]] NvKeplerStatus devinit_and_units();
  void elcg_on();
  [[nodiscard]] NvKeplerStatus memory();
  [[nodiscard]] NvKeplerStatus engines_idle();
  [[nodiscard]] NvKeplerStatus resume_memory();
  [[nodiscard]] NvKeplerStatus resume_graphics();
  [[nodiscard]] NvKeplerStatus abandon_suspend(const char* step, NvKeplerStatus status, bool fifo_parked, bool gr_released);
  [[nodiscard]] NvKeplerStatus graphics();
  void teardown();
  void set_status(const char* a, const char* b = nullptr, const char* c = nullptr);
  void queue_recovery(uint32_t channel);
  void run_recoveries();
  void restart_graphics();
  // The falcons that run beside PGRAPH: the PMU (8.3) and the video engines (8.4), each with its PMC interrupt bits enabled once it runs.
  [[nodiscard]] NvKeplerStatus auxiliary_on();
  void auxiliary_off();
  // Section 12: the display after everything else (a failure other than a lost device leaves the GPU running without it), and its stop.
  [[nodiscard]] NvKeplerStatus display_on();
  void display_off();

  // INvKeplerPmcHandlers
  bool handle(NvKeplerPmcUnit unit, uint32_t leaf) override;
  // INvKeplerFifoEvents
  void mmu_fault(const nv_memfifo::NvMemFifoMmuFault& fault) override;
  void rebind_bar(uint32_t bar) override;
  bool software_method(uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) override;
  void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal) override;
  void ctxsw_timeout() override;
  void runlist_event(uint32_t runlists) override;
  void non_stall() override;

  NvKeplerDeviceConfig config_;
  NvKeplerIdentity identity_;
  NvKeplerEngines engines_;
  NvKeplerGrTopology topology_;
  nv_memfifo::NvMemFifoVram vram_;
  NvKeplerLtcCounts ltc_;
  NvKeplerTagPool tags_;
  driver::DmaBuffer flush_page_;
  UniquePointer<NvKeplerVbios> vbios_;
  NvKeplerVoltConfig volt_config_;
  Optional<NvKeplerVolt> volt_;
  NvKeplerPllLimitSet pll_limits_;
  NvKeplerStatus vbios_status_ = NvKeplerStatus::NoFirmware;
  nv_vbios::NvVbiosShadowKind vbios_source_ = nv_vbios::NvVbiosShadowKind::Count;
  NvKeplerDevinitReport devinit_;
  NvKeplerRamInitReport ram_init_;
  NvKeplerMemoryType memory_type_ = NvKeplerMemoryType::Unknown;
  UniquePointer<NvKeplerInstmem> instmem_;
  UniquePointer<NvKeplerFifoManager> fifo_;
  UniquePointer<NvKeplerGrEngine> gr_;
  UniquePointer<NvKeplerGrFirmware> firmware_;
  UniquePointer<NvKeplerPmuEngine> pmu_;
  NvKeplerStatus pmu_status_ = NvKeplerStatus::NoFirmware;
  UniquePointer<NvKeplerVideo> video_[kNvKeplerVideoEngines];
  NvKeplerStatus video_status_[kNvKeplerVideoEngines] = {NvKeplerStatus::NoFirmware, NvKeplerStatus::NoFirmware, NvKeplerStatus::NoFirmware};
  char video_missing_[kNvKeplerVideoEngines][64] = {};
  UniquePointer<NvKeplerDisplayBios> display_bios_;
  UniquePointer<NvKeplerInstmemDisplayMemory> display_memory_;
  UniquePointer<NvKeplerDisplay> display_;
  NvKeplerStatus display_status_ = NvKeplerStatus::Unsupported;
  NvKeplerDisplayStep display_step_ = NvKeplerDisplayStep::None;
  NvKeplerObject mmu_scratch_[2];
  uint64_t heap_address_ = 0, heap_bytes_ = 0, tag_address_ = 0;
  uint32_t pmc_enable_before_ = 0;
  uint32_t elcg_engines_ = 0;   // engines whose ELCG is on (15.5); put back to RUN at stop (15.8 step 5)
  bool touched_ = false;      // PMC_ENABLE was written
  bool sensor_ = false;
  bool running_ = false;
  void (*teardown_hook_)(void*) = nullptr;
  void* teardown_context_ = nullptr;
  bool suspended_ = false;
  NvKeplerTagRam tag_ram_;
  char resume_status_[96] = "";  // status() before the suspend, given back by resume() when PGRAPH has no contexts
  NvKeplerDeviceCounters counters_;
  NvKeplerGrInitConfig gr_init_;
  NvKeplerGpioIntr gpio_seen_;
  static constexpr uint32_t kMaxPendingRecoveries = 16;
  uint16_t pending_recoveries_[kMaxPendingRecoveries] = {};
  uint32_t pending_count_ = 0;
  uint32_t pending_bars_ = 0;   // bit 1: BAR1, bit 2: BAR2
  bool pending_ctxsw_ = false;
  char status_[96] = "not started";
  char name_[96] = "NVIDIA Kepler GPU";
};

}  // namespace hardware::nv_kepler
