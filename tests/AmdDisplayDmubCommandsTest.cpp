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

// DMUB boot options per part, the firmware-version rules, the ring command layouts (OUTBOX1_ENABLE, QUERY_FEATURE_CAPS, DP_AUX_ACCESS)
// at the offsets of DisplayCore.DmubInterface.md, the outbox1 notification parser with truncated and corrupted slots, and the
// section 18 register probe.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmubCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayProbe.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using V = AmdDisplayVersion;
using S = AmdDisplayStatus;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

void test_boot_options() {
  uint32_t o = 0;
  DmubBootChoices c;
  CHECK(dmub_boot_options(ip(3, 2, 0), c, &o) && o == 0);
  c.dpia_supported = true; c.enable_dpia = true; c.ips_disable = 5; c.power_optimization = true;
  CHECK(dmub_boot_options(ip(3, 2, 0), c, &o) && o == ((1u << 9) | (1u << 7) | (5u << 20) | (1u << 11)));
  c.ips_disable = 8;
  CHECK(!dmub_boot_options(ip(3, 2, 0), c, &o));
  c = DmubBootChoices{};
  AmdDisplayIdentity yc = ip(3, 1, 2);
  CHECK(dmub_boot_options(yc, c, &o) && o == 0);
  yc.yellow_carp_b0 = true;
  CHECK(dmub_boot_options(yc, c, &o) && o == (1u << 10));
  AmdDisplayIdentity d35 = ip(3, 5, 0);
  d35.internal_revision = 0x10;
  CHECK(dmub_boot_options(d35, c, &o) && o == (1u << 25));
  d35.internal_revision = 0x11;
  CHECK(dmub_boot_options(d35, c, &o) && o == ((1u << 25) | (1u << 23)));
  AmdDisplayIdentity d421 = ip(4, 2, 1);
  d421.internal_revision = 0x40;
  CHECK(dmub_boot_options(d421, c, &o) && o == ((1u << 25) | (1u << 23)));
  CHECK(dmub_boot_options(ip(4, 1, 0), c, &o) && o == 0);
  c.dpia_hpd_int_enable_supported = true; c.ips_pg_disable = true;
  CHECK(dmub_boot_options(ip(4, 1, 0), c, &o) && o == ((1u << 15) | (1u << 19)));
}

void test_version_rules() {
  CHECK(dmub_firmware_version(4, 0, 59) == 0x04003B00);
  CHECK(dmub_needs_pstate_sanity_checks(V::Dcn31, dmub_firmware_version(4, 0, 0)));
  CHECK(dmub_needs_pstate_sanity_checks(V::Dcn31, dmub_firmware_version(4, 0, 58) | 0x7F));
  CHECK(!dmub_needs_pstate_sanity_checks(V::Dcn31, dmub_firmware_version(4, 0, 59)));
  CHECK(!dmub_needs_pstate_sanity_checks(V::Dcn31, dmub_firmware_version(3, 9, 0)));
  CHECK(dmub_needs_pstate_sanity_checks(V::Dcn314, dmub_firmware_version(8, 0, 15)));
  CHECK(!dmub_needs_pstate_sanity_checks(V::Dcn314, dmub_firmware_version(8, 0, 16)));
  CHECK(!dmub_needs_pstate_sanity_checks(V::Dcn315, dmub_firmware_version(4, 0, 1)));
  CHECK(!dmub_psr_su_firmware_ok(V::Dcn31, dmub_firmware_version(4, 0, 58)));
  CHECK(dmub_psr_su_firmware_ok(V::Dcn316, dmub_firmware_version(4, 0, 59)));
  CHECK(dmub_psr_su_firmware_ok(V::Dcn32, 0));
  CHECK(dcn21_uses_dmcu(0) && dcn21_uses_dmcu(1) && dcn21_uses_dmcu(0x01000000) && !dcn21_uses_dmcu(0x01010000));
}

