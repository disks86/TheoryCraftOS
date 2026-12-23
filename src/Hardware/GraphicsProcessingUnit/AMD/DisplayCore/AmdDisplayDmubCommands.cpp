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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmubCommands.hpp"

namespace hardware::amd_display {

namespace {

using V = AmdDisplayVersion;

constexpr uint32_t kOutbox1EnablePayload = 4;        // dmub_rb_cmd_outbox1_enable: 8 bytes
constexpr uint32_t kQueryFeatureCapsPayload = 14;    // dmub_rb_cmd_query_feature_caps: 18 bytes
constexpr uint32_t kDpAuxAccessPayload = 36;         // dmub_rb_cmd_dp_aux_access: 40 bytes
constexpr uint32_t kMaxAuxBytes = 16;

void put_le32(ByteView out, uint64_t offset, uint32_t value) {
  out[offset] = uint8_t(value);
  out[offset + 1] = uint8_t(value >> 8);
  out[offset + 2] = uint8_t(value >> 16);
  out[offset + 3] = uint8_t(value >> 24);
}
uint32_t get_le32(ConstByteView in, uint64_t offset) {
  return uint32_t(in[offset]) | uint32_t(in[offset + 1]) << 8 | uint32_t(in[offset + 2]) << 16 | uint32_t(in[offset + 3]) << 24;
}

}  // namespace

bool dmub_boot_options(const AmdDisplayIdentity& identity, const DmubBootChoices& c, uint32_t* options) {
  if (c.ips_disable > 7) [[unlikely]] return false;
  uint32_t o = 0;
  o |= c.skip_phy_init_panel_sequence ? kDmubOptionSkipPhyInitPanelSequence : 0;
  o |= c.z10_disable ? kDmubOptionZ10Disable : 0;
  o |= c.enable_dpia ? kDmubOptionEnableDpia : 0;
  o |= c.dpia_supported ? kDmubOptionDpiaSupported : 0;
  o |= c.power_optimization ? kDmubOptionPowerOptimization : 0;
  o |= c.usb4_cm_version ? kDmubOptionUsb4CmVersion : 0;
  o |= c.dpia_hpd_int_enable_supported ? kDmubOptionDpiaHpdIntEnableSupported : 0;
  o |= c.ips_pg_disable ? kDmubOptionIpsPgDisable : 0;
  o |= uint32_t(c.ips_disable) << kDmubOptionIpsDisableShift;
  o |= c.override_hbr3_pll_vco ? kDmubOptionOverrideHbr3PllVco : 0;
  o |= c.disable_dpia_bw_allocation ? kDmubOptionDisableDpiaBwAllocation : 0;
  if (identity.version == V::Dcn31 && identity.yellow_carp_b0) o |= kDmubOptionSelMuxPhyCdToFg;
  const V v = identity.version;
  if (v == V::Dcn35 || v == V::Dcn351 || v == V::Dcn36 || v == V::Dcn42 || v == V::Dcn421) {
    o |= kDmubOptionLowerHbr3PhySsc;
    if (identity.internal_revision > 0x10) o |= kDmubOptionIpsSequentialOno;
  }
  *options = o;
  return true;
}

bool dmub_needs_pstate_sanity_checks(AmdDisplayVersion version, uint32_t firmware_version) {
  const uint32_t first = dmub_firmware_version(4, 0, 0);
  if (version == V::Dcn31) return firmware_version >= first && firmware_version <= dmub_firmware_version(4, 0, 58) + 0xFF;
  if (version == V::Dcn314) return firmware_version >= first && firmware_version <= dmub_firmware_version(8, 0, 15) + 0xFF;
  return false;
}

bool dmub_psr_su_firmware_ok(AmdDisplayVersion version, uint32_t firmware_version) {
  if (amd_dcn_group(version) == AmdDcnGroup::Dcn31) return firmware_version >= dmub_firmware_version(4, 0, 59);
  return true;   // the document places a firmware floor on DCN 3.1 only
}

bool dcn21_uses_dmcu(uint32_t v) { return v == 0 || v == 0x1 || v == 0x01000000; }

bool dmub_build_outbox1_enable(ByteView command64, bool enable) {
  if (command64.size() < kDmubCommandBytes) [[unlikely]] return false;
  command64.fill(0);
  put_le32(command64, 0, dmub_command_header(kDmubCmdOutbox1Enable, 0, kOutbox1EnablePayload));
  put_le32(command64, 4, enable ? 1 : 0);
  return true;
}

bool dmub_build_query_feature_caps(ByteView command64) {
  if (command64.size() < kDmubCommandBytes) [[unlikely]] return false;
  command64.fill(0);
  put_le32(command64, 0, dmub_command_header(kDmubCmdQueryFeatureCaps, 0, kQueryFeatureCapsPayload));
  return true;
}

bool dmub_parse_feature_caps(ConstByteView reply64, DmubFeatureCaps* caps) {
  if (reply64.size() < 4 + kQueryFeatureCapsPayload) [[unlikely]] return false;
  if (reply64[0] != kDmubCmdQueryFeatureCaps) [[unlikely]] return false;
  const ConstByteView d = reply64.subview(4, kQueryFeatureCapsPayload);
  caps->psr = d[0x0];
  caps->fw_assisted_mclk_switch_ver = d[0x1];
  caps->subvp_psr_support = d[0x6];
  caps->gecc_enable = d[0x7];
  caps->replay_supported = d[0x8];
  caps->abm_aux_backlight_support = d[0xC];
  caps->lsdma_support_in_dmu = d[0xD];
  return true;
}

bool dmub_build_dp_aux_access(ByteView command64, const DmubAuxAccess& a) {
  if (command64.size() < kDmubCommandBytes) [[unlikely]] return false;
  if (a.length > kMaxAuxBytes || a.address > 0xFFFFF) [[unlikely]] return false;
  const bool write = a.action == kDmubAuxDpcdWrite || (a.action & uint8_t(~kDmubAuxMot)) == kDmubAuxI2cWrite;
  switch (a.action) {
    case kDmubAuxI2cWrite: case kDmubAuxI2cRead: case kDmubAuxI2cStatus:
    case kDmubAuxI2cWrite | kDmubAuxMot: case kDmubAuxI2cRead | kDmubAuxMot: case kDmubAuxI2cStatus | kDmubAuxMot:
      if (!a.i2c_over_aux) [[unlikely]] return false;
      break;
    case kDmubAuxDpcdWrite: case kDmubAuxDpcdRead:
      if (a.i2c_over_aux) [[unlikely]] return false;
      break;
    default:
      return false;
  }
  if (write ? a.data.size() != a.length : a.data.size() != 0) [[unlikely]] return false;
  command64.fill(0);
  put_le32(command64, 0, dmub_command_header(kDmubCmdDpAuxAccess, 0, kDpAuxAccessPayload));
  ByteView c = command64.subview(4, kDpAuxAccessPayload);
  c[0x0] = a.instance;
  c[0x1] = a.manual_acquire_release;
  c[0x2] = a.sw_crc;
  c[0x4] = uint8_t(a.timeout);
  c[0x5] = uint8_t(a.timeout >> 8);
  put_le32(c, 0x8, uint32_t(a.channel));
  ByteView p = c.subview(0xC, 24);
  p[0x0] = a.i2c_over_aux;
  p[0x1] = a.action;
  p[0x2] = a.length;
  put_le32(p, 0x4, a.address);
  return p.subview(0x8, a.data.size()).copy_from(a.data);
}

bool dmub_parse_notification(ConstByteView slot64, DmubNotification* out) {
  if (slot64.size() < kDmubCommandBytes) [[unlikely]] return false;
  *out = DmubNotification{};
  out->type = slot64[0];
  switch (slot64[0]) {
    case kDmubOutNull:
      out->kind = DmubNotification::Kind::Null;
      return true;
    case kDmubOutDpAuxReply: {
      out->kind = DmubNotification::Kind::AuxReply;
      out->handle = get_le32(slot64, 0x4);
      out->instance = slot64[0x8];
      if (slot64[0x9] > uint8_t(DmubAuxResult::ProtocolError)) [[unlikely]] return false;
      out->result = DmubAuxResult(slot64[0x9]);
      out->reply_command = slot64[0xC];
      out->reply_length = slot64[0xD];
      if (out->reply_length > kMaxAuxBytes) [[unlikely]] return false;
      for (uint32_t i = 0; i < out->reply_length; ++i) out->reply_data[i] = slot64[0x10 + i];
      return true;
    }
    case kDmubOutDpHpdNotify:
      out->kind = DmubNotification::Kind::HpdNotify;
      out->instance = slot64[0x4];
      if (slot64[0x5] > uint8_t(DmubHpdType::None) || slot64[0x6] > 1) [[unlikely]] return false;
      out->hpd_type = DmubHpdType(slot64[0x5]);
      out->plugged = slot64[0x6] == 1;
      return true;
    default:
      out->kind = DmubNotification::Kind::Other;   // a notification this driver does not handle yet: the caller skips it
      return true;
  }
}

}  // namespace hardware::amd_display
