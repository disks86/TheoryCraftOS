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

// Identification of the NvEvo unit (DisplayEvo.md section 1): every row of table 1.1, the classes of 1.2, the per-generation facts, the
// resource registers of 1.3 against a register model (with an all-ones device), the channel numbering of 5.5 and the user areas of 6.4.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) {
  const Optional<NvEvoChip> found = nv_evo_identify_chipset(chipset);
  if (!found.has_value()) {
    printf("  chipset 0x%x not identified\n", chipset);
    ++g_failed;
    return NvEvoChip{};
  }
  return *found;
}

void table_1_1() {
  struct Row {
    uint32_t chipset;
    NvEvoDisplayImpl display;
    NvEvoI2cImpl i2c;
    NvEvoGpioImpl gpio;
    NvEvoFamily family;
  };
  using D = NvEvoDisplayImpl;
  using I = NvEvoI2cImpl;
  using G = NvEvoGpioImpl;
  using F = NvEvoFamily;
  const Row rows[] = {
      {0x04, D::Nv04, I::Nv04, G::None, F::Nv04},     {0x05, D::Nv04, I::Nv04, G::None, F::Nv04},     {0x10, D::Nv04, I::Nv04, G::Nv10, F::Nv04},
      {0x4b, D::Nv04, I::Nv04, G::Nv10, F::Nv04},     {0x4e, D::Nv04, I::Nv4e, G::Nv10, F::Nv04},     {0x4c, D::Nv04, I::Nv04, G::Nv10, F::Nv04},
      {0x67, D::Nv04, I::Nv04, G::Nv10, F::Nv04},     {0x63, D::Nv04, I::Nv04, G::Nv10, F::Nv04},     {0x50, D::Nv50, I::Nv50, G::Nv50, F::Evo1},
      {0x84, D::G84, I::Nv50, G::Nv50, F::Evo1},      {0x92, D::G84, I::Nv50, G::Nv50, F::Evo1},      {0x94, D::G94, I::G94, G::G94, F::Evo1},
      {0x98, D::G94, I::G94, G::G94, F::Evo1},        {0xa0, D::Gt200, I::Nv50, G::G94, F::Evo1},     {0xa3, D::Gt215, I::G94, G::G94, F::Evo1},
      {0xa8, D::Gt215, I::G94, G::G94, F::Evo1},      {0xaa, D::Mcp77, I::G94, G::G94, F::Evo1},      {0xac, D::Mcp77, I::G94, G::G94, F::Evo1},
      {0xaf, D::Mcp89, I::G94, G::G94, F::Evo1},      {0xc0, D::Gt215, I::G94, G::G94, F::Evo1},      {0xcf, D::Gt215, I::G94, G::G94, F::Evo1},
      {0xd7, D::Gf119, I::Gf117, G::Gf119, F::Evo2},  {0xd9, D::Gf119, I::Gf119, G::Gf119, F::Evo2},  {0xe4, D::Gk104, I::Gk104, G::Gk104, F::Evo2},
      {0xe7, D::Gk104, I::Gk104, G::Gk104, F::Evo2},  {0xf0, D::Gk110, I::Gk110, G::Gk104, F::Evo2},  {0x108, D::Gk110, I::Gk110, G::Gk104, F::Evo2},
      {0x117, D::Gm107, I::Gk110, G::Gk104, F::Evo2}, {0x126, D::Gm200, I::Gm200, G::Gk104, F::Evo2}, {0x130, D::Gp100, I::Gm200, G::Gk104, F::Evo2},
      {0x132, D::Gp102, I::Gm200, G::Gk104, F::Evo2}, {0x13b, D::Gp102, I::Gm200, G::Gk104, F::Evo2}, {0x140, D::Gv100, I::Gm200, G::Gk104, F::NvDisplay},
      {0x162, D::Tu102, I::Gm200, G::Gk104, F::NvDisplay}, {0x168, D::Tu102, I::Gm200, G::Gk104, F::NvDisplay},
      {0x170, D::None, I::None, G::None, F::None},   {0x172, D::Ga102, I::Gm200, G::Ga102, F::NvDisplay}, {0x177, D::Ga102, I::Gm200, G::Ga102, F::NvDisplay},
      {0x192, D::Ad102, I::None, G::None, F::NvDisplay}, {0x1a7, D::Gb202, I::None, G::None, F::NvDisplay},
  };
  for (const Row& r : rows) {
    const NvEvoChip c = chip(r.chipset);
    if (c.display != r.display || c.i2c != r.i2c || c.gpio != r.gpio || c.family != r.family) {
      printf("  chipset 0x%x: display %s i2c %u gpio %u family %u\n", r.chipset, nv_evo_display_name(c.display), unsigned(c.i2c), unsigned(c.gpio),
             unsigned(c.family));
      ++g_failed;
    }
  }
  // Chipsets the table does not list, and an all-ones BOOT_0.
  CHECK(!nv_evo_identify_chipset(0x00).has_value());
  CHECK(!nv_evo_identify_chipset(0xc2).has_value());
  CHECK(!nv_evo_identify_chipset(0x131).has_value());
  CHECK(!nv_evo_identify_chipset(0x1b0).has_value());
  CHECK(!nv_evo_identify(0xffffffffu).has_value());
  CHECK(nv_evo_identify(0x1720a0a1u).has_value() && nv_evo_identify(0x1720a0a1u)->chipset == 0x172);
}

