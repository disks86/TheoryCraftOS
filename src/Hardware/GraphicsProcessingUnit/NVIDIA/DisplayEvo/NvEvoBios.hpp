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

// What the display unit needs from the video BIOS (docs/Hardware/Nvidia/DisplayEvo.md 12.3, 12.5, 12.10, 12.13, and VideoBios.md "GPIO
// table", "I2C (CCB) table", "DCB", "Display (IED) output table", "PLL limits table" / "Programming the PLLs", "DAC load detection"). VideoBios is a unit of the same wave, so this interface is written against its document, not its code: the family
// unit that owns the GPU parses the tables with the VideoBios unit and hands this unit an implementation of INvEvoBios. Entries come
// already decoded to the fields the display code uses, whatever the table version was; the version-specific meaning of the reset fields
// (unk0, unk1) is chosen by the GPIO implementation of the chip (12.13.1).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

// One GPIO table entry (VideoBios.md "GPIO table", versions below 0x40, 0x40 and 0x41).
struct NvEvoGpioEntry {
  static constexpr uint8_t kUnused = 0xff;

  uint8_t line = 0;                // the GPIO line (bits 4:0, or 5:0 in version 0x41)
  uint8_t function = kUnused;      // the function tag (12.13.1: PANEL_POWER 0x01, HPD 0x07 ..., 0xff unused)
  uint8_t log[2] = {0, 0};         // how to drive logical state 0 and 1: bit 0 = output value, bit 1 = D (1 = input / tristate)
  bool default_on = false;         // the state to put the line in at reset (version 0x40 bit 24, 0x41 bit 7)
  uint8_t unk0 = 0;                // version 0x40: bit 25 (NVIO special function); 0x41: bits 23:16 (output hardware select)
  uint8_t unk1 = 0;                // version 0x40: bit 26 (SOR special function); 0x41: bits 28:24 (input hardware select, 0 = none)
};

// The access method of an I2C (CCB) entry (VideoBios.md "I2C (CCB) table": types 0, 4, 5, 6 and the version 0x41 PMGR form).
enum class NvEvoCcbType : uint8_t {
  Unused,
  Nv04BitBang,   // drive and sense are VGA CRTC register indexes (12.10.2)
  Nv4eBitBang,   // drive is the register offset from 0x600800
  NvioBitBang,   // i2c_port is the NVIO bit-bang port; aux_port the AUX channel sharing the pad when `shared`
  NvioAux,       // aux_port is the AUX channel; `shared` when an I2C bus uses the same pad
  Pmgr,          // version 0x41: i2c_port and aux_port, 0x1f = none; the AUX port shares the pad with the I2C port
};

struct NvEvoCcbEntry {
  static constexpr uint8_t kNone = 0x1f;

  NvEvoCcbType type = NvEvoCcbType::Unused;
  uint8_t drive = 0;              // Nv04BitBang: drive (write) CRTC index; Nv4eBitBang: register offset from 0x600800
  uint8_t sense = 0;              // Nv04BitBang: sense (read) CRTC index
  uint8_t i2c_port = kNone;       // NvioBitBang, Pmgr
  uint8_t aux_port = kNone;       // NvioAux, Pmgr, and NvioBitBang when shared
  bool shared = false;            // a hybrid pad: switch it to the right mode before use (12.11.3)
};

// DCB output entry types (VideoBios.md "Output entries, DCB 2.0 and later", word 0 bits 3:0).
namespace dcb_type {
inline constexpr uint8_t kCrt = 0, kTv = 1, kTmds = 2, kLvds = 3, kSdi = 5, kDp = 6, kUnused = 0xf;
}

// One DCB output entry, decoded to the fields the display uses (VideoBios.md "DCB: display configuration block").
struct NvEvoDcbOutput {
  uint8_t type = dcb_type::kUnused;
  uint8_t i2c_index = 0xf;      // CCB index of the EDID bus, 0xf = none
  uint8_t heads = 0;            // heads that may drive the output
  uint8_t connector = 0;        // connector table index
  uint8_t location = 0;         // 0 on chip, 1 on the board (external encoder through a PIOR)
  uint8_t or_mask = 0;          // word 0 bits 27:24: the OR (DCB 4.1: pad macro) mask
  uint8_t link = 0;             // SOR sublink mask: 1 = A, 2 = B, 3 = both (dual link); 0 when the entry has none
  uint8_t ext_encoder = 0;      // word 1 bits 15:8 when location != 0 (0x0d / 0x0e: ANX9805)
  bool hdmi_allowed = false;    // DFP word 1 bit 17
  bool edp = false;             // DP: the connector table entry is eDP (connector type 0x47): an internal panel (12.4.3, 12.6.4)
  uint8_t dp_max_bw = 0;        // DP: link-rate code 0x06, 0x0a, 0x14 or 0x1e
  uint8_t dp_max_lanes = 0;     // DP: 1, 2 or 4
  uint32_t crt_max_khz = 0;     // CRT: maximum pixel clock (0 = no limit given)

