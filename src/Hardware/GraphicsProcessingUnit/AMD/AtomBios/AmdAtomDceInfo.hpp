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

// The atomfirmware display tables DC reads beyond displayobjectinfo (docs/Hardware/AMD/AtomBios.md 12.16, and the atomfirmware spread
// spectrum of 15.3 / 12.16):
//
//   - dce_info 4.1-4.5 (master data 27): display caps, boot display clock, the reference clocks by firmware_info revision, the DP/HDMI/DVI
//     spread, the latencies of 4.4/4.5 and the golden display settings (4.4 through dc_golden_table_offset, 4.5 inline);
//   - the spread-spectrum fields of smu_info 3.x (engine and GPU clock, WAFL/XGMI clock) and the per-signal spread DC takes for DP, HDMI,
//     DVI and XGMI by dce_info revision;
//   - integrated_info 1.11, 1.12, 2.1, 2.2, 2.3 (APUs): GPU/CPU caps, system config, the v11 LVDS/HDMI/DVI spread and panel sequencing,
//     extdispconninfo, the eDP tables of 2.x, the HDMI retimer sets;
//   - the HDMI retimer (TI SN65DP159) and redriver (Pericom PI3EQX1204) programming DC does on every HDMI stream enable, over an I2C bus
//     the caller provides (and an adapter over ProcessI2cChannelTransaction).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_atom {

// ---------------------------------------------------------------------------------------------------------------------------------------
// dce_info

// display_caps bits (dce_info_caps_def).
inline constexpr uint32_t kDceCapForceDisplayConnected = 0x02;
inline constexpr uint32_t kDceCapDisableDfpDpHbr2 = 0x04;
inline constexpr uint32_t kDceCapInterlacedTimings = 0x08;
inline constexpr uint32_t kDceCapLttprSupport = 0x20;
inline constexpr uint32_t kDceCapVbiosLttprTransparent = 0x40;

inline constexpr uint16_t kDefaultDceRefclk10khz = 2700;   // 27 MHz when dce_refclk_10khz is 0
inline constexpr uint32_t kGpioAuxControls = 6;

// The golden display settings: the AUX PHY and GPIO AUX control values DC writes.
struct AtomDcGolden {
  bool present = false;
  uint32_t aux_dphy_rx_control0 = 0, aux_dphy_tx_control = 0, aux_dphy_rx_control1 = 0;
  uint32_t gpio_aux_ctrl[kGpioAuxControls] = {};
};

struct AtomSignalSpread {
  uint16_t percentage = 0;      // 1/1000 % (dce_info percentage divider 1000)
  uint16_t rate_10hz = 0;
  uint8_t mode = 0;             // atom_spread_spectrum_mode: bit 0 centre spread, bit 1 external
};

struct AtomDceInfo {
  uint8_t crev = 0;             // 1-5 (frev 4)
  uint32_t display_caps = 0;
  uint32_t bootup_dispclk_10khz = 0;
  uint16_t dce_refclk_10khz = 0;          // raw; crystal() applies the 27 MHz default
  uint16_t i2c_engine_refclk_10khz = 0;
  uint16_t dpphy_refclk_10khz = 0;
  AtomSignalSpread dvi, hdmi, dp;
  uint8_t dfp_hardcode_mode_num = 0, dfp_hardcode_refreshrate = 0;   // 4.1: hardcode_mode_num, no refresh rate
  uint8_t vga_hardcode_mode_num = 0, vga_hardcode_refreshrate = 0;   // 4.2+
  uint16_t hw_chip_id = 0;                                            // 4.4+
  uint8_t dcnip_min_ver = 0, dcnip_max_ver = 0;                       // dceip_* on 4.1
  uint8_t max_disp_pipe_num = 0, max_vbios_active_disp_pipe_num = 0, max_ppll_num = 0, max_disp_phy_num = 0, max_aux_pairs = 0;
  uint8_t remote_display_config = 0;
  // 4.4 and 4.5.
  uint32_t dispclk_pll_vco_10khz = 0;
  uint32_t dp_ref_clk_10khz = 0;
  uint32_t max_mclk_chg_lat_100ns = 0, max_sr_exit_lat_100ns = 0, max_sr_enter_exit_lat_100ns = 0;
  AtomDcGolden golden;

