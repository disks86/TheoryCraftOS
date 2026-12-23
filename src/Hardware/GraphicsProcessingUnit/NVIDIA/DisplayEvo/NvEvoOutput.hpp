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

// The register side of the output resources (docs/Hardware/Nvidia/DisplayEvo.md 12.3.3, 12.4 to 12.6, 12.7.6, 12.9, 12.14.2): DAC power and
// load detection, SOR power and clock for every generation, the G94 TMDS workaround, the PIOR power and clock, the RG divider, the GM200+
// output routing and the OR choice, protocol selection, the EVO1-style DP transfer unit and watermark of the supervisor, eDP panel power,
// and HDA audio (capable SORs, ELD upload, plug and unplug).
//
// Locking: every call does read-modify-writes on shared OR registers and may wait (2 s polls); the owner serializes the calls and makes
// them from a context that can sleep (the supervisor's deferred work, a mode set).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSupervisor.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// DAC power fields (12.5): within the 8-bit normal or alternate field, a set bit turns the part OFF.
namespace dac_power {
inline constexpr uint8_t kHsyncOff = 0x01, kVsyncOff = 0x04, kDataOff = 0x10, kPowerDown = 0x40;
inline constexpr uint8_t kAllOff = 0x55, kOn = 0x00, kLoadDetect = 0x15;   // 0x15: powered, data and syncs disabled
}
inline constexpr uint32_t kNvEvoDacLoadDefault = 340;
inline constexpr uint32_t kNvEvoDacLoadWaitUs = 9500;
inline constexpr uint64_t kNvEvoOrTimeoutUs = 2'000'000;

// What the protocol choice of 12.4.2 needs to know about the output and the mode.
struct NvEvoProtocolRequest {
  NvEvoDcbOutput output;
  uint32_t pixel_clock_khz = 0;
  bool hdmi_sink = false;          // the sink is HDMI (no dual-link TMDS then)
  NvEvoPanelInfo panel;            // LVDS
  bool panel_strap_dual = false;   // LVDS: the panel strap asks for dual link
  uint32_t dp_bpc = 0;             // DP: 6, 8 or 10
};
struct NvEvoProtocolChoice {
  NvEvoOrType type = NvEvoOrType::Sor;
  uint8_t protocol = 0;         // the OR protocol code of 12.3.6 (DAC: 0 RGB_CRT; PIOR: 0 EXT_TMDS_ENC)
  uint8_t link = 0;             // the SOR sublinks it uses
  uint8_t depth = 0;            // EVO depth code (DP and LVDS: 2 18 bpp, 5 24 bpp, 6 30 bpp; 0 default)
  bool double_clock = false;    // PIOR: the head runs at twice the pixel clock (12.4.2, 12.14.4)
};
// The OR type, protocol, sublinks and depth for an output (12.4.2). BadArgument for an output type that has no OR protocol (TV, SDI on
// chip), for a DP bpc other than 6, 8 or 10, and for a PIOR output that is not TMDS or DP.
[[nodiscard]] NvEvoStatus nv_evo_choose_protocol(const NvEvoProtocolRequest& request, NvEvoProtocolChoice& out);

// The GM200+ OR choice policy (12.4.3) over SOR masks: LVDS and eDP take the SOR of the output's own index (identity); otherwise the SOR
// already armed for the output, then a free SOR whose HDA capability matches `audio`, then any free SOR. NoSpace when none is free.
struct NvEvoSorChoiceRequest {
  bool identity = false;        // LVDS or eDP
  uint32_t identity_sor = 0;    // the output's own index (ffs(or_mask) - 1)
  int32_t armed_sor = -1;       // the SOR armed for this output, -1 none
  uint32_t free_mask = 0;       // SORs not used by another output
  uint32_t hda_mask = 0;        // SORs that can carry HDA audio
  bool audio = false;
};
[[nodiscard]] NvEvoStatus nv_evo_choose_sor(const NvEvoSorChoiceRequest& request, uint32_t& sor);

