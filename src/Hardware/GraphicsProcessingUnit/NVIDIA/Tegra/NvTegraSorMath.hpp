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

// The arithmetic and the tables of the SOR (docs/Hardware/Nvidia/Tegra.md 12.11, 16, Tegra.Tables.md): the HDMI production settings and the DP drive
// tables by chip, the head timing words, the pixel depth, the HDMI link speed, the audio NVAL/AVAL pairs, the DisplayPort link choice, rate downgrade,
// bandwidth codes and AUX read intervals, and the transfer-unit and watermark calculation (the downstream watermark of section 16). The SOR output that
// programs them is checklist item D13 (status file).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDcMath.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraTables.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

// The HDMI production row of 12.11 step 24 for a pixel clock: the first with max_pixel_hz >= the clock. Null when the SoC has no HDMI-capable SOR
// (Tegra210 SOR1, Tegra186, Tegra194 have one) or no row is fast enough (the mode is refused).
const tables::SorHdmiSettings* sor_hdmi_settings(NvTegraSoc soc, uint64_t pixel_hz);

// The DP drive tables of a SoC (Tegra.Tables.md): swing and pre-emphasis by chip, post cursor and TX pull-up from Tegra124 everywhere. Empty for a SoC
// without a SOR.
struct NvTegraSorDriveTables {
  const tables::SorDriveTable* swing = nullptr;
  const tables::SorDriveTable* pre_emphasis = nullptr;
  const tables::SorDriveTable* post_cursor = nullptr;
  const tables::SorDriveTable* tx_pu = nullptr;
};
[[nodiscard]] Optional<NvTegraSorDriveTables> sor_drive_tables(NvTegraSoc soc);
// One lane's drive values for the sink's request (levels 0..3; a level above 3 or swing + pre-emphasis above 3 gives 0, as the tables hold).
struct NvTegraSorLaneDrive {
  uint8_t swing = 0, pre_emphasis = 0, post_cursor = 0, tx_pu = 0;
};
NvTegraSorLaneDrive sor_lane_drive(const NvTegraSorDriveTables& tables, uint32_t voltage_swing, uint32_t pre_emphasis, uint32_t post_cursor);

// SOR_STATE1 PIXELDEPTH for bits per component (6, 8, 10, 12, 16; any other: 24 bits per pixel).
uint32_t sor_pixel_depth(uint32_t bpc);

// SOR_HEAD_STATE1..5 for a mode (12.11 head timing): totals, sync end, blank end, blank start, each vertical << 16 | horizontal (15 bits each).
// Empty when the mode is not ordered (mode_timings).
struct NvTegraSorHeadTiming {
  uint32_t state1 = 0, state2 = 0, state3 = 0, state4 = 0, state5 = 0;
};
[[nodiscard]] Optional<NvTegraSorHeadTiming> sor_head_timing(const NvTegraMode& mode);

// HDMI through the SOR (12.11 HDMI steps 11, 17, 19 and HDMI 2.0): from 340 MHz on the link runs at 5.4 Gbps per lane with a quarter-rate clock and
// scrambling, and the SOR clock is half the pixel clock.
inline constexpr uint64_t kSorHdmi2PixelHz = 340'000'000;
struct NvTegraSorHdmiLink {
  uint32_t link_speed = 0;   // SOR_CLK_CNTRL DP_LINK_SPEED: G2_70 or G5_40
  uint32_t link_rate_code = 0;   // 10 (2.7 Gbps) or 20 (5.4 Gbps), as the atomic check names it
  uint64_t sor_clock_hz = 0;
  bool scrambling = false;   // SCDC high TMDS clock ratio and scrambling, SOR_HDMI2_CTRL SCRAMBLE | CLOCK_MODE_DIV_BY_4
};
NvTegraSorHdmiLink sor_hdmi_link(uint64_t pixel_hz);
// SOR_HDMI_CTRL MAX_AC_PACKET: ((htotal - hdisplay) - 0x38 - 18) / 32, 0 when the blanking is shorter, at most 31.
uint32_t sor_hdmi_max_ac_packet(const NvTegraMode& mode);