void test_commands() {
  uint8_t slot[64];
  CHECK(dmub_build_outbox1_enable(ByteView(slot, 64), true));
  CHECK(slot[0] == 71 && slot[3] == 4 && le32(slot + 4) == 1 && slot[8] == 0);
  uint8_t small[32];
  CHECK(!dmub_build_outbox1_enable(ByteView(small, 32), true));
  CHECK(dmub_build_query_feature_caps(ByteView(slot, 64)) && slot[0] == 6 && slot[3] == 14 && le32(slot + 4) == 0);
  // The reply as the firmware leaves it.
  slot[4 + 0x0] = 1; slot[4 + 0x1] = 3; slot[4 + 0x6] = 1; slot[4 + 0x8] = 1; slot[4 + 0xC] = 1; slot[4 + 0xD] = 1;
  DmubFeatureCaps caps;
  CHECK(dmub_parse_feature_caps(ConstByteView(slot, 64), &caps));
  CHECK(caps.psr == 1 && caps.fw_assisted_mclk_switch_ver == 3 && caps.subvp_psr_support == 1 && caps.gecc_enable == 0);
  CHECK(caps.replay_supported == 1 && caps.abm_aux_backlight_support == 1 && caps.lsdma_support_in_dmu == 1);
  CHECK(!dmub_parse_feature_caps(ConstByteView(slot, 17), &caps));
  slot[0] = 7;
  CHECK(!dmub_parse_feature_caps(ConstByteView(slot, 64), &caps));

  // DP_AUX_ACCESS: a DPCD write of three bytes at 0x103 on AUX 2 over a DPIA.
  const uint8_t data[3] = {1, 2, 3};
  DmubAuxAccess a;
  a.instance = 2; a.timeout = 0x1234; a.channel = DmubAuxChannel::Dpia; a.action = kDmubAuxDpcdWrite; a.length = 3; a.address = 0x103;
  a.data = ConstByteView(data, 3);
  CHECK(dmub_build_dp_aux_access(ByteView(slot, 64), a));
  CHECK(slot[0] == 70 && slot[3] == 36);
  const uint8_t* c = slot + 4;
  CHECK(c[0] == 2 && c[1] == 0 && c[4] == 0x34 && c[5] == 0x12 && le32(c + 8) == 1);
  CHECK(c[0xC] == 0 && c[0xD] == 0x80 && c[0xE] == 3 && le32(c + 0x10) == 0x103 && c[0x14] == 1 && c[0x16] == 3 && c[0x17] == 0);
  // An I2C read with MOT: no data.
  a.data = ConstByteView(); a.i2c_over_aux = true; a.action = kDmubAuxI2cRead | kDmubAuxMot; a.length = 16; a.address = 0x50;
  CHECK(dmub_build_dp_aux_access(ByteView(slot, 64), a) && slot[4 + 0xD] == 0x50 && slot[4 + 0xC] == 1);
  // Refusals: too long, a read with data, a write with the wrong count, an unknown action, I2C action without the flag.
  a.length = 17;
  CHECK(!dmub_build_dp_aux_access(ByteView(slot, 64), a));
  a.length = 3; a.data = ConstByteView(data, 3);
  CHECK(!dmub_build_dp_aux_access(ByteView(slot, 64), a));
  a.action = kDmubAuxI2cWrite;
  a.data = ConstByteView(data, 2);
  CHECK(!dmub_build_dp_aux_access(ByteView(slot, 64), a));
  a.action = 0x30;
  CHECK(!dmub_build_dp_aux_access(ByteView(slot, 64), a));
  a.action = kDmubAuxI2cRead; a.i2c_over_aux = false; a.data = ConstByteView();
  CHECK(!dmub_build_dp_aux_access(ByteView(slot, 64), a));
  a.action = kDmubAuxDpcdRead; a.address = 0x100000;
  CHECK(!dmub_build_dp_aux_access(ByteView(slot, 64), a));
}

