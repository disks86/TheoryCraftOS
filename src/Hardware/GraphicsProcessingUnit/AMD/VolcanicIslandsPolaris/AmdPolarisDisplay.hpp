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

// What the GFX8 family owes the display side (docs/Hardware/AMD/VolcanicIslandsPolaris.md section 12; the display engine itself is the
// DisplayCore unit's, written against docs/Hardware/AMD/DisplayCore.md):
//
// - the display interrupts of the IH ring (KernelRegisters companion section 13): V-update and page-flip of controllers 1 to 6
//   (sources 7 to 18), the vertical interrupts and external-timing events (sources 19 to 24 with their source data), hot-plug and HPD RX
//   of pins A to F (source 42 with its source data). decode_display_interrupt() names an entry; AmdPolarisEngines routes the sources to a
//   listener (the display driver acknowledges them in the DCE, which is not this unit's);
// - the VBIOS command tables the DisplayCore unit's sequences call (`amd_display::IAmdDisplayVbios` and `IAmdDisplayDceCrtcVbios`), run
//   by the AtomBios unit's interpreter on this board's video BIOS (AmdPolarisDisplayVbios). `DMIF_ADDR_CALC` = `GB_ADDR_CONFIG` is
//   written with the graphics constants (AmdPolarisGfx, 7.4.2).
//
// Threads: the decoder is a pure function. AmdPolarisDisplayVbios may be called from any thread: every table runs under the
// interpreter's own context lock; the PLL each transmitter last had its pixel clock set on is kept under the object's mutex.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDpLink.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDceScanout.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisIh.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_polaris {

// --- Display interrupts (KernelRegisters companion section 13) --------------------------------------------------------------------

enum class DisplayInterruptKind : uint8_t {
  VUpdate,            // Dn_V_UPDATE_INT (sources 7, 9, ..., 17)
  PageFlip,           // Dn_GRPH_PFLIP (sources 8, 10, ..., 18)
  Vertical0,          // Dn_VERTICAL_INTERRUPT0 (sources 19 to 24, data 7)
  Vertical1,          // data 8
  Vertical2,          // data 9
  ExtTimingSyncLoss,  // data 10 (controllers 1 to 5 only)
  ExtTimingSync,      // data 11
  ExtTimingSignal,    // data 12
  Hotplug,            // HOTPLUG_DETECT_A..F (source 42, data 0 to 5)
  HpdRx,              // HPD_RX_A..F (source 42, data 6 to 11): a DP sink's short pulse
};
const char* display_interrupt_kind_name(DisplayInterruptKind kind);

struct DisplayInterrupt {
  DisplayInterruptKind kind = DisplayInterruptKind::VUpdate;
  uint8_t index = 0;   // the 0-based display controller (D1 = 0), or the 0-based HPD pin (A = 0)
};

// The display sources of the IH ring, in the companion's order: 7 to 24, then 42.
inline constexpr uint32_t kDisplayIhSources[] = {7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 42};
inline constexpr uint32_t kDisplayIhSourceCount = sizeof(kDisplayIhSources) / sizeof(kDisplayIhSources[0]);

// The entry's event. False for a source that is not a display source, or a display source with source data the companion does not list
// (for example data 10 to 12 on source 24: controller 6 has no external-timing events).
[[nodiscard]] bool decode_display_interrupt(const IhEntry& entry, DisplayInterrupt* out);

// Section 12: the chip has display controllers (every GFX8 part but Topaz).
constexpr bool chip_has_display(DisplayVersion version) { return version != DisplayVersion::None; }

// --- VBIOS display tables (AtomBios.md 12.9 to 12.11, 12.17; DisplayCore.md 7.1, 12.2.6) ---------------------------------------------

class AmdPolarisDisplayVbios final : public amd_display::IAmdDisplayVbios, public amd_display::IAmdDisplayDceCrtcVbios {
 public:
  // The PHYs a transmitter index can name (UNIPHY A to G).
  static constexpr uint32_t kTransmitters = 7;

  // `bios` must be fetched (or given an image) and outlive this object, and must not be re-opened while it is used (fetch() and
  // use_image() replace the interpreter). `access` reads BIOS_SCRATCH_6 for the accelerated-mode flag.
  AmdPolarisDisplayVbios(AmdPolarisBios& bios, AmdPolarisAccess& access) : bios_(bios), access_(access) {}

  // Reads what the tables need from FirmwareInfo once (the DP external clock of 12.11). False when the BIOS is not open or its
  // FirmwareInfo cannot be read (every call below then fails).
  [[nodiscard]] bool prepare();
  bool prepared() const { return prepared_; }

