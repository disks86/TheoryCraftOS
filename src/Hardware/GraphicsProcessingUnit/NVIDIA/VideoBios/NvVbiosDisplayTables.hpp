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

// The display tables of the NVIDIA video BIOS (docs/Hardware/Nvidia/VideoBios.md section 12): the IED output table of BIT 'U' with its
// output configurations and clock-compare lists, the DisplayPort table of BIT 'd' with its link-compare lists, script order around link
// training and drive levels, and the DAC load-detection values of BIT 'i' and 'A'.
//
// The parsers return script pointers; running a script is the init-script interpreter's work (the display supervisor of DisplayEvo calls
// both). Nothing here writes to the GPU except reading the OR protocol of a SOR.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware {
namespace nv_vbios {

// How an output entry's type/mask key is compared with a DCB output.
enum class NvVbiosKeyMatch : uint8_t {
  ModeSet,   // (mask & hashm) == hashm, with hashm one bit per field (dcb_hashm_for_head): nouveau's test, the specification's at a mode set
  Post,      // the specification's rule at POST: the head, OR and link fields each share a bit with the DCB entry's
};
// `type`/`mask` from the table (version 0x20 masks already have 0x00c0 ORed in). For Post, `hashm` is the DCB entry's whole mask
// (NvVbiosDcbOutput::hashm); a field the DCB entry leaves 0 (the link below DCB 4.0) does not constrain the match.
bool display_key_matches(uint16_t type, uint16_t mask, uint16_t hasht, uint16_t hashm, NvVbiosKeyMatch rule);

// --- IED output table (BIT 'U') ----------------------------------------------------------------------------------------------------------

struct NvVbiosIedTable {
  uint32_t address = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, entry_count = 0;
  uint8_t output_header_length = 0;   // +4: length of each output entry's header (at least 0x0a)
};
[[nodiscard]] NvVbiosTableStatus parse_ied_table(const NvVbiosRom& rom, uint32_t address, NvVbiosIedTable* out);

inline constexpr uint8_t kIedFlagDriverSkip = 0x02, kIedFlagManualPower = 0x04;

struct NvVbiosIedOutput {
  uint8_t index = 0;            // position in the table
  uint32_t address = 0;         // ROM address of the output entry
  uint16_t type = 0, mask = 0;  // mask with 0x00c0 for a version 0x20 table
  uint8_t flags = 0;            // bit 1 driver skip, bit 2 manual power control
  uint8_t config_count = 0;
  uint16_t script[3] = {};      // init (once at boot), off (supervisor 1), off (supervisor 2; 0 when the header is shorter than 0x0c)
  bool driver_skip() const { return (flags & kIedFlagDriverSkip) != 0; }
  bool manual_power_control() const { return (flags & kIedFlagManualPower) != 0; }
};
// Output entry `index` (Absent for a null pointer or an index the table does not have).
[[nodiscard]] NvVbiosTableStatus read_ied_output(const NvVbiosRom& rom, const NvVbiosIedTable& table, uint8_t index,
                                                 NvVbiosIedOutput* out);
// The first output entry (in table order) whose key matches.
[[nodiscard]] NvVbiosTableStatus find_ied_output(const NvVbiosRom& rom, const NvVbiosIedTable& table, uint16_t hasht, uint16_t hashm,
                                                 NvVbiosKeyMatch rule, NvVbiosIedOutput* out);

struct NvVbiosIedConfig {
  uint8_t index = 0;
  uint8_t protocol = 0;         // the OR protocol field (0xff = any)
  uint8_t flags = 0;            // bit 0 dual link, bit 1 24-bit LVDS
  uint16_t clock_list[2] = {};  // clock-compare lists 0 (supervisor 2.2) and 1 (supervisor 3.0)
};
inline constexpr uint8_t kIedConfigDualLink = 0x01, kIedConfig24Bit = 0x02, kIedProtocolAny = 0xff;
[[nodiscard]] NvVbiosTableStatus read_ied_config(const NvVbiosRom& rom, const NvVbiosIedTable& table, const NvVbiosIedOutput& output,
                                                 uint8_t index, NvVbiosIedConfig* out);
// The first configuration with protocol == `or_protocol` (or 0xff) and flags == `wanted_flags` exactly.
[[nodiscard]] NvVbiosTableStatus find_ied_config(const NvVbiosRom& rom, const NvVbiosIedTable& table, const NvVbiosIedOutput& output,
                                                 uint8_t or_protocol, uint8_t wanted_flags, NvVbiosIedConfig* out);
// The wanted configuration flags: 0x01 for a dual-link SOR (link mask 3), 0x02 for LVDS at 24 bits per pixel.
uint8_t ied_wanted_flags(uint8_t link_mask, bool lvds_24bit);

// The OR protocol values (SOR control bits 11:8).
inline constexpr uint8_t kOrProtocolLvds = 0, kOrProtocolTmdsA = 1, kOrProtocolTmdsB = 2, kOrProtocolTmdsDual = 5, kOrProtocolDpA = 8,
                         kOrProtocolDpB = 9;
// The SOR control register of the generation: the requested ("assembly") state or the armed one. False before NV50.
[[nodiscard]] bool sor_control_register(uint16_t chipset, uint8_t sor, bool armed, uint32_t* address);
// Bits 11:8 of that register.
[[nodiscard]] bool read_or_protocol(driver::IRegisterSpace& bar0, uint16_t chipset, uint8_t sor, bool armed, uint8_t* protocol);

// A clock-compare list: 4-byte entries {u16 clock in 10 kHz, u16 script}, descending, ending with clock 0. The script of the first entry
// whose clock is strictly below the SOR clock (the specification's rule; nouveau also takes an equal one). Absent for a null list, a null
// script or no match.
[[nodiscard]] NvVbiosTableStatus ied_clock_script(const NvVbiosRom& rom, uint16_t list, uint32_t sor_khz, uint16_t* script);

// When each IED script runs (the EVO supervisor interrupts).
enum class NvVbiosIedMoment : uint8_t { AfterPost, Supervisor1, Supervisor2_0, Supervisor2_1, Supervisor2_2, Supervisor3 };
struct NvVbiosIedStep {
  enum class Kind : uint8_t { None, Script, ClockList } kind = Kind::None;
  uint8_t which = 0;   // script 0/1/2, or clock-compare list 0/1
};
// Supervisor 2.1 runs no script (the VPLL is programmed there).
NvVbiosIedStep ied_step(NvVbiosIedMoment moment);

// The arguments of script 0 after a POST (section 7 step 4): `or` = index of the lowest set bit of the OR mask, and the link mask (1 =
// A, 2 = B) as the display code passes it (not nouveau's 0/1). False for an output without an OR.
[[nodiscard]] bool ied_post_arguments(const NvVbiosDcbOutput& output, uint8_t* or_index, uint8_t* link_mask);

// --- DisplayPort table (BIT 'd') ---------------------------------------------------------------------------------------------------------

struct NvVbiosDpTable {
  uint32_t address = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, entry_count = 0;
  uint8_t output_length = 0;      // +4: the output entry's (header) length
  uint8_t level_length = 0;       // v2x/0x30: +5; v0x40+: +6
  uint8_t level_tables = 0;       // v0x40+: +5
  uint8_t levels_per_table = 0;   // v0x40+: +7
  bool has_flags = false;
  uint8_t flags = 0;              // v0x40+: +8: bit 0 force SST, bit 1 force MST, bit 2 MST, bit 3 cloning, bit 4 post-cursor-2 off (4.1)
  bool has_regular_swing = false, has_low_swing = false;
  uint16_t regular_swing = 0, low_swing = 0;   // v0x42 when the header carries them (+9, +11): DRVI 7:0, DRVZ 11:8, CMH 15:12
  bool mst_supported() const { return version >= 0x40 && has_flags && (flags & 0x04) != 0; }
};
[[nodiscard]] NvVbiosTableStatus parse_dp_table(const NvVbiosRom& rom, uint32_t address, NvVbiosDpTable* out);

inline constexpr uint8_t kDpScriptBeforeTraining = 0, kDpScriptAfterTraining = 1, kDpScriptEnableSpread = 2, kDpScriptDisableSpread = 3,
                         kDpScriptDisableTraining = 4;

struct NvVbiosDpOutput {
  uint8_t index = 0;
  uint32_t address = 0;
  uint16_t type = 0, mask = 0;
  uint8_t flags = 0;          // bit 0 SPPLL0, bit 1 SPPLL1, bit 4 default 18 bpp (v0x40+)
  uint16_t script[5] = {};    // before/after link training, enable/disable spread, disable link training (0 = none or beyond the length)
  uint16_t link_list = 0;     // link-compare list (0 = none)
  uint8_t level_count = 0;    // v2x/0x30: the output's drive-level entries
  bool has_selector = false;
  uint8_t selector = 0;       // drive-level table selector (+0x11)
  bool sppll0() const { return (flags & 0x01) != 0; }
  bool sppll1() const { return (flags & 0x02) != 0; }
};
[[nodiscard]] NvVbiosTableStatus read_dp_output(const NvVbiosRom& rom, const NvVbiosDpTable& table, uint8_t index, NvVbiosDpOutput* out);
[[nodiscard]] NvVbiosTableStatus find_dp_output(const NvVbiosRom& rom, const NvVbiosDpTable& table, uint16_t hasht, uint16_t hashm,
                                                NvVbiosKeyMatch rule, NvVbiosDpOutput* out);

// Walks a link-compare list: skips entries while `link_bw` (the DP bandwidth code: 0x06, 0x0a, 0x14, 0x1e) is below the entry's rate and
// gives the script of the first entry at or below it. `format30`: {u8 bw, u16 script} entries (version 0x30 and later, and script 0
// on GA100+); else {u16 rate in 10 kHz, u16 script}, compared with bw x 2700. At most 4 entries are looked at. Absent when none applies.
[[nodiscard]] NvVbiosTableStatus dp_link_script(const NvVbiosRom& rom, uint16_t list, bool format30, uint8_t link_bw, uint16_t* script);

// The scripts to run, in order, at each step of link training (section 12, "Order of the DP scripts"). A 0 entry is "nothing".
struct NvVbiosDpScripts {
  uint16_t scripts[2] = {};
  uint8_t count = 0;
};
// Before training: enable spread (DPCD 0x003 bit 0 set) or disable spread, then (before GA100) script 0.
NvVbiosDpScripts dp_scripts_before_training(const NvVbiosDpOutput& output, uint16_t chipset, bool sink_max_downspread);
// For a link configuration: on GA100+ script 0 walked as a link-compare list, then the output's link-compare list.
[[nodiscard]] NvVbiosTableStatus dp_scripts_for_link(const NvVbiosRom& rom, const NvVbiosDpTable& table, const NvVbiosDpOutput& output,
                                                     uint16_t chipset, uint8_t link_bw, NvVbiosDpScripts* out);

// Training patterns the source can send: TPS3 from GF119 (chipset 0xd0), TPS4 from GM200 (0x110).
bool dp_source_supports_tps3(uint16_t chipset);
bool dp_source_supports_tps4(uint16_t chipset);
// Clears the sink's TPS3 (DPCD 0x002 bit 6) and TPS4 (DPCD 0x003 bit 7) capability bits the source cannot use.
void dp_gate_training_patterns(uint16_t chipset, uint8_t* dpcd_max_lane_count, uint8_t* dpcd_max_downspread);

// A lane's request after the clamping of section 12.
struct NvVbiosDpLaneRequest {
  uint8_t voltage_swing = 0, pre_emphasis = 0, post_cursor2 = 0;
  bool max_swing = false, max_pre_emphasis = false, max_post_cursor2 = false;
};
NvVbiosDpLaneRequest dp_clamp_request(uint8_t voltage_swing, uint8_t pre_emphasis, uint8_t post_cursor2);

struct NvVbiosDpLevel {
  uint8_t drive_current = 0, pre_emphasis = 0, tx_power_up = 0;
  uint8_t post_cursor = 0;   // v0x30 - 0x41
  uint32_t index = 0;        // position of the entry
};
// The level entry for a clamped request: v2x by search (+0 swing, +1 pre-emphasis), v0x30+ by index pc x 10 + vsoff[vs] + pe (plus the
// selector x 40 or x 10). Invalid for an index beyond the table.
[[nodiscard]] NvVbiosTableStatus dp_drive_level(const NvVbiosRom& rom, const NvVbiosDpTable& table, const NvVbiosDpOutput& output,
                                                const NvVbiosDpLaneRequest& request, NvVbiosDpLevel* out);

// --- DAC load detection ('i' +13, 'A' +0) -------------------------------------------------------------------------------------------------

struct NvVbiosDacLoad {
  bool present = false;
  uint32_t dac_value = 0, tv_dac_value = 0;
  bool from_a_table = false;   // the DAC value came from the 'A' table
};
// `i_table` from 'i' +13, `a_table` from 'A' +0 (0 = none), `vbios_major` the VBIOS major version. Absent without an 'i' table;
// UnknownVersion for an 'i' table that is not version 0x00/0x10 (an 'A' table of another shape is ignored).
[[nodiscard]] NvVbiosTableStatus read_dac_load(const NvVbiosRom& rom, uint16_t i_table, uint16_t a_table, uint8_t vbios_major,
                                               NvVbiosDacLoad* out);

}  // namespace nv_vbios
}  // namespace hardware
