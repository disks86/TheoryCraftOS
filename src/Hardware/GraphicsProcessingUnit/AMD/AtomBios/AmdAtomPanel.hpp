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

// Panels, TV and the pre-DCE4 output tables (docs/Hardware/AMD/AtomBios.md 12.12 LCD panel, 12.13 the backlight's scratch and ownership,
// 12.14 TV, DAC and TMDS tables, and lcd_info 2.1 of 12.16):
//
//   - DTD and mode-timing conversion to a mode (legacy and atomfirmware misc flags);
//   - LVDS_Info / LCD_Info (legacy, with the mode patch records) and lcd_info 2.1;
//   - the backlight level in BIOS_SCRATCH_2 bits 15:8 and the firmware capability that gives the driver the backlight;
//   - AnalogTV_Info (standards and timings, crev 1 and 2), TVEncoderControl, CompassionateData DAC adjustments, TMDS_Info PLL settings.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"

namespace hardware::amd_atom {

// A display mode in the usual totals-and-positions form.
struct AtomMode {
  uint32_t clock_khz = 0;
  uint16_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint16_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  uint8_t h_border = 0, v_border = 0;
  uint16_t width_mm = 0, height_mm = 0;     // image size (DTD only)
  bool nhsync = false, nvsync = false;      // a set polarity bit means negative sync
  bool csync = false, interlace = false, doublescan = false;
  bool h_replication2 = false, v_replication2 = false;
};

// 12.12: an ATOM_DTD_FORMAT (28 bytes) at image offset `offset` as a mode (totals = active + blanking, sync start = active + sync offset,
// sync end = start + width; misc: polarity, composite, interlace, double clock = double scan, replication). BadRead when it leaves the image.
[[nodiscard]] AtomError legacy_dtd_mode(const AmdAtomImage& image, uint32_t offset, AtomMode* mode);
// 12.16: an atom_dtd_format of lcd_info 2.1: the same, but no double-scan flag (DC sets none from this table).
[[nodiscard]] AtomError fw_dtd_mode(const AmdAtomImage& image, uint32_t offset, AtomMode* mode);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.12 legacy LVDS_Info / LCD_Info

struct AtomLcdRecords {
  uint8_t mode_patches = 0;                 // ATOM_PATCH_RECORD_MODE records seen
  bool has_rts = false;
  uint8_t rts = 0;
  bool has_cap = false;
  uint16_t lcd_cap = 0;                     // LCDPANEL_CAP_* bits
  bool has_fake_edid = false;
  uint32_t fake_edid_offset = 0;            // image offset of the EDID bytes
  uint32_t fake_edid_bytes = 0;             // 128 for a length byte of 128, n x 128 for any other n; 0 for an empty record
  bool has_panel_size = false;
  uint16_t panel_width_mm = 0, panel_height_mm = 0;
  bool ended = false;                       // the walk reached ATOM_RECORD_END_TYPE (not an unknown type)
};

struct AtomLegacyLcd {
  uint8_t frev = 0, crev = 0;
  AtomMode native;
  uint16_t off_delay_ms = 0;                // usOffDelayInMs (crev 1, 2); ucOffDelay_in4Ms x 4 (crev 3)
  uint8_t misc = 0;                         // ucLVDS_Misc / ucLCD_Misc
  uint8_t ss_id = 0;                        // ucSS_Id
  uint16_t record_table = 0;                // usModePatchTableOffset (0: none)
  uint32_t record_offset = 0;               // its image offset: absolute for frev 1 crev < 2, otherwise from the table
  AtomLcdRecords records;
};

// Reads master data 6 of a legacy image (frev 1, crev 1-3). The width and height of the native mode come from the DTD image size and are
// replaced by a panel resolution record. TableMissing / BadRevision (frev 2 is lcd_info 2.1) / TableMalformed (a short table or a record
// list outside the image).
[[nodiscard]] AtomError read_legacy_lcd(const AmdAtomImage& image, AtomLegacyLcd* lcd);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.16 lcd_info 2.1 (atomfirmware)

struct AtomFwLcd {
  uint8_t crev = 0;
  AtomMode native;
  uint16_t backlight_pwm_hz = 0, special_handle_cap = 0, panel_misc = 0, lvds_max_slink_pclk = 0;
  uint16_t lvds_ss_percentage = 0, lvds_ss_rate_10hz = 0;
  uint8_t pwr_on_digon_to_de = 0, pwr_on_de_to_vary_bl = 0, pwr_down_vary_bloff_to_de = 0, pwr_down_de_to_digoff = 0, pwr_off_delay = 0;
  uint8_t pwr_on_vary_bl_to_blon = 0, pwr_down_bloff_to_vary_bloff = 0;
  uint8_t panel_bpc = 0;
  uint8_t dpcd_edp_config_cap = 0, dpcd_max_link_rate = 0, dpcd_max_lane_count = 0, dpcd_max_downspread = 0;
  uint8_t min_bl_level = 0, max_bl_level = 0, boot_bl_level = 0;
  uint8_t dp_lvds_rx_id = 0;
  bool realtek_edp_to_lvds() const { return dp_lvds_rx_id == 2; }   // eDP_TO_LVDS_REALTEK_ID
};
// Reads master data 6 of an atomfirmware image (frev 2, crev 1 or later). Fields beyond the declared size read as 0.
[[nodiscard]] AtomError read_fw_lcd(const AmdAtomImage& image, AtomFwLcd* lcd);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.13 backlight

// ATOM_BIOS_INFO_BL_CONTROLLED_BY_GPU in the legacy firmware capability: the driver owns the backlight; otherwise ACPI does.
constexpr bool gpu_controls_backlight(uint32_t firmware_capability) { return (firmware_capability & 0x20) != 0; }
// The stored level: BIOS_SCRATCH_2 bits 15:8.
[[nodiscard]] uint8_t backlight_level(IAmdAtomHost& host, uint32_t scratch_base);
// Stores the level in BIOS_SCRATCH_2 bits 15:8 (the other bits kept; no write when the level is already there).
void store_backlight_level(IAmdAtomHost& host, uint32_t scratch_base, uint8_t level);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.14 TV

enum class AtomTvStandard : uint8_t { Ntsc = 1, NtscJ = 2, Pal = 3, PalM = 4, PalCn = 5, PalN = 6, Pal60 = 7, Secam = 8 };
inline constexpr uint8_t kAtomTvComponent = 16;   // ATOM_TV_CV: component video in TVEncoderControl

struct AtomTvInfo {
  uint8_t crev = 0;
  uint8_t supported = 0;                    // ucTV_SupportedStandard
  AtomTvStandard boot_default = AtomTvStandard::Ntsc;   // an unknown code is NTSC
  uint8_t ext_asic_id = 0, ext_asic_slave = 0;
};
[[nodiscard]] AtomError read_tv_info(const AmdAtomImage& image, AtomTvInfo* info);
// The timing index a standard uses: 0 for NTSC, NTSC-J and PAL-M, 1 for every other.
constexpr uint32_t tv_timing_index(AtomTvStandard s) {
  return (s == AtomTvStandard::Ntsc || s == AtomTvStandard::NtscJ || s == AtomTvStandard::PalM) ? 0 : 1;
}
// The TV timing of `standard` (crev 1: ATOM_MODE_TIMING with both totals of the PAL entry reduced by 1; crev 2: DTD conversion).
[[nodiscard]] AtomError tv_timing(const AmdAtomImage& image, AtomTvStandard standard, AtomMode* mode);

// TVEncoderControl (command 29): action ATOM_ENABLE / ATOM_DISABLE, the standard (ATOM_TV_CV for the component device), pixel clock / 10.
[[nodiscard]] AtomError tv_encoder_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, bool enable, AtomTvStandard standard,
                                           bool component, uint32_t pixel_clock_khz, AtomRun* run = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.14 DAC adjustments (CompassionateData) and TMDS_Info

struct AtomDacAdjust {
  uint32_t primary = 0;                     // DAC_MACRO_CNTL: (DAC1 BG << 8) | DAC1 DAC
  uint32_t tv_dac_vga = 0;                  // TV_DAC_CNTL for VGA on DAC2: (CRT2 BG << 16) | (CRT2 DAC << 20)
  uint32_t tv_dac_ntsc = 0;                 // for NTSC, NTSC-J, PAL-M, PAL-60
  uint32_t tv_dac_pal = 0;                  // for the other TV standards
  uint32_t tv_dac_for(AtomTvStandard s) const {
    const bool ntsc = s == AtomTvStandard::Ntsc || s == AtomTvStandard::NtscJ || s == AtomTvStandard::PalM || s == AtomTvStandard::Pal60;
    return ntsc ? tv_dac_ntsc : tv_dac_pal;
  }
};
[[nodiscard]] AtomError read_dac_adjust(const AmdAtomImage& image, AtomDacAdjust* adjust);

inline constexpr uint32_t kTmdsEntries = 4;
inline constexpr uint32_t kTmdsNoLimit = 0xFFFFFFFFu;
struct AtomTmdsPll {
  uint16_t max_frequency_10khz = 0;
  uint8_t count = 0;
  uint32_t limit_10khz[kTmdsEntries] = {};  // kTmdsNoLimit for the entry at usMaxFrequency
  uint32_t value[kTmdsEntries] = {};        // TMDS_PLL_CNTL
  // The value for a pixel clock: the first entry whose limit is above it; false when none is.
  bool select(uint32_t pixel_clock_10khz, uint32_t* out) const;
};
[[nodiscard]] AtomError read_tmds_pll(const AmdAtomImage& image, AtomTmdsPll* pll);
// R300-class and RV280: the value replaces the whole register when its bits 31:20 are non-zero, otherwise only bits 19:0, with bit 22 of
// the read-back value inverted (it reads back inverted). Other chips: the value itself.
constexpr uint32_t tmds_pll_register(uint32_t read_back, uint32_t value, bool r300_class) {
  if (!r300_class || (value & 0xFFF00000u) != 0) return value;
  return ((read_back ^ (1u << 22)) & 0xFFF00000u) | (value & 0x000FFFFFu);
}

}  // namespace hardware::amd_atom