// The audio pairs of 12.11 audio step 7, in the order 0320, 0441, 0882, 1764, 0480, 0960, 1920. AVAL is 0 for a rate of 0.
inline constexpr uint32_t kSorAudioPairs = 7;
struct NvTegraSorAudioPair {
  uint32_t nval = 0, aval = 0;
};
void sor_audio_pairs(uint32_t sample_rate_hz, NvTegraSorAudioPair (&pairs)[kSorAudioPairs]);

// --- DisplayPort (12.11 link, 16)
inline constexpr uint32_t kDpRbrKhz = 162000, kDpHbrKhz = 270000, kDpHbr2Khz = 540000;
// The DPCD bandwidth code of a supported rate (0x06, 0x0a, 0x14); 0 for any other.
uint8_t dp_bandwidth_code(uint32_t rate_khz);
// SOR_PLL1 LOADADJ for a rate (3, 4, 6); 0 for an unsupported rate.
uint32_t dp_load_adjust(uint32_t rate_khz);
// The next lower supported rate (5.4 -> 2.7 -> 1.62); empty at 1.62 or for an unsupported rate.
[[nodiscard]] Optional<uint32_t> dp_lower_rate(uint32_t rate_khz);
// Whether a rate is one the SOR can drive (RBR, HBR, HBR2): other entries of an eDP 1.4 rate table are dropped.
bool dp_rate_supported(uint32_t rate_khz);
// The first lane count (1, 2, 4 up to max_lanes) and, inside it, the first rate (up to max_rate_khz) with lanes x rate x 8 >= clock x bpc x 3. Empty when
// none fits (the mode is refused, -ERANGE).
struct NvTegraDpLink {
  uint32_t lanes = 0, rate_khz = 0;
};
[[nodiscard]] Optional<NvTegraDpLink> dp_choose_link(uint32_t mode_khz, uint32_t bpc, uint32_t max_lanes, uint32_t max_rate_khz);
// The wait before reading the lane status (12.11 AUX read interval, corrected in 16): TRAINING_AUX_RD_INTERVAL (capped at 4) x 4 ms; with a field of 0,
// 100 µs for clock recovery and 400 µs for channel equalisation; clock recovery on DPCD 1.4 and later always 100 µs.
uint32_t dp_aux_read_interval_us(uint8_t field, uint8_t dpcd_revision, bool clock_recovery);

// The transfer unit and watermark of 12.11 (precision 100 000), with the downstream watermark of section 16.
struct NvTegraDpTu {
  uint32_t tu_size = 0, active_count = 0, active_frac = 0;
  bool active_polarity = false;
  uint32_t watermark = 0;
  bool watermark_clamped = false;   // the computed watermark exceeded a cap and was clamped to it
  int64_t hblank_symbols = 0, vblank_symbols = 0;
  uint64_t error = 0;               // the best error found (in units of 1/100000)
};
// Empty when the mode needs more than the link carries (input >= output), the mode or link is malformed, or no transfer-unit size has a non-positive
// error.
[[nodiscard]] Optional<NvTegraDpTu> dp_transfer_unit(const NvTegraMode& mode, uint32_t bpp, uint32_t lanes, uint32_t rate_khz, bool enhanced_framing);
// The register values of 12.11 TU step 8.
struct NvTegraDpTuWords {
  uint32_t linkctl_tu = 0;   // SOR_DP_LINKCTL0 TU_SIZE field
  uint32_t config0 = 0;      // SOR_DP_CONFIG0
  uint32_t hblank = 0, vblank = 0;
};
NvTegraDpTuWords dp_tu_words(const NvTegraDpTu& tu);

}  // namespace hardware::nv_tegra
