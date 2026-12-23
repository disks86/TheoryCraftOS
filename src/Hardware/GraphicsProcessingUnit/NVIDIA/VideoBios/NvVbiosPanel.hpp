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

// The legacy flat-panel tables of NV04 - NV4x (and G80/G9x LVDS) images (docs/Hardware/Nvidia/VideoBios.md section 12, "Legacy flat-panel
// tables" and "No DCB"): the flat-panel strap, the flat-panel mode table with its strap translation, the LVDS table with its record
// index and the order of its operations, the TMDS table with its clock-compare walk, and the outputs made up for a BMP image without a
// usable DCB.
//
// Running a script is the init-script interpreter's work: the operation sequences call it through INvVbiosScriptRunner and do the
// register work the document puts around it (head selection through CR44, SEL_CLK preservation, NV_PBUS_POWERCTRL_2). Binding the panel
// to a head afterwards uses the NV04-style RAMDAC registers of NV30NV40.md and is left to the family unit (the result says when).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"

namespace hardware {
namespace nv_vbios {

// --- Flat-panel strap --------------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kFpStrapGm10x = 0x001800;
inline constexpr uint8_t kFpStrapNone = 0x0f;   // a strap (or a translated index) of 0xf: no strap-derived panel
// BMP below 5 with ROM byte 0x48 bit 2: CR58 with CR57 = 0x0f. Otherwise 0x001800 bits 3:0 (GM10x and later), PEXTDEV_BOOT_0 bits 27:24
// (NV50 - Kepler) or bits 19:16 (earlier). `bmp` is nullptr on a BIT image.
uint8_t read_fp_strap(driver::IRegisterSpace& bar0, NvVbiosVga& vga, uint16_t chipset, const NvVbiosRom& rom, const NvVbiosBmp* bmp);
// The "mobile" flag of the pre-NV50 display path: CR4B bit 6 on images below major 5 (the init always sets it), else the feature byte
// (BMP +9 or BIT 'i' +5) bit 4.
bool legacy_mobile_flag(NvVbiosVga& vga, uint8_t vbios_major, uint8_t feature_byte);

// --- Flat-panel mode table ---------------------------------------------------------------------------------------------------------------

struct NvVbiosFpModeTable {
  uint32_t address = 0;
  uint8_t version = 0;               // 0x05, 0x10 or 0x20
  uint8_t header_length = 0, record_length = 0;
  uint8_t entry_count = 0;           // 0x20: +3; older tables have no count (indexes up to 0x0e)
  int8_t record_adjust = 0;          // -1, 0, -7: added to the record start before the field offsets
  uint8_t min_front_porch = 0x4b;    // 0x20: +4; else the default
};
[[nodiscard]] NvVbiosTableStatus parse_fp_mode_table(const NvVbiosRom& rom, uint32_t address, NvVbiosFpModeTable* out);

// The strap translation: the byte at `xlat + strap x width`. On BMP images the table is BMP +107 with width 1; with an LVDS table of
// version 0x30/0x40 it is at LVDS + header length + 1 with the LVDS record length as width (see fp_strap_translation()).
struct NvVbiosFpXlat {
  uint32_t address = 0;
  uint8_t width = 1;
};
[[nodiscard]] NvVbiosTableStatus fp_strap_translation(const NvVbiosRom& rom, const NvVbiosBmp* bmp, uint32_t lvds_table,
                                                      NvVbiosFpXlat* out);
// Translates `strap` into a record index. Absent when the strap or the index is 0x0f (no strap-derived panel); Invalid for an index the
// table does not have. `no_ddc` (LVDS tables after 0x10): the panel has no DDC unless both the strap and the index are 0x0f.
[[nodiscard]] NvVbiosTableStatus fp_record_index(const NvVbiosRom& rom, const NvVbiosFpModeTable& table, const NvVbiosFpXlat& xlat,
                                                 uint8_t strap, uint8_t* index, bool* no_ddc = nullptr);

struct NvVbiosFpMode {
  uint32_t pixel_khz = 0;
  uint16_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint16_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool hsync_positive = false, vsync_positive = false;
};
[[nodiscard]] NvVbiosTableStatus read_fp_mode(const NvVbiosRom& rom, const NvVbiosFpModeTable& table, uint8_t index, NvVbiosFpMode* out);

// --- LVDS table --------------------------------------------------------------------------------------------------------------------------

struct NvVbiosLvdsTable {
  uint32_t address = 0;
  uint8_t version = 0;                // 0x0a, 0x30, 0x40
  uint8_t header_length = 0, record_length = 0;
  // Versions 0x30/0x40 (each present only when the header is long enough).
  bool has_strapless_mask = false;
  uint8_t strapless_24bit = 0;        // bit 0 OR-A single, bit 1 OR-A dual, bit 2 OR-C single, bit 3 OR-C dual
  uint32_t dual_link_khz = 0;         // +5 (10 kHz units); version 0x0a: the BMP's (+156, default 90 MHz)
  uint16_t panel_on_script[2] = {}, panel_off_script[2] = {};   // +7/+9, +11/+13 for output set 0/1
  bool has_scripts = false;
  bool has_reset_tables = false;      // +15 .. +29
};
// `address` from BIT 'L' +0 or BMP +117; `bmp` (may be nullptr) gives the 0x0a dual-link clock.
[[nodiscard]] NvVbiosTableStatus parse_lvds_table(const NvVbiosRom& rom, uint32_t address, const NvVbiosBmp* bmp, NvVbiosLvdsTable* out);

struct NvVbiosLvdsPanel {
  uint8_t record_index = 0;
  bool power_off_before_reset = false, reset_after_clock_change = false, dual_link = false, link_c_increment = false, bpp24 = false;
  uint8_t script_index[7] = {};   // version 0x0a: INIT_SUB numbers for operations 1 - 6 (index 0 unused)
  uint16_t off_delay_ms = 0;      // version 0x0a: delay after "panel off"
};

// The record for a strapped panel: version 0x0a translates the strap through the BMP's LVDS strap table (BMP +119); 0x30/0x40 use the
// strap itself.
[[nodiscard]] NvVbiosTableStatus read_lvds_panel_strapped(const NvVbiosRom& rom, const NvVbiosLvdsTable& table, const NvVbiosBmp* bmp,
                                                          uint8_t strap, NvVbiosLvdsPanel* out);
// For a panel with EDID (no strap): version 0x0a recomputes the record index from the pixel clock per chip (NV17 - NV24, NV25 - NV28,
// NV31, NV34; Unsupported on other chips); 0x30/0x40 take dual link from the transition clock (not on NV25 - NV28) and 24-bit from the
// strapless mask for the output set (OR mask 4 = set 1) and link mode.
[[nodiscard]] NvVbiosTableStatus read_lvds_panel_edid(const NvVbiosRom& rom, const NvVbiosLvdsTable& table, const NvVbiosBmp* bmp,
                                                      uint16_t chipset, uint32_t pixel_khz, uint8_t or_mask, NvVbiosLvdsPanel* out);

// Runs a script for the operation sequences (the interpreter, with the output and the head as the script's context).
class INvVbiosScriptRunner {
 public:
  // INIT_SUB `index` of the script table (BMP-era LVDS and TMDS records).
  [[nodiscard]] virtual bool run_sub(uint8_t index, const NvVbiosDcbOutput& output, int head) = 0;
  // The script at ROM address `script`.
  [[nodiscard]] virtual bool run_script(uint16_t script, const NvVbiosDcbOutput& output, int head) = 0;
 protected:
  INvVbiosScriptRunner() = default;
  INvVbiosScriptRunner(const INvVbiosScriptRunner&) = default;
  INvVbiosScriptRunner& operator=(const INvVbiosScriptRunner&) = default;
  ~INvVbiosScriptRunner() = default;
};

enum class NvVbiosLvdsOp : uint8_t { Init = 1, Reset = 2, BacklightOn = 3, BacklightOff = 4, PanelOn = 5, PanelOff = 6 };

inline constexpr uint32_t kSelClk = 0x680524, kSelClkHeadBinding = 0x50000, kPbusPowerCtrl2 = 0x001588;

enum class NvVbiosPanelStatus : uint8_t { Ok, Skipped, ScriptFailed, Truncated, Invalid };

class NvVbiosLvds {
 public:
  NvVbiosLvds(const NvVbiosRom& rom, const NvVbiosLvdsTable& table, const NvVbiosLvdsPanel& panel, driver::IRegisterSpace& bar0,
              NvVbiosVga& vga, driver::ITimeSource& time, INvVbiosScriptRunner& runner)
      : rom_(rom), table_(table), panel_(panel), bar0_(bar0), vga_(vga), time_(time), runner_(runner) {}

