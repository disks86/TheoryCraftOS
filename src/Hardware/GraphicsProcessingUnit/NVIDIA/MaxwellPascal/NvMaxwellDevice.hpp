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

// One Maxwell / Pascal discrete GPU brought up over BAR0 (docs/Hardware/Nvidia/MaxwellPascal.md section 7, with 1.2, 4, 14.1 and 15): the
// start-up of 7 in its order as far as the device has reached (stage list below), every step undone on failure and on stop(); the
// interrupt dispatch of 14.1 for the units that are up; the probe values (name, VRAM, temperature).
//
// Stages of start(), in the document's order:
//   1. PMC_BOOT_0 and the chip variant (1.3); a chip outside the unit, or a Tegra part (the Tegra unit's), is refused before any write.
//   2. MC init (7.1 steps 1-2) and the privring start-up (7.3: GM107 only; GM200+ get it from the VBIOS devinit).
//   3. VBIOS (VideoBios section 6), the posted decision and the devinit (7.2); a resume forces the devinit (15).
//   4. The engine fuses (7.2), the FB size and heaps with the GP106 scrub wait and the mixed-density bit (7.4 steps 1-2), the GP100 RAM
//      scripts (7.4 step 3), the LTC parameters (7.5 step 1).
//   5. The memory stage (NvMaxwellMemory): VRAM management, the MMU set-up of 7.4 steps 4-8, the compression tag store and the LTC set-up
//      (7.5 steps 2-3), BAR1 and BAR2 bound to their address spaces (9.4).
//   6. PFIFO (7.7 steps 1-6): the channel count, USERD (channels x 0x200 bytes of VRAM in a BAR1 window at the top of BAR1's linear view
//      of VRAM, 7.7 step 5), the
//      PBDMAs, PTOP's engine list and the PFIFO interrupt enables. PTOP is read here, before the VPR scrub, because the scrub runs on the
//      NVDEC falcon whose base only PTOP gives (7.6 step 2, 5.3).
//   7. On GP102..GP108 the VPR scrub (7.6): a locked VPR is released by scrubber.bin on NVDEC; a VPR that stays locked fails the start,
//      since the VRAM allocator already owns the top of VRAM.
//   8. The ACR (7 step 6, 8.6 steps 1-4) on every chip but GM107 / GM108: the firmware files read and the WPR image built
//      (NvMaxwellSecureBoot over NvMaxwellAcrMemory: the WPR area in VRAM, the ACR address space and the HS copies), then the HS load on
//      the PMU (GM200, GM204, GM206, GP100) or SEC2 (GP102..GP108) with the WPR check, and on GP102..GP108 the SEC2 RTOS started. A board
//      without the firmware files (NoFirmware) still runs: the ACR is released, acr_state() stays Idle, acr_missing() names the first
//      file that was missing, and PGRAPH cannot be offered. Any other failure fails the start, with the HS unload run first when the load
//      got as far as the falcon.
//   9. The copy engines (7 step 7, 13.1): every CE that PTOP lists with an interrupt bit and that the chip's CE mask after the fuses
//      (1.3, 7.2) has; a status the firmware left behind is read and cleared (a dead or PRI-error read fails the start); their PTOP bits
//      join the stall tree and service() logs and clears them (14.1: "log, clear"). A CE PTOP lists but the fuses report absent
//      (fifo().unfused_ce) is left masked.
//  10. The thermal sensor and the GM107 fan tachometer (15).
//  11. Interrupts: PRIVRING, LTC, THERM and PFIFO allowed in the stall tree and armed (7.1 steps 3-4, 7.7 step 7), the copy engines' bits,
//      and the RTOS falcon's bit (SEC2: its PTOP bit, 5.1 bit 15) while the SEC2 RTOS runs; service() passes it to
//      NvMaxwellSecureBoot::service().
// stop() runs 8.6 step 6 (SEC2 UNLOAD, ucode_unload on the PMU) before the memory stage goes, so that suspend leaves no protected VRAM.
// Not reached yet by the device (open items of the status file): the display and PGRAPH. The parts exist and
// are tested on their own; the device does not offer a graphics device or a display until it runs them. No channel exists yet, so a
// PFIFO interrupt can only report: an MMU fault is recorded (last_fault()), a BAR fault is acknowledged (14.3), a software method is not
// claimed (no software object exists) and a PBDMA error is counted.
//
// Not synchronized: the owner (NvMaxwellInstance) serializes start(), stop(), service() and the probe calls under one lock. claim_interrupt()
// is the exception: it is the fast routine's half and touches only registers and atomics.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellAcrMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellCe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevinit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifoIntr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPrivring.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellSecureBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellVpr.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_maxwell {

struct NvMaxwellDeviceConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  driver::IFirmwareSource* firmware = nullptr;   // may be null: the ACR then reports NoFirmware and a locked VPR (7.6) fails
  uint16_t pci_device = 0, subsystem_vendor = 0, subsystem_device = 0;
  NvMaxwellVbiosSources vbios;
  bool resumed = false;                           // a resume from suspend: the devinit is forced (7.2 step 3, 15)
  uint64_t bar1_bytes = 0, bar2_bytes = 0;        // the PCI apertures of BAR1 and BAR2 (section 4), covered by the BAR spaces (9.4)
};

