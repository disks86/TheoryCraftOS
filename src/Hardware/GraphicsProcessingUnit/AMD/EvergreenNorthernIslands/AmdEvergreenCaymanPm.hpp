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

// The Cayman (NI) DPM as the device runs it (docs/Hardware/AMD/EvergreenNorthernIslands.md 7.1 step 8, 15.7, 15.7.1, 15.7.2, 15.8):
// the board facts gathered from the BIOS and the chip, the engine of AmdEvergreenCaymanDpm set up and enabled with the boot state, the
// late enable once the rings run, the state choice and the adjust rules, the state change, the display configuration, suspend and resume.
//
// What is gathered for the engine:
//   - the Cypress board facts (cy_board_from_bios: FirmwareInfo 2.x references and capability, the voltage objects, the VRAM module,
//     the PowerPlay platform caps, response times, thermal controller and ACPI state), with the maximum VDDC from SetVoltage;
//   - PowerPlay header 5 (AtomBios.PowerPlay): the TDP and near-TDP limits, the SQ ramping threshold, the leakage current, the overdrive
//     TDP limit, and the CAC leakage table (per VDDC table index the standardized VDDC and the leakage) for power containment and CAC;
//   - the VBIOS memory-clock register table (VRAM_Info 2.1) for dynamic AC timing;
//   - for the adjust rules (15.7.1 with the Cayman constants of its "Driver constants" paragraph): the dependency tables of PowerPlay
//     header 4, the DC limits, the AC maxima and the Cayman display-clock table {0/0, 36000/720, 54000/810, 72000/900} at the FirmwareInfo
//     default display clock.
//
// A PowerPlay state becomes a state of as many levels as it has modes (at most eight in a PowerPlay table, sixteen in the SMC). The
// adjust rules run on every state before it is given to the engine: the DC clamp, memory-clock switching (off with two or more CRTCs or
// a vertical blank shorter than 450 us on GDDR5, 100 us otherwise), the blacklist and the engine-clock grid, monotonic levels, the ratio
// limit 3 and the delta limit 12500, the dependency tables, the 200 mV VDDC-VDDCI delta, DC compatibility and the 900 mV PCIe gen 2
// rule. The state choice is AmdEvergreenCypressPm's (cy_pick_state) with this DPM's conversion. Cayman never runs ULV (15.7.1).
//
// Thread safety: every public call takes one mutex; the environment is called under it (this lock, then the display's).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCaymanDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenUvdClocks.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_evergreen {

// A PowerPlay state as a Cayman state: one level per mode (0xFF01 becomes `max_vddc_mv`; another voltage flag, or 0xFF01 without a
// maximum, is false), the DC flag, the UVD clocks and whether it is a UVD state. False for a state without modes.
[[nodiscard]] bool ni_state_from_power_state(const PowerState& state, uint16_t max_vddc_mv, NiState* out);
bool ni_state_converts(const PowerState& state, uint16_t max_vddc_mv);
// The adjust rules of 15.7.1 on the state's levels (the input as btc_adjust_input builds it for a Cayman); a state that is not DC
// compatible gets the DC flag.
BtcAdjustResult ni_adjust_state(const BtcAdjustInput& in, NiState* state);
// PowerPlay header 5 and the CAC leakage table into the board (TableMissing of either: the values stay 0 and the leakage table empty,
// which leaves power containment and CAC off). A leakage table in the new three-voltage format holds no leakage values: left empty. Only
// the first 32 entries are kept (the SMC table indexes them by VDDC step, of which there are at most 32). False for a table that does
// not read. `scratch` (about 3 KB) is work space.
[[nodiscard]] bool ni_board_from_powerplay(const amd_atom::AmdAtomImage& image, amd_atom::AtomCacLeakageTable* scratch, NiBoard* board);

enum class NiPmStatus : uint8_t {
  Ok,
  NotCayman,       // not a Cayman
  NoImage,         // the BIOS image does not open
  NoFirmwareInfo,  // FirmwareInfo is missing, unreadable, or not a 2.x table
  NoReference,     // a PLL reference of 0
  BadBoard,        // the board facts do not read (voltage objects, PowerPlay, the dependency or CAC tables)
  NoBootState,     // the default state does not convert
  NoMemory,        // an allocation failed
  EnableFailed,    // AmdEvergreenCaymanDpm::enable refused (dpm_status() says why)
  NotEnabled,      // a call that needs DPM running
  RingsBusy,       // the state change waits: a ring did not go idle
  StateFailed,     // the engine's state change, display change or late enable failed (dpm_status())
  Unchanged,       // the state and display configuration are the ones running
};
const char* ni_pm_status_name(NiPmStatus status);

