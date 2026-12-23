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

// The per-panel data of the VBT (docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.6.7; layouts in DisplaySkylakeAndLater.Vbt.md):
// panel type selection, the LFP data pointers (block 41, validated or generated) and timings (block 42 DTD, block 58 generic DTD),
// backlight (43), eDP (27), power features (12/44), PSR (9), general features (1), DSC parameters (56), swing overrides (57), the
// MIPI DSI configuration (52) and the MIPI sequences (53).
//
// Everything is read from the copy IntelDisplaySklVbt validated, through bounds-checked views: a field past the end of its block reads
// as absent, never past the block. The VBT is untrusted firmware data.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbt.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

inline constexpr uint32_t kVbtPanels = 16;
inline constexpr uint32_t kVbtMipiConfigs = 6;

// ---------------------------------------------------------------- panel type (8.6.7 steps 1-3)

enum class PanelTypeSource : uint8_t { OpRegion, Vbt, PnpId, Fallback, NeedEdid };
struct PanelTypeInputs {
  bool second_panel = false;          // the child with handle LFP2: block 40 panel_type2
  int16_t opregion_type = -1;         // SWSCI "panel details" (0-15), -1 none
  bool opregion_trusted = false;      // the machine is one where the OpRegion value is used
  ConstByteView edid;                 // the panel's EDID once read (at least 18 bytes for the PnP ID); empty before
};
struct PanelTypeResult {
  uint8_t type = 0;
  PanelTypeSource source = PanelTypeSource::Fallback;
};
[[nodiscard]] PanelTypeResult select_panel_type(const IntelDisplaySklVbt& vbt, const PanelTypeInputs& inputs);

// ---------------------------------------------------------------- block 41 / 42

struct LfpDataPointers {
  uint32_t fp_timing[kVbtPanels] = {};   // offsets inside block 42's data
  uint32_t dtd[kVbtPanels] = {};
  uint32_t pnp[kVbtPanels] = {};
  uint32_t fp_timing_size = 0;
  uint32_t name_offset = 0, name_size = 0;   // the panel name table (16 x 13 bytes) when name_size is 13
  bool generated = false;
};
// Block 41 checked against block 42 (8.6.7), or generated when block 41 is missing (BDB 155+). False when neither works.
[[nodiscard]] bool vbt_lfp_data_pointers(const IntelDisplaySklVbt& vbt, LfpDataPointers* out);

struct VbtPanelTiming {
  uint32_t clock_khz = 0;
  uint16_t hactive = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint16_t vactive = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool hsync_positive = false, vsync_positive = false;
  uint16_t width_mm = 0, height_mm = 0;
};
// The 18-byte EDID detailed timing of block 42 (bdb_edid_dtd).
[[nodiscard]] bool decode_vbt_dtd(ConstByteView dtd, VbtPanelTiming* out);
// One generic_dtd_entry of block 58.
[[nodiscard]] bool decode_vbt_generic_dtd(ConstByteView entry, VbtPanelTiming* out);

// ---------------------------------------------------------------- one panel

enum class VbtDrrs : uint8_t { None, Static, Seamless };

struct VbtPanel {
  uint8_t panel_type = 0;
  // Timing: block 58 if present (BDB 229+), else block 42.
  bool has_timing = false, timing_from_generic_dtd = false;
  VbtPanelTiming timing;
  bool generic_dtd_size_unexpected = false;   // block 58 entry size other than the documented one (a warning)
  uint8_t pnp_id[10] = {};
  bool has_pnp_id = false;
  VbtDrrs drrs = VbtDrrs::None;
  uint8_t seamless_drrs_min_refresh = 0;      // BDB 188+, 0 = not given
  // Block 43
  bool backlight_present = false, backlight_active_low = false;
  uint16_t backlight_pwm_hz = 0;
  uint8_t backlight_min_brightness = 0;       // 0-255 after the 16-bit scaling
  uint8_t backlight_control_type = 0, backlight_controller = 0;   // BDB 191+
  uint16_t backlight_level = 0;
  uint8_t backlight_precision_bits = 8;
  uint32_t hdr_dpcd_refresh_timeout_ms = 30;
  // Block 27
  bool has_edp = false;
  uint16_t t1_t3 = 0, t8 = 0, t9 = 0, t10 = 0, t11_t12 = 0;   // 100 µs units
  uint8_t edp_bpp = 0;                         // 18, 24, 30; 0 for code 3
  uint32_t fast_link_rate_khz = 0;
  uint8_t fast_link_lanes = 0, fast_link_preemphasis = 0, fast_link_vswing = 0;
  bool low_vswing = false;                     // BDB 173+: edp_vswing_preemph 0
  uint8_t sdrrs_msa_timing_delay = 0;
  uint32_t edp_max_link_rate_khz = 0;          // BDB 244+, 0 = no cap
  bool edp_dsc_disable = false, pipe_joiner = false;
  // Blocks 12 / 44
  bool psr_enabled = false, hobl = false, vrr = false;
  // Block 9
  bool has_psr = false, psr_full_link = false, psr_require_aux_wakeup = false;
  uint8_t psr_idle_frames = 0;
  uint32_t psr_tp1_wakeup_us = 0, psr_tp2_tp3_wakeup_us = 0, psr2_tp2_tp3_wakeup_us = 0;
  // Block 1
  bool ssc_enabled = false, rotate_180 = false;
  uint32_t ssc_khz = 0;
  int8_t afc_startup = -1;                      // BDB 249+: 0 or 7; -1 = leave the hardware default
};
// Fills `out` for panel type 0-15. False only for a panel type out of range; missing blocks leave their fields at the defaults.
[[nodiscard]] bool vbt_parse_panel(const IntelDisplaySklVbt& vbt, const DisplayInfo& info, uint8_t panel_type, VbtPanel* out);