  // The IED/DP table type key (VideoBios.md: extdev << 8 | location << 4 | type, extdev only off chip).
  constexpr uint16_t hasht() const {
    return static_cast<uint16_t>((location != 0 ? uint32_t{ext_encoder} << 8 : 0u) | uint32_t{location & 3u} << 4 | (type & 0xfu));
  }
};

// The IED ("output table", BIT 'U') scripts of one output (VideoBios.md "Display (IED) output table" and DisplayEvo.md 12.3.4).
enum class NvEvoIedScript : uint8_t {
  Init,      // script 0: once after POST
  OffInt1,   // script 1: supervisor stage 1, the output going off
  OffInt2,   // script 2: supervisor stage 2.0
  OnInt2,    // the configuration's clock-compare list 0: supervisor stage 2.2
  OnInt3,    // the configuration's clock-compare list 1: supervisor stage 3
};

// IED configuration flags (12.3.4): dual-link SOR and 24-bit LVDS.
namespace ied_flag {
inline constexpr uint8_t kDualLink = 0x01, kLvds24 = 0x02;
}

struct NvEvoIedRequest {
  NvEvoIedScript script = NvEvoIedScript::Init;
  uint32_t dcb_index = 0;   // the output the script is for (its DCB entry gives the script context)
  uint16_t hasht = 0;       // NvEvoDcbOutput::hasht()
  uint16_t hashm = 0;       // 0x100 << head | ffs(link) << 6 | or_mask (12.3.4, VideoBios.md)
  uint8_t protocol = 0;     // the OR protocol code (bits 11:8 of the OR state), matched with the configuration's protocol
  uint8_t flags = 0;        // ied_flag bits, matched exactly
  uint32_t clock_khz = 0;   // compared with the clock-compare list (OnInt2, OnInt3)
  uint8_t or_index = 0;     // script context
  uint8_t link = 0;
  uint8_t head = 0;
};

// The LVDS panel facts the supervisor and protocol selection need (12.3.3 step 1, 12.4.2; VideoBios.md flat-panel tables).
struct NvEvoPanelInfo {
  bool dual_link = false;               // the panel strap or VBIOS panel data asks for dual link
  bool bpc8 = false;                    // the panel takes 8 bits per colour (24-bit LVDS); else 6 (18-bit)
  uint32_t dual_link_clock_khz = 0;     // the VBIOS "dual-link transition clock" (0 = not given)
};

// The DP scripts of an output's DisplayPort table entry (VideoBios.md "DisplayPort table, BIT 'd'"; DisplayEvo.md 12.7.4).
enum class NvEvoDpScript : uint8_t {
  BeforeTraining,    // script 0 (before GA100; from GA100 it is a rate list, NvEvoDpList::Script0Rates)
  AfterTraining,     // script 1
  EnableSpread,      // script 2
  DisableSpread,     // script 3
  DisableTraining,   // script 4: the link is turned off
};

// What finds an output's DP table entry and gives its scripts their context: the output (`hasht`, `hashm` as for the IED table) and the
// SOR and link mask (no head: VideoBios.md "each run with the output, or = SOR index, link = link mask, no head").
struct NvEvoDpOutputKey {
  uint32_t dcb_index = 0;
  uint16_t hasht = 0;
  uint16_t hashm = 0;
  uint8_t or_index = 0;
  uint8_t link = 0;
};

struct NvEvoDpInfo {
  uint8_t version = 0;   // the DP table version (0x20 to 0x42): below 0x30 the link-compare list holds rates in 10 kHz units
  uint8_t flags = 0;     // the output entry's flags (bit 0 SPPLL0, bit 1 SPPLL1, bit 4 default 18 bpp)
  bool mst = false;      // version 0x40+: table header +8 bit 2, the board supports MST
};

// The two rate lists 12.7.4 step 3 walks: the link-compare list and, from GA100, script 0 read as a list.
enum class NvEvoDpList : uint8_t { LinkCompare, Script0Rates };
struct NvEvoDpListEntry {
  uint32_t value = 0;     // LinkCompare below version 0x30: rate in 10 kHz units; otherwise a DPCD bw code
  uint16_t script = 0;    // script offset, 0 = none
};

// A drive level entry (VideoBios.md "Drive levels"): the SOR values for one (post-cursor2, voltage swing, pre-emphasis) request.
struct NvEvoDpDriveLevel {
  uint8_t drive_current = 0;
  uint8_t pre_emphasis = 0;
  uint8_t post_cursor = 0;   // 0 for versions without a post-cursor byte
  uint8_t tx_pu = 0;
};

// The limits of one PLL (VideoBios.md "PLL limits table", after its fix-ups): frequencies in kHz, the VCO2 fields 0 for a one-stage PLL.
struct NvEvoPllLimits {
  uint32_t vco1_min_khz = 0, vco1_max_khz = 0;
  uint32_t vco2_min_khz = 0, vco2_max_khz = 0;
  uint32_t vco1_input_min_khz = 0, vco1_input_max_khz = 0;
  uint32_t vco2_input_min_khz = 0, vco2_input_max_khz = 0;
  uint8_t n1_min = 0, n1_max = 0, m1_min = 0, m1_max = 0;
  uint8_t n2_min = 0, n2_max = 0, m2_min = 0, m2_max = 0;
  uint8_t log2p_min = 0, log2p_max = 0;   // log2p_max is the usable maximum
  uint32_t refclk_khz = 0;                // 0: the crystal
};

