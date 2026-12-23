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

// Vc4DisplayChip: identification (Vc4Display.md section 1), the per-chip wiring of section 12.1, the DMA windows of section 4, and the presence checks
// against register models (a block that answers the ID, one that does not, one whose window is too short).
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void identification() {
  Optional<TopNode> node = top_node_from_compatible("brcm,bcm2835-vc4");
  CHECK(node && node->generation == Generation::Gen4 && node->has_display);
  node = top_node_from_compatible("brcm,cygnus-vc4");
  CHECK(node && node->chip == Chip::Cygnus && !node->has_display);
  node = top_node_from_compatible("brcm,bcm2711-vc5");
  CHECK(node && node->generation == Generation::Gen5 && node->chip == Chip::Bcm2711);
  node = top_node_from_compatible("brcm,bcm2712-vc6");
  CHECK(node && node->generation == Generation::Gen6);
  CHECK(!top_node_from_compatible("brcm,bcm2712-vc7"));
  CHECK(!top_node_from_compatible(""));
  CHECK(!top_node_from_compatible("brcm,bcm2835-vc"));   // prefix only
  CHECK(top_node_from_hvs_compatible("brcm,bcm2711-hvs")->generation == Generation::Gen5);
  CHECK(!top_node_from_hvs_compatible("brcm,bcm2711-vc5"));
  CHECK(*chip_from_soc_compatible("brcm,bcm2835") == Chip::Bcm2835);
  CHECK(*chip_from_soc_compatible("brcm,bcm2837") == Chip::Bcm2837 && *chip_from_soc_compatible("brcm,bcm2836") == Chip::Bcm2837);
  CHECK(!chip_from_soc_compatible("brcm,bcm2838"));

  // Stepping: 0x54 D0, everything else C0 (also garbage in the upper bits).
  CHECK(stepping_from_version(0x53) == Chip::Bcm2712C0);
  CHECK(stepping_from_version(0x54) == Chip::Bcm2712D0);
  CHECK(stepping_from_version(0xffffff54) == Chip::Bcm2712D0);
  CHECK(stepping_from_version(0x55) == Chip::Bcm2712C0);
  CHECK(stepping_from_version(0) == Chip::Bcm2712C0);
  RegisterModel hvs("hvs", 0x1a000);
  hvs.define(reg::kScaler6Version).reset_value(0x12340054);
  CHECK(read_stepping(hvs) == 0x54);
}

void chips() {
  for (Chip chip : {Chip::Bcm2835, Chip::Bcm2837, Chip::Bcm2711, Chip::Bcm2712C0, Chip::Bcm2712D0, Chip::Cygnus}) {
    const ChipInfo& info = chip_info(chip);
    CHECK(info.chip == chip);
    // The COB splits do not overlap and fit their totals.
    for (uint32_t x = 0; x < kFifoCount; ++x) CHECK(info.cob_top[x] > info.cob_base[x]);
    // Every pixel valve's encoders are in its table and its FIFO mask names FIFOs that exist.
    for (uint32_t i = 0; i < info.pixel_valve_count; ++i) {
      const PixelValveInfo& pv = info.pixel_valves[i];
      CHECK(pv.fifo_mask != 0 && pv.fifo_mask < (1u << kFifoCount));
      CHECK(pv.encoder_count >= 1 && pv.encoder_count <= 2);
      CHECK(pixel_valve_by_compatible(info, pv.compatible) == &pv);
    }
  }
  const ChipInfo& gen4 = chip_info(Chip::Bcm2835);
  CHECK(gen4.cob_base[0] == 12288 && gen4.cob_top[0] == 20735 && gen4.cob_top[2] == 6143);
  CHECK(gen4.lbm_units == 48 * 1024 && gen4.lbm_alignment == 32 && gen4.dlist_offset == 0x2000 && gen4.dlist_words == 4096);
  const ChipInfo& gen5 = chip_info(Chip::Bcm2711);
  CHECK(gen5.cob_base[0] == 24608 && gen5.cob_top[0] == 44416 && gen5.cob_base[1] == 12304 && gen5.cob_top[1] == 24592 && gen5.cob_top[2] == 12288);
  CHECK(gen5.lbm_units == 60 * 1024 && gen5.lbm_alignment == 64 && gen5.dlist_offset == 0x4000 && gen5.pixel_valve_count == 5);
  const ChipInfo& gen6 = chip_info(Chip::Bcm2712D0);
  CHECK(gen6.cob_base[0] == 19216 && gen6.cob_top[0] == 34560 && gen6.cob_base[1] == 3856 && gen6.cob_top[2] == 3840);
  CHECK(gen6.lbm_units == 1024 && gen6.writeback_count == 2);

  // 12.1 tables.
  const PixelValveInfo* pv2 = pixel_valve_by_compatible(gen5, "brcm,bcm2711-pixelvalve2");
  CHECK(pv2 && pv2->fifo_depth == 256 && pv2->pixels_per_clock == 2 && pv2->hvs_output == 4 && pv2->fifo_mask == 0b111 && pv2->hdmi_handover);
  CHECK(*clk_select_for(*pv2, Encoder::Hdmi0) == 0);
  CHECK(!clk_select_for(*pv2, Encoder::Vec));
  const PixelValveInfo* pv4 = pixel_valve_by_compatible(gen5, "brcm,bcm2711-pixelvalve4");
  CHECK(pv4 && pv4->hvs_output == 5 && pv4->fifo_depth == 64 && pv4->pixels_per_clock == 2);
  const PixelValveInfo* old_pv2 = pixel_valve_by_compatible(gen4, "brcm,bcm2835-pixelvalve2");
  CHECK(old_pv2 && *clk_select_for(*old_pv2, Encoder::Hdmi0) == 1 && *clk_select_for(*old_pv2, Encoder::Vec) == 2 && old_pv2->fifo_mask == 0b010);
  const PixelValveInfo* pv1 = pixel_valve_by_compatible(gen4, "brcm,bcm2835-pixelvalve1");
  CHECK(pv1 && pv1->fifo_mask == 0b100 && pv1->hvs_output == 2);
  CHECK(!pixel_valve_by_compatible(gen6, "brcm,bcm2712-pixelvalve2"));   // no driver data (section 1)
  CHECK(!pixel_valve_by_compatible(gen5, "brcm,bcm2835-pixelvalve0"));
  const WritebackInfo* moplet = writeback_by_compatible(gen6, "brcm,bcm2712-moplet");
  CHECK(moplet && moplet->hvs_output == 4 && moplet->fifo_mask == 0b010 && !moplet->byte_enable && moplet->high_address_offset == 0x1c);
  CHECK(writeback_by_compatible(gen4, "brcm,bcm2835-txp")->power_down);
  CHECK(!writeback_by_compatible(gen4, "brcm,bcm2712-mop"));
  CHECK(encoder_name(Encoder::Hdmi1)[0] == 'H');
}