// What start() reached, for status() and the tests.
enum class NvMaxwellStage : uint8_t { None, Identified, Mc, Vbios, Posted, Memory, Bars, Fifo, Vpr, Acr, Ce, Thermal, Running };
const char* nvmaxwell_stage_name(NvMaxwellStage stage);

struct NvMaxwellDeviceCounters {
  uint32_t services = 0;              // dispatch passes that found something pending
  uint32_t privring_errors = 0;       // PRIVRING interrupts serviced
  uint32_t ltc_events = 0;            // LTC slice events recorded
  uint32_t therm_events = 0;          // THERM interrupts acknowledged
  uint32_t fifo_events = 0;           // PFIFO interrupt passes
  uint32_t mmu_faults = 0;            // MMU faults read out (14.3), BAR faults included
  uint32_t bar_faults = 0;            // faults of fault unit 4 (BAR1) or 5 (BAR2), acknowledged with the BAR fault recovery
  uint32_t pbdma_errors = 0;          // PBDMA interrupts that were not a handled software method (14.4)
  uint32_t fifo_masked = 0;           // PFIFO bits nobody understood, masked off in 0x002140
  uint32_t rtos_events = 0;           // RTOS falcon interrupt passes (SEC2 on GP102..GP108)
  uint32_t rtos_errors = 0;           // passes that reported a halted RTOS or a bad message
  uint32_t ce_events = 0;             // copy-engine status words logged and cleared (13.1)
  uint32_t ce_launch_errors = 0;      // of those, with LAUNCHERR set
  uint32_t ce_unknown = 0;            // of those, with bits 13.1 does not name (cleared with the rest)
  uint32_t ce_stale = 0;              // status words the firmware left behind, cleared at the start
};

class NvMaxwellDevice {
 public:
  explicit NvMaxwellDevice(const NvMaxwellDeviceConfig& config);
  ~NvMaxwellDevice() { stop(); }
  NvMaxwellDevice(const NvMaxwellDevice&) = delete;
  NvMaxwellDevice& operator=(const NvMaxwellDevice&) = delete;

  // The stages above. On failure every step is undone (interrupts blocked and disarmed, PMC_ENABLE as the firmware left it) and status()
  // says which step failed: Unsupported for a chip outside the unit, DeviceLost for a dead GPU, NoFirmware when the board needs posting and
  // no VBIOS image is there, and every part's own status.
  [[nodiscard]] NvMaxwellStatus start();
  // Interrupts held off and blocked, the thermal interrupts shut down (15), PMC_ENABLE back to the firmware's value. Safe to call twice.
  void stop();
  bool running() const { return stage_ == NvMaxwellStage::Running; }
  NvMaxwellStage stage() const { return stage_; }

  // The fast routine's half (14.1, DriverArchitecture 3.11): true when a leaf has an allowed bit pending, after holding delivery off. Only
  // register accesses and atomics; safe from interrupt context and at the same time as the other calls.
  bool claim_interrupt();
  // One dispatch pass (14.1): the service frame of 7.1, PRIVRING, LTC, THERM and PFIFO handled (the only bits allowed in the tree), re-armed
  // (with the MSI re-arm of section 4 when set_msi(true)). DeviceLost when a leaf reads all-ones (nothing is re-armed then).
  [[nodiscard]] NvMaxwellStatus service();

  // The owner says whether an MSI delivers the interrupt (service() then ends with the MSI re-arm of section 4).
  void set_msi(bool enabled) { msi_ = enabled; }

  const NvMaxwellChip& chip() const { return chip_; }
  const char* name() const { return name_; }
  const char* status() const { return status_; }
  uint64_t vram_bytes() const { return fb_.has_vram ? fb_.vram.size : 0; }
  // Degrees Celsius x 1000, -1 without a usable sensor (Unsupported) or on a read error.
  int32_t temperature_millicelsius();
  const NvMaxwellEngines& engines() const { return engines_; }
  const NvMaxwellLtcInfo& ltc() const { return ltc_; }
  // The memory stage (VRAM, MMU, BARs); running() only from stage Bars on.
  const NvMaxwellMemory& memory_stage() const { return memory_; }
  // PFIFO (stage Fifo on): the engine list, PBDMAs, channel count and USERD placement.
  const NvMaxwellFifoInfo& fifo() const { return fifo_; }
  const NvMaxwellVramBlock& userd() const { return userd_; }
  uint64_t userd_bar1() const { return userd_bar1_; }
  const NvMaxwellVprReport& vpr_report() const { return vpr_; }
  // The ACR (stage Acr on): Loaded while the WPR is in place (and the RTOS up); Idle on GM107 / GM108 and without the firmware files.
  NvMaxwellAcrState acr_state() const { return acr_.state(); }
  const NvMaxwellAcrReport& acr_report() const { return acr_.report(); }
  const NvMaxwellAcrMemoryReport& acr_memory() const { return acr_memory_.report(); }
  // The first firmware file that was missing when the ACR was skipped ("" otherwise).
  const char* acr_missing() const { return acr_missing_; }
  // The status of the last ACR unload (stop(), suspend): Ok, or the falcon step that failed (the WPR may still be protected then).
  NvMaxwellStatus last_acr_unload() const { return acr_unload_; }
  const NvMaxwellFifoReport& last_fifo() const { return fifo_report_; }
  // The copy engines (stage Ce on): their PMC_INTR bits in the stall tree, and the last status word logged (`status` 0 before the first).
  uint32_t ce_interrupts() const { return ce_bits_; }
  uint32_t ce_count() const { return ce_count_; }
  const NvMaxwellCeEvent& last_ce() const { return last_ce_; }
  // The last MMU fault read out; `valid` false before the first.
  struct LastFault {
    bool valid = false;
    NvMaxwellMmuFault fault;
  };
  const LastFault& last_fault() const { return last_fault_; }
  NvMaxwellPostDecision post_decision() const { return post_; }
  const NvMaxwellDevinitReport& devinit_report() const { return devinit_; }
  const NvMaxwellPrivringReport& last_privring() const { return privring_; }
  NvMaxwellDeviceCounters counters() const { return counters_; }