// ---------------------------------------------------------------- block 56: DSC

struct VbtDscParams {
  uint8_t version_major = 0, version_minor = 0;
  uint8_t max_bpc = 0;                // 12, 10 or 8: the highest the entry supports (0: none)
  uint8_t max_bpp_code = 0;           // compressed bpp = min(pipe bpp, 6 + 2 x code)
  uint8_t slices_per_line = 0;        // 4, 2 or 1 (0: none)
  uint32_t rc_buffer_bytes = 0;
  uint8_t line_buffer_depth = 0;      // bits
  bool block_prediction = false;
  uint16_t slice_height = 0;
  uint32_t compressed_bpp(uint32_t pipe_bpp) const {
    const uint32_t cap = 6u + 2u * max_bpp_code;
    return pipe_bpp < cap ? pipe_bpp : cap;
  }
};
// The entry a DSI child names (compression_enable set, compression_method_cps clear). False otherwise or when block 56 is unusable.
[[nodiscard]] bool vbt_dsc_params(const IntelDisplaySklVbt& vbt, const VbtChild& child, VbtDscParams* out);

// ---------------------------------------------------------------- block 57: swing overrides

enum class VswingPhy : uint8_t { C10, C20, Combo, ElkhartLakeCombo, JasperLakeCombo };
// The table index of 8.6.7 for a PHY, an output kind and a link rate.
[[nodiscard]] uint32_t vbt_vswing_table_index(VswingPhy phy, bool edp, bool low_swing_edp, uint32_t link_rate_kbps, bool uhbr);
// Table `index` of block 57: rows x num_columns values (rows 16 on version 14+, else 10). False when the block lacks it.
struct VbtVswingTable {
  uint32_t rows = 0, columns = 0;
  ConstByteView values;   // rows x columns little-endian u32
  uint32_t value(uint32_t row, uint32_t column) const;
};
[[nodiscard]] bool vbt_vswing_table(const IntelDisplaySklVbt& vbt, const DisplayInfo& info, uint32_t index, VbtVswingTable* out);

// ---------------------------------------------------------------- block 52: MIPI configuration

