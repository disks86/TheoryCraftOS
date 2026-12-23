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

// The whole display-engine bring-up of docs/Hardware/AMD/DisplayCore.md section 7, in the document's order:
//  - AmdDisplayDceInit: 7.1 for DCE 6.0 to 12.1 (VBIOS power gating per pipe with the master-update mode and the DCE 11.x pre-fetch
//    unit, memories powered, transmitters initialised, VGA off and every CRTC blanked, audio, panels and ABM, the DMCU check, DISPCLK);
//  - AmdDisplayBringUp: 7.2 for DCN, steps 1 to 15, composing AmdDisplayInit (the register steps 2, 4, 7, 8, 13) with the steps that
//    sit in other blocks: the DCCG init (1), the VBIOS golden init with the DCN 2.1 S0i3 marker and the self-refresh re-write (3), DIG
//    transmitter INIT with the firmware-lit DIGs noted (5), DP stream blank (6), panels and ABM (10), the DMCU (11), the DIO memories
//    (12), the HPD and outbox interrupts (15).
// What belongs to other units goes through IAmdDisplayBringUpHooks: the clock manager's clock read (7.2 step 1, 15.1), the audio
// endpoint init (7.1 step 6, 7.2 step 9: the document lists no register for it), the SMU watermark-range table (7.2 step 14, the
// FirmwarePspSmu unit owns the table layout) and the DCN 3.2+ MALL/SubVP/FAMS configuration (DMUB commands sized by the bandwidth model).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmcu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubbub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayInit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayLinkEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPixelClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayStreamEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVbios.hpp"

namespace hardware::amd_display {

class IAmdDisplayBringUpHooks {
 public:
  virtual AmdDisplayStatus read_clocks() = 0;             // 7.2 step 1: DISPCLK/DPPCLK through the SMU or DENTIST (15.1)
  virtual AmdDisplayStatus init_audio() = 0;              // 7.1 step 6, 7.2 step 9
  virtual AmdDisplayStatus send_watermark_ranges() = 0;   // 7.2 step 14
  virtual AmdDisplayStatus init_mall() = 0;               // DCN 3.2+: MALL/SubVP state and DMUB_CMD__FW_ASSISTED_MCLK_SWITCH

 protected:
  IAmdDisplayBringUpHooks() = default;
  ~IAmdDisplayBringUpHooks() = default;
};

// The panels of the eDP/LVDS links (12.10) with what their ABM init takes.
struct AmdDisplayBringUpPanels {
  ArrayView<AmdDisplayPanel* const> panels;
  bool abm = false;                         // run the ABM register init (a DMCU or DMUB is present)
  uint32_t abm_current_backlight = 0, abm_user_level = 0;
};

// The DMCU (DCE 11 to DCN 2.0): checked at 7.1 step 8; on DCN 1.0 / Navi 12 initialised at 7.2 step 11 unless the PSP loads it.
struct AmdDisplayBringUpDmcu {
  AmdDisplayDmcu* dmcu = nullptr;
  bool loaded_by_psp = false;
  uint32_t usb_c_uniphy_mask = 0;
  bool fractional_pwm = false;
};

// --- 7.1 ----------------------------------------------------------------------------------------------------------------------------

struct AmdDisplayDceInitOptions {
  uint32_t crystal_khz = 0;                         // step 1: from the firmware information table (required)
  uint32_t dispclk_khz = 0;                         // step 9: the default DISPCLK of that table; 0 leaves it to the mode set
  ArrayView<const AmdVbiosTransmitter> transmitters;   // step 4: the display object table's link encoders
  AmdDisplayBringUpPanels panels;
  AmdDisplayBringUpDmcu dmcu;
};
struct AmdDisplayDceInitReport {
  uint32_t pipes = 0;
  uint32_t blanked_crtcs = 0;    // bit mask of CRTCs that were running and are now blank
  uint32_t dispclk_khz = 0;      // what SetDCEClock reported
};

class AmdDisplayDceInit {
 public:
  AmdDisplayDceInit(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity, IAmdDisplayVbios& vbios)
      : registers_(registers), time_(time), identity_(identity), vbios_(vbios) {}

  // NotSupported on DCN; BadArgument without the crystal; Failed when a VBIOS table fails.
  [[nodiscard]] AmdDisplayStatus init(const AmdDisplayDceInitOptions& options, IAmdDisplayBringUpHooks& hooks, AmdDisplayDceInitReport* report);
  // Step 2 for one pipe: INIT for controller 1 (pipe 0 only), DISABLE for controller pipe + 1, MASTER_UPDATE_MODE = 0, the pre-fetch unit.
  [[nodiscard]] AmdDisplayStatus init_pipe(uint32_t pipe);
  // Step 3.
  [[nodiscard]] AmdDisplayStatus power_memories();
  // Step 5 for one CRTC; `blanked` says whether it was running (and the blank state was waited for).
  [[nodiscard]] AmdDisplayStatus disable_vga_and_blank(uint32_t crtc, bool* blanked);

