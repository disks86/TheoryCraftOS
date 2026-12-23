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

// The generated tables of the NvEvo unit (generate_tables.py) against values the main document states in its own words: the PIO and
// window-immediate method offsets of 6.4 and 10.1, the head method strides, the notifier words of 9.4 and 7.5, the NVDisplay control
// registers of 5.7 and the capability area of 5.10; and the hand-written NvEvoRegisters.hpp against the generated register file.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCapClasses.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsEvo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsNvd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegsNvd.hpp"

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

void pio_and_immediate_methods() {
  // 6.4: 0x507a FREE at +0x08 (bits 5:0), UPDATE at +0x80, SET_CURSOR_HOT_SPOT_POINT_OUT at +0x84; 0xc37a UPDATE at +0x200, position +0x208.
  CHECK(evo::c507a::Free::offset() == 0x08);
  CHECK(evo::c507a::Free::kCount.mask() == 0x3f);
  CHECK(evo::c507a::Update::offset() == 0x80);
  CHECK(evo::c507a::SetCursorHotSpotPointOut::offset() == 0x84);
  CHECK(nvd::cc37a::Update::offset() == 0x200);
  CHECK(nvd::cc37a::SetCursorHotSpotPointOut::offset(0) == 0x208);
  // 10.1: window-immediate UPDATE 0x200, SET_POINT_OUT 0x208 + b*4, unchanged in later classes.
  CHECK(nvd::cc37b::Update::offset() == 0x200);
  CHECK(nvd::cc37b::SetPointOut::offset(1) == 0x20c);
  CHECK(nvd::cc57b::Update::offset() == 0x200);
  CHECK(nvd::cca7b::Update::offset() == 0x200);
  CHECK(evo::c507a::kCursorChannelPio == 0x507a);
}

void head_methods() {
  // 507d head stride 0x400 (HEAD_SET_PIXEL_CLOCK(a) at 0x804 + a*0x400, MODE CLK_CUSTOM = 2).
  CHECK(evo::c507d::HeadSetPixelClock::offset(0) == 0x804);
  CHECK(evo::c507d::HeadSetPixelClock::offset(1) == 0xc04);
  CHECK(evo::c507d::HeadSetPixelClock::kModeClkCustom == 2);
  CHECK(evo::c507d::HeadSetPixelClock::kFrequency.mask() == 0x003fffff);
  // 10.1: core 0x2008 + h*0x400 is HEAD_SET_CONTROL on c37d (STRUCTURE bits 1:0); WINDOW_SET_CONTROL OWNER (7.5 step 6).
  CHECK(nvd::cc37d::HeadSetControl::offset(1) == 0x2408);
  CHECK(nvd::cc37d::HeadSetControl::kStructure.mask() == 0x3);
  CHECK(nvd::cc37d::WindowSetControl::offset(2) == 0x1100);
  CHECK(nvd::cc37d::WindowSetControl::kOwner.shift == 0);
  // c57d and later: HEAD_SET_DISPLAY_ID(h, n) at 0x2020 + h*0x400 + n*4.
  CHECK(nvd::cc57d::HeadSetDisplayId::offset(1, 1) == 0x2424);
}

void notifiers() {
  // 9.4: 507d core notifier word 0 bit 0 DONE, bits 29:16 timestamp; word 1 bit 0 DONE for GET_CAPABILITIES.
  CHECK(evo::c507d::NvDispCoreNotifier1Completion0::kWord == 0);
  CHECK(evo::c507d::NvDispCoreNotifier1Completion0::kDone.mask() == 0x1);
  CHECK(evo::c507d::NvDispCoreNotifier1Completion0::kTimestamp.mask() == 0x3fff0000);
  CHECK(evo::c507d::NvDispCoreNotifier1Capabilities1::kWord == 1);
  CHECK(evo::c507d::NvDispCoreNotifier1Sizeof::kWord == 0x54);
  // 7.5 step 5: the 907d-class capability DONE bit is in CAPABILITIES_4.
  CHECK(evo::c907d::CoreNotifier3Capabilities4::kWord == 4);
  CHECK(evo::c907d::CoreNotifier3Capabilities4::kDone.mask() == 0x1);
  CHECK(evo::c907d::kCoreNotifier3Sizeof == 0x150);
  // 9.4: BASE_NOTIFIER_1 status bits 31:30 (0 not begun, 1 begun, 2 finished); NV_DISP_NOTIFIER present count 7:0, status 31:30.
  CHECK(evo::c507c::NvDispBaseNotifier10::kStatus.mask() == 0xc0000000u);
  CHECK(evo::c507c::NvDispBaseNotifier10::kStatusFinished == 2);
  CHECK(nvd::cc37d::NvDispNotifier0::kPresentCount.mask() == 0xff);
  CHECK(nvd::cc37d::NvDispNotifier0::kStatusBegun == 1);
}

void registers() {
  // 5.7 against the GV100 register file.
  CHECK(regs::gv100::NvPdispFeChnctlCore::offset() == nvd::chan_ctrl(0));
  CHECK(regs::gv100::NvPdispFeChnctlWin::offset(3) == nvd::chan_ctrl(1 + 3));
  CHECK(regs::gv100::NvPdispFeChnstatusCore::offset() == nvd::kCoreState);
  CHECK(regs::gv100::NvPdispFeExcept::offset(5) == nvd::exc_stat(5));
  CHECK(regs::gv100::NvPdispFeExcept::kReasonTrap == 2);
  CHECK(regs::gv100::NvPdispFeInstMem0::offset() == nvd::kInst);
  CHECK(regs::gv100::NvPdispFeHwSysCap::offset() == nvd::kHeadSorMask);
  CHECK(regs::gv100::NvPdispFeRmIntrStatCtrlDisp::offset() == nvd::kCtrlDisp);
  // A per-index field: DP test pattern lanes are 8 bits wide at i*8 (12.7.1).
  CHECK(regs::gv100::NvPdispSorDpTpg::lane_pattern(2).shift == 16);
  CHECK(regs::gv100::NvPdispSorDpTpg::lane_pattern(2).bits == 4);
  // 5.10: SYS_CAP bit i head i, bit 8 + i SOR i.
  CHECK(caps::cc373::SysCap::offset() == 0);
  CHECK(caps::cc373::SysCap::head_exists(3) == 0x8);
  CHECK(caps::cc373::SysCap::sor_exists(1) == 0x200);
}

}  // namespace

int main() {
  pio_and_immediate_methods();
  head_methods();
  notifiers();
  registers();
  if (g_failed) {
    printf("NvEvoTablesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoTablesTest: all passed\n");
  return 0;
}