  uint16_t crystal_10khz() const { return dce_refclk_10khz != 0 ? dce_refclk_10khz : kDefaultDceRefclk10khz; }
  bool force_display_connected() const { return (display_caps & kDceCapForceDisplayConnected) != 0; }
  bool dp_hbr2_disabled_on_dfp() const { return (display_caps & kDceCapDisableDfpDpHbr2) != 0; }
  bool interlace_allowed() const { return (display_caps & kDceCapInterlacedTimings) != 0; }
  bool lttpr_supported() const { return (display_caps & kDceCapLttprSupport) != 0; }
  bool lttpr_transparent_by_vbios() const { return (display_caps & kDceCapVbiosLttprTransparent) != 0; }
};

// Reads master data 27 (frev 4, crev 1-5). Fields a short declared size does not cover read as 0. For 4.4 the golden table is read when
// dc_golden_table_offset is non-zero and dc_golden_table_ver is 1, and its nine used dwords lie inside the image (otherwise it is absent);
// 4.5 carries the same values in the table. TableMissing / BadRevision / TableMalformed (shorter than the 4.1 fields up to dpphy_refclk).
[[nodiscard]] AtomError read_dce_info(const AmdAtomImage& image, AtomDceInfo* info);

// The display reference clocks by firmware_info revision (12.16 table).
struct AtomDisplayClocks {
  uint8_t firmware_info_crev = 0;
  uint8_t dce_info_crev = 0;
  uint16_t crystal_10khz = 0;             // dce_refclk_10khz, 27 MHz if 0
  uint16_t dpphy_refclk_10khz = 0;
  uint16_t i2c_engine_refclk_10khz = 0;
  uint32_t dispclk_pll_vco_10khz = 0;     // dce_info 4.4/4.5; 0 otherwise (firmware_info 3.1: getsmuclockinfo on SYSPLL0, the caller's)
  uint32_t smu_syspll3_0_vco_10khz = 0;   // smu_info 3.3+ (Vega20 takes the display VCO from SYSPLL3_0)
  uint32_t bootup_dcefclk_10khz = 0;      // smu_info 3.2, 3.3, 3.5 and 4.0: the default display engine clock (firmware_info 3.4)
};
// firmware_info 3.1-3.3 take any dce_info 4.x; 3.4 needs dce_info 4.4 or 4.5; 3.5 needs 4.5 (BadRevision otherwise, and for a firmware_info
// that is not frev 3 crev 1-5). smu_info is optional.
[[nodiscard]] AtomError read_display_clocks(const AmdAtomImage& image, AtomDisplayClocks* clocks);

// ---------------------------------------------------------------------------------------------------------------------------------------
// smu_info spread spectrum and the per-signal spread of 12.16

struct AtomSmuSpread {
  uint8_t crev = 0;                       // smu_info frev 3: 1-6 carry these fields; 4.0 has none of them
  uint16_t sclk_ss_percentage = 0, sclk_ss_rate_10hz = 0;
  uint8_t gpuclk_ss_mode = 0;
  uint16_t gpuclk_ss_percentage = 0, gpuclk_ss_rate_10hz = 0;
  bool has_wafl = false;                  // 3.3+
  uint8_t waflclk_ss_mode = 0;
  uint16_t waflclk_ss_percentage = 0;
};
// Reads the spread fields of master data 8. TableMissing, BadRevision (not frev 3 crev 1-6), TableMalformed (shorter than the GPU clock
// fields).
[[nodiscard]] AtomError read_smu_spread(const AmdAtomImage& image, AtomSmuSpread* ss);

enum class AtomFwSsSignal : uint8_t { Dvi, Hdmi, Dp, Xgmi };

// The spread DC uses for a signal (12.16 "Spread spectrum for DP, HDMI and DVI"), as an AtomSpreadSpectrum with percentage divider 1000,
// the rate in 10 Hz and `type` = the mode byte:
//   - DVI, HDMI: dce_info's own fields (every 4.x revision);
//   - DP: dce_info 4.1 its own fields; 4.2-4.4 smu_info's GPU clock spread; 4.5 integrated_info's GPU clock spread (no rate) when that
//     table exists, else dce_info's own fields;
//   - XGMI: smu_info 3.3+ WAFL clock spread (no rate).
// *found false when the source has a zero percentage (no spread) or does not exist (no smu_info for DP on 4.2-4.4).
[[nodiscard]] AtomError find_fw_display_ss(const AmdAtomImage& image, AtomFwSsSignal signal, bool* found, AtomSpreadSpectrum* ss);

// ---------------------------------------------------------------------------------------------------------------------------------------
// integrated_info (APUs)

