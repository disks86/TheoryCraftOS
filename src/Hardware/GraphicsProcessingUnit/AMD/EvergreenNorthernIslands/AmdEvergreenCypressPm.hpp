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

// The Cypress DPM as the device runs it (docs/Hardware/AMD/EvergreenNorthernIslands.md 7.1 step 8, 15.7 and 15.8): the board facts
// and the boot state gathered from the BIOS and the chip, the engine of AmdEvergreenCypressDpm set up and enabled, the late enable once
// the rings run, the choice of the PowerPlay state to run and the state change, the display configuration, suspend and resume.
//
// What is gathered for the engine (R600R700.Dpm.md 7.1 "Fix-ups applied while parsing"):
//   - FirmwareInfo (2.x): the engine PLL reference (usCoreReferenceClock), the memory PLL reference (usMemoryReferenceClock), the
//     firmware capability (internal spread spectrum), the boot VDDC and VDDCI;
//   - MC_SEQ_MISC0 (GDDR5, the VRAM_Info timing entry size), BIOS_SCRATCH_4 (the memory module);
//   - the board's maximum VDDC from SetVoltage (AtomBios.md 15.5: crev 2 SET_VOLTAGE_GET_MAX_VOLTAGE, crev 3 ATOM_GET_VOLTAGE_LEVEL of
//     the virtual id 0xFF01), which replaces the 0xFF01 placeholder of a level;
//   - the boot state: the PowerPlay default state at the FirmwareInfo default clocks (AmdEvergreenPowerStates) with the boot VDDC and
//     VDDCI of FirmwareInfo where it gives them.
//
// The state choice is not given by the document (it says only that DPM switches between the PowerPlay states); this unit picks it from
// the PowerPlay classification (status file, open gaps): with UVD active the first UVD state (classification UVDSTATE, then HDSTATE,
// then SDSTATE); otherwise the first state of the user's UI class (battery, balanced, performance) that is usable now: not limited to a
// single display while two or more CRTCs scan out, not ATOM_PPLIB_DISALLOW_ON_DC on battery, and convertible into the engine's three
// levels; the other UI classes in a fixed order after it, and the boot state last.
//
// Thread safety: every public call takes one mutex; the environment is called under it (the order is this lock, then the display's).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenBtcDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenUvdClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenWatermark.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenWindows.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_evergreen {

// The user's choice of state class (the UI classes of the PowerPlay classification).
enum class CyUserState : uint8_t { Battery, Balanced, Performance };

struct CyPickInput {
  CyUserState user = CyUserState::Balanced;
  bool on_ac = true;
  bool uvd_active = false;
  uint32_t active_crtcs = 0;
  uint16_t max_vddc_mv = 0;   // for the 0xFF01 placeholder (cy_state_from_power_state)
};

// Whether a PowerPlay state converts into the levels of a DPM (the 0xFF01 placeholder resolved with the maximum VDDC).
using CyStateCheck = bool (*)(const PowerState& state, uint16_t max_vddc_mv);
// The Cypress check: cy_state_from_power_state.
bool cy_state_converts(const PowerState& state, uint16_t max_vddc_mv);

// The state to run (the rules in the header comment); `converts` decides which states the DPM can run (null: the Cypress check). False
// only when not even the default state converts.
[[nodiscard]] bool cy_pick_state(const PowerStateTable& table, const CyPickInput& input, uint32_t* index, CyStateCheck converts = nullptr);