void classes_and_facts() {
  CHECK(chip(0x50).classes.core == 0x507d && chip(0x50).head_layout == NvEvoHeadLayout::L507d);
  CHECK(chip(0x86).classes.root == 0x8270 && chip(0x86).classes.cursor == 0x827a);
  CHECK(chip(0xa0).classes.core == 0x837d && chip(0xa0).classes.overlay_imm == 0x827b);
  CHECK(chip(0x96).classes.core == 0x887d && chip(0x96).classes.base == 0x837c);
  CHECK(chip(0xaa).classes.core == 0x887d);
  CHECK(chip(0xc4).classes.core == 0x857d && chip(0xc4).head_layout == NvEvoHeadLayout::L827d);
  CHECK(chip(0xd9).classes.core == 0x907d && chip(0xd9).head_layout == NvEvoHeadLayout::L907d);
  CHECK(chip(0xf1).classes.core == 0x927d && chip(0xf1).classes.overlay == 0x917e);
  CHECK(chip(0x118).classes.core == 0x947d && chip(0x118).classes.base == 0x927c);
  CHECK(chip(0x134).classes.core == 0x987d && chip(0x134).head_layout == NvEvoHeadLayout::L917d);
  const NvEvoChip gv100 = chip(0x140);
  CHECK(gv100.classes.core == 0xc37d && gv100.classes.base == 0 && gv100.classes.overlay == 0xc37e && gv100.classes.caps == 0xc373);
  CHECK(gv100.push_format == NvEvoPushFormat::Nvd14 && !gv100.push_tail_bug && gv100.gsp == NvEvoGsp::Never);
  const NvEvoChip ad102 = chip(0x194);
  CHECK(ad102.classes.core == 0xc77d && ad102.classes.overlay == 0xc67e && ad102.classes.caps == 0xc373 && ad102.gsp == NvEvoGsp::Required);
  const NvEvoChip gb202 = chip(0x1a2);
  CHECK(gb202.classes.core == 0xca7d && gb202.push_format == NvEvoPushFormat::Nvd16 && !gb202.has_ctxdma && gb202.head_layout == NvEvoHeadLayout::Lca7d);
  CHECK(chip(0x164).gsp == NvEvoGsp::Optional && chip(0x174).gsp == NvEvoGsp::Optional);
  CHECK(chip(0x98).push_tail_bug && chip(0x13b).push_tail_bug);
  CHECK(chip(0x132).gp102_push_registers && !chip(0x130).gp102_push_registers);
  CHECK(!chip(0x50).has_hdmi && chip(0x84).has_hdmi);
  CHECK(!chip(0x86).has_dp && chip(0x94).has_dp && chip(0x117).has_dp);
  CHECK(!chip(0x94).has_hda && chip(0xa3).has_hda && chip(0xaf).has_hda && chip(0xc8).has_hda && chip(0xd9).has_hda);
  CHECK(!chip(0xc8).tps3 && chip(0xd9).tps3 && !chip(0xe4).tps4 && chip(0x117).tps4);
  // 12.7.1 lane maps.
  const NvEvoChip g94 = chip(0x94), mcp89 = chip(0xaf), gm107 = chip(0x117), gk104 = chip(0xe4);
  CHECK(g94.dp_lane_map[0] == 2 && g94.dp_lane_map[1] == 1 && g94.dp_lane_map[2] == 0 && g94.dp_lane_map[3] == 3);
  CHECK(gk104.dp_lane_map[0] == 2 && gk104.dp_lane_map[3] == 3);
  CHECK(mcp89.dp_lane_map[0] == 3 && mcp89.dp_lane_map[3] == 0);
  CHECK(gm107.dp_lane_map[0] == 0 && gm107.dp_lane_map[3] == 3);
  // 12.14.1 PIORs.
  CHECK(chip(0x50).max_piors == 3 && chip(0xd9).max_piors == 4 && chip(0x140).max_piors == 4 && chip(0x162).max_piors == 0);
  CHECK(nv_evo_push_usable_words(chip(0x50)) == 1023 - 12 && nv_evo_push_usable_words(gv100) == 1023);
  CHECK(nv_evo_ramht_entries(chip(0xd9)) == 512 && nv_evo_ramht_entries(gv100) == 1024);
  CHECK(nv_evo_chipset(0x0a8000a1u) == 0xa8);
}