inline constexpr uint32_t kExtDisplayPaths = 7;
inline constexpr uint32_t kRetimerSets = 4;          // dp0..dp3: DIG A-D
inline constexpr uint32_t kRetimerRegs = 9;
inline constexpr uint32_t kRetimer6gRegs = 3;
inline constexpr uint8_t kRetimerMaxIndex = 0x20;

// gpucapinfo / system_config bits DC uses.
inline constexpr uint32_t kGpuCapRetimerSettings = 0x20;   // the HDMI retimer sets are valid
inline constexpr uint32_t kSysConfigPciePowerGating = 0x1;
inline constexpr uint32_t kSysConfigDdrPllShutdown = 0x2;
inline constexpr uint32_t kSysConfigDdrPllPowerDown = 0x4;

// External chip codes: (caps & AMD_EXT_DISPLAY_PATH_CAPS__EXT_CHIP_MASK). DC compares against these; the older un-prefixed set of
// atomfirmware.h (0xE, 0x10, 0x12) is not recognised (no retimer or redriver programming), as in DC.
inline constexpr uint16_t kExtChipMask = 0x7E;
enum class AtomExtChip : uint8_t {
  None = 0,
  DpFixedVs = 0x2,
  Pi3eqx1204 = 0x4,         // HDMI 2.0 redriver
  DpEarly8b10bTps2 = 0x6,
  Sn65dp159 = 0x8,          // HDMI 2.0 retimer
  ParadePs175 = 0xC,
};

struct AtomExtDisplayPath {
  uint16_t device_tag = 0, device_acpi_enum = 0;
  uint16_t connector_object = 0;
  uint8_t aux_ddc_lut_index = 0, hpd_lut_index = 0;
  uint16_t ext_encoder_object = 0;
  uint8_t channel_mapping = 0, chpn_invert = 0;
  uint16_t caps = 0;
  uint8_t ext_chip_code() const { return static_cast<uint8_t>(caps & kExtChipMask); }
};

struct AtomExtDisplayInfo {
  uint8_t guid[16] = {};
  AtomExtDisplayPath paths[kExtDisplayPaths];
  uint8_t checksum = 0, stereo_pin_id = 0, remote_display_config = 0, edp_to_lvds_rx_id = 0;
  bool has_fix_dp_voltage_swing = false;  // integrated_info 2.2+ (12.16)
  uint8_t fix_dp_voltage_swing = 0;
  // The path whose connector object id is `connector_object` (DC matches the link's connector id); nullptr when none. 0 matches nothing.
  const AtomExtDisplayPath* find(uint16_t connector_object) const;
  // DC's link->chip_caps for a connector: the path's caps, 0 when no path names it.
  uint16_t chip_caps(uint16_t connector_object) const {
    const AtomExtDisplayPath* p = find(connector_object);
    return p ? p->caps : 0;
  }
};

// An external display connection info structure (atom_external_display_connection_info, the same layout as the legacy
// ATOM_EXTERNAL_DISPLAY_CONNECTION_INFO) at `offset` of a table reader. False (and *out unchanged) when the reader does not cover all 140
// bytes. `fix_swing` reads fixdpvoltageswing (12.16: integrated_info 2.2+; the legacy tables carry ucFixDPVoltageSwing at the same place).
[[nodiscard]] bool read_ext_display_connection(const AtomTableReader& table, uint32_t offset, bool fix_swing, AtomExtDisplayInfo* out);

struct AtomRetimerPair {
  uint8_t index = 0, value = 0;
};
struct AtomRetimerSet {
  uint8_t slave_address_8bit = 0;         // HdmiSlvAddr (the 7-bit address is >> 1)
  uint8_t reg_count = 0, reg6g_count = 0;  // raw counts as stored
  AtomRetimerPair regs[kRetimerRegs];
  AtomRetimerPair regs6g[kRetimer6gRegs];
  // 12.16 step 1: unusable when the address is 0, a count exceeds its array, or an index (within the counts) is above 0x20.
  bool usable() const;
};

// The DP/TMDS PHY tuning sets of integrated_info 1.11 (14 nm PHY layout), 1.12 and 2.1 (DCN PHY layout). The values are passed to the PHY
// unchanged; their meaning is the display unit's.
enum class AtomPhyTuningLayout : uint8_t { None, Phy14nm, Dcn };
enum AtomTmdsTuningSet : uint8_t { kTuningTmds, kTuningHdmiClk5, kTuningHdmiClk6, kTuningHdmiClk8, kTmdsTuningSets };
enum AtomDpTuningSet : uint8_t { kTuningRbr, kTuningHbr, kTuningHbr2, kTuningHbr3, kTuningEdp, kDpTuningSets };
inline constexpr uint32_t kDpTuningLevels = 10;