 private:
  [[nodiscard]] NvMaxwellStatus fail(NvMaxwellStatus status, const char* step);
  [[nodiscard]] NvMaxwellStatus bring_up();
  [[nodiscard]] NvMaxwellStatus post();
  [[nodiscard]] NvMaxwellStatus memory();
  [[nodiscard]] NvMaxwellStatus fifo_start();
  void fifo_stop();
  void fifo_service();
  [[nodiscard]] NvMaxwellStatus acr_start();
  void acr_stop();
  [[nodiscard]] NvMaxwellStatus ce_start();
  [[nodiscard]] NvMaxwellStatus ce_service(uint32_t leaf0);
  void thermal();
  void set_status(const char* text);

  // What the PFIFO pass hands over (no channel exists at this stage: see the stage list).
  class FifoEvents final : public INvMaxwellFifoEvents {
   public:
    explicit FifoEvents(NvMaxwellDevice& device) : device_(device) {}
    void mmu_fault(const NvMaxwellMmuFault& fault) override;
    void bar_fault(uint32_t bar) override;
    bool software_method(uint32_t pbdma, uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) override;
    void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal) override;
    void ctxsw_timeout() override;
    void non_stall() override;
    uint32_t bars = 0;   // bit b: a BAR-b fault was seen in this pass

   private:
    NvMaxwellDevice& device_;
  };

  NvMaxwellDeviceConfig config_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvMaxwellChip chip_;
  NvMaxwellStage stage_ = NvMaxwellStage::None;
  uint32_t pmc_before_ = 0;          // PMC_ENABLE as the firmware left it
  bool pmc_saved_ = false;
  bool therm_up_ = false;
  bool msi_ = false;
  NvMaxwellVbios vbios_;
  Optional<NvMaxwellInterrupts> interrupts_;
  NvMaxwellPostDecision post_ = NvMaxwellPostDecision::NeedsPost;
  NvMaxwellDevinitReport devinit_;
  NvMaxwellEngines engines_;
  NvMaxwellFbInfo fb_;
  NvMaxwellLtcInfo ltc_;
  NvMaxwellMemory memory_;
  NvMaxwellFifoInfo fifo_;
  NvMaxwellVramBlock userd_;
  uint64_t userd_bar1_ = 0;          // BAR1 offset of the USERD window
  bool userd_window_ = false;        // the window was taken out of BAR1's linear view
  bool userd_mapped_ = false;        // and maps USERD
  bool fifo_up_ = false;
  NvMaxwellVprReport vpr_;
  NvMaxwellAcrMemory acr_memory_;    // lent to acr_; both run over memory_, so they are declared after it and stopped before it
  NvMaxwellSecureBoot acr_;
  uint32_t rtos_bit_ = 0;            // the RTOS falcon's PMC_INTR bit, 0 without a running RTOS
  NvMaxwellStatus acr_unload_ = NvMaxwellStatus::Ok;
  char acr_missing_[64] = "";
  // One serviced copy engine: its instance (the register stride of 13.1) and its PMC_INTR bit.
  struct CeLine {
    uint8_t instance = 0;
    uint32_t bit = 0;
  };
  CeLine ce_lines_[kMaxCeInstances];
  uint32_t ce_count_ = 0;
  uint32_t ce_bits_ = 0;
  NvMaxwellCeEvent last_ce_;
  NvMaxwellFifoReport fifo_report_;
  LastFault last_fault_;
  NvMaxwellPrivringReport privring_;
  NvMaxwellLtcIntrReport ltc_report_;
  NvMaxwellDeviceCounters counters_;
  char name_[96] = "NVIDIA Maxwell/Pascal GPU";
  char status_[96] = "not started";
};

}  // namespace hardware::nv_maxwell
