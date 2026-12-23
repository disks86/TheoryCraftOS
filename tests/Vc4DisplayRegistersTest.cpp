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

// The generated register and table headers of the Vc4Display unit against values read off docs/Hardware/Broadcom/Vc4Display*.md by hand: a second
// reading, so that a mistake of the generator (a field off by one, a table row dropped, the wrong cell) shows here.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayTables.hpp"

using namespace hardware::vc4_display;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void registers() {
  // Section 5 tables.
  CHECK(reg::kScalerDispctrl == 0x000 && reg::kScalerDispstat == 0x004 && reg::kScalerDispectrl == 0x00c && reg::kScalerDispdither == 0x014);
  CHECK(reg::kScalerDispeoln == 0x018 && reg::scaler_displistx(2) == 0x028 && reg::scaler_displactx(1) == 0x034);
  CHECK(reg::scaler_dispctrlx(1) == 0x050 && reg::scaler_dispbkgndx(2) == 0x064 && reg::scaler_dispstatx(0) == 0x048 && reg::scaler_dispbasex(2) == 0x06c);
  CHECK(reg::kScalerGamaddr == 0x078 && reg::kScalerOledoffs == 0x080 && reg::kScalerGamdata == 0x0e0);
  CHECK(reg::kScalerDispslave1 == 0x0c8);   // the typo fixed (section 5, 16)
  CHECK(reg::kScalerDispctrlEnable == 0x80000000u);
  CHECK(reg::kScalerDispctrlDsp3Mux.shift == 18 && reg::kScalerDispctrlDsp3Mux.bits == 2);
  CHECK(reg::kScalerDispeolnDsp4Mux.shift == 30 && reg::kScalerDispditherDsp5Mux.shift == 30 && reg::kScalerDispectrlDsp2Mux.shift == 31);
  CHECK(reg::scaler_dispstat_euflow(0) == (1u << 9) && reg::scaler_dispstat_euflow(2) == (1u << 25));
  CHECK(reg::scaler_dispstat_irqmask(1) == 0x3f00u << 8);
  CHECK(reg::scaler_dispctrl_dspeislur(2) == (1u << 15) && reg::scaler5_dispctrl_dspeislur(1) == (1u << 13));
  CHECK(reg::scaler_dispctrl_dispeirq(0) == 2 && reg::scaler_dispctrl_dispeirq(2) == 8);
  CHECK(reg::kScalerDispctrlxWidth.shift == 12 && reg::kScalerDispctrlxWidth.bits == 12 && reg::kScaler5DispctrlxWidth.shift == 16 &&
        reg::kScaler5DispctrlxWidth.bits == 13);
  CHECK(reg::kScalerDispctrlxOneshot == (1u << 29) && reg::kScaler5DispctrlxOneshot == (1u << 15));
  CHECK(reg::kScalerDispstat1Frcnt0.shift == 18 && reg::kScaler5Dispstat1Frcnt0.shift == 20 && reg::kScaler5Dispstat2Frcnt2.shift == 14);
  CHECK(reg::kScalerDlistStart == 0x2000 && reg::kScaler5DlistStart == 0x4000);

  // GEN6, both steppings.
  CHECK(reg::kScaler6Control == 0x20 && reg::kScaler6CxmSize == 0x04);
  CHECK(reg::kScaler6VersionField.shift == 0 && reg::kScaler6VersionField.bits == 8);
  CHECK(reg::scaler6_dispx_ctrl0(false, 1) == 0x050 && reg::scaler6_dispx_ctrl0(true, 1) == 0x140);
  CHECK(reg::scaler6_dispx_lptrs(false, 2) == 0x07c && reg::scaler6_dispx_lptrs(true, 2) == 0x190);
  CHECK(reg::scaler6_dispx_cob(false, 0) == 0x040 && reg::scaler6_dispx_cob(true, 0) == 0x114);
  CHECK(reg::scaler6_dispx_status(true, 2) == 0x198 && reg::scaler6_dispx_dl(true, 1) == 0x15c && reg::scaler6_dispx_dl(false, 1) == 0x068);
  CHECK(reg::kScaler6dPriMap0 == 0x038 && reg::kScaler6PriMap0 == 0x0b8);
  CHECK(reg::kScaler6ControlPfLines.shift == 18 && reg::kScaler6ControlDsp1Target.shift == 12 && reg::kScaler6ControlMaxReqs.shift == 4);
  CHECK(reg::kScaler6DispxStatusFrcnt.shift == 16 && reg::kScaler6DispxStatusFrcnt.bits == 6 && reg::kScaler6DispxStatusYline.bits == 13);
  CHECK(reg::kScaler6DispxLptrsHeade.bits == 12);

  // Pixel valve.
  CHECK(reg::kPvControl == 0 && reg::kPvVControl == 4 && reg::kPvHorza == 0x0c && reg::kPvVertbEven == 0x20 && reg::kPvIntstat == 0x28);
  CHECK(reg::kPvMuxCfg == 0x34 && reg::kPvPipeInitCtrl == 0x94);
  CHECK(reg::kPvControlFifoLevel.shift == 15 && reg::kPvControlFifoLevel.bits == 6 && reg::kPv5ControlFifoLevelHigh.shift == 25);
  CHECK(reg::kPvVcontrolOddDelay.shift == 6 && reg::kPvVcontrolOddDelay.bits == 17 && reg::kPvVcontrolOddTiming == (1u << 29));
  CHECK(reg::kPvIntVfpStart == (1u << 7));

  // Identification.
  CHECK(reg::kDsi0Id == 0x74 && reg::kDsi1Id == 0x8c && reg::kDsiIdValue == 0x00647369);
  CHECK(reg::kDpiId == 0x04 && reg::kDpiIdValue == 0x00647069);
  CHECK(reg::kTxpDstPtrHighMop == 0x24 && reg::kTxpDstPtrHighMoplet == 0x1c);

  // Expressions with constants.
  CHECK(reg::kVc6VcoMinFreq == 8000000000ull);
}