struct AtomTmdsTuning {
  bool present = false;
  uint32_t max_symclk_10khz = 0;
  uint8_t encoder_mode = 0, phy_sel = 0;
  // 14 nm layout.
  uint16_t margin_deemph = 0;
  uint8_t deemph_6db_4 = 0, boostadj = 0, tx_driver_fifty_ohms = 0, deemph_sel = 0;
  // DCN layout.
  uint8_t tx_eq_main = 0, tx_eq_pre = 0, tx_eq_post = 0, tx_vboost_lvl = 0;
};
struct AtomDpTuningLevel {
  uint8_t vs_pemph_level = 0;
  uint16_t margin_deemph = 0;                // 14 nm
  uint8_t deemph_6db_4 = 0, boostadj = 0;    // 14 nm
  uint8_t tx_eq_main = 0, tx_eq_pre = 0, tx_eq_post = 0, tx_vboost_lvl = 0;   // DCN
};
struct AtomDpTuning {
  bool present = false;
  uint8_t phy_sel = 0, version = 0;
  uint16_t table_size = 0;
  AtomDpTuningLevel levels[kDpTuningLevels];
};
struct AtomPhyTuning {
  AtomPhyTuningLayout layout = AtomPhyTuningLayout::None;
  // 1.11 names them dvi, hdmi, hdmi6g (at the 1.12 TMDS, CLK5, CLK8 offsets) and has no CLK6 set; its dp_tuningset sits where 1.12 has rbr.
  AtomTmdsTuning tmds[kTmdsTuningSets];
  AtomDpTuning dp[kDpTuningSets];
};

// The ISP camera data of integrated_info 1.11/1.12 (atom_camera_data), passed through for the camera unit.
struct AtomCameraData {
  uint32_t version_code = 0, crc = 0;
  struct Module {
    uint8_t id = 0;
    uint8_t name[8] = {};
    struct Timing { uint8_t profile_id = 0; uint32_t param = 0; } timing[6];
  } modules[3];
  uint8_t flashlight_id = 0;
  uint8_t flashlight_name[8] = {};
  uint16_t dphy_elec[3] = {};
};

struct AtomEdpInfo {
  uint16_t backlight_pwm_hz = 0, ss_percentage = 0, ss_rate_10hz = 0;
  uint8_t pwr_on_off_delay = 0, pwr_on_vary_bl_to_blon = 0, pwr_down_bloff_to_vary_bloff = 0;
  uint8_t panel_bpc = 0, bootup_bl_level = 0;
};

struct AtomIntegratedDisplay {
  uint8_t frev = 0, crev = 0;             // 1.11, 1.12, 2.1, 2.2, 2.3
  uint32_t vbios_misc = 0, gpucapinfo = 0, system_config = 0, cpucapinfo = 0;
  uint16_t gpuclk_ss_percentage = 0, gpuclk_ss_type = 0;
  uint16_t dpphy_override = 0;
  uint8_t memorytype = 0, umachannelnumber = 0;
  uint8_t htc_hyst_limit = 0, htc_tmp_limit = 0;
  // The v11 layout (1.11, 1.12).
  bool has_v11_panel = false;
  uint16_t lvds_ss_percentage = 0, lvds_ss_rate_10hz = 0, hdmi_ss_percentage = 0, hdmi_ss_rate_10hz = 0;
  uint16_t dvi_ss_percentage = 0, dvi_ss_rate_10hz = 0;
  uint16_t lvds_misc = 0, backlight_pwm_hz = 0;
  uint8_t pwr_on_digon_to_de = 0, pwr_on_de_to_vary_bl = 0, pwr_down_vary_bloff_to_de = 0, pwr_down_de_to_digoff = 0;
  uint8_t pwr_off_delay = 0, pwr_on_vary_bl_to_blon = 0, pwr_down_bloff_to_vary_bloff = 0, min_allowed_bl_level = 0;
  // 2.x.
  bool has_edp = false;
  AtomEdpInfo edp[2];
  // Every revision.
  bool has_ext_display = false;
  AtomExtDisplayInfo ext_display;
  // 1.11, 1.12, 2.1: the PHY tuning sets (each present when the declared size covers it).
  AtomPhyTuning phy_tuning;
  // 1.11, 1.12.
  bool has_camera = false;
  AtomCameraData camera;
  // 2.3.
  bool has_v23_ids = false;
  uint8_t gpu_package_id = 0;
  uint32_t cpuid = 0, vram_bit_width = 0;
  // 1.11, 1.12, 2.1.
  bool has_retimer_sets = false;
  AtomRetimerSet retimer[kRetimerSets];