class AmdEvergreenCaymanPm final {
 public:
  AmdEvergreenCaymanPm(allocators::IAllocator& allocator, AmdEvergreenHardware& hw, amd_radeon::IAmdRadeonAtomRunner& runner,
                       IAmdEvergreenCypressPmEnvironment& env);
  ~AmdEvergreenCaymanPm();
  AmdEvergreenCaymanPm(const AmdEvergreenCaymanPm&) = delete;
  AmdEvergreenCaymanPm& operator=(const AmdEvergreenCaymanPm&) = delete;

  // 7.1 step 8: everything above gathered, the engine set up and enabled with the boot state. `bios` is kept (it must outlive this
  // object), the table is copied. On any failure nothing stays enabled and the caller runs the profile method instead.
  [[nodiscard]] NiPmStatus init(ConstByteView bios, const PowerStateTable& table, const AmdEvergreenFirmware& firmware);
  // After the ring tests (start-up and resume): the thermal range and interrupt.
  [[nodiscard]] NiPmStatus late_enable();
  // The state choice with the adjust rules and, when the result differs from the running state, the change: the rings idle, the
  // watermarks of the new state, the display configuration, the engine's switch order. Unchanged when nothing had to change.
  [[nodiscard]] NiPmStatus apply();
  [[nodiscard]] NiPmStatus set_user_state(CyUserState user);
  [[nodiscard]] NiPmStatus set_power_source(bool on_ac);
  [[nodiscard]] NiPmStatus set_uvd_active(bool active);
  // The user's TDP percentage (0 .. the overdrive limit, polarity down as the reference driver passes it); it takes effect with the next
  // enable. False above the overdrive limit.
  [[nodiscard]] bool set_tdp_adjustment(uint32_t percent);
  // 15.8 step 1 and the driver's stop: DPM disabled; the running state becomes the boot state.
  void disable();
  // 15.8 resume (after ASIC_Init and the golden registers, before the start-up): set up and enabled again with the boot state.
  [[nodiscard]] NiPmStatus resume(const AmdEvergreenFirmware& firmware);

  bool enabled() const;
  NiDpmStatus dpm_status() const;
  uint32_t current_state() const;          // index into the table
  NiState current_levels() const;
  // The clocks running now: the level CURRENT_STATE_INDEX names of the current state (the highest for an index past it); the boot state's
  // while DPM is off.
  void current_clocks(uint32_t* sclk_10khz, uint32_t* mclk_10khz);
  // The current state's high and low level clocks, for the display watermarks.
  void watermark_clocks(WatermarkClocks* high, WatermarkClocks* low) const;
  NiBoard board() const;
  BtcPmTables adjust_tables() const;
  BtcAdjustResult last_adjust() const;
  uint16_t max_vddc() const;
  const AmdEvergreenCaymanDpm* engine() const { return dpm_.get(); }
  const PowerStateTable* table() const { return table_.get(); }

 private:
  [[nodiscard]] NiPmStatus apply_locked();
  [[nodiscard]] NiPmStatus enable_locked(const AmdEvergreenFirmware& firmware);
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
  UniquePointer<AmdEvergreenCaymanDpm> dpm_;
  UniquePointer<amd_atom::AtomMcRegisterTable> vbios_mc_;
  UniquePointer<BtcPmTables> tables_;
  UniquePointer<NiBoard> board_;
  BtcAdjustResult last_adjust_;
  NiState boot_;
  uint16_t max_vddc_ = 0;
  bool gddr5_ = false;
  bool enabled_ = false;
  NiDpmStatus dpm_status_ = NiDpmStatus::Ok;
  CyPickInput pick_;
  uint32_t current_ = 0;
  NiState current_levels_;
  uint32_t display_mask_ = 0;
  bool display_known_ = false;
};

}  // namespace hardware::amd_evergreen