  // BIOS_SCRATCH_6.ATOM_S6_ACC_MODE (AtomBios.md 5.1).
  bool accelerated_mode() override;
  // EnableDispPowerGating (12.9) for the 1-based controller: Init, Enable, Disable. False for controller 0 or above 6.
  bool enable_disp_power_gating(uint32_t controller, amd_display::AmdVbiosPipeGating action) override;
  // UNIPHY / DIG1 TransmitterControl (12.10, the DC convention of 12.17 on crev 6): INIT with the connector's object id, ENABLE and
  // DISABLE with the link's symbol clock (DP: the link rate; TMDS: the character clock, dual link at 8 lanes of DVI), POWER_ON and
  // POWER_OFF of an eDP panel. The PHY clock source of crev 5 is the PLL the last set_pixel_clock() of the same transmitter named
  // (PPLL1 before any), or the board's DP external clock for DP. False for a transmitter above G, a table failure, or a value the
  // table's revision cannot carry.
  bool transmitter_control(const amd_display::AmdVbiosTransmitter& transmitter, amd_display::AmdVbiosTransmitterAction action) override;
  // SetPixelClock crev 7 (12.11: the table computes the dividers itself): the clock in 100 Hz units, the deep-colour ratio, DVI dual
  // link, the transmitter's encoder object, the PLL and the OTG. False on an image whose SetPixelClock is another revision: crev 5 and
  // 6 take dividers from a divider search that no document describes (status file, open gaps).
  bool set_pixel_clock(const amd_display::AmdVbiosPixelClock& clock) override;
  // SetDCEClock 2.1 (12.11, 12.17): DISPCLK from ATOM_GCK_DFS (AtomBios.md 12.17's PLL ids); `actual_khz` = what the table returns.
  // DPREFCLK is refused (false): neither document gives its clock source and reference for these chips.
  bool set_dce_clock(amd_display::AmdVbiosDceClock clock, uint32_t khz, uint32_t* actual_khz) override;

  // SetCRTC_UsingDTDTiming (12.9) from DisplayCore's DTD parameters.
  bool set_crtc_using_dtd_timing(const amd_display::AmdVbiosDtdTiming& timing) override;
  // EnableCRTC (12.9).
  bool enable_crtc(uint32_t crtc, bool enable) override;

  // --- The output path of a stream (AtomBios.md 12.8, 12.10, 12.11 and 15.3; used by AmdPolarisDisplayEngine::enable_output)

  // The TransmitterControl parameters of `transmitter` for `action` as transmitter_control() builds them (the PHY clock source of the
  // last set_pixel_clock() of that transmitter included). False for a transmitter above G.
  [[nodiscard]] bool transmitter_args(const amd_display::AmdVbiosTransmitter& transmitter, amd_display::AmdVbiosTransmitterAction action,
                                      amd_atom::AtomTransmitterArgs* out);
  // SelectCRTC_Source (12.10) of `crtc` to the 0-based DIG with the encoder mode (ATOM_ENCODER_MODE_*) and the destination depth.
  [[nodiscard]] amd_atom::AtomError select_crtc_source(uint32_t crtc, uint8_t dig, uint8_t encoder_mode, uint8_t bpc);
  // The enable and disable sequences of a DIG output (12.10), and the DP link training of 12.8 steps 1 to 5 on the output's encoder
  // and transmitter (DIGxEncoderControl training commands and SETUP_VSEMPH).
  [[nodiscard]] amd_atom::AtomError enable_dig_output(const amd_atom::AtomDigOutput& output, amd_atom::IAtomDigOutputHooks& hooks,
                                                      amd_atom::IAtomHpdSense& hpd, driver::ITimeSource& time);
  [[nodiscard]] amd_atom::AtomError disable_dig_output(const amd_atom::AtomDigOutput& output, amd_atom::IAtomDigOutputHooks& hooks);
  [[nodiscard]] amd_atom::AtomError train_dp_link(const amd_atom::AtomDigOutput& output, amd_atom::IAtomDpcd& dpcd, driver::ITimeSource& time,
                                                  const amd_atom::AtomDpLinkConfig& link, amd_atom::AtomDpTrainingResult* result);
  // 12.10 eDP panel power: transmitter POWER_ON with the connector's HPD polled every 1 ms for up to 300 ms, or POWER_OFF.
  [[nodiscard]] amd_atom::AtomError edp_panel_power(const amd_atom::AtomTransmitterArgs& transmitter, bool on, amd_atom::IAtomHpdSense& hpd,
                                                    driver::ITimeSource& time);
  // 12.11 step 4 / 15.3: spread spectrum off on PPLL1, PPLL2 or DCPLL (EnableSpreadSpectrumOnPPLL crev 3, the DCE 5+ form) before a
  // non-DP SetPixelClock on DCE 10 and 11.0. Nothing is called when `pll_shared` (another enabled CRTC uses the PLL).
  [[nodiscard]] amd_atom::AtomError spread_spectrum_off(uint8_t pll, bool pll_shared);
  // 12.10 connection bits: BIOS_SCRATCH_0 connected, BIOS_SCRATCH_3 active, BIOS_SCRATCH_6 ACC_REQ cleared, for ATOM_DEVICE_*_INDEX
  // `device_index`. False for an index above DFP5 or a BIOS that is not open.
  [[nodiscard]] bool set_device_state(uint8_t device_index, bool connected, bool active);

  // The interpreter's result of the last table run here (for the status and the tests).
  amd_atom::AtomError last_error() const;
  uint32_t dp_external_clock_khz() const { return dp_external_clock_khz_; }

 private:
  [[nodiscard]] amd_atom::AmdAtomInterpreter* interpreter();
  bool record(amd_atom::AtomError error);

  AmdPolarisBios& bios_;
  AmdPolarisAccess& access_;
  bool prepared_ = false;
  uint32_t dp_external_clock_khz_ = 0;
  mutable kernel::Mutex mutex_;   // guards transmitter_pll_ and last_error_
  uint8_t transmitter_pll_[kTransmitters] = {};
  amd_atom::AtomError last_error_ = amd_atom::AtomError::None;
};

// The encoder object id (ObjectID.h, AtomBios.md 12.1) of the UNIPHY that drives transmitter `transmitter` (A/B: UNIPHY, C/D: UNIPHY1,
// E/F: UNIPHY2, G: UNIPHY3). False above G.
[[nodiscard]] bool uniphy_encoder_object(uint32_t transmitter, uint8_t* object_id);

}  // namespace hardware::amd_polaris
