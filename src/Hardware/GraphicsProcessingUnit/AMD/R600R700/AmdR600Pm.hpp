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

// Power management of an R600/R700 as the sequence driver runs it (docs/Hardware/AMD/R600R700.md 7.2 and 15.7,
// R600R700.Dpm.md section 1): which method a chip gets, the DPM preconditions, and the DPM engine of the chip's family
// (AmdR600Rv6xxDpm, AmdR600Rs780Dpm or AmdR600Rv770Dpm) brought up with the boot state, stopped first in the suspend order, and restored
// on resume.
//
// Method (15.7 and Dpm section 1): DPM on RV730, RV710 and RV740 by default; on RV610, RV630, RV620, RV635, RV670, RS780, RS880 and
// RV770 only when the `dpm` option says On (the Linux module option dpm=1); never on R600, which has no DPM engine. DPM needs the RLC
// image and, on the R7xx chips (all discrete), the SMC image; without them the chip keeps the clocks the firmware set. The "profile"
// method of the reference (reclocking through ATOM from a timer) is not run: the documents name it but give no profile table or
// selection rule (open gap in the status file).
//
// The order (7.2): prepare() after the microcode is fetched (7.1 step 7: the method, the engine's set-up of Dpm 5.1 / 6.1 / 7.1); start()
// on R7xx between the golden registers and the start-up sequence ("with DPM, the power-state restore"; at load the same place, after
// step 9 of 7.1), on RV6xx and RS780 after the start-up sequence; late_start() once the start-up sequence has installed the interrupt
// handler; stop() is the first step of the suspend order, of a recovery and of the teardown; release() at teardown.
// start() is the engine's setup_asic (5.8 / 7.1 step 6) and enable with the boot state (5.5 / 6.2 / 7.9); late_start() the late enable
// (5.5 last paragraph, 7.9 "Late enable": the thermal range and interrupt).
//
// Threads: the sequence driver calls prepare/start/stop/release from its one thread; the run-time calls (set_state, force_level,
// display_configuration, current_clocks) may come from any thread. One lock (the power-management lock the engines' comments name)
// serialises all of them; the engines sleep in their waits, so none of this runs in interrupt context.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PmBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rs780Dpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv6xxDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv770Dpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Smc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_r600 {

// The `dpm` option (Dpm section 1).
enum class AmdR600DpmOption : uint8_t { Auto, On, Off };

enum class AmdR600PmState : uint8_t {
  NotPrepared,    // prepare() has not run (or release() ran)
  Off,            // the option turned DPM off, or Auto on a chip where it is off by default
  NoEngine,       // R600: no DPM engine
  NoTable,        // no power table, or one of another engine
  NoBios,         // no ATOM DPM queries
  NoRlc,          // the RLC image is missing (15.7)
  NoSmc,          // R7xx without the SMC image (15.7)
  InitFailed,     // the engine's set-up refused the table (dpm_status() says why)
  Ready,          // prepared; DPM not running
  Running,        // DPM runs
  EnableFailed,   // enable refused or failed (dpm_status() says why); the boot clocks stay
};
const char* pm_state_name(AmdR600PmState state);

struct AmdR600PmConfig {
  AmdR600DpmOption dpm = AmdR600DpmOption::Auto;
  const AmdR600PowerTable* table = nullptr;     // parsed by the caller from the PowerPlay table (Dpm section 2)
  IAmdR600DpmBios* bios = nullptr;              // AmdR600AtomDpmBios over the card's interpreter
  IAmdR600UvdClocks* uvd_clocks = nullptr;      // the UPLL (15.5); null: a state change that needs new UVD clocks fails
  AmdR600Rv6xxConfig rv6xx;
  AmdR600Rs780Info rs780_info;                  // from IntegratedSystemInfo (rs780_system_info)
  AmdR600Rs780Config rs780;
  AmdR600Rv770Config rv770;
};

class AmdR600PowerManager final : public IAmdR600PowerManagement, public IAmdR600ClockReadout, private IAmdR600DpmHost {
 public:
  AmdR600PowerManager(AmdR600Mmio& mmio, const AmdR600PmConfig& config) : mmio_(mmio), smc_(mmio), config_(config) {}
  ~AmdR600PowerManager();
  AmdR600PowerManager(const AmdR600PowerManager&) = delete;
  AmdR600PowerManager& operator=(const AmdR600PowerManager&) = delete;

  void prepare(const AmdR600Microcode& microcode) override;
  void start() override;
  void late_start(amd_radeon::AmdRadeonIrq& irq) override;
  void stop() override;
  void release() override;

  // Dpm 5.6 / 6.3 / 7.10: change to state `index` of the power table. NotRunning when DPM does not run, BadState for an index outside the
  // table.
  [[nodiscard]] AmdR600DpmStatus set_state(uint32_t index);
  // Dpm 5.6 / 7.10 "Forcing a level". RS780/RS880 have no forced levels (6.3): WrongEngine.
  [[nodiscard]] AmdR600DpmStatus force_level(AmdR600ForcedLevel level);
  // Dpm 5.6 / 6.3 / 7.10 "Display configuration change": `active_crtcs` bit 0 CRTC 1, bit 1 CRTC 2; RS780 uses the first active CRTC and
  // its refresh rate (60 Hz when 0 or none is active).
  void display_configuration(uint32_t active_crtcs, uint32_t refresh_hz);
  // The engine and memory clocks (10 kHz) the chip runs now: R7xx from the SMC's current level, RV6xx from the current level of the
  // sequencer's state, RS780 the engine clock read back (memory 0: the IGP's memory clock is the system's). False when DPM does not run.
  [[nodiscard]] bool current_clocks(uint32_t* sclk, uint32_t* mclk) override;

  AmdR600PmState state() const;
  AmdR600DpmStatus dpm_status() const;
  AmdR600DpmEngine engine() const { return engine_; }
  // The table index of the state DPM runs (the boot state after start()).
  uint32_t current_index() const;
  bool thermal_interrupt_on() const;

 private:
  bool set_uvd_clocks(uint32_t vclk_10khz, uint32_t dclk_10khz) override;
  void thermal_interrupt(bool on) override;
  [[nodiscard]] bool enabled_by_option() const;
  [[nodiscard]] bool running_locked() const;
  void stop_locked();
  void release_thermal_locked();

  AmdR600Mmio& mmio_;
  AmdR600Smc smc_;
  AmdR600PmConfig config_;
  mutable kernel::Mutex lock_;
  Optional<AmdR600Rv6xxDpm> rv6xx_;
  Optional<AmdR600Rs780Dpm> rs780_;
  Optional<AmdR600Rv770Dpm> rv770_;
  ConstByteView smc_image_;                    // the microcode's SMC image; valid from prepare() to release()
  amd_radeon::AmdRadeonIrq* irq_ = nullptr;    // while the thermal reference is held, the counts it was taken on
  AmdR600DpmEngine engine_ = AmdR600DpmEngine::None;
  AmdR600PmState state_ = AmdR600PmState::NotPrepared;
  AmdR600DpmStatus dpm_status_ = AmdR600DpmStatus::NotInitialised;
  uint32_t current_index_ = 0;
  uint32_t active_crtcs_ = 0, refresh_hz_ = 60;
  bool thermal_ = false;   // the IrqSource::Thermal reference is held
  bool late_started_ = false;
};

}  // namespace hardware::amd_r600
