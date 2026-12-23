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

// The DisplayPort ports of G4x, the PCH platforms (CPU eDP port A on Ironlake to Ivy Bridge, PCH ports B to D), Valleyview and
// Cherryview (docs/Hardware/Intel/DisplayLegacy.md section 12.6), and their side of link training (12.7): the port register layout of
// each platform, the drive and pattern encodings (G4x layout, the Sandy Bridge and Ivy Bridge port A codes, the Valleyview/Cherryview
// PHY signal levels of 12.21), the value prepared before enabling, Cougar Point's TRANS_DP_CTL, the CPU eDP PLL, the enable sequence
// with link training through the shared DpLinkTrainer (AMD/DpLinkTrain.hpp), the disable sequence with the Ibex Peak transcoder-A
// workaround, the Valleyview/Cherryview panel power sequencer kick (12.16), and the fallback choice of a lower link after a failed
// training.
//
// Ports by number: 0 A, 1 B, 2 C, 3 D. One IntelDisplayLegacyDpPort per port, used by one thread at a time (the mode-set lock).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DpLinkTrain.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPllProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPps.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

inline constexpr uint8_t kPortA = 0;

// Which of the port register layouts of section 12.6 a port has.
enum class DpPortLayout : uint8_t {
  G4x,        // G4x ports B to D
  Ibx,        // Ibex Peak ports B to D (G4x fields, pipe select bit 30)
  Cpt,        // Cougar Point ports B to D: pattern in 10:8, no pipe select, framing and sync in TRANS_DP_CTL
  IlkPortA,   // Ironlake CPU eDP: G4x fields plus the eDP PLL
  SnbPortA,   // Sandy Bridge CPU eDP: combined drive code 27:22, pattern 29:28, pipe select bit 30
  IvbPortA,   // Ivy Bridge CPU eDP: combined drive code 27:22, pattern 10:8, pipe select 30:29
  Vlv,        // Valleyview ports B, C (drive in the DPIO PHY)
  Chv,        // Cherryview ports B to D (drive in the DPIO PHY, pipe select 17:16)
};
[[nodiscard]] Optional<DpPortLayout> dp_port_layout(const Chip& chip, uint8_t port);
[[nodiscard]] Optional<reg::Reg> dp_port_register(const Chip& chip, uint8_t port);

// The highest levels the source asks of itself (section 12.6): 3 and 3 on the PCH ports B to D, Valleyview and Cherryview; 2 and 2 on
// G4x and CPU port A.
struct DpDriveLimits {
  uint8_t max_swing = 2;
  uint8_t max_pre_emphasis = 2;
};
[[nodiscard]] DpDriveLimits dp_drive_limits(DpPortLayout layout);

struct DpDrive {
  uint8_t swing = 0;
  uint8_t pre_emphasis = 0;
};
// The drive a DP_TRAINING_LANEx_SET value asks for, limited to the source: pre-emphasis to its maximum, then the swing to its maximum
// and to 3 - pre-emphasis.
[[nodiscard]] DpDrive clamp_dp_drive(DpPortLayout layout, uint8_t lane_set);
// The port register bits of a drive (0 on Valleyview/Cherryview, whose levels are in the PHY) and the field they occupy.
[[nodiscard]] uint32_t dp_drive_bits(DpPortLayout layout, const DpDrive& drive);
[[nodiscard]] uint32_t dp_drive_mask(DpPortLayout layout);
// Section 12.6 tables: the Sandy Bridge and Ivy Bridge port A codes (field 27:22 value, before the shift).
[[nodiscard]] uint32_t snb_port_a_code(const DpDrive& drive);
[[nodiscard]] uint32_t ivb_port_a_code(const DpDrive& drive);

enum class DpTrainPattern : uint8_t { Pattern1, Pattern2, Idle, Normal };
[[nodiscard]] uint32_t dp_pattern_bits(DpPortLayout layout, DpTrainPattern pattern);
[[nodiscard]] uint32_t dp_pattern_mask(DpPortLayout layout);