void test_notifications() {
  uint8_t slot[64] = {};
  DmubNotification n;
  CHECK(dmub_parse_notification(ConstByteView(slot, 64), &n) && n.kind == DmubNotification::Kind::Null);
  // AUX reply: handle, instance, result, then the reply data.
  slot[0] = 1;
  slot[4] = 0x78; slot[5] = 0x56; slot[6] = 0x34; slot[7] = 0x12;
  slot[8] = 3; slot[9] = 0;
  slot[0xC] = 0x00; slot[0xD] = 2; slot[0x10] = 0x12; slot[0x11] = 0x14;
  CHECK(dmub_parse_notification(ConstByteView(slot, 64), &n) && n.kind == DmubNotification::Kind::AuxReply);
  CHECK(n.handle == 0x12345678 && n.instance == 3 && n.result == DmubAuxResult::Success && n.reply_length == 2 && n.reply_data[1] == 0x14);
  slot[9] = 4;
  CHECK(dmub_parse_notification(ConstByteView(slot, 64), &n) && n.result == DmubAuxResult::HpdDisconnect);
  // Corrupted: an unknown result, a length past 16, a truncated slot.
  slot[9] = 8;
  CHECK(!dmub_parse_notification(ConstByteView(slot, 64), &n));
  slot[9] = 0; slot[0xD] = 17;
  CHECK(!dmub_parse_notification(ConstByteView(slot, 64), &n));
  CHECK(!dmub_parse_notification(ConstByteView(slot, 63), &n));
  // HPD notify.
  uint8_t hpd[64] = {2, 0, 0, 0, 4, 1, 1};
  CHECK(dmub_parse_notification(ConstByteView(hpd, 64), &n) && n.kind == DmubNotification::Kind::HpdNotify);
  CHECK(n.instance == 4 && n.hpd_type == DmubHpdType::Irq && n.plugged);
  hpd[5] = 3;
  CHECK(!dmub_parse_notification(ConstByteView(hpd, 64), &n));
  hpd[5] = 0; hpd[6] = 2;
  CHECK(!dmub_parse_notification(ConstByteView(hpd, 64), &n));
  // Every single-bit flip of a valid AUX reply either parses or is refused; nothing reads past the slot.
  uint8_t valid[64] = {1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 16};
  for (uint32_t bit = 0; bit < 64 * 8; ++bit) {
    uint8_t flipped[64];
    for (uint32_t i = 0; i < 64; ++i) flipped[i] = valid[i];
    flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
    DmubNotification m;
    if (dmub_parse_notification(ConstByteView(flipped, 64), &m) && m.kind == DmubNotification::Kind::AuxReply) CHECK(m.reply_length <= 16);
  }
  uint8_t other[64] = {9};
  CHECK(dmub_parse_notification(ConstByteView(other, 64), &n) && n.kind == DmubNotification::Kind::Other && n.type == 9);
}

void test_probe() {
  {
    const AmdDisplayIdentity id = ip(3, 2, 0);
    RegisterModel mmio{"dcn", 0x1000000};
    AmdDisplayRegisterMap map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id));
    uint64_t offset = 0;
    CHECK(map.offset(AmdDisplayReg::DmcubCntl, 0, &offset));
    mmio.poke(offset, 0x00000001);
    uint32_t value = 0;
    CHECK(amd_display_probe_registers(map, &value) == S::Ok && value == 1);
    mmio.set_dead(true);
    CHECK(amd_display_probe_registers(map, &value) == S::Failed && value == 0xFFFFFFFFu);
  }
  {
    // DCE 11.2 reads CRTC0's status.
    const AmdDisplayIdentity id = amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 0x50, 0x67DF);
    RegisterModel mmio{"dce", 0x1000000};
    AmdDisplayRegisterMap map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id));
    CHECK(amd_display_probe_registers(map) == S::Ok);
    uint64_t offset = 0;
    CHECK(map.offset(AmdDisplayReg::CrtcStatus, 0, &offset) && mmio.read_count(offset) == 1);
  }
}

}  // namespace

int main() {
  test_boot_options();
  test_version_rules();
  test_commands();
  test_notifications();
  test_probe();
  if (g_failed != 0) {
    printf("AmdDisplayDmubCommandsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayDmubCommandsTest: all passed\n");
  return 0;
}