// The EVO1-style DP transfer unit and watermark of 12.7.6, computed in supervisor stage 2.2.
struct NvEvoDpTuInput {
  uint32_t lanes = 0;        // nr
  uint32_t bw = 0;           // DPCD link-rate code (link_kBps = bw * 27000 per lane)
  bool enhanced_framing = false;
  uint32_t pixel_khz = 0;
  uint32_t depth_bits = 0;   // bits per pixel
  uint32_t h_total = 0, h_blank_start = 0, h_blank_end = 0;
  uint32_t v_blank_start = 0, v_blank_end = 0;
  bool tu_registers = true;  // G94 to GF116: run the TU search; GF119+: bestTU = 64
};
struct NvEvoDpTu {
  bool skipped = false;      // lanes, bw or the pixel clock was 0: nothing to program (12.7.6 "Skip if nr or bw is 0")
  uint32_t h_symbols = 0;    // audio symbols (64-bit unsigned arithmetic, register fields take the low bits)
  uint32_t v_symbols = 0;
  uint32_t tu = 64;
  uint32_t vtu_i = 0, vtu_f = 0, vtu_a = 0;
  uint32_t watermark = 0;
};
// Ok with `skipped` when lanes, bw or the pixel clock is 0. BadArgument when the mode needs the whole link or more (link_ratio >= symbol)
// or no TU fits: nothing is to be programmed then.
[[nodiscard]] NvEvoStatus nv_evo_dp_tu(const NvEvoDpTuInput& in, NvEvoDpTu& out);

// eDP panel power through the PANEL_POWER GPIO (12.6.4): on() when the AUX channel is powered up, off() when it is powered down.
class NvEvoPanelPower {
 public:
  NvEvoPanelPower(NvEvoGpio& gpio, const INvEvoBios& bios, driver::ITimeSource& time) : gpio_(gpio), bios_(bios), time_(time) {}
  // Reads the function; if it is off, turns it on and remembers that; then waits 300 ms either way. NotFound when the table has no
  // PANEL_POWER entry (no wait then: nothing to sequence).
  [[nodiscard]] NvEvoStatus on();
  // Turns the function off again only if on() turned it on.
  [[nodiscard]] NvEvoStatus off();
  bool driver_turned_on() const { return turned_on_; }

 private:
  NvEvoGpio& gpio_;
  const INvEvoBios& bios_;
  driver::ITimeSource& time_;
  bool turned_on_ = false;
};

class NvEvoOutputs {
 public:
  // `gsp_rm`: TU102+ under GSP-RM (3.3): the OR registers are GSP-RM's and every register call answers GspOwned.
  NvEvoOutputs(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip, bool gsp_rm = false);

  // DAC (12.5). power(): `alternate` picks the alternate (power-saving) state's field (shift 16), `field` the dac_power bits.
  // Unsupported on NVDisplay (no DACs); BadArgument past the family's DACs; Timeout when bit 31 stays set 2 s.
  [[nodiscard]] NvEvoStatus dac_power(uint32_t dac, bool alternate, uint8_t field);
  // The load-detection sequence; `rgb` = bits 29:27 of the result (all three set: a monitor). Timeout when bit 31 (valid) is clear.
  // `load_value` 0 takes the default 340.
  [[nodiscard]] NvEvoStatus dac_load(uint32_t dac, uint32_t load_value, uint8_t& rgb);

  // SOR power (12.6.1): the normal state (or the alternate one) on or off, then the power sequencer.
  [[nodiscard]] NvEvoStatus sor_power(uint32_t sor, bool on, bool alternate = false);
  // SOR clock for a TMDS or LVDS protocol (12.6.2): `dual` = both sublinks, `high_speed` = TMDS above 340 MHz (GF119+).
  [[nodiscard]] NvEvoStatus sor_clock(uint32_t sor, uint8_t protocol, uint8_t link_mask, uint32_t pixel_khz);
  // The G94 TMDS workaround (12.6.3), stage 2 and stage 3; does nothing (Ok) when the chip does not need it or the condition is false.
  [[nodiscard]] NvEvoStatus g94_war_stage2(uint32_t sor, uint8_t protocol);
  [[nodiscard]] NvEvoStatus g94_war_stage3(uint32_t sor, uint8_t protocol);

