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


// The display engine object of the Intel legacy display (docs/Hardware/Intel/DisplayLegacy.md sections 7.1, 14.1, 15.6, 15.7): what a
// family unit (Gen3, Gen4Gen5, Gen6SandyBridge, Gen7IvyBridgeHaswell, Gen8Broadwell) drives to bring the display up and to carry it
// across every loss of its registers.
//
//   - initialize(): section 7.1 steps 3 to 8 at load: the power wells (Haswell/Broadwell power well 2 with the BIOS request taken
//     over; the Valleyview/Cherryview display well, the Valleyview DPIO common lane well, the two Cherryview PHYs), clock gating and
//     chicken bits, the CDCLK, raw clock and fuses, the PCH reference clocks, the VGA plane off. Steps 9 to 11 (the takeover or the
//     first modes, interrupts, hotplug) stay with the family unit, which then calls save_panel_registers() once it has programmed its
//     panel power sequencers and backlight (step 7).
//   - suspend() / resume(): section 15.7. Every pipe in use is disabled and kept, the PPS delays and the backlight PWM configuration
//     are saved, the interrupts are uninstalled; on resume section 7 runs again (with the Valleyview/Cherryview PHY common lanes), the
//     panel registers come back, the interrupts and hotplug pins are installed again, the kept pipes are set with their full enable
//     sequences and the pipe events enabled before come back.
//   - recover_after_reset(): section 14.1 (a GT reset on Gen2 to i965GM also resets the display; G4x and later keep running) and
//     section 15.6 (a function-level reset resets the display on every platform): the pipes are forgotten (the reset cleared them),
//     then the resume path runs with the panel registers of the last save.
//
// The mode-set object of the platform (IntelDisplayLegacyGmchModeSet, ...PchModeSet, ...VlvModeSet, ...HswModeSet) is reached through
// IPipeLifecycle; the engine neither owns it nor the encoders, interrupts, VGA ports or hooks it is given.
//
// Locking: the engine is used under the family unit's mode-set lock, one thread at a time (as the mode-set object it drives). The
// interrupt routine of DisplayInterrupts may run meanwhile; install/uninstall are its own thread-side calls.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRefClock.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_legacy {

struct EngineConfig {
  const IPciBus* pci = nullptr;              // the GMCH CDCLK straps (configuration space of 0:2.0, 0:0.0, 0:0.3)
  IVgaPorts* vga_ports = nullptr;            // the legacy VGA ports for the VGA plane disable (section 7.3); none: the screen-off step is skipped
  IDisplayPowerHooks* power_hooks = nullptr; // the family unit's work around the power wells (section 7.7)
  ChvPhyControl* chv_phy = nullptr;          // Cherryview: the display's DISPLAY_PHY_CONTROL copy (required there)
  DisplayInterrupts* interrupts = nullptr;   // installed again after a loss with the hotplug pins and pipe events it had (none: not touched)
  IPipeLifecycle* pipes = nullptr;           // the platform's mode-set object (required for suspend, resume and reset recovery)
  ClockGatingInputs clock_gating;            // section 7.2 (the VBT's FDI receiver polarity)
  DrefInputs dref;                           // Ironlake to Ivy Bridge: the PCH reference clock inputs of section 7.4 (from the VBT)
  bool vga_present = false;                  // Lynx Point: a VGA output exists (CLKOUT_DP for FDI, section 7.4)
};

// What section 7.5 and 7.6 read at the last bring-up.
struct EngineClocks {
  uint32_t cdclk_khz = 0;
  uint32_t vco_khz = 0;      // the HPLL or CCK VCO where the platform has one, else 0
  uint32_t rawclk_khz = 0;   // 0 on the platforms for which the document gives no raw clock (Gen2 to i965GM except Pineview)
};

// The PPS and backlight PWM registers of section 15.7, as read at the last save.
struct PanelRegisters {
  static constexpr uint8_t kMaxPps = 2;          // Valleyview/Cherryview: one per pipe A/B
  static constexpr uint8_t kMaxBacklight = 4;    // Valleyview/Cherryview: two per PWM instance
  struct Pps {
    uint32_t on_delays = 0, off_delays = 0, divisor = 0;
  };
  struct Backlight {
    const reg::Reg* r = nullptr;
    uint8_t index = 0;
    uint32_t enable_bits = 0;   // cleared on restore: the backlight comes on with the output's enable step
    uint32_t value = 0;
  };
  bool valid = false;
  uint8_t pps_count = 0;
  uint8_t backlight_count = 0;
  Pps pps[kMaxPps];
  Backlight backlight[kMaxBacklight];
};

// Which reset recover_after_reset() follows.
enum class DisplayReset : uint8_t {
  Gt,              // a GT (render) reset: section 14.1, the display is lost only on Gen2 to i965GM
  FunctionLevel,   // a function-level reset of the device: section 15.6, the display is lost on every platform
};