  // Runs `op` with its prerequisites: nothing if it was the last one run on `head`; "init" once first (versions below 0x30); "reset"
  // before "panel on" when configured, and "panel off" before "reset" when configured. `pixel_khz` picks the reset script (0x30/0x40).
  // Skipped when nothing ran. After an Ok the family unit re-binds the panel to the head (NV30NV40.md).
  NvVbiosPanelStatus run(NvVbiosLvdsOp op, const NvVbiosDcbOutput& output, int head, uint32_t pixel_khz);
  // Forgets the operation history (the board was not posted: the LVDS bookkeeping is reset).
  void reset_history();

  // The script one operation runs (version 0x0a: an INIT_SUB number in *sub; 0x30/0x40: a ROM address in *script, 0 = none).
  [[nodiscard]] NvVbiosPanelStatus script_for(NvVbiosLvdsOp op, const NvVbiosDcbOutput& output, uint32_t pixel_khz, bool* is_sub,
                                              uint8_t* sub, uint16_t* script) const;

 private:
  NvVbiosPanelStatus run_one(NvVbiosLvdsOp op, const NvVbiosDcbOutput& output, int head, uint32_t pixel_khz);

  const NvVbiosRom& rom_;
  NvVbiosLvdsTable table_;
  NvVbiosLvdsPanel panel_;
  driver::IRegisterSpace& bar0_;
  NvVbiosVga& vga_;
  driver::ITimeSource& time_;
  INvVbiosScriptRunner& runner_;
  uint8_t last_op_[2] = {};
  bool init_done_ = false;
};

// --- TMDS table --------------------------------------------------------------------------------------------------------------------------

struct NvVbiosTmdsTable {
  uint32_t address = 0;               // 0 for the BMP form
  uint8_t version = 0;                // 0x11 (BIT 'T'); 0 for the BMP form
  uint16_t script_pointer[2] = {};    // +7, +9: expected to be empty scripts (never run)
  uint16_t clock_table[2] = {};       // outputs 0 and 1
  bool bit_records = false;           // 4-byte {clock, script pointer} records (BIT); else 3-byte {clock, INIT_SUB number} (BMP)
};
// BIT 'T' +0 (version 0x11 only).
[[nodiscard]] NvVbiosTableStatus parse_tmds_table(const NvVbiosRom& rom, uint32_t address, NvVbiosTmdsTable* out);
// The BMP form: the two clock-compare tables at BMP +89 and +91. Absent when both are 0.
[[nodiscard]] NvVbiosTableStatus tmds_table_from_bmp(const NvVbiosBmp& bmp, NvVbiosTmdsTable* out);
// Whether +7/+9 point at empty scripts (first byte 0x71, DONE) or nowhere, as expected.
[[nodiscard]] bool tmds_scripts_empty(const NvVbiosRom& rom, const NvVbiosTmdsTable& table);
// Whether the scripts apply to an output: on-chip TMDS always; off-chip transmitters only below NV17 and on NV1A and NV20.
bool tmds_scripts_apply(uint16_t chipset, uint8_t location);

struct NvVbiosTmdsScript {
  bool is_sub = false;
  uint8_t sub = 0;
  uint16_t script = 0;
};
// The table of the output (ffs(OR mask) 1 -> table 0, 2 or 3 -> table 1) walked for `pixel_khz`: the first record with pixel >= clock x
// 10 (a clock of 0 ends the table and always matches). Absent without a table for the output.
[[nodiscard]] NvVbiosTableStatus tmds_clock_script(const NvVbiosRom& rom, const NvVbiosTmdsTable& table, uint8_t or_mask,
                                                   uint32_t pixel_khz, NvVbiosTmdsScript* out);

struct NvVbiosTmdsResult {
  NvVbiosPanelStatus status = NvVbiosPanelStatus::Skipped;
  bool bind_dual_link = false;   // bind the flat-panel output to the head as dual link (pixel clock 165 MHz or more)
};
// Picks and runs the output's script with the head selected through CR44, preserving SEL_CLK bits 0x50000 across it.
NvVbiosTmdsResult run_tmds(const NvVbiosRom& rom, const NvVbiosTmdsTable& table, driver::IRegisterSpace& bar0, NvVbiosVga& vga,
                           INvVbiosScriptRunner& runner, uint16_t chipset, const NvVbiosDcbOutput& output, int head, uint32_t pixel_khz);

// --- No DCB ------------------------------------------------------------------------------------------------------------------------------

struct NvVbiosMadeUpOutputs {
  uint32_t count = 0;
  NvVbiosDcbOutput outputs[2];
};
// The outputs of a BMP image without a usable DCB: a CRT on OR B (I2C = BMP +54), then a TV on OR A if `tv_encoder_found` (the family unit
// probed the TV encoders on the BMP TV bus), else a TMDS output on OR B when the BMP has a TMDS script table. `imac_g4` (machine
// "PowerMac4,5") replaces them with TMDS on OR B (I2C 0) and CRT on OR C (I2C 1). Invalid for a BIT image (no DCB there is an error).
[[nodiscard]] NvVbiosTableStatus make_up_outputs(const NvVbiosBmp* bmp, bool has_bit, bool two_heads, bool tv_encoder_found, bool imac_g4,
                                                 NvVbiosMadeUpOutputs* out);

}  // namespace nv_vbios
}  // namespace hardware