  // PIOR power (12.14.2) and clock (EVO1 only).
  [[nodiscard]] NvEvoStatus pior_power(uint32_t pior, bool on, bool alternate = false);
  [[nodiscard]] NvEvoStatus pior_clock(uint32_t pior);
  // DAC clock of stage 2.2 (mask 0x07070707 to 0).
  [[nodiscard]] NvEvoStatus dac_clock(uint32_t dac);
  // The head's RG clock divider (12.3.3 step 3, bits 3:0).
  [[nodiscard]] NvEvoStatus rg_divider(uint32_t head, uint32_t divider);

  // GM200+ output routing (12.4.3). route(): pad = ffs(DCB or_mask) - 1, `output_link` the DCB entry's sublink mask (pad link 2n for
  // bit 0, 2n + 1 for bit 1; 0 is taken as 1), `sor` the SOR or -1 to unroute; `sor_link` the SOR's sublink feeding the first pad link
  // used (0 primary, 1 secondary); the second pad link of a dual-link output takes sor_link + 1.
  [[nodiscard]] NvEvoStatus route(uint32_t pad, uint8_t output_link, int32_t sor, uint32_t sor_link);
  // Readback: `routed` false when a used pad link has FRONTEND 0; otherwise the SOR and the sublink mask (1 << FRONTEND_SOR per link).
  [[nodiscard]] NvEvoStatus route_get(uint32_t pad, uint8_t output_link, bool& routed, uint32_t& sor, uint8_t& link_mask);

  // DP: program the TU, watermark and audio symbols of 12.7.6 for SOR `sor` (sublink B adds 0x80) driving `head`.
  [[nodiscard]] NvEvoStatus dp_tu_program(uint32_t sor, uint8_t link_mask, uint32_t head, const NvEvoDpTu& tu, bool tu_registers);

  // HDA (12.9). hda_sors(): the audio-capable SOR mask over `sor_count` SORs (none before GT215 or on G94 to GT200 / MCP77).
  [[nodiscard]] NvEvoStatus hda_sors(uint32_t sor_count, uint32_t& mask);
  // Plug with an ELD (at most 0x60 bytes; empty = presence without ELD), or unplug.
  [[nodiscard]] NvEvoStatus hda_plug(uint32_t sor, uint32_t head, ConstByteView eld);
  [[nodiscard]] NvEvoStatus hda_unplug(uint32_t sor, uint32_t head);

  const NvEvoChip& chip() const { return chip_; }

 private:
  [[nodiscard]] NvEvoStatus usable() const;
  [[nodiscard]] NvEvoStatus wait_clear(uint32_t reg, uint32_t mask);
  // Wait for the apply bit, mask (field << shift | apply | extra_mask) to (apply | value << shift), wait again (12.5, 12.6.1, 12.14.2).
  [[nodiscard]] NvEvoStatus or_power(uint32_t reg, uint32_t field_bits, uint32_t value_bits, bool alternate, uint32_t extra_mask);
  bool g94_war_needed(uint32_t sor, uint8_t protocol);
  uint32_t sor_limit() const;

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvEvoChip chip_;
  bool gsp_rm_;
};

// SOR i's block (0x61c000 + i*0x800) and the DP sublink offset (12.7.1).
constexpr uint32_t nv_evo_sor_base(uint32_t sor) { return 0x61c000u + sor * 0x800u; }
constexpr uint32_t nv_evo_dp_loff(uint8_t link_mask) { return (link_mask & 1u) ? 0u : 0x80u; }
// Whether a SOR protocol code is TMDS, DP or LVDS.
constexpr bool nv_evo_protocol_tmds(uint8_t p) { return p == sor_protocol::kTmdsA || p == sor_protocol::kTmdsB || p == sor_protocol::kTmdsDual; }
constexpr bool nv_evo_protocol_dp(uint8_t p) { return p == sor_protocol::kDpA || p == sor_protocol::kDpB; }

}  // namespace hardware::nv_evo