struct DpPortSettings {
  uint8_t pipe = 0;
  uint32_t lanes = 4;              // 1, 2 or 4
  bool enhanced_framing = false;   // the sink has DP_ENHANCED_FRAME_CAP
  bool hsync_high = false;
  bool vsync_high = false;
  bool limited_range = false;      // CEA 16-235 (G4x, Valleyview, Cherryview port bit)
  bool audio = false;
};
// The port value prepared before enabling (section 12.6): `current` gives DP_DETECTED and, on port A, the eDP PLL bits, which are kept;
// voltage and pre-emphasis 0, the port width, then the layout's fields, with the normal pattern and DP_PORT_EN clear. Cougar Point ports
// B to D take framing and sync from TRANS_DP_CTL and the pipe from the transcoder, and only G4x, Valleyview and Cherryview have the
// limited-range bit (the PCH platforms set the range in TRANSCONF): those settings are not in the value. Empty for a pipe the layout
// cannot select or a lane count other than 1, 2, 4.
[[nodiscard]] Optional<uint32_t> dp_port_value(DpPortLayout layout, uint32_t current, const DpPortSettings& settings);

// Cougar Point TRANS_DP_CTL(pipe) for a DP port B to D (port select B 0, C 1, D 2), bpc 6/8/10/12, enhanced framing and sync polarity,
// with TRANS_DP_OUTPUT_ENABLE. Empty for another port or bpc.
[[nodiscard]] Optional<uint32_t> cpt_trans_dp_ctl(uint8_t port, uint32_t bpc, bool enhanced_framing, bool hsync_high, bool vsync_high);
// Writes it (section 12.3 enable step 6); WrongPlatform without a Cougar Point PCH.
[[nodiscard]] DisplayStatus cpt_trans_dp_enable(const DisplayIo& io, uint8_t pipe, uint32_t value);
// TRANS_DP_CTL = port none (section 12.3 disable).
[[nodiscard]] DisplayStatus cpt_trans_dp_disable(const DisplayIo& io, uint8_t pipe);

// --- The CPU eDP PLL (port A, Ironlake to Ivy Bridge)

// EDP_PLL_FREQ for 162000 or 270000 kHz, 500 us, Ironlake: a vblank on the other pipe if it runs, EDP_PLL_ENABLE, 200 us. The port and
// the pipe must be off (WrongState).
inline constexpr uint64_t kEdpPllFrequencyDelayUs = 500, kEdpPllEnableDelayUs = 200;
[[nodiscard]] DisplayStatus edp_pll_enable(const DisplayIo& io, uint8_t pipe, uint32_t link_khz);
[[nodiscard]] DisplayStatus edp_pll_disable(const DisplayIo& io);
[[nodiscard]] bool edp_pll_enabled(const DisplayIo& io);

// Waits for the next vblank of `pipe` by watching its frame counter (G4x and later), 100 us apart for up to 100 ms; nothing when the
// pipe does not run. Timeout when the counter does not move.
inline constexpr uint64_t kVblankWaitTimeoutUs = 100000;
[[nodiscard]] DisplayStatus wait_vblank_if_active(const DisplayIo& io, uint8_t pipe);

// --- Valleyview/Cherryview panel power sequencers (section 12.16)

// Which PPS instance (pipe A or B) each port holds. A port keeps the instance it got until release().
class VlvPpsAllocator {
 public:
  // The instance `port` holds, else the first instance no other port holds; empty when both are taken or for a port without one.
  [[nodiscard]] Optional<uint8_t> acquire(uint8_t port);
  void release(uint8_t port);
  [[nodiscard]] Optional<uint8_t> instance_of(uint8_t port) const;

 private:
  int8_t owner_[2] = {-1, -1};
};

// The kick that makes PPS instance `pps_pipe` latch `port` (its port select already programmed): the pipe's DPLL is enabled
// temporarily with the fixed 162000 kHz DisplayPort dividers if it is off (Cherryview pipe B also forces the common lane 2 override
// on, through `control`), the port register is written with DP_DETECTED kept, one lane, pattern 1 and the pipe select, again with
// DP_PORT_EN, and again without, then the temporary PLL is turned off. The port must be off (WrongState). Cherryview needs `control`
// and `shadow` (InvalidArgument without).
[[nodiscard]] DisplayStatus vlv_pps_kick(const DisplayIo& io, uint8_t port, uint8_t pps_pipe, ChvPhyControl* control, ChvDpllMdShadow* shadow);

// --- Link fallback (section 12.7 step 6)