class INvEvoBios {
 public:
  // GPIO table: the number of entries and entry `index` (false past the end). Entries with function 0xff are unused.
  virtual uint32_t gpio_count() const = 0;
  [[nodiscard]] virtual bool gpio_entry(uint32_t index, NvEvoGpioEntry& out) const = 0;

  // I2C (CCB) table: entry `index` (false when the table has no such entry; the BMP fall-back of 12.10.2 for index 0 and 1 is the
  // implementation's to provide as an Nv04BitBang entry), and the primary and secondary bus index (VideoBios.md: CCB 3.0 header byte 4,
  // or 2 for both without that header).
  [[nodiscard]] virtual bool ccb_entry(uint32_t index, NvEvoCcbEntry& out) const = 0;
  virtual uint8_t ccb_primary() const = 0;
  virtual uint8_t ccb_secondary() const = 0;

  // DCB output entries, in table order (skipped and terminating entries already removed). False past the end.
  virtual uint32_t dcb_output_count() const = 0;
  [[nodiscard]] virtual bool dcb_output(uint32_t index, NvEvoDcbOutput& out) const = 0;

  // Finds the IED entry and configuration of `request` (VideoBios.md "Matching") and runs the script it selects with the request's
  // output, OR, link and head as context. Ok when the script ran, or when the entry selects no script (a null pointer means "run
  // nothing"); NotFound when no entry or configuration matches; another status when the script failed. May sleep (scripts delay).
  [[nodiscard]] virtual NvEvoStatus run_ied_script(const NvEvoIedRequest& request) = 0;

  // Programs head `head`'s VPLL to `khz` (DisplayEvo.md 12.3.2 stage 2.1): the limits of the head's PLL limits entry, the coefficients
  // of the chip's PLL algorithm and the register writes of VideoBios.md "Programming the PLLs (devinit pll_set)". BadArgument when no
  // coefficients reach the clock. May sleep.
  [[nodiscard]] virtual NvEvoStatus set_vpll(uint32_t head, uint32_t khz) = 0;
  // The limits of head `head`'s VPLL (VPLL0 / VPLL1 of the PLL limits table, or the fall-back limits VideoBios.md gives when the table
  // has none). False when the image gives no limits at all. Used by the NV11 unused-head check (DisplayEvo.md 7.1 step 3).
  [[nodiscard]] virtual bool vpll_limits(uint32_t head, NvEvoPllLimits& out) const = 0;

  // The LVDS panel data; false when the board has no LVDS panel data.
  [[nodiscard]] virtual bool lvds_panel(NvEvoPanelInfo& out) const = 0;

  // The DAC load-detection test value (VideoBios.md "DAC load detection"); 0 when the VBIOS gives none (DisplayEvo.md 12.5: 340).
  virtual uint32_t dac_load_value() const = 0;
  // The TV-DAC test value of the same table (BIT 'i' +13, the second u32); 0 when the VBIOS gives none (DisplayEvo.md 12.1.8: 0xa0).
  virtual uint32_t tv_dac_load_value() const = 0;

  // The output's DP table entry (matched by hasht / hashm). NotFound when the table or the entry is missing.
  [[nodiscard]] virtual NvEvoStatus dp_info(const NvEvoDpOutputKey& key, NvEvoDpInfo& out) const = 0;
  // Runs one of the entry's scripts with the key as context. Ok when it ran or the entry has no such script (a zero pointer); NotFound
  // without an entry; another status when the script failed. May sleep.
  [[nodiscard]] virtual NvEvoStatus run_dp_script(const NvEvoDpOutputKey& key, NvEvoDpScript script) = 0;
  // Entry `index` of a rate list, in table order (highest rate first); false past the end of the list or when there is no list. The
  // implementation bounds the walk by the image size.
  [[nodiscard]] virtual bool dp_list_entry(const NvEvoDpOutputKey& key, NvEvoDpList list, uint32_t index, NvEvoDpListEntry& out) const = 0;
  // Runs the init script at `script` (an offset taken from a rate list) with the key as context; 0 runs nothing. May sleep.
  [[nodiscard]] virtual NvEvoStatus run_script_at(const NvEvoDpOutputKey& key, uint16_t script) = 0;
  // The drive level for the clamped request (each 0 to 3, without the "maximum reached" flags), looked up as VideoBios.md "Drive
  // levels" describes for the table version. False when the entry or the level is missing.
  [[nodiscard]] virtual bool dp_drive_level(const NvEvoDpOutputKey& key, uint8_t post_cursor2, uint8_t swing, uint8_t pre_emphasis,
                                            NvEvoDpDriveLevel& out) const = 0;

 protected:
  INvEvoBios() = default;
  ~INvEvoBios() = default;
};

}  // namespace hardware::nv_evo
