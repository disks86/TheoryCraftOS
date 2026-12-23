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

// Output enumeration (DisplayLegacy.md sections 1.3, 1.5, 8): the port straps read from the port registers of each platform family,
// and the list built from the capabilities, the fuses, the straps and the VBT child devices on Gen2 (DVO), Gen4 (SDVO), G4x (HDMI
// or SDVO on the shared registers, DP), Sandy Bridge (LVDS, CPU eDP, PCH ports, the CRT fuse), Valleyview (DSI, eDP on a DP port) and
// Haswell (DDI straps, DP/HDMI by the child's type, DDI A eDP, VGA through DDI E removed by DDI_A_4_LANES), the display-absent fuse,
// the VBT's denials, and the pins and AUX channels taken from the children.

#include <stdint.h>
#include <stdio.h>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyOutputs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbtTables.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

namespace {

void dump(const char* name, const OutputList& list) {
  printf("  %s:", name);
  for (const OutputInfo& o : list.view()) printf(" %s%c(pin %u aux %u)", output_kind_name(o.kind), 'A' + o.port, o.ddc_pin, o.aux_port);
  printf("\n");
}

const OutputInfo* find(const OutputList& list, OutputKind kind, uint8_t port) {
  for (const OutputInfo& o : list.view()) {
    if (o.kind == kind && o.port == port) return &o;
  }
  return nullptr;
}

OutputList enumerate(const Chip& chip, const Fuses& fuses, const PortStraps& straps, const VbtInfo& vbt) {
  return enumerate_outputs(chip, fused_capabilities(chip, fuses), fuses, straps, vbt);
}

VbtChild child(uint16_t type, uint8_t dvo_port, uint8_t ddc_pin = 0, uint8_t aux = 0) {
  VbtChild c;
  c.handle = 0x100;
  c.device_type = type;
  c.dvo_port = dvo_port;
  c.ddc_pin = ddc_pin;
  c.aux_channel = aux;
  return c;
}

void test_straps() {
  {
    Rig rig(Platform::SandyBridge, Pch::CougarPoint, true);
    rig.mmio.poke(0xE1180, 1u << 1);   // PCH_LVDS
    rig.mmio.poke(0x64000, 1u << 2);   // DP_A
    rig.mmio.poke(0xE1150, 1u << 2);   // PCH_HDMIC
    rig.mmio.poke(0xE4300, 1u << 2);   // PCH_DP_D
    rig.mmio.poke(0xE4100, 1u << 1);   // PCH_DP_B: another bit, not detected
    const PortStraps s = read_port_straps(rig.io);
    CHECK(s.lvds && s.dp[0] && !s.dp[1] && !s.dp[2] && s.dp[3]);
    CHECK(!s.hdmi[0] && s.hdmi[1] && !s.hdmi[2] && !s.sdvo[0] && !s.sdvo[1]);
  }
  {
    Rig rig(Platform::GM45, Pch::None, true);
    rig.mmio.poke(0x61140, 1u << 2);   // GEN3_SDVOB
    rig.mmio.poke(0x64200, 1u << 2);   // DP_C
    const PortStraps s = read_port_straps(rig.io);
    CHECK(s.sdvo[0] && !s.sdvo[1] && !s.dp[1] && s.dp[2] && !s.dp[3] && !s.lvds);
  }
  {
    Rig rig(Platform::I965G);
    rig.mmio.poke(0x61160, 1u << 2);   // GEN3_SDVOC
    rig.mmio.poke(0x64100, 1u << 2);   // DP_B does not exist before G4x: not read
    const PortStraps s = read_port_straps(rig.io);
    CHECK(!s.sdvo[0] && s.sdvo[1] && !s.dp[1]);
  }
  {
    Rig rig(Platform::Cherryview, Pch::None, true);
    rig.mmio.poke(0x1E116C, 1u << 2);  // CHV_HDMID
    rig.mmio.poke(0x1E4100, 1u << 2);  // VLV_DP_B
    const PortStraps s = read_port_straps(rig.io);
    CHECK(s.hdmi[2] && !s.hdmi[0] && s.dp[1] && !s.dp[3]);
  }
  {
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    rig.mmio.poke(0x64100, ~0u);       // DDI_BUF_CTL(B): presence is in the fuses, not here
    const PortStraps s = read_port_straps(rig.io);
    CHECK(!s.dp[1] && !s.hdmi[0]);
  }
}

void test_gen2_gen4() {
  {
    const Chip chip = make_chip(Platform::I830, Pch::None, true);
    const OutputList list = enumerate(chip, Fuses{}, PortStraps{}, vbt_defaults(Platform::I830));
    dump("i830", list);
    CHECK(list.has(OutputKind::Vga) && list.has(OutputKind::Dvo, 0) && list.has(OutputKind::Dvo, 1) && list.has(OutputKind::Dvo, 2));
    CHECK(!list.has(OutputKind::Sdvo) && !list.has(OutputKind::Hdmi) && !list.has(OutputKind::DisplayPort));
    CHECK(find(list, OutputKind::Vga, 0)->ddc_pin == 2 && find(list, OutputKind::Vga, 0)->output_bit == kOutputVga);
  }
  {
    const Chip chip = make_chip(Platform::I965G);
    PortStraps straps;
    straps.sdvo[0] = straps.sdvo[1] = true;
    VbtInfo vbt = vbt_defaults(Platform::I965G);
    vbt.int_crt_support = false;   // the VBT says there is no CRT
    const OutputList list = enumerate(chip, Fuses{}, straps, vbt);
    dump("i965G", list);
    CHECK(list.has(OutputKind::Sdvo, 1) && list.has(OutputKind::Sdvo, 2) && !list.has(OutputKind::Vga) && !list.has(OutputKind::Lvds));
    CHECK(find(list, OutputKind::Sdvo, 1)->ddc_pin == 5 && find(list, OutputKind::Sdvo, 2)->ddc_pin == 4);
    CHECK(!list.has(OutputKind::Dvo));
  }
}

void test_g4x() {
  const Chip chip = make_chip(Platform::GM45, Pch::None, true);
  PortStraps straps;
  straps.sdvo[0] = true;
  straps.sdvo[1] = true;
  straps.dp[1] = true;
  straps.dp[3] = true;
  VbtInfo vbt = vbt_defaults(Platform::GM45);
  {
    const OutputList list = enumerate(chip, Fuses{}, straps, vbt);
    dump("GM45", list);
    CHECK(list.has(OutputKind::Lvds) && list.has(OutputKind::Vga));
    CHECK(list.has(OutputKind::Hdmi, 1) && list.has(OutputKind::Hdmi, 2) && list.has(OutputKind::DisplayPort, 1) && list.has(OutputKind::DisplayPort, 3));
    CHECK(!list.has(OutputKind::Sdvo) && !list.has(OutputKind::Hdmi, 3) && !list.has(OutputKind::DisplayPort, 2));
    CHECK(find(list, OutputKind::Lvds, 0)->ddc_pin == 3 && find(list, OutputKind::DisplayPort, 1)->ddc_pin == 0);
  }
  {
    vbt.sdvo[0].valid = true;   // an SDVO chip on port B
    const OutputList list = enumerate(chip, Fuses{}, straps, vbt);
    CHECK(list.has(OutputKind::Sdvo, 1) && !list.has(OutputKind::Hdmi, 1) && list.has(OutputKind::Hdmi, 2));
  }
  {
    // A VBT child list without a panel: no LVDS. A TV child: the TV encoder.
    vbt.children[0] = child(vbt::kDeviceTypeHdmi, vbt::kDvoPortHdmic, 6);
    vbt.children[1] = child(vbt::kDeviceTypeIntTv, vbt::kDvoPortTv);
    vbt.child_count = 2;
    const OutputList list = enumerate(chip, Fuses{}, straps, vbt);
    dump("GM45 children", list);
    CHECK(!list.has(OutputKind::Lvds));
    const OutputInfo* hdmi = find(list, OutputKind::Hdmi, 2);
    CHECK(hdmi && hdmi->ddc_pin == 6 && hdmi->child == 0);
    vbt.children[2] = child(vbt::kDeviceTypeIntLfp, vbt::kDvoPortLvds);
    vbt.child_count = 3;
    CHECK(enumerate(chip, Fuses{}, straps, vbt).has(OutputKind::Lvds));
    vbt.int_lvds_support = false;
    CHECK(!enumerate(chip, Fuses{}, straps, vbt).has(OutputKind::Lvds));
  }
}

void test_sandy_bridge() {
  const Chip chip = make_chip(Platform::SandyBridge, Pch::CougarPoint, true);
  PortStraps straps;
  straps.lvds = true;
  straps.dp[0] = true;
  straps.hdmi[1] = true;
  straps.dp[3] = true;
  VbtInfo vbt = vbt_defaults(Platform::SandyBridge);
  {
    const OutputList list = enumerate(chip, Fuses{}, straps, vbt);
    dump("SNB", list);
    CHECK(list.has(OutputKind::Lvds) && list.has(OutputKind::Edp, 0) && list.has(OutputKind::Vga) && list.has(OutputKind::Hdmi, 2) &&
          list.has(OutputKind::DisplayPort, 3));
    CHECK(!list.has(OutputKind::Hdmi, 1) && !list.has(OutputKind::DisplayPort, 1) && !list.has(OutputKind::Tv) && !list.has(OutputKind::Sdvo));
    CHECK(list.outputs[0].kind == OutputKind::Lvds);   // the panel first
  }
  {
    Fuses fuses;
    fuses.crt_disabled = true;
    PortStraps no_lvds = straps;
    no_lvds.lvds = false;
    const OutputList list = enumerate(chip, fuses, no_lvds, vbt);
    CHECK(!list.has(OutputKind::Vga) && !list.has(OutputKind::Lvds) && list.has(OutputKind::Edp, 0));
  }
  {
    Fuses fuses;
    fuses.display_absent = true;
    CHECK(enumerate(chip, fuses, straps, vbt).count == 0);
  }
  {
    // A DP child on port D naming AUX C (code 0x20 = DP_AUX_C).
    vbt.children[0] = child(vbt::kDeviceTypeDp, vbt::kDvoPortDpd, 0, 0x20);
    vbt.children[1] = child(vbt::kDeviceTypeLfp, vbt::kDvoPortLvds);
    vbt.child_count = 2;
    const OutputList list = enumerate(chip, Fuses{}, straps, vbt);
    const OutputInfo* dp = find(list, OutputKind::DisplayPort, 3);
    CHECK(dp && dp->child == 0 && dp->aux_port == vbt.children[0].aux_port());
    CHECK(list.has(OutputKind::Lvds));
  }
}

void test_valleyview() {
  const Chip chip = make_chip(Platform::Valleyview, Pch::None, true);
  PortStraps straps;
  straps.dp[1] = true;
  straps.hdmi[0] = true;
  straps.dp[2] = true;
  VbtInfo vbt = vbt_defaults(Platform::Valleyview);
  vbt.children[0] = child(vbt::kDeviceTypeMipiOutput | vbt::kDeviceTypeInternalConnector, vbt::kDvoPortMipia);
  vbt.children[1] = child(vbt::kDeviceTypeEdp, vbt::kDvoPortDpc);
  vbt.child_count = 2;
  const OutputList list = enumerate(chip, Fuses{}, straps, vbt);
  dump("VLV", list);
  CHECK(list.has(OutputKind::Dsi, 0) && !list.has(OutputKind::Dsi, 2));
  CHECK(list.has(OutputKind::Edp, 2) && !list.has(OutputKind::DisplayPort, 2) && !list.has(OutputKind::Hdmi, 2));
  CHECK(list.has(OutputKind::DisplayPort, 1) && list.has(OutputKind::Hdmi, 1));
  CHECK(list.has(OutputKind::Vga) && !list.has(OutputKind::Lvds));   // VLV_ADPA (section 5.8); no LVDS
  CHECK(find(list, OutputKind::Dsi, 0)->child == 0 && find(list, OutputKind::Edp, 2)->child == 1);
}

void test_haswell() {
  const Chip chip = make_chip(Platform::Haswell, Pch::LynxPointH);
  Fuses fuses;
  fuses.ddi_b_present = fuses.ddi_c_present = fuses.ddi_d_present = true;
  VbtInfo vbt = vbt_defaults(Platform::Haswell);
  {
    const OutputList list = enumerate(chip, fuses, PortStraps{}, vbt);
    dump("HSW", list);
    for (uint8_t port = 1; port <= 3; ++port) {
      CHECK(list.has(OutputKind::DisplayPort, port) && list.has(OutputKind::Hdmi, port));
      CHECK(find(list, OutputKind::DisplayPort, port)->output_bit == (kOutputDdiA << port));
    }
    CHECK(list.has(OutputKind::Vga) && !list.has(OutputKind::Edp) && !list.has(OutputKind::Lvds));
    CHECK(find(list, OutputKind::Hdmi, 3)->ddc_pin == 6 && find(list, OutputKind::DisplayPort, 3)->aux_port == 3);
  }
  {
    fuses.ddi_a_present = true;
    fuses.ddi_a_4_lanes = true;   // port E does not exist: no VGA
    fuses.ddi_d_present = false;
    vbt.children[0] = child(vbt::kDeviceTypeDp, vbt::kDvoPortDpb);
    vbt.children[1] = child(vbt::kDeviceTypeHdmi, vbt::kDvoPortHdmic, 4);
    vbt.children[1].hdmi_level_shift = 6;
    vbt.children[1].lane_reversal = true;
    vbt.children[2] = child(vbt::kDeviceTypeEdp, vbt::kDvoPortDpa);
    vbt.child_count = 3;
    const OutputList list = enumerate(chip, fuses, PortStraps{}, vbt);
    dump("HSW children", list);
    CHECK(list.has(OutputKind::Edp, 0) && !list.has(OutputKind::Vga));
    CHECK(list.has(OutputKind::DisplayPort, 1) && !list.has(OutputKind::Hdmi, 1));
    CHECK(list.has(OutputKind::Hdmi, 2) && !list.has(OutputKind::DisplayPort, 2));
    CHECK(!list.has(OutputKind::DisplayPort, 3) && !list.has(OutputKind::Hdmi, 3));
    const OutputInfo* hdmi = find(list, OutputKind::Hdmi, 2);
    CHECK(hdmi && hdmi->hdmi_level_shift == 6 && hdmi->lane_reversal && hdmi->child == 1);
    CHECK(find(list, OutputKind::Edp, 0)->child == 2);
  }
  {
    // The CRT fuse and the VBT both remove VGA.
    Fuses f2;
    f2.ddi_b_present = true;
    f2.crt_disabled = true;
    CHECK(!enumerate(chip, f2, PortStraps{}, vbt_defaults(Platform::Haswell)).has(OutputKind::Vga));
  }
}

void test_limits() {
  // Sixteen children naming every port: the list stays within kMaxOutputs, and a child table that is unusable is ignored.
  const Chip chip = make_chip(Platform::Haswell, Pch::LynxPointH);
  Fuses fuses;
  fuses.ddi_a_present = fuses.ddi_b_present = fuses.ddi_c_present = fuses.ddi_d_present = true;
  VbtInfo vbt = vbt_defaults(Platform::Haswell);
  for (uint8_t i = 0; i < kVbtMaxChildren; ++i) vbt.children[i] = child(vbt::kDeviceTypeDpDualMode, static_cast<uint8_t>(vbt::kDvoPortDpb + i % 3));
  vbt.child_count = kVbtMaxChildren;
  const OutputList list = enumerate(chip, fuses, PortStraps{}, vbt);
  CHECK(list.count <= kMaxOutputs && list.has(OutputKind::DisplayPort, 1) && list.has(OutputKind::Hdmi, 1));
  CHECK(find(list, OutputKind::Hdmi, 2)->child == 1);
}

}  // namespace

int main() {
  test_straps();
  test_gen2_gen4();
  test_g4x();
  test_sandy_bridge();
  test_valleyview();
  test_haswell();
  test_limits();
  if (g_failed == 0) printf("IntelDisplayLegacyOutputsTest: all passed\n");
  else printf("IntelDisplayLegacyOutputsTest: %d failed\n", g_failed);
  return g_failed == 0 ? 0 : 1;
}
