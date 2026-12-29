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

// Power management of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7: the method selection, and the "profile" method (fixed ATOM
// power states switched by the driver) on top of RadeonKmsCore's profile tables (AmdRadeonPmProfile) and clock-change steps
// (AmdRadeonPmChange, RadeonKmsCore.md 15.2): the clocks through ATOM SetEngineClock / SetMemoryClock, the voltages through SetVoltage
// (VDDC, and VDDCI on the chips whose states carry one) unless the value is a flag, leakage ids translated through SetVoltage's
// GET_VOLTAGE_LEVEL, CRTC_DISP_READ_REQUEST_DISABLE set on the active CRTCs around the change, the display watermarks after it, and the
// Barts-to-Cayman default restore at start and resume.
//
// The DPM implementations of 15.7 (Cypress, BTC, NI, Sumo, Trinity: checklist items K8-K12) are not part of this file. Where the method
// selection names one, the profile method runs instead, as it does in the radeon driver when DPM does not start (RadeonKmsCore.md 15.2).
//
// Thread safety: every public call takes one mutex; the environment's calls are made under it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenWatermark.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPmChange.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_evergreen {

// 15.7: the DPM implementation a chip would use.
enum class DpmImplementation : uint8_t { Cypress, Sumo, Btc, Ni, Trinity };
DpmImplementation dpm_implementation(const AmdEvergreenChip& chip);
const char* dpm_implementation_name(DpmImplementation dpm);

// The user's radeon.dpm option: Auto (-1, the default), Off (0), On (1).
enum class DpmOption : uint8_t { Auto, Off, On };

struct PmSelectionInput {
  bool rlc_firmware = false;
  bool smc_firmware = false;
  uint16_t subsystem_vendor = 0, subsystem_device = 0;
  DpmOption option = DpmOption::Auto;
};

struct PmSelection {
  DpmImplementation dpm = DpmImplementation::Cypress;
  bool dpm_selected = false;   // the document's method is DPM
  bool quirk = false;          // a board of RadeonKmsCore.md 15.2's quirk list (DPM off unless the option asks for it)
};

// 15.7 and RadeonKmsCore.md 15.2: DPM needs the RLC firmware, and on discrete chips the SMC firmware too; the user's option Off, or a
// quirk-list board with the option left at Auto, turns it off.
PmSelection select_pm_method(const AmdEvergreenChip& chip, const PmSelectionInput& input);

// What the power management needs of the rest of the device.
class IAmdEvergreenPmEnvironment {
 public:
  // Every fence of every ring signalled (false: a ring did not go idle).
  [[nodiscard]] virtual bool wait_rings_idle() = 0;
  // The CRTCs scanning out (bit per CRTC).
  virtual uint32_t active_crtc_mask() = 0;
  // 12.5 after a clock change, with the clocks now running (kHz).
  virtual void bandwidth_update(const WatermarkClocks& clocks) = 0;

 protected:
  ~IAmdEvergreenPmEnvironment() = default;
};

enum class PmInitStatus : uint8_t { Ok, NoProfiles, DefaultsFailed };
const char* pm_init_status_name(PmInitStatus status);

namespace pm {
// SetVoltage modes and types (AtomBios.md 15.5; atombios.h values in RadeonKmsCore's generated parameters).
inline constexpr uint8_t kTypeVddc = 1, kTypeVddci = 4;
inline constexpr uint32_t kMaxClock10khz = 0xFFFFFF;   // SetEngineClock / SetMemoryClock: a 24-bit clock
}  // namespace pm

class AmdEvergreenPm final : private amd_radeon::IAmdRadeonPmHooks {
 public:
  AmdEvergreenPm(AmdEvergreenHardware& hw, amd_radeon::IAmdRadeonAtomRunner& runner, IAmdEvergreenPmEnvironment& env);