// The backlight registers of the platform in their restore order, with the enable bits a restore clears (section 12.17). Returns the
// number written into `out` (at most PanelRegisters::kMaxBacklight).
[[nodiscard]] uint8_t backlight_save_list(Platform platform, PanelRegisters::Backlight (&out)[PanelRegisters::kMaxBacklight]);
// Whether a GT reset also resets the display (section 14.1: Gen2 to i965GM).
[[nodiscard]] bool gt_reset_clobbers_display(Platform platform);

class IntelDisplayLegacyEngine {
 public:
  IntelDisplayLegacyEngine(const DisplayIo& io, const EngineConfig& config);
  IntelDisplayLegacyEngine(const IntelDisplayLegacyEngine&) = delete;
  IntelDisplayLegacyEngine& operator=(const IntelDisplayLegacyEngine&) = delete;

  // Section 7.1 steps 3 to 8 at load. Statuses: the power-up's (Timeout, SidebandFailed, NoSideband, DeviceGone); InvalidArgument on
  // Cherryview without config.chv_phy; when the CDCLK cannot be read: NoSideband/SidebandFailed on Valleyview/Cherryview,
  // NotAvailable on a GMCH part without config.pci, DeviceGone otherwise (all-ones, values outside the document's tables); DeviceGone
  // when the raw clock cannot be read where the platform has one; the clock gating's, the PCH reference clock's and the VGA disable's.
  // On a failure the power-well requests this call made are withdrawn again. WrongState when called a second time.
  [[nodiscard]] DisplayStatus initialize();
  [[nodiscard]] bool initialized() const { return initialized_; }
  [[nodiscard]] bool suspended() const { return suspended_; }
  [[nodiscard]] const EngineClocks& clocks() const { return clocks_; }
  // Section 7.5: raises or lowers the CDCLK to the choice for `pipes` (choose_cdclk at the platform's maximum) on Broadwell,
  // Valleyview and Cherryview, and records it in clocks(). Ok without a change when the CDCLK already runs at the choice;
  // WrongPlatform where the CDCLK cannot change; InvalidArgument when the pipes need more than the maximum; WrongState before
  // initialize(); set_cdclk's statuses otherwise (the old value stays in clocks()).
  [[nodiscard]] DisplayStatus change_cdclk(ArrayView<const PipeDemand> pipes);
  [[nodiscard]] const Fuses& fuses() const { return fuses_; }
  [[nodiscard]] const DisplayIo& io() const { return io_; }

  // Reads the PPS delays and divider of every sequencer and the backlight PWM registers into the saved set (section 15.7). The family
  // unit calls it after it programmed them; suspend() calls it too.
  void save_panel_registers();
  [[nodiscard]] const PanelRegisters& panel_registers() const { return panel_; }

  // Section 15.7 before S3/S4. Every step runs; the first failure is returned (the pipes are kept all the same). WrongState before
  // initialize(), when already suspended, or without config.pipes.
  [[nodiscard]] DisplayStatus suspend();
  // Section 15.7 after S3/S4 (and after runtime D3): section 7 again, the saved panel registers, the interrupts, the kept pipes with
  // `gamma` (per pipe, as IPipeLifecycle::resume_pipes), their pipe events. A bring-up failure stops there (the pipes stay kept, a
  // second resume() may be tried); later failures are returned after every pipe was tried. WrongState when not suspended.
  [[nodiscard]] DisplayStatus resume(ArrayView<const ArrayView<const Rgb16>> gamma = {});
  // Sections 14.1 and 15.6 after the reset happened. `reinitialized` (if given) says whether the display needed it: a GT reset on G4x
  // and later leaves it running and nothing is done (Ok). Otherwise the pipes are forgotten and the resume path runs; statuses as
  // resume(). WrongState before initialize(), while suspended, or without config.pipes.
  [[nodiscard]] DisplayStatus recover_after_reset(DisplayReset reset, ArrayView<const ArrayView<const Rgb16>> gamma = {},
                                                  bool* reinitialized = nullptr);

 private:
  struct InterruptState {
    bool valid = false;
    uint16_t hotplug_pins = 0;
    uint32_t pipe_events[kMaxPipes] = {};
  };

  [[nodiscard]] DisplayStatus bring_up(bool at_load);
  [[nodiscard]] DisplayStatus power_up(bool at_load, uint32_t rawclk_khz);
  void power_down();
  [[nodiscard]] DisplayStatus read_clocks();
  [[nodiscard]] DisplayStatus program_reference_clocks();
  void restore_panel_registers();
  void record_interrupts();
  [[nodiscard]] DisplayStatus restore_interrupts_before_pipes();
  [[nodiscard]] DisplayStatus restore_pipe_events();
  [[nodiscard]] DisplayStatus come_back(ArrayView<const ArrayView<const Rgb16>> gamma);

  DisplayIo io_;
  EngineConfig config_;
  EngineClocks clocks_;
  Fuses fuses_;
  PanelRegisters panel_;
  InterruptState irq_;
  bool initialized_ = false;
  bool suspended_ = false;
};

}  // namespace hardware::intel_display_legacy