enum class DsiPixelFormat : uint8_t { Unknown = 0, Rgb565 = 1, Rgb666 = 2, Rgb666Loose = 3, Rgb888 = 4 };
enum class DsiVideoMode : uint8_t { Unknown = 0, NonBurstSyncPulse = 1, NonBurstSyncEvents = 2, Burst = 3 };
struct VbtMipiConfig {
  uint8_t lane_count = 0;
  DsiPixelFormat pixel_format = DsiPixelFormat::Unknown;
  bool command_mode = false;
  DsiVideoMode video_mode = DsiVideoMode::Unknown;
  uint8_t dual_link = 0;             // 0 none, 1 front/back, 2 pixel alternate
  uint8_t pixel_overlap = 0;
  uint8_t escape_clock_divider = 0;  // byte_clk_sel
  uint32_t lp_rx_timeout = 0, hs_tx_timeout = 0, turn_around_timeout = 0, device_reset_timer = 0, master_init_timer = 0, dbi_bw_timer = 0;
  uint32_t lp_byte_clk = 0;
  bool bta_disabled = false, bgr = false, eot_disabled = false, clock_stop = false, lp_clock_during_lpm = false, blanking_during_bllp = false;
  uint16_t rotation_degrees = 0;
  uint32_t target_burst_khz = 0;
  // D-PHY timing fields (12.15): the 0x36 word and the per-name counts.
  uint8_t prepare_cnt = 0, clk_zero_cnt = 0, trail_cnt = 0, exit_zero_cnt = 0;
  uint32_t clk_lane_switch_cnt = 0, hl_switch_cnt = 0;
  uint8_t tclk_miss = 0, tclk_post = 0, tclk_pre = 0, tclk_prepare = 0, tclk_settle = 0, tclk_term_enable = 0, tclk_trail = 0;
  uint16_t tclk_prepare_clkzero = 0, ths_prepare_hszero = 0;
  uint8_t td_term_enable = 0, teot = 0, ths_exit = 0, ths_prepare = 0, ths_settle = 0, ths_skip = 0, ths_trail = 0, tinit = 0, tlpx = 0;
  // mipi_pps_data (BDB 177+), 100 µs units
  bool has_pps = false;
  uint16_t panel_on_delay = 0, bl_enable_delay = 0, bl_disable_delay = 0, panel_off_delay = 0, panel_power_cycle_delay = 0;
  // BDB 197+: 0 port A, 1 port C (B on version 11+), 2 both
  uint8_t dl_dcs_backlight_ports = 0, dl_dcs_cabc_ports = 0;
  uint32_t bits_per_pixel() const {
    switch (pixel_format) {
      case DsiPixelFormat::Rgb565: return 16;
      case DsiPixelFormat::Rgb666: return 18;
      case DsiPixelFormat::Rgb666Loose:
      case DsiPixelFormat::Rgb888: return 24;
      default: return 0;
    }
  }
};
[[nodiscard]] bool vbt_mipi_config(const IntelDisplaySklVbt& vbt, uint8_t panel_type, VbtMipiConfig* out);
// The DSI pixel clock of 8.6.7 for a mode clock and vtotal: halved for dual link, plus the front/back overlap; in burst mode scaled by
// the burst ratio. False when the target burst frequency is below the bit rate, or the format or lane count is unknown.
[[nodiscard]] bool vbt_dsi_pixel_clock(const VbtMipiConfig& config, uint32_t mode_clock_khz, uint32_t vtotal, uint32_t* pixel_clock_khz);

// ---------------------------------------------------------------- block 53: MIPI sequences

enum class MipiSequence : uint8_t {
  End = 0, DeassertReset = 1, InitOtp = 2, DisplayOn = 3, DisplayOff = 4, AssertReset = 5, BacklightOn = 6, BacklightOff = 7,
  TearOn = 8, TearOff = 9, PowerOn = 10, PowerOff = 11, Count = 12,
};
struct VbtMipiSequences {
  uint8_t version = 0;
  ConstByteView sequence[uint32_t(MipiSequence::Count)];   // the element stream of each (empty when absent)
  bool swapped_init_otp = false;                           // the version 11+ fix-up was applied
};
[[nodiscard]] bool vbt_mipi_sequences(const IntelDisplaySklVbt& vbt, const DisplayInfo& info, uint8_t panel_type, VbtMipiSequences* out);

enum class MipiElementType : uint8_t { SendPacket = 1, Delay = 2, Gpio = 3, I2c = 4, Spi = 5, Pmic = 6 };
struct MipiElement {
  uint8_t opcode = 0;            // MipiElementType, or an unknown opcode of a version 3 stream (skipped by size)
  // send packet
  bool hs_mode = false;
  uint8_t virtual_channel = 0, port = 0, data_type = 0;
  ConstByteView payload;         // send packet, I2C and SPI payload
  // delay
  uint32_t delay_us = 0;
  // GPIO
  uint8_t gpio_index = 0, gpio_number = 0;
  bool gpio_level = false;
  uint8_t gpio_source = 0;       // version 2: bits 2:1
  // I2C
  uint8_t i2c_bus = 0, i2c_register = 0;
  uint16_t i2c_address = 0;
  // PMIC
  uint16_t pmic_address = 0;
  uint32_t pmic_register = 0, pmic_value = 0, pmic_mask = 0;
};
// Walks one sequence's elements.
class MipiElementReader {
 public:
  MipiElementReader(ConstByteView stream, uint8_t version) : stream_(stream), version_(version) {}
  // True with the next element; false at the end (element byte 0) or on a malformed element (then failed() is true).
  [[nodiscard]] bool next(MipiElement* element);
  bool failed() const { return failed_; }
  // Bytes consumed so far (after the end element: the stream's length up to and including it).
  uint64_t position() const { return position_; }

 private:
  ConstByteView stream_;
  uint64_t position_ = 0;
  uint8_t version_;
  bool failed_ = false;
};

}  // namespace hardware::intel_display_skl
