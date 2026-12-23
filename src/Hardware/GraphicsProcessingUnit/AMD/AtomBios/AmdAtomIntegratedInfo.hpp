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

// The legacy IntegratedSystemInfo (master data 30, frev 1) of the IGP and APU images: every revision the companion gives a layout for
// (crev 1 ATOM_INTEGRATED_SYSTEM_INFO, 2, 5, 6, 7, 8, 9, 10), read into one structure with the fields grouped by the revisions that carry them.
// The units that use them (docs/Hardware/AMD/R300.Bandwidth.md section 3 for RS690/RS740 bandwidth, R600R700.Dpm.md 6.1 for the RS780 NB
// voltage PWM, SouthernSeaIslands.Dpm.md and FirmwarePspSmu.md for the Kaveri platform data, AtomBios.md 9.2 for the UMA width and 15.3 for
// the spread overrides) take their fields from here; the per-chip rules (defaults, the revision a chip demands) stay with them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"

namespace hardware::amd_atom {

inline constexpr uint32_t kDispClkVoltageLevels = 4;     // sDISPCLK_Voltage
inline constexpr uint32_t kDispClkVoltageMappingV2 = 8;  // sDispClkVoltageMapping (crev 9, 10)
inline constexpr uint32_t kAvailableSclkLevels = 5;      // sAvail_SCLK
inline constexpr uint32_t kNbPStates = 4;
inline constexpr uint32_t kCsrM3ArbEntries = 10;
inline constexpr uint32_t kExtHdmiRedriverRegs = 9;      // crev 9 asExtHDMIRegSetting
inline constexpr uint32_t kVbiosMessageBytes = 40;

struct AtomClkVoltage {
  uint32_t voltage = 0;             // ulVoltageIndex (crev 6-8) or usVoltageLevel (crev 9, 10 mapping)
  uint32_t max_clock_10khz = 0;     // ulMaximumSupportedCLK
};

struct AtomAvailableSclk {
  uint32_t sclk_10khz = 0;          // ulSupportedSCLK
  uint16_t voltage_index = 0;       // usVoltageIndex
  uint16_t voltage_id = 0;          // usVoltageID (the 7-bit VID)
};

// crev 1: RS690/RS740 (ATOM_INTEGRATED_SYSTEM_INFO).
struct AtomIgpV1 {
  uint32_t boot_memory_clock_10khz = 0;     // ulBootUpMemoryClock (sideport)
  uint32_t max_system_memory_clock = 0, min_system_memory_clock = 0;
  uint16_t cycles_in_period = 0;            // ucNumberOfCyclesInPeriod + (ucNumberOfCyclesInPeriodHi << 8)
  uint8_t lcd_timing_sel = 0;
  uint16_t inter_nb_voltage_low = 0, inter_nb_voltage_high = 0;
  uint16_t fsb_clock = 0;                   // usFSBClock (the HT link clock, MHz)
  uint16_t capability_flag = 0;
  uint16_t pcie_nb_cfg_reg7 = 0;
  uint16_t k8_memory_clock_mhz = 0;
  uint16_t k8_sync_start_delay = 0, k8_data_return_time = 0;
  uint16_t max_nb_voltage = 0, min_nb_voltage = 0;   // low byte + (high byte << 8)
  uint8_t starting_pwm_high_time = 0;
  uint8_t ht_link_width = 0;
};

// crev 2: RS780/RS880 (ATOM_INTEGRATED_SYSTEM_INFO_V2).
struct AtomIgpV2 {
  uint32_t boot_sideport_clock_10khz = 0, min_sideport_clock_10khz = 0;
  uint32_t boot_req_display_vector = 0, other_display_misc = 0;
  uint32_t ddi_slot_config[2] = {};
  uint8_t docking_pin_bit = 0, docking_pin_polarity = 0;
  uint32_t docking_pin_cfg_info = 0;
  uint16_t cycles_in_period = 0;            // bit 15: invert the PWM waveform
  uint32_t ht_link_freq_10khz = 0;
  uint16_t min_ht_link_width = 0, max_ht_link_width = 0;
  uint16_t uma_sync_start_delay = 0, uma_data_return_time = 0, link_status_zero_time = 0;
  uint16_t dac_efuse = 0;
  uint32_t high_voltage_ht_link_freq = 0, low_voltage_ht_link_freq = 0;
  uint16_t max_upstream_ht_link_width = 0, max_downstream_ht_link_width = 0;
  uint16_t min_upstream_ht_link_width = 0, min_downstream_ht_link_width = 0;
  uint16_t firmware_version = 0, full_t0_time = 0;
};

// crev 5 (ATOM_INTEGRATED_SYSTEM_INFO_V5).
struct AtomIgpV5 {
  uint32_t lclock_freq = 0;
  uint32_t boot_req_display_vector = 0, other_display_misc = 0;
  uint8_t htc_tmp_limit = 0, tj_offset = 0;
  uint32_t ddi_slot_config[4] = {};
  uint32_t csr_m3_arb_default[kCsrM3ArbEntries] = {}, csr_m3_arb_uvd[kCsrM3ArbEntries] = {}, csr_m3_arb_fs3d[kCsrM3ArbEntries] = {};
};

// crev 6-10: the Fusion APUs (Sumo/Llano, Trinity, Kaveri, Kabini/Mullins, Carrizo).
struct AtomFusionInfo {
  AtomClkVoltage dispclk_voltage[kDispClkVoltageLevels];   // crev 6-9
  AtomClkVoltage dispclk_voltage5;                          // crev 8: s5thDISPCLK_Voltage
  uint32_t dispclk_mapping_count = 0;                       // crev 9, 10: kDispClkVoltageMappingV2 entries
  AtomClkVoltage dispclk_mapping[kDispClkVoltageMappingV2];
  uint32_t boot_req_display_vector = 0;
  uint32_t other_display_misc = 0;          // ulOtherDisplayMisc (6, 7) / ulVBIOSMisc (8+)
  uint32_t gpu_cap_info = 0;
  uint32_t sb_mmio_base = 0;                // crev 6, 7
  uint32_t disp_clk2_freq = 0;              // crev 8+
  uint16_t requested_pwm_freq_hz = 0;
  uint8_t htc_tmp_limit = 0, htc_hyst_limit = 0;   // raw (Kaveri's drivers take 203 / 5 for 0)
  uint32_t min_engine_clock_10khz = 0;      // crev 6, 7
  uint16_t ext_disp_conn_info_offset = 0;
  uint16_t panel_refresh_rate_range = 0;
  uint32_t csr_m3_arb_default[kCsrM3ArbEntries] = {}, csr_m3_arb_uvd[kCsrM3ArbEntries] = {}, csr_m3_arb_fs3d[kCsrM3ArbEntries] = {};  // crev 6
  bool has_tdp_config = false;              // crev 7+
  uint8_t ctdp_enable = 0;
  uint16_t ctdp_value = 0, tdp_value = 0;
  uint32_t available_sclk_count = 0;        // crev 6-9: kAvailableSclkLevels; crev 10 has none
  AtomAvailableSclk available_sclk[kAvailableSclkLevels];
  uint32_t gmc_restore_reset_time = 0;
  uint32_t minimum_nclk = 0;                // crev 6, 7
  uint32_t idle_nclk = 0;
  uint32_t ddr_dll_power_up_time = 0, ddr_pll_power_up_time = 0;
  uint16_t pcie_clk_ss_percentage = 0, pcie_clk_ss_type = 0;
  uint16_t lvds_ss_percentage = 0, lvds_ss_rate_10hz = 0, hdmi_ss_percentage = 0, hdmi_ss_rate_10hz = 0;
  uint16_t dvi_ss_percentage = 0, dvi_ss_rate_10hz = 0;
  // crev 6, 7: SCLK DPM boost.
  uint32_t sclk_dpm_boost_margin = 0, sclk_dpm_throttle_margin = 0;
  uint16_t sclk_dpm_tdp_limit_pg = 0, sclk_dpm_tdp_limit_boost = 0;
  uint32_t boost_engine_clock_10khz = 0;
  uint8_t boost_vid_2bit = 0, enable_boost = 0;
  uint16_t gnb_tdp_limit = 0;
  uint16_t max_lvds_pclk_single_link = 0;
  uint8_t lvds_misc = 0;
  // crev 7+: LVDS sequencing in 4 ms units, the backlight floor, the LCD bit depth.
  bool has_lvds_sequence = false;
  uint8_t travis_lvds_vol_adjust = 0;
  uint8_t lvds_pwr_on_digon_to_de = 0, lvds_pwr_on_de_to_vary_bl = 0, lvds_pwr_off_vary_bl_to_de = 0, lvds_pwr_off_de_to_digon = 0;
  uint8_t lvds_off_to_on_delay = 0, lvds_pwr_on_vary_bl_to_blon = 0, lvds_pwr_off_blon_to_vary_bl = 0;
  uint8_t min_allowed_bl_level = 0;
  uint32_t lcd_bit_depth_control = 0;
  // NB P-states: crev 6 has the voltages of P0/P1 only; crev 7 four voltages and the clocks; crev 8+ the voltage array; crev 10 two memclks.
  uint32_t nb_pstate_count = 0;             // entries of the clocks below (0 on crev 6)
  uint32_t nb_pstate_memclk_count = 0;
  uint32_t nb_pstate_memclk_10khz[kNbPStates] = {};
  uint32_t nb_pstate_nclk_10khz[kNbPStates] = {};
  uint32_t nb_pstate_voltage_count = 0;
  uint16_t nb_pstate_voltage[kNbPStates] = {};
  uint8_t nb_dpm_enable = 0;                // crev 7
  uint8_t dpm_vclk_fid[4] = {}, dpm_dclk_fid[4] = {};   // crev 7
  uint32_t psp_version = 0;                 // crev 8+
  uint8_t edp_v1_4_vs_mode = 0;             // crev 9, 10
  // crev 9: the external HDMI redriver.
  bool has_ext_hdmi_redriver = false;
  uint8_t ext_hdmi_redriver_slave_8bit = 0, ext_hdmi_redriver_reg_count = 0;
  AtomRetimerPair ext_hdmi_redriver_regs[kExtHdmiRedriverRegs];
  char vbios_message[kVbiosMessageBytes + 1] = {};   // crev 7+: strVBIOSMsg, NUL-terminated
  bool has_ext_display = false;
  AtomExtDisplayInfo ext_display;
};

struct AtomLegacyIntegratedInfo {
  uint8_t crev = 0;
  uint32_t boot_engine_clock_10khz = 0;     // ulBootUpEngineClock (every revision)
  uint32_t boot_uma_clock_10khz = 0;        // ulBootUpUMAClock (2, 5, 6+); crev 1 has none
  uint32_t dentist_vco_freq = 0;            // 5, 6+
  uint32_t system_config = 0;               // 2, 5, 6+
  uint32_t cpu_cap_info = 0;                // 2, 5, 6+
  uint8_t memory_type = 0;
  uint8_t uma_channel_number = 0;           // 2, 5, 6+
  uint16_t max_nb_voltage = 0, min_nb_voltage = 0;   // 1, 2, 5
  uint16_t boot_nb_voltage = 0;             // 2, 5, 6+
  AtomIgpV1 v1;                             // crev 1
  AtomIgpV2 v2;                             // crev 2
  AtomIgpV5 v5;                             // crev 5
  AtomFusionInfo fusion;                    // crev 6-10
};

// Reads master data 30 of a legacy image: frev 1, crev 1, 2, 5, 6, 7, 8, 9 or 10. Fields beyond a short declared size read as 0, and the
// arrays and sub-structures they cut are absent. TableMissing, BadRevision (frev 2, or a crev with no layout: 3, 4, 11+), TableMalformed
// (shorter than ulBootUpEngineClock).
[[nodiscard]] AtomError read_legacy_integrated_info(const AmdAtomImage& image, AtomLegacyIntegratedInfo* info);

// RS780 PWM: bit 15 of the cycle count inverts the waveform; bits 14:0 are the count.
constexpr bool nb_pwm_inverted(uint16_t cycles) { return (cycles & 0x8000u) != 0; }
// The NB voltage-control mode bit of crev 2's ulSystemConfig: set = PWM, clear = GPIO (R600R700.Dpm.md 6.1).
constexpr bool nb_voltage_by_pwm(uint32_t system_config) { return (system_config & 0x4u) != 0; }
// Kaveri: NB DPM present (ulSystemConfig bit 3) and DFS bypass allowed (ulGPUCapInfo 0x10, SYS_INFO_GPUCAPS__ENABLE_DFS_BYPASS).
constexpr bool nb_dpm_present(uint32_t system_config) { return (system_config & 0x8u) != 0; }
constexpr bool dfs_bypass_allowed(uint32_t gpu_cap_info) { return (gpu_cap_info & 0x10u) != 0; }

}  // namespace hardware::amd_atom