void dma() {
  const ChipInfo& bcm2711 = chip_info(Chip::Bcm2711);
  CHECK(*hvs_bus_address(bcm2711, 0x1000, 0x1000) == 0xc0001000);
  CHECK(*hvs_bus_address(bcm2711, 0x3ff00000, 0x100000) == 0xfff00000);
  CHECK(!hvs_bus_address(bcm2711, 0x3ff00000, 0x100001));   // one byte past 1 GiB
  CHECK(!hvs_bus_address(bcm2711, 0x40000000, 1));
  CHECK(!hvs_bus_address(bcm2711, 0, 0));
  CHECK(!hvs_bus_address(bcm2711, ~uint64_t{0} - 4, 16));   // would wrap
  CHECK(*hvs_bus_address(chip_info(Chip::Bcm2835), 0, 16) == 0x40000000);
  CHECK(*hvs_bus_address(chip_info(Chip::Bcm2837), 0x100, 16) == 0xc0000100);
  CHECK(*hvs_bus_address(chip_info(Chip::Bcm2712C0), 0x8'0000'0000, 4096) == 0x8'0000'0000);
  CHECK(!hvs_bus_address(chip_info(Chip::Bcm2712C0), uint64_t{1} << 36, 4096));
  CHECK(!hvs_bus_address(chip_info(Chip::Cygnus), 0, 16));
}

void presence() {
  RegisterModel dsi0("dsi0", 0x78);
  dsi0.define(reg::kDsi0Id).reset_value(0x00647369);
  CHECK(dsi_present(dsi0, DsiPort::Dsi0));
  RegisterModel dsi1("dsi1", 0x90);
  dsi1.define(reg::kDsi1Id).reset_value(0x00647369);
  CHECK(dsi_present(dsi1, DsiPort::Dsi1));
  CHECK(!dsi_present(dsi0, DsiPort::Dsi1));   // window too short: never read past it
  RegisterModel absent("absent", 0x90);
  absent.set_dead(true);
  CHECK(!dsi_present(absent, DsiPort::Dsi1));
  CHECK(!dpi_present(absent));
  CHECK(!txp_present(absent));   // all-ones: pilot 0xff
  RegisterModel dpi("dpi", 0x8c);
  dpi.define(reg::kDpiId).reset_value(0x00647069);
  CHECK(dpi_present(dpi));
  RegisterModel txp("txp", 0x20);
  txp.define(reg::kTxpDstCtrl).reset_value((0x54u << 24) | (1u << 22));
  CHECK(txp_present(txp));
  txp.poke(reg::kTxpDstCtrl, (0x54u << 24) | (2u << 22));
  CHECK(!txp_present(txp));
  RegisterModel tiny("tiny", 4);
  CHECK(!txp_present(tiny) && !dpi_present(tiny) && !rp1_video_out_present(tiny));
  RegisterModel video_out("video_out", 0x100);
  video_out.define(0x24).reset_value(0x564f4346);
  CHECK(rp1_video_out_present(video_out));
}

}  // namespace

int main() {
  identification();
  chips();
  dma();
  presence();
  if (g_failed) {
    printf("Vc4DisplayChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayChipTest: all passed\n");
  return 0;
}
