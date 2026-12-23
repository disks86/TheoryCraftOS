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
//    1. identify (7.1: BOOT_1, BOOT_0, crystal), refuse a board the system firmware did not post (7.2; see below);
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
// value it had before start(). stop() does the same for a running device.
//
// The posted test is 7.2's whole rule, through the VideoBios unit's `posted_state`: 0x02240c bit 1, and when it is clear the VGA
// CRTC registers 0x00 and 0x1a (a mode the x86 ROM set counts as posted when a display engine exists). A board that still needs
// posting is refused ("not posted") rather than guessed at, because devinit (running the VBIOS init scripts) is not wired in yet
// (status file, B1) and running scripts twice can harm a board.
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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrIntr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerLtc.hpp"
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
// Not handled, so masked (14.1): PFB (nouveau only reports it and no source names its status registers), PTHERM (polled, 14.5), PMU
// (no PMU program, F1), PDISP (the display, J1) and the video engines (L1).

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
  // One pass of the interrupt dispatch; DeviceLost for a device that has fallen off the bus.
  [[nodiscard]] NvKeplerStatus poll();
  // Whether poll() ends with the MSI re-arm (14.1): set once the function's MSI is programmed, cleared before it is switched off.
  void set_msi(bool msi) { config_.msi = msi; }
  bool msi() const { return config_.msi; }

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
  uint64_t instance_heap() const { return heap_address_; }
  uint64_t tag_ram() const { return tag_address_; }

 private:
  [[nodiscard]] NvKeplerStatus fail(const char* step, NvKeplerStatus status);
  [[nodiscard]] NvKeplerStatus bring_up();
  [[nodiscard]] NvKeplerStatus memory();
  [[nodiscard]] NvKeplerStatus graphics();
  void teardown();
  void set_status(const char* a, const char* b = nullptr, const char* c = nullptr);
  void queue_recovery(uint32_t channel);
  void run_recoveries();
  void restart_graphics();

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
  UniquePointer<NvKeplerInstmem> instmem_;
  UniquePointer<NvKeplerFifoManager> fifo_;
  UniquePointer<NvKeplerGrEngine> gr_;
  UniquePointer<NvKeplerGrFirmware> firmware_;
  NvKeplerObject mmu_scratch_[2];
  uint64_t heap_address_ = 0, tag_address_ = 0;
  uint32_t pmc_enable_before_ = 0;
  uint32_t elcg_engines_ = 0;   // engines whose ELCG is on (15.5); put back to RUN at stop (15.8 step 5)
  bool touched_ = false;      // PMC_ENABLE was written
  bool sensor_ = false;
  bool running_ = false;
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
