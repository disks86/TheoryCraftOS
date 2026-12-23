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

// DMUB boot options and firmware-version rules (docs/Hardware/AMD/DisplayCore.md 8.1, 8.2, 16) and the ring commands and outbox1
// notifications a display driver uses first (DisplayCore.DmubInterface.md): OUTBOX1_ENABLE, QUERY_FEATURE_CAPS and its reply,
// DP_AUX_ACCESS, the DP AUX reply and the DP HPD notification. Pure functions over 64-byte slots; AmdDisplayDmub sends and reads them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

inline constexpr uint32_t kDmubOptionDpiaHpdIntEnableSupported = 1u << 15;
inline constexpr uint32_t kDmubOptionIpsPgDisable = 1u << 19;
inline constexpr uint8_t kDmubCmdQueryFeatureCaps = 6;
inline constexpr uint8_t kDmubCmdDpAuxAccess = 70;

// The firmware version word: major << 24 | minor << 16 | revision << 8 (the low byte is not named in the sources).
[[nodiscard]] constexpr uint32_t dmub_firmware_version(uint8_t major, uint8_t minor, uint8_t revision) {
  return uint32_t(major) << 24 | uint32_t(minor) << 16 | uint32_t(revision) << 8;
}

// What the platform decides (DPIA/USB4, power features); the per-version options are added by dmub_boot_options.
struct DmubBootChoices {
  bool skip_phy_init_panel_sequence = false, z10_disable = false, enable_dpia = false, dpia_supported = false;
  bool power_optimization = false, usb4_cm_version = false, dpia_hpd_int_enable_supported = false, ips_pg_disable = false;
  uint8_t ips_disable = 0;   // 3 bits
  bool override_hbr3_pll_vco = false, disable_dpia_bw_allocation = false;
};
// DMCUB_SCRATCH14 for this part: the choices plus sel_mux_phy_c_d_phy_f_g on Yellow Carp B0 (DCN31B), lower_hbr3_phy_ssc on DCN 3.5,
// 3.5.1, 3.6, 4.2 and 4.2.1, and there ips_sequential_ono when external_rev_id > 0x10. False for ips_disable above 7.
[[nodiscard]] bool dmub_boot_options(const AmdDisplayIdentity& identity, const DmubBootChoices& choices, uint32_t* options);

// Section 16: DCN 3.1.2/3.1.3 with firmware 4.0.0..4.0.58 and DCN 3.1.4 with 4.0.0..8.0.15 get the p-state sanity checks.
[[nodiscard]] bool dmub_needs_pstate_sanity_checks(AmdDisplayVersion version, uint32_t firmware_version);
// 8.2: PSR selective update needs firmware 4.0.59 or later on DCN 3.1 (every 3.1.x). True where no firmware floor applies (whether the
// panel and the part support PSR-SU at all is the PSR code's question).
[[nodiscard]] bool dmub_psr_su_firmware_ok(AmdDisplayVersion version, uint32_t firmware_version);
// Section 16: DCN 2.1 uses its DMCU (not the DMCUB) for PSR/ABM only with DMCUB firmware 0, 0x1 or 0x01000000.
[[nodiscard]] bool dcn21_uses_dmcu(uint32_t dmcub_firmware_version);

// Ring commands into a 64-byte slot (zero-filled first). False when the slot is short or an argument is out of range.
[[nodiscard]] bool dmub_build_outbox1_enable(ByteView command64, bool enable);
[[nodiscard]] bool dmub_build_query_feature_caps(ByteView command64);

struct DmubFeatureCaps {
  uint8_t psr = 0, fw_assisted_mclk_switch_ver = 0, subvp_psr_support = 0, gecc_enable = 0, replay_supported = 0;
  uint8_t abm_aux_backlight_support = 0, lsdma_support_in_dmu = 0;
};
// The QUERY_FEATURE_CAPS slot as the firmware left it. False when it is not that command's reply.
[[nodiscard]] bool dmub_parse_feature_caps(ConstByteView reply64, DmubFeatureCaps* caps);

enum class DmubAuxChannel : uint8_t { LegacyDdc = 0, Dpia = 1 };
// dp_aux_request_action: the native/I2C request code in the high nibble with MOT 0x40.
inline constexpr uint8_t kDmubAuxI2cWrite = 0x00, kDmubAuxI2cRead = 0x10, kDmubAuxI2cStatus = 0x20, kDmubAuxMot = 0x40;
inline constexpr uint8_t kDmubAuxDpcdWrite = 0x80, kDmubAuxDpcdRead = 0x90;
struct DmubAuxAccess {
  uint8_t instance = 0;
  bool manual_acquire_release = false, sw_crc = false;
  uint16_t timeout = 0;
  DmubAuxChannel channel = DmubAuxChannel::LegacyDdc;
  bool i2c_over_aux = false;
  uint8_t action = kDmubAuxDpcdRead;
  uint8_t length = 0;             // at most 16
  uint32_t address = 0;
  ConstByteView data;             // a write's bytes (length of them)
};
[[nodiscard]] bool dmub_build_dp_aux_access(ByteView command64, const DmubAuxAccess& access);

// aux_return_code_type.
enum class DmubAuxResult : uint8_t { Success = 0, Unknown = 1, InvalidReply = 2, Timeout = 3, HpdDisconnect = 4, EngineAcquire = 5, InvalidOperation = 6, ProtocolError = 7 };
enum class DmubHpdType : uint8_t { Hpd = 0, Irq = 1, None = 2 };

// One outbox1 notification.
struct DmubNotification {
  enum class Kind : uint8_t { Null, AuxReply, HpdNotify, Other } kind = Kind::Null;
  uint8_t type = 0;               // the raw header type
  // AuxReply
  uint32_t handle = 0;
  uint8_t instance = 0;
  DmubAuxResult result = DmubAuxResult::Success;
  uint8_t reply_command = 0, reply_length = 0;
  uint8_t reply_data[16] = {};
  // HpdNotify
  DmubHpdType hpd_type = DmubHpdType::Hpd;
  bool plugged = false;
};
// False for a short slot or a malformed notification (length above 16, unknown result or HPD codes).
[[nodiscard]] bool dmub_parse_notification(ConstByteView slot64, DmubNotification* out);

}  // namespace hardware::amd_display