// The BTC and Cayman adjust-rule inputs read from the BIOS (15.7.1, 15.7.2): the dependency tables of the PowerPlay table, the display-clock
// table of the chip, the AC and DC limits.
struct BtcPmTables {
  BtcDependencyTable vddc_on_sclk, vddci_on_mclk, vddc_on_mclk, vddc_on_dispclk;
  BtcLimits ac, dc;
  bool dc_limits = false;
  uint32_t dispclk_10khz = 0;
};
// Reads them: the PowerPlay dependency and DC-limit tables (a missing table is empty), the AC maxima (the extended header's clocks where it
// gives them, else the highest clocks of the states; `board_max_vddc` and the highest VDDCI of the states), `dispclk_table` with the
// FirmwareInfo default display clock. False for a PowerPlay table that does not open, a malformed table, more than 32 entries or a
// voltage flag `max_vddc` cannot resolve. `scratch` is about 3 KB of work space.
[[nodiscard]] bool btc_read_pm_tables(const amd_atom::AmdAtomImage& image, const PowerStateTable& table, uint16_t max_vddc,
                                      uint16_t board_max_vddc, const BtcDependencyTable& dispclk_table, uint32_t dispclk_10khz,
                                      amd_atom::AtomClockVoltageTable* scratch, BtcPmTables* out);
// The adjust-rule input of the moment from the tables, the chip's limits and the board's voltage steps.
BtcAdjustInput btc_adjust_input(const BtcPmTables& tables, const AmdEvergreenChip& chip, const CyBoard& board, const CyPickInput& pick,
                                uint32_t vblank_us, bool gddr5);

// What the device needs of the rest of itself.
class IAmdEvergreenCypressPmEnvironment {
 public:
  // Every fence of every ring signalled (false: a ring did not go idle; the state change then waits).
  [[nodiscard]] virtual bool wait_rings_idle() = 0;
  // The CRTCs scanning out (bit per CRTC).
  virtual uint32_t active_crtc_mask() = 0;
  // 12.5 for the state about to run: `high` its high level's clocks, `low` its low level's (kHz).
  virtual void dpm_bandwidth_update(const WatermarkClocks& high, const WatermarkClocks& low) = 0;
  // The shortest vertical blank of the CRTCs scanning out, in microseconds; 0xFFFFFFFF when none scans out (BTC rule 2 of 15.7.1).
  virtual uint32_t vblank_time_us() = 0;

 protected:
  ~IAmdEvergreenCypressPmEnvironment() = default;
};

enum class CyPmStatus : uint8_t {
  Ok,
  NotCypress,      // not one of the chips of the Cypress DPM (Cedar .. Hemlock, Barts, Turks, Caicos)
  NoImage,         // the BIOS image does not open
  NoFirmwareInfo,  // FirmwareInfo is missing, unreadable, or not a 2.x table (the memory PLL reference is only there)
  NoReference,     // a PLL reference of 0
  BadBoard,        // cy_board_from_bios refused (voltage objects, no PowerPlay states); BTC: a dependency table too long or malformed
  NoBootState,     // the default state does not convert into three levels
  NoMemory,        // an allocation failed
  EnableFailed,    // AmdEvergreenCypressDpm::enable refused (dpm_status() says why)
  NotEnabled,      // a call that needs DPM running
  RingsBusy,       // the state change waits: a ring did not go idle
  StateFailed,     // AmdEvergreenCypressDpm::set_state or display_changed failed (dpm_status())
  Unchanged,       // the state and display configuration are the ones running
};
const char* cy_pm_status_name(CyPmStatus status);

// The board's maximum VDDC from SetVoltage (above); 0 when the table cannot say.
uint16_t cy_query_max_vddc(amd_radeon::IAmdRadeonAtomRunner& runner);

class AmdEvergreenCypressPm final {
 public:
  AmdEvergreenCypressPm(allocators::IAllocator& allocator, AmdEvergreenHardware& hw, amd_radeon::IAmdRadeonAtomRunner& runner,
                        IAmdEvergreenCypressPmEnvironment& env);
  ~AmdEvergreenCypressPm();
  AmdEvergreenCypressPm(const AmdEvergreenCypressPm&) = delete;
  AmdEvergreenCypressPm& operator=(const AmdEvergreenCypressPm&) = delete;