 private:
  [[nodiscard]] AmdDisplayStatus init_prefetch();

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayIdentity identity_;
  IAmdDisplayVbios& vbios_;
};

// --- 7.2 ----------------------------------------------------------------------------------------------------------------------------

struct AmdDisplayBringUpOptions {
  AmdDisplayInitOptions init;                       // steps 4, 7, 8 (vbios_accelerated is taken from the VBIOS)
  bool dmub_optimized_init = false;                 // step 3: the DMUB boot status has kDmubBootOptimizedInitDone
  ArrayView<const AmdVbiosTransmitter> transmitters;   // step 5
  AmdDisplayBringUpPanels panels;                   // step 10
  AmdDisplayBringUpDmcu dmcu;                       // step 11
  uint32_t hpd_pins = 0;                            // step 15: bit mask of the HPD pins to enable (connect and short pulse)
  bool dmub_outbox = false;                         // step 15: the DMCUB outbox 1 interrupt
};
struct AmdDisplayBringUpReport {
  AmdDisplayInitReport init;
  bool vga_released = false;
  bool golden_init = false;
  uint32_t enabled_digs = 0;      // step 5: DIG back ends the firmware left enabled
  uint32_t fec_digs = 0;          // ... and those of them with FEC active
  uint32_t blanked_streams = 0;   // step 6: DIG front ends (stream encoders) blanked
};

class AmdDisplayBringUp {
 public:
  AmdDisplayBringUp(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity, IAmdDisplayVbios& vbios)
      : registers_(registers), identity_(identity), group_(amd_dcn_group(identity.version)), vbios_(vbios),
        init_(registers, time, identity.version), clocks_(registers, time, identity.version), pixel_clock_(registers, time, identity.version),
        hubbub_(registers, time, identity.version), link_encoder_(registers, time, identity.version),
        stream_encoder_(registers, time, identity.version), interrupts_(registers, time, identity.version) {}

  // Steps 1 to 15 in order; stops at the first failure. NotSupported on DCE (AmdDisplayDceInit is that path).
  [[nodiscard]] AmdDisplayStatus bring_up(const AmdDisplayBringUpOptions& options, IAmdDisplayBringUpHooks& hooks, AmdDisplayBringUpReport* report);

  // Step 1 (the DCCG part): DCN 2.0/2.1 timer dividers; DCN 3.1+ SYMCLK32 sources to the reference and every DPSTREAMCLK off.
  // `s0i3_marker` says whether the DCN 2.1 S0i3 marker was found (read before the dividers could overwrite it).
  [[nodiscard]] AmdDisplayStatus init_dccg(bool* s0i3_marker);
  // Step 3: golden init through the VBIOS (INIT for controller 1, DISABLE for 1 + n), then self-refresh kept off if it was.
  [[nodiscard]] AmdDisplayStatus golden_init(bool stutter_disabled);
  // Step 5.
  [[nodiscard]] AmdDisplayStatus init_link_encoders(ArrayView<const AmdVbiosTransmitter> transmitters, AmdDisplayBringUpReport* report);
  // Step 6: the DP stream encoders feeding an enabled DP DIG are blanked.
  [[nodiscard]] AmdDisplayStatus blank_dp_streams(AmdDisplayBringUpReport* report);
  // Step 12: DIO_MEM_PWR_CTRL = 0 (no light-sleep disable, no forced power) where the version has it.
  [[nodiscard]] AmdDisplayStatus power_down_dio_memories();
  // Step 15.
  [[nodiscard]] AmdDisplayStatus enable_interrupts(uint32_t hpd_pins, bool dmub_outbox);

 private:
  AmdDisplayRegisterMap& registers_;
  AmdDisplayIdentity identity_;
  AmdDcnGroup group_;
  IAmdDisplayVbios& vbios_;
  AmdDisplayInit init_;
  AmdDisplayClocks clocks_;
  AmdDisplayPixelClock pixel_clock_;
  AmdDisplayHubbub hubbub_;
  AmdDisplayLinkEncoder link_encoder_;
  AmdDisplayStreamEncoder stream_encoder_;
  AmdDisplayInterrupts interrupts_;
};

// Shared by both paths: panels (and their ABM) of 7.1 step 7 and 7.2 step 10.
[[nodiscard]] AmdDisplayStatus amd_display_init_panels(const AmdDisplayBringUpPanels& panels);

}  // namespace hardware::amd_display