// The next link to try after a failed training of `failed`: the next lower rate of 270000 and 162000 kHz (540000 on DDI ports) with the
// same lanes, else half the lanes at the highest rate the sink and source share, as long as it still carries `pixel_clock_khz` at
// `bits_per_pixel`. Empty when nothing smaller carries the mode. `max_rate_khz` is the source's limit (270000, or 540000 on DDI).
[[nodiscard]] Optional<DpLinkConfig> dp_fallback_link(const DpLinkConfig& failed, const Dpcd::Capabilities& caps, uint32_t max_rate_khz,
                                                      uint32_t pixel_clock_khz, uint32_t bits_per_pixel);

// An eDP panel's power sequencer and backlight for the port sequences (both optional; a DisplayPort sink has neither).
struct DpPanel {
  IntelDisplayLegacyPps* pps = nullptr;
  IntelDisplayLegacyBacklight* backlight = nullptr;
  uint32_t level = 0;                 // the backlight level enable() ends with
};

class IntelDisplayLegacyDpPort final : public IDpSource {
 public:
  IntelDisplayLegacyDpPort(const DisplayIo& io, uint8_t port);
  IntelDisplayLegacyDpPort(const IntelDisplayLegacyDpPort&) = delete;
  IntelDisplayLegacyDpPort& operator=(const IntelDisplayLegacyDpPort&) = delete;

  [[nodiscard]] bool exists() const { return exists_; }
  [[nodiscard]] DpPortLayout layout() const { return layout_; }
  [[nodiscard]] DpDriveLimits limits() const { return dp_drive_limits(layout_); }
  [[nodiscard]] uint32_t value() const { return value_; }
  // Whether the strap says a display is attached (DP_DETECTED).
  [[nodiscard]] bool detected() const;
  [[nodiscard]] bool enabled() const;

  // Encoder pre-enable: keeps the prepared value (nothing written). InvalidArgument when dp_port_value() refuses the settings.
  [[nodiscard]] DisplayStatus prepare(const DpPortSettings& settings);

  // Section 12.6 "Enable", after the transcoder runs: the port on with pattern 1 (two writes), the eDP panel on, the Valleyview/Cherryview
  // lanes ready, link training at `link` (its lanes must be the prepared width; at most 2.7 Gbit/s; on port A the eDP PLL must run at
  // that rate), the normal pattern, the backlight on. `outcome` (if given) receives the trainer's result. A failed training turns the
  // port and the panel off again and returns LinkFailed (try dp_fallback_link() with a new mode set); a lane wait that times out turns
  // them off and returns Timeout.
  [[nodiscard]] DisplayStatus enable(IDpcdAux& aux, const Dpcd::Capabilities& caps, const DpLinkConfig& link, const DpPanel& panel,
                                     DpLinkTrainer::Outcome* outcome = nullptr);
  // Encoder disable: backlight off, VDD on, DPCD SET_POWER D3 (when `aux` is given; `sink_powered_down` says whether the sink took it),
  // panel off.
  [[nodiscard]] DisplayStatus disable(IDpcdAux* aux, const DpPanel& panel, bool* sink_powered_down = nullptr);
  // Post-disable: DP_PORT_EN cleared, the Ibex Peak pipe B workaround, the panel power-down delay (eDP), port A's eDP PLL off,
  // Cherryview's data lane reset asserted, Valleyview's PHY lanes back in reset (PCS_DW0, PCS_DW1).
  [[nodiscard]] DisplayStatus post_disable(const DpPanel& panel);

  // IDpSource, called by DpLinkTrainer::train.
  bool start_training() override;
  bool set_pattern(uint8_t pattern) override;
  bool complete_training() override;
  bool set_drive(uint8_t lane_set) override;
  void delay_us(uint32_t microseconds) override { io_.delay_us(microseconds); }

  // The drive the port was last set to (after the source limits).
  [[nodiscard]] DpDrive drive() const { return drive_; }

 private:
  void write_value();
  [[nodiscard]] DisplayStatus wait_lanes();
  void turn_off(const DpPanel& panel);

  DisplayIo io_;
  uint8_t port_;
  bool exists_ = false;
  DpPortLayout layout_ = DpPortLayout::G4x;
  reg::Reg reg_{};
  uint32_t value_ = 0;
  DpPortSettings settings_;
  bool prepared_ = false;
  DpDrive drive_;
};

}  // namespace hardware::intel_display_legacy