  // 7.1 step 8: everything above gathered, the engine set up and enabled with the boot state. `bios` is kept (it must outlive this
  // object), and the table is copied. On any failure nothing stays enabled and the caller runs the profile method instead.
  [[nodiscard]] CyPmStatus init(ConstByteView bios, const PowerStateTable& table, const AmdEvergreenFirmware& firmware);
  // After the ring tests (start-up and resume): the late enable (thermal range and interrupt). The state choice is the caller's next
  // apply() (the device holds it back while a CRTC it does not drive scans out).
  [[nodiscard]] CyPmStatus late_enable();
  // The state choice and, when it differs from the running one, the change: the watermarks for the new state, the display
  // configuration, the rings idle, then the engine's state change. Unchanged when nothing had to change.
  [[nodiscard]] CyPmStatus apply();
  [[nodiscard]] CyPmStatus set_user_state(CyUserState user);
  [[nodiscard]] CyPmStatus set_power_source(bool on_ac);
  [[nodiscard]] CyPmStatus set_uvd_active(bool active);
  // 15.8 step 1 and the driver's stop: DPM disabled; the running state becomes the boot state.
  void disable();
  // 15.8 resume (after ASIC_Init and the golden registers, before the start-up): set up and enabled again with the boot state.
  [[nodiscard]] CyPmStatus resume(const AmdEvergreenFirmware& firmware);

  bool enabled() const;
  CyDpmStatus dpm_status() const;          // the engine's answer of the last failed enable, state change or display change
  uint32_t current_state() const;          // index into the table
  CyState current_levels() const;
  // The clocks running now: the level CURRENT_PROFILE_INDEX names (0 .. 2) of the current state; the boot state's while DPM is off.
  void current_clocks(uint32_t* sclk_10khz, uint32_t* mclk_10khz);
  // The current state's high and low level clocks, for the display watermarks.
  void watermark_clocks(WatermarkClocks* high, WatermarkClocks* low) const;
  CyBoard board() const;
  // BTC (15.7.1): the additions given to the engine and the inputs of the adjust rules (the dependency tables and the limits).
  CyBtcBoard btc_board() const;
  using BtcTables = BtcPmTables;
  BtcTables btc_tables() const;
  // The last state built for the engine after the adjust rules (BTC) and whether memory-clock switching was allowed for it.
  BtcAdjustResult last_adjust() const;
  uint16_t max_vddc() const;
  const AmdEvergreenCypressDpm* engine() const { return dpm_.get(); }
  // The copy of the power states init() was given (null before); unchanged after init.
  const PowerStateTable* table() const { return table_.get(); }

 private:
  [[nodiscard]] CyPmStatus apply_locked();
  [[nodiscard]] CyPmStatus btc_init(const PowerStateTable& table, uint32_t bios_scratch4, uint32_t dispclk_10khz);
  void btc_adjust(CyState* state);
  [[nodiscard]] CyPmStatus enable_locked(const AmdEvergreenFirmware& firmware);
  void disable_locked();

  allocators::IAllocator& allocator_;
  AmdEvergreenHardware& hw_;
  amd_radeon::IAmdRadeonAtomRunner& runner_;
  IAmdEvergreenCypressPmEnvironment& env_;
  mutable kernel::Mutex lock_;
  amd_atom::AmdAtomImage image_;
  UniquePointer<PowerStateTable> table_;
  UniquePointer<AmdEvergreenSmcSram> sram_;
  UniquePointer<AmdEvergreenSmc> smc_;
  UniquePointer<AmdEvergreenCypressAtom> atom_;
  UniquePointer<AmdEvergreenUpll> upll_;
  UniquePointer<AmdEvergreenCypressDpm> dpm_;
  CyBoard board_;
  CyBtcBoard btc_board_;
  UniquePointer<amd_atom::AtomMcRegisterTable> vbios_mc_;
  UniquePointer<BtcTables> btc_tables_;
  BtcAdjustResult last_adjust_;
  CyState boot_;
  uint16_t max_vddc_ = 0;
  bool enabled_ = false;
  CyDpmStatus dpm_status_ = CyDpmStatus::Ok;
  CyPickInput pick_;
  uint32_t current_ = 0;           // the state running (the table's default state, as the boot state, after an enable)
  CyState current_levels_;
  uint32_t display_mask_ = 0;      // the CRTC mask of the last display change
  bool display_known_ = false;
};

}  // namespace hardware::amd_evergreen