  bool pcie_power_gating() const { return (system_config & kSysConfigPciePowerGating) != 0; }
  bool ddr_pll_shutdown() const { return (system_config & kSysConfigDdrPllShutdown) != 0; }
  bool ddr_pll_power_down() const { return (system_config & kSysConfigDdrPllPowerDown) != 0; }
  bool retimer_settings_valid() const { return (gpucapinfo & kGpuCapRetimerSettings) != 0; }
};

// Reads master data 30 of an atomfirmware image (frev 1 crev 11/12, frev 2 crev 1-3). A sub-structure the declared size does not cover
// is absent (its has_* flag false). TableMissing / BadRevision / TableMalformed (shorter than the common fields up to htc_tmp_limit).
[[nodiscard]] AtomError read_integrated_display(const AmdAtomImage& image, AtomIntegratedDisplay* info);

// ---------------------------------------------------------------------------------------------------------------------------------------
// HDMI retimer and redriver programming (12.16, DC link_dpms.c)

// The I2C bus of the connector's DDC line, as DC uses it for the external chip: two-byte register writes, one 16-byte buffer write, and a
// one-byte register read (a write of the index, then a read). Addresses are 7-bit.
class IAtomI2cBus {
 public:
  virtual ~IAtomI2cBus() = default;
  [[nodiscard]] virtual bool write(uint8_t address, ConstByteView data) = 0;
  [[nodiscard]] virtual bool read_register(uint8_t address, uint8_t index, uint8_t* value) = 0;
};

// An IAtomI2cBus over ProcessI2cChannelTransaction (12.7) on one line id.
class AtomHwI2cBus final : public IAtomI2cBus {
 public:
  AtomHwI2cBus(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t line_id)
      : interpreter_(&interpreter), image_(&image), line_id_(line_id) {}
  [[nodiscard]] bool write(uint8_t address, ConstByteView data) override;
  [[nodiscard]] bool read_register(uint8_t address, uint8_t index, uint8_t* value) override;
 private:
  AmdAtomInterpreter* interpreter_;   // non-owning, never null
  const AmdAtomImage* image_;         // non-owning, never null
  uint8_t line_id_;
};

inline constexpr uint8_t kRetimerDefaultSlave = 0xBA >> 1;
inline constexpr uint8_t kRedriverSlave = 0xF0 >> 1;
inline constexpr uint32_t kRedriverBufferBytes = 16;
inline constexpr uint32_t kHdmi6gThresholdKhz = 340000;

struct AtomHdmiChipRequest {
  uint16_t chip_caps = 0;                 // the path's caps (AtomExtDisplayInfo::chip_caps)
  uint8_t dig = 0;                        // the stream's DIG: 0-3 = A-D select dp0..dp3; others have no retimer set
  uint32_t tmds_clock_khz = 0;            // above 340 MHz: the 6G settings
  bool vga_640x480 = false;               // a 640 x 480 timing: the extra FF:01, 00:23, FF:00 writes
  const AtomIntegratedDisplay* integrated = nullptr;   // the retimer sets; nullptr = none (the default sequence)
};

enum class AtomHdmiChipAction : uint8_t { None, RetimerFromTable, RetimerDefault, Redriver };

// Programs the external chip of an HDMI stream: SN65DP159 (code 0x8) from the DIG's retimer set when gpucapinfo bit 0x20 is set and the set
// is usable, else the default sequence to slave 0xBA; PI3EQX1204 (code 0x4) one 16-byte buffer to 0xF0 (bytes 3-5 0x4E, byte 6 0x4E above
// 340 MHz else 0x4A); any other code nothing. Stops at the first failed I2C access (I2cFailed). For the stream disable DC passes a clock of
// 0 and no 640 x 480 flag. `action` receives what was done.
[[nodiscard]] AtomError program_hdmi_ext_chip(IAtomI2cBus& bus, const AtomHdmiChipRequest& request, AtomHdmiChipAction* action = nullptr);

}  // namespace hardware::amd_atom
