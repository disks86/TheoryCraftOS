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

// The DMUB ring commands of the eDP panel (docs/Hardware/AMD/DisplayCore.md 12.10, "DCN 2.1+: the same through DMUB ABM commands", and
// the layouts of DisplayCore.DmubInterface.md): DMUB_CMD__ABM (init config, set pipe, set backlight, set level, ambient level, PWM
// fraction, pause, query caps with its reply, set event), DMUB_CMD__PANEL_CNTL (hardware init and the backlight query with its reply)
// and DMUB_CMD__VBIOS / LVTMA_CONTROL (panel power through the firmware). Pure functions over 64-byte slots; AmdDisplayDmub sends them.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

inline constexpr uint8_t kDmubCmdAbm = 66;
inline constexpr uint8_t kDmubCmdPanelCntl = 74;
inline constexpr uint8_t kDmubCmdVbios = 128;
inline constexpr uint8_t kDmubVbiosLvtmaControl = 15;
inline constexpr uint8_t kDmubAbmControlVersion1 = 1;   // DMUB_CMD_ABM_CONTROL_VERSION_1, the `version` of the ABM commands

// dmub_cmd_abm_type.
enum class DmubAbmCommand : uint8_t {
  InitConfig = 0, SetPipe = 1, SetBacklight = 2, SetLevel = 3, SetAmbientLevel = 4, SetPwmFrac = 5, Pause = 6, SaveRestore = 7,
  QueryCaps = 8, SetEvent = 9, GetAceCurve = 10, GetHistogramData = 11,
};
// set_pipe_option (SET_ABM_PIPE_*).
enum class DmubAbmPipeOption : uint8_t { GraduallyDisable = 0, Normal = 1, ImmediateKeepGainDisable = 254, ImmediatelyDisable = 255 };
// dmub_backlight_control_type.
enum class DmubBacklightControl : uint32_t { Pwm = 0, VesaAux = 1, AmdAux = 2 };
// dmub_cmd_panel_cntl_type.
enum class DmubPanelCntlCommand : uint8_t { HwInit = 0, QueryBacklightInfo = 1 };
// uc_pwr_action of LVTMA_CONTROL: the AtomBios transmitter actions (AtomBios.Constants.md ATOM_TRANSMITTER_ACTION_*).
enum class DmubLvtmaAction : uint8_t { BacklightOff = 2, BacklightOn = 3, PowerOn = 12, PowerOff = 13 };

inline constexpr uint32_t kDmubAbmConfigTableBytes = 248;   // struct abm_config_table

struct DmubAbmSetPipe {
  uint8_t otg_instance = 0, panel_instance = 0;
  DmubAbmPipeOption option = DmubAbmPipeOption::Normal;
  uint8_t ramping_boundary = 0;
  uint8_t pwrseq_instance = 0;
};
struct DmubAbmSetBacklight {
  uint32_t frame_ramp = 0;
  uint32_t user_level = 0;       // 16.16 fraction of full (at most 0x10000)
  uint8_t panel_mask = 1;        // bit n = panel instance n; at least one
  uint8_t aux_instance = 0;
  DmubBacklightControl control = DmubBacklightControl::Pwm;
  uint32_t min_luminance = 0, max_luminance = 0;     // AUX backlight: millinits
  uint32_t min_backlight_pwm = 0, max_backlight_pwm = 0;
};

// False when the slot is short or an argument is out of range (empty panel mask, a level above 1.0, an unknown option).
[[nodiscard]] bool dmub_build_abm_set_pipe(ByteView command64, const DmubAbmSetPipe& pipe);
[[nodiscard]] bool dmub_build_abm_set_backlight(ByteView command64, const DmubAbmSetBacklight& backlight);
// SET_LEVEL (`value` = ABM level), SET_AMBIENT_LEVEL (lux), SET_PWM_FRAC (0/1); each with the control version and the panel mask.
[[nodiscard]] bool dmub_build_abm_set_level(ByteView command64, uint32_t level, uint8_t panel_mask);
[[nodiscard]] bool dmub_build_abm_set_ambient_level(ByteView command64, uint32_t lux, uint8_t panel_mask);
[[nodiscard]] bool dmub_build_abm_set_pwm_frac(ByteView command64, bool fractional, uint8_t panel_mask);
// SET_EVENT: the variable-backlight scaling strength mapping and its enable.
[[nodiscard]] bool dmub_build_abm_set_event(ByteView command64, uint32_t scaling_strength_mapping, bool scaling_enable, uint8_t panel_mask);
[[nodiscard]] bool dmub_build_abm_pause(ByteView command64, uint8_t panel_mask, uint8_t otg_instance, bool pause);
// INIT_CONFIG: the ABM configuration table at `address` (the DMUB-visible address of a buffer holding abm_config_table), `bytes` long.
[[nodiscard]] bool dmub_build_abm_init_config(ByteView command64, uint64_t address, uint16_t bytes, uint8_t panel_mask);
[[nodiscard]] bool dmub_build_abm_query_caps(ByteView command64, uint8_t panel_instance);

// struct fixed_pt_format and abm_caps of the QUERY_CAPS reply.
struct DmubFixedPointFormat {
  bool sign = false;
  uint8_t integer_bits = 0, fraction_bits = 0;
};
struct DmubAbmCaps {
  uint8_t num_hg_bins = 0, num_ace_segments = 0;
  DmubFixedPointFormat ace_thresholds, ace_offsets, ace_slopes;
};
inline constexpr uint8_t kDmubAbmMaxHgBins = 64;        // ABM_MAX_NUM_OF_HG_BINS
inline constexpr uint8_t kDmubAbmMaxAceSegments = 64;   // ABM_MAX_NUM_OF_ACE_SEGMENTS
// False when the slot is not an ABM QUERY_CAPS reply, its counts exceed ABM_MAX_NUM_OF_HG_BINS / ABM_MAX_NUM_OF_ACE_SEGMENTS, a sign
// byte is not 0/1, or a format has more than 32 bits.
[[nodiscard]] bool dmub_parse_abm_caps(ConstByteView reply64, DmubAbmCaps* software, DmubAbmCaps* hardware);

[[nodiscard]] bool dmub_build_panel_cntl(ByteView command64, DmubPanelCntlCommand command, uint32_t pwrseq_instance);
struct DmubPanelInfo {
  uint32_t pwrseq_instance = 0, current_backlight = 0, bl_pwm_cntl = 0, bl_pwm_period_cntl = 0, bl_pwm_ref_div1 = 0, bl_pwm_ref_div2 = 0;
  bool backlight_on = false, powered_on = false;
};
// The PANEL_CNTL slot as the firmware left it (both sub-commands return the data). False for another command.
[[nodiscard]] bool dmub_parse_panel_cntl(ConstByteView reply64, DmubPanelInfo* info);

// VBIOS LVTMA_CONTROL: switch the panel power or backlight of a sequencer; `bypass_wait` skips the firmware's panel delays.
[[nodiscard]] bool dmub_build_lvtma_control(ByteView command64, DmubLvtmaAction action, bool bypass_wait, uint8_t pwrseq_instance);

}  // namespace hardware::amd_display