void hdmi_placement() {
  using reg::HdmiBlock;
  using reg::HdmiRegister;
  using reg::HdmiVariant;
  const auto at = [](HdmiVariant v, HdmiRegister r) { return reg::kHdmiPlacement[static_cast<int>(v)][static_cast<int>(r)]; };
  // M_CTL exists only on BCM2835 (hd + 0x0c).
  CHECK(at(HdmiVariant::Bcm2835, HdmiRegister::MCtl).block == HdmiBlock::Hd && at(HdmiVariant::Bcm2835, HdmiRegister::MCtl).offset == 0x0c);
  for (int v = 1; v < 5; ++v) CHECK(reg::kHdmiPlacement[v][static_cast<int>(HdmiRegister::MCtl)].block == HdmiBlock::None);
  CHECK(at(HdmiVariant::Bcm2835, HdmiRegister::CecCntrl1).offset == 0xe8 && at(HdmiVariant::Bcm2712Hdmi1, HdmiRegister::CecCntrl1).offset == 0x10);
  CHECK(at(HdmiVariant::Bcm2835, HdmiRegister::Hotplug).block == HdmiBlock::Hdmi);
  // HDMI1 of BCM2711 uses the second MAI in `hd`.
  CHECK(at(HdmiVariant::Bcm2711Hdmi0, HdmiRegister::MaiCtl).offset != at(HdmiVariant::Bcm2711Hdmi1, HdmiRegister::MaiCtl).offset);
  // No CEC block on BCM2835: CEC registers are in `hdmi` there; BCM2711 has a `cec` block.
  CHECK(at(HdmiVariant::Bcm2711Hdmi0, HdmiRegister::CecCntrl1).block == HdmiBlock::Cec);
  CHECK(at(HdmiVariant::Bcm2835, HdmiRegister::CecCntrl1).block == HdmiBlock::Hdmi);
  CHECK(at(HdmiVariant::Bcm2712Hdmi0, HdmiRegister::CscCtl).block == HdmiBlock::Csc);
}

void tables() {
  CHECK(table::kDefaultKernel[0] == 0x07ebfc00 && table::kDefaultKernel[5] == 0x0001c6e3 && table::kDefaultKernel[10] == 0x07ebfc00);
  CHECK(table::kDefaultKernel[6] == table::kDefaultKernel[4] && table::kDefaultKernel[9] == table::kDefaultKernel[1]);   // mirrored
  CHECK(table::kDefaultKernelTaps[15] > table::kDefaultKernelTaps[0]);
  CHECK(table::kFormatCount >= 20);
  bool found_xrgb = false, found_p030 = false;
  for (const table::FormatEntry& f : table::kFormats) {
    if (f.format == table::Format::Xrgb8888) {
      found_xrgb = true;
      CHECK(f.hvs == table::HvsFormat::Rgba8888 && f.order_gen4 >= 0);
    }
    if (f.format == table::Format::P030) {
      found_p030 = true;
      CHECK(f.order_gen4 < 0);
    }
  }
  CHECK(found_xrgb && found_p030);
  CHECK(static_cast<int>(table::HvsFormat::YcbcrYuv4202plane) == 9 && static_cast<int>(table::HvsFormat::Rgba1010102) == 16);
  // CFC1 offsets column: limited range has an offset, full range BT.601 Y row has none.
  CHECK(table::kCfc1Matrices[0][0][4] != 0);
  CHECK(table::kD0PlaneCsc[0][0] == 0x1f002543 && table::kD0PlaneCsc[1][1] == 0x0000395e && table::kD0PlaneCsc[3][0] == 0x00002000);
  CHECK(table::kBcm2711PhyLanes[0].min_rate == 0);
  CHECK(table::kBcm2712PhyLanes[0].max_rate == 222000000);
  CHECK(table::kRp1Dphy[0].max_mbps > 0);
  CHECK(table::kRp1VecModes[0].timing[0] != 0 || table::kRp1VecModes[0].timing[1] != 0);
  // Every row of the rate-keyed tables is in rate order.
  for (uint32_t i = 1; i < sizeof(table::kBcm2711PhyLanes) / sizeof(table::kBcm2711PhyLanes[0]); ++i)
    CHECK(table::kBcm2711PhyLanes[i].min_rate > table::kBcm2711PhyLanes[i - 1].max_rate);
  for (uint32_t i = 1; i < sizeof(table::kRp1Dphy) / sizeof(table::kRp1Dphy[0]); ++i) CHECK(table::kRp1Dphy[i].max_mbps > table::kRp1Dphy[i - 1].max_mbps);
}

}  // namespace

int main() {
  registers();
  hdmi_placement();
  tables();
  if (g_failed) {
    printf("Vc4DisplayRegistersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayRegistersTest: all passed\n");
  return 0;
}