  // 7.1 step 8 with the profile method: the leakage ids of the table translated, the profile tables built, and on Barts .. Cayman with
  // MC firmware the default VDDC, VDDCI, engine and memory clock programmed (RadeonKmsCore.md 15.2). The current state becomes the
  // default state. NoProfiles: the table gave no state the profile tables can use (nothing programmed).
  [[nodiscard]] PmInitStatus init(const PmSelection& selection, const PowerStateTable& table, bool mc_firmware);
  bool ready() const;

  // RadeonKmsCore.md 15.2: the profile, the power source and the active CRTCs choose a state and clock mode; the clocks change when it is
  // another one. Each returns what the change did (Unchanged when nothing had to change).
  [[nodiscard]] amd_radeon::PmChangeStatus apply();
  [[nodiscard]] amd_radeon::PmChangeStatus set_profile(amd_radeon::PmProfileChoice choice);
  [[nodiscard]] amd_radeon::PmChangeStatus set_power_source(bool on_ac);

  // 15.8: the profile method has nothing to stop at suspend (the clocks stay as they are until the power goes). At resume the ASIC_Init
  // posted the default clocks, so the current state is the default one again; Barts .. Cayman restore their defaults (with MC firmware),
  // and the profile is applied again.
  [[nodiscard]] amd_radeon::PmChangeStatus resume();

  amd_radeon::PmClockState current() const;
  uint16_t current_vddc() const;
  uint16_t current_vddci() const;
  PmSelection selection() const;
  amd_radeon::PmProfileIndex profile_index() const;
  // SetVoltage, SetEngineClock and SetMemoryClock calls that failed (each also fails or holds back its change).
  uint32_t atom_failures() const;

 private:
  // IAmdRadeonPmHooks (called under lock_ by pm_change_clocks).
  bool wait_rings_idle() override { return env_.wait_rings_idle(); }
  void unmap_vram() override {}
  void vblank_hold(uint32_t crtc_mask, bool hold) override;
  bool wait_vblank(uint32_t crtc_mask, uint64_t timeout_us) override;
  bool in_vblank(uint32_t crtc_mask) override;
  void set_voltage_misc(uint32_t state, uint32_t mode) override;
  bool set_engine_clock(uint32_t clock) override;
  bool set_memory_clock(uint32_t clock) override;
  void bandwidth_update() override;

  [[nodiscard]] amd_radeon::PmChangeStatus apply_locked();
  [[nodiscard]] bool set_voltage(uint8_t type, uint16_t mv);
  [[nodiscard]] bool voltage_level(uint8_t type, uint16_t id, uint16_t* mv);
  [[nodiscard]] bool clock_table(uint32_t table, uint32_t clock_10khz);
  [[nodiscard]] bool restore_defaults();
  uint16_t translate(uint8_t type, uint16_t value);
  void read_requests(uint32_t crtc_mask, bool disable);
  const PowerClockMode* mode_of(uint32_t state, uint32_t mode) const;

  AmdEvergreenHardware& hw_;
  amd_radeon::IAmdRadeonAtomRunner& runner_;
  IAmdEvergreenPmEnvironment& env_;
  amd_radeon::AmdRadeonChip radeon_chip_;
  mutable kernel::Mutex lock_;
  bool ready_ = false;
  bool mc_firmware_ = false;
  PmSelection selection_;
  PowerStateTable table_;
  amd_radeon::PmProfiles profiles_;
  amd_radeon::PmProfileChoice choice_ = amd_radeon::PmProfileChoice::Default;
  amd_radeon::PmProfileIndex index_ = amd_radeon::PmProfileIndex::Default;
  bool on_ac_ = true;
  amd_radeon::PmClockState current_;
  uint16_t vddc_ = 0, vddci_ = 0;   // the voltages programmed last (0: not known)
  bool voltage_held_ = false;       // this change's voltage step failed: no clock goes up
  uint32_t active_crtcs_ = 0;       // of the change in progress (the Barts .. Cayman VDDCI rule)
  uint32_t failures_ = 0;
};

}  // namespace hardware::amd_evergreen