void nv04_heads() {
  CHECK(nv_evo_nv04_heads(0x04, 0x0020) == 1);
  CHECK(nv_evo_nv04_heads(0x10, 0x0100) == 1);
  CHECK(nv_evo_nv04_heads(0x15, 0x0150) == 1);
  CHECK(nv_evo_nv04_heads(0x1a, 0x01a0) == 1);
  CHECK(nv_evo_nv04_heads(0x20, 0x0200) == 1);
  CHECK(nv_evo_nv04_heads(0x11, 0x0110) == 2);
  CHECK(nv_evo_nv04_heads(0x40, 0x0040) == 2);
  const NvEvoResources r = nv_evo_nv04_resources(2);
  CHECK(r.head_mask == 3 && r.dac_mask == 3 && r.sor_mask == 0);
}

void resources() {
  drivertest::RegisterModel bar("bar0", 0x1000000);
  NvEvoResources r;
  bar.poke(0x610184, (0x5u << 20) | (0xbu << 24) | (0x3u << 28));
  CHECK(nv_evo_read_resources(bar, chip(0x50), r) == NvEvoStatus::Ok);
  CHECK(r.dac_mask == 5 && r.sor_mask == 0x3 && r.pior_mask == 3 && r.head_mask == 3);   // two SORs before G94
  CHECK(nv_evo_read_resources(bar, chip(0x94), r) == NvEvoStatus::Ok);
  CHECK(r.sor_mask == 0xb);
  bar.poke(0x612004, 0x0000f70fu);
  bar.poke(0x022448, 4);
  CHECK(nv_evo_read_resources(bar, chip(0xe4), r) == NvEvoStatus::Ok);
  CHECK(r.head_mask == 0xf && r.dac_mask == 0x0 && r.sor_mask == 0xf7 && r.heads == 4);
  bar.poke(0x610060, 0x0000ff0fu);
  bar.poke(0x610064, 0xffu);
  bar.poke(0x610074, (8u << 20) | (8u << 8) | 4u);
  CHECK(nv_evo_read_resources(bar, chip(0x140), r) == NvEvoStatus::Ok);
  CHECK(r.head_mask == 0xf && r.sor_mask == 0xff && r.window_mask == 0xff && r.heads == 4 && r.sors == 8 && r.windows == 8);
  CHECK(nv_evo_read_resources(bar, chip(0x10), r) == NvEvoStatus::Unsupported);
  bar.set_dead(true);
  CHECK(nv_evo_read_resources(bar, chip(0x50), r) == NvEvoStatus::DeviceLost);
  CHECK(nv_evo_read_resources(bar, chip(0xd9), r) == NvEvoStatus::DeviceLost);
  CHECK(nv_evo_read_resources(bar, chip(0x140), r) == NvEvoStatus::DeviceLost);
  CHECK(bar.violations().empty());
}

void numbering() {
  using K = NvEvoChannelKind;
  NvEvoChannelId id;
  const NvEvoChip nv50 = chip(0x50), gf119 = chip(0xd9), gp102 = chip(0x132), gv100 = chip(0x140);
  CHECK(nv_evo_channel(nv50, K::Core, 0, id) == NvEvoStatus::Ok && id.ctrl == 0 && id.user == 0);
  CHECK(nv_evo_channel(nv50, K::Base, 1, id) == NvEvoStatus::Ok && id.ctrl == 2);
  CHECK(nv_evo_channel(nv50, K::Overlay, 0, id) == NvEvoStatus::Ok && id.ctrl == 3);
  CHECK(nv_evo_channel(nv50, K::OverlayImm, 1, id) == NvEvoStatus::Ok && id.ctrl == 6 && id.user == 6);
  CHECK(nv_evo_channel(nv50, K::Cursor, 1, id) == NvEvoStatus::Ok && id.ctrl == 8);
  CHECK(nv_evo_channel(nv50, K::Cursor, 2, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_channel(nv50, K::Window, 0, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_channel(gf119, K::Overlay, 3, id) == NvEvoStatus::Ok && id.ctrl == 8);
  CHECK(nv_evo_channel(gf119, K::OverlayImm, 0, id) == NvEvoStatus::Ok && id.ctrl == 9 && id.user == 9);
  CHECK(nv_evo_channel(gf119, K::Cursor, 3, id) == NvEvoStatus::Ok && id.ctrl == 16 && id.user == 16);
  CHECK(nv_evo_channel(gf119, K::Base, 4, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_channel(gp102, K::OverlayImm, 1, id) == NvEvoStatus::Ok && id.ctrl == 10 && id.user == 14);
  CHECK(nv_evo_channel(gp102, K::Cursor, 2, id) == NvEvoStatus::Ok && id.ctrl == 15 && id.user == 19);
  CHECK(nv_evo_channel(gv100, K::Window, 0, id) == NvEvoStatus::Ok && id.ctrl == 1);
  CHECK(nv_evo_channel(gv100, K::Window, 31, id) == NvEvoStatus::Ok && id.ctrl == 32);
  CHECK(nv_evo_channel(gv100, K::WindowImm, 2, id) == NvEvoStatus::Ok && id.ctrl == 35);
  CHECK(nv_evo_channel(gv100, K::Cursor, 7, id) == NvEvoStatus::Ok && id.ctrl == 80);
  CHECK(nv_evo_channel(gv100, K::Cursor, 8, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_channel(gv100, K::Window, 32, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_channel(gv100, K::Base, 0, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_channel(chip(0x10), K::Core, 0, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_channel(gv100, K::Core, 1, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_channel_is_pio(NvEvoFamily::Evo1, K::OverlayImm) && !nv_evo_channel_is_pio(NvEvoFamily::NvDisplay, K::WindowImm));
  CHECK(nv_evo_channel_is_pio(NvEvoFamily::NvDisplay, K::Cursor) && !nv_evo_channel_is_pio(NvEvoFamily::Evo2, K::Base));

  // 6.4 user areas.
  CHECK(nv_evo_channel(gp102, K::Cursor, 0, id) == NvEvoStatus::Ok);
  CHECK(nv_evo_user_area(gp102, id).offset == 0x640000 + 17 * 0x1000 && nv_evo_user_area(gp102, id).size == 0x1000);
  CHECK(nv_evo_channel(gv100, K::Core, 0, id) == NvEvoStatus::Ok);
  CHECK(nv_evo_user_area(gv100, id).offset == 0x680000 && nv_evo_user_area(gv100, id).size == 0x10000);
  CHECK(nv_evo_channel(gv100, K::WindowImm, 0, id) == NvEvoStatus::Ok);
  CHECK(nv_evo_user_area(gv100, id).offset == 0x690000 + 32 * 0x1000);   // NV_UDISP_FE_CHN_ASSY_BASEADR_WINIM(0)
  CHECK(nv_evo_channel(gv100, K::Cursor, 1, id) == NvEvoStatus::Ok);
  CHECK(nv_evo_user_area(gv100, id).offset == 0x6d8000 + 0x1000);        // NV_UDISP_FE_CHN_ASSY_BASEADR_CURS(1)
}

}  // namespace

int main() {
  table_1_1();
  classes_and_facts();
  nv04_heads();
  resources();
  numbering();
  if (g_failed) {
    printf("NvEvoChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoChipTest: all passed\n");
  return 0;
}
