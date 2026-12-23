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

// Vc4DisplayHvs against a register model of the HVS window: the exact writes of bring-up on GEN4, GEN5, GEN6 C0 and D0 (Vc4Display.md 7.2, 7.3), the
// failures of bring-up (window, CXM_SIZE, display-list memory), resume, the muxes and FIFO assignment (12.1), channel enable and disable (12.2), list heads
// and flips (10.5), background, gamma and CTM (11), the underrun interrupt (14) and the scanout position (12.5). Expected values are worked out by hand
// from the document, not from the code.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHvs.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayTables.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// An HVS model: DISPSTAT is write-one-to-clear; the channel status registers start "disabled, empty".
struct HvsModel {
  RegisterModel regs;
  explicit HvsModel(const ChipInfo& chip, uint64_t window = 0) : regs("hvs", window ? window : chip.hvs_window_bytes) {
    if (chip.generation != Generation::Gen6) {
      regs.define(reg::kScalerDispstat).write_one_to_clear();
      for (uint32_t x = 0; x < kFifoCount; ++x) regs.define(reg::scaler_dispstatx(x)).reset_value(reg::kScalerDispstatxEmpty);
    } else {
      regs.define(reg::kScaler6CxmSize).reset_value(8192).read_only();
    }
  }
};

void bring_up_gen4() {
  const ChipInfo& chip = chip_info(Chip::Bcm2835);
  HvsModel m(chip);
  // Stale error/EOF/underrun enables and an unrelated bit (20) the set-up must keep.
  m.regs.define(reg::kScalerDispctrl).reset_value(0x0000fff1 | (1u << 20));
  Hvs hvs(m.regs, chip);
  CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
  std::vector<W> expected = {
      {reg::kScalerDispctrl, 0x8010fff1},           // 4.1 ENABLE
      {reg::kScalerDispectrl, 0},                   // 4.2 DSP2_MUX 0
      {reg::kScalerDispctrl, 0x801cfff1},           //     DSP3_MUX 3
      {reg::kScalerDispeoln, 0xc0000000},           //     DSP4_MUX 3
      {reg::kScalerDispdither, 0xc0000000},         //     DSP5_MUX 3
      {reg::kScalerDispctrl, 0xaa1c000e},           // 4.3 DISPEIRQ 0..2, panic 2/2/2, bits 0 and 4..15 cleared
  };
  for (uint32_t i = 0; i < table::kKernelWords; ++i) expected.push_back({0x2000 + (32 + i) * 4, table::kDefaultKernel[i]});
  expected.push_back({reg::kScalerDispbase0, 0x50ff3000});   // (20736 - 1) << 16 | 12288
  expected.push_back({reg::kScalerDispbase1, 0x2fff1800});
  expected.push_back({reg::kScalerDispbase2, 0x17ff0000});
  CHECK(m.regs.wrote_exactly(expected));
  CHECK(hvs.default_kernel() == 32 && !hvs.nearest_kernel());
  CHECK(hvs.dlist().allocation_count() == 1 && hvs.lbm().units() == 48 * 1024);
  CHECK(m.regs.violations().empty());

  // Resume: the same set-up, the kernel into the same words, nothing new allocated.
  m.regs.clear_log();
  CHECK(hvs.resume() == HvsStatus::Ok);
  CHECK(m.regs.writes_to(0x2000 + 32 * 4).size() == 1 && m.regs.writes_to(reg::kScalerDispbase2).size() == 1);
  CHECK(hvs.dlist().allocation_count() == 1 && hvs.default_kernel() == 32);
}

void bring_up_gen5() {
  const ChipInfo& chip = chip_info(Chip::Bcm2711);
  HvsModel m(chip);
  Hvs hvs(m.regs, chip);
  CHECK(hvs.bring_up(KernelSet::RaspberryPi) == HvsStatus::Ok);
  // Every enable is cleared, DISPEIRQ 0..2 and panics set.
  CHECK(m.regs.peek(reg::kScalerDispctrl) == (0x80000000u | (3u << 18) | 0x2a000000u | 0xe));
  m.regs.clear_log();
  m.regs.poke(reg::kScalerDispctrl, 0xffffffff);
  CHECK(hvs.resume() == HvsStatus::Ok);
  // GEN5 clears SLVEIRQ (5), EOF 7/11/15, EOLN 8/12/16, underrun 9/13/17, DMA (4), SCL (0); DSP3_MUX back to 3, panic 2.
  const uint32_t cleared = 1u | (1u << 4) | (1u << 5) | (1u << 7) | (1u << 11) | (1u << 15) | (1u << 8) | (1u << 12) | (1u << 16) | (1u << 9) | (1u << 13) |
                           (1u << 17) | (1u << 24) | (1u << 26) | (1u << 28);   // and the low bit of each panic field
  CHECK(m.regs.peek(reg::kScalerDispctrl) == (0xffffffffu & ~cleared));
  CHECK(m.regs.peek(reg::kScalerDispbase0) == ((44416u << 16) | 24608));
  CHECK(m.regs.peek(reg::kScalerDispbase1) == ((24592u << 16) | 12304));
  CHECK(m.regs.peek(reg::kScalerDispbase2) == (12288u << 16));
  // The Raspberry Pi pair: Mitchell at 32, nearest at 43, in the GEN5 SRAM at 0x4000.
  CHECK(hvs.default_kernel() == 32 && *hvs.nearest_kernel() == 43);
  CHECK(m.regs.peek(0x4000 + 32 * 4) == table::kMitchellKernel[0] && m.regs.peek(0x4000 + 53 * 4) == table::kNearestKernel[10]);
  uint32_t back[11] = {};
  CHECK(hvs.read_dlist(43, back));
  CHECK(back[5] == table::kNearestKernel[5]);
}

void bring_up_gen6() {
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2712C0);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    const std::vector<W> writes = m.regs.writes();
    CHECK(writes.size() >= 3 + 96);
    CHECK(writes[0].offset == reg::kScaler6Control && writes[0].value == 0x802000f0);   // HVS_EN | PF_LINES 8 | MAX_REQS 15
    CHECK(writes[1].offset == 0xb8 && writes[1].value == 0xffffffff && writes[2].offset == 0xbc);
    // CFC1: matrix 0 coefficients from 0xa008, then NL_CSC_CTRL(0); matrix 5's control last.
    CHECK(writes[3].offset == 0xa008 && writes[3].value == table::kCfc1Matrices[0][0][0]);
    CHECK(writes[17].offset == 0xa008 + 14 * 4 && writes[17].value == table::kCfc1Matrices[0][2][4]);
    CHECK(writes[18].offset == 0xa000 && writes[18].value == 0x8000);
    CHECK(writes[98].offset == 0xa000 + 5 * 0x3000 && writes[98].value == 0x8000);
    CHECK(m.regs.peek(0x4000 + 32 * 4) == table::kDefaultKernel[0]);
    CHECK(m.regs.peek(0x40) == ((34560u << 16) | 19216) && m.regs.peek(0x60) == ((19200u << 16) | 3856) && m.regs.peek(0x80) == (3840u << 16));
    CHECK(m.regs.writes_to(0x200).empty());   // no D0 converter writes on C0
    CHECK(hvs.dlist().words() == 8192 && hvs.lbm().units() == 1024 && hvs.upm().free_units() == 1024);
  }
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2712D0);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    CHECK(m.regs.peek(0x38) == 0xffffffff && m.regs.peek(0x3c) == 0xffffffff && m.regs.writes_to(0xb8).empty());
    CHECK(m.regs.writes_to(0xa000).empty());
    // Set 1 (limited BT.709) and set 7 (mainline's matrix), with the clamps and CFG.
    CHECK(m.regs.peek(0x240) == 0x1f002543 && m.regs.peek(0x244) == 0x0000395e && m.regs.peek(0x248) == 0xfff00000 && m.regs.peek(0x24c) == 1);
    CHECK(m.regs.peek(0x260) == table::kD0PlaneCsc[1][4] && m.regs.peek(0x268) == 0xfff00000);
    CHECK(m.regs.peek(0x3c0) == 0x1f002566 && m.regs.peek(0x3e4) == 0x43d80000);
    CHECK(m.regs.peek(0x114) == ((34560u << 16) | 19216) && m.regs.peek(0x194) == (3840u << 16));
  }
}

void bring_up_failures() {
  {
    // A window shorter than the chip's: nothing touched.
    const ChipInfo& chip = chip_info(Chip::Bcm2711);
    HvsModel m(chip, 0x6000);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::WindowTooSmall);
    CHECK(m.regs.accesses().empty());
  }
  {
    HvsModel m(chip_info(Chip::Cygnus));
    Hvs hvs(m.regs, chip_info(Chip::Cygnus));
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::NoDisplay);
    CHECK(m.regs.accesses().empty());
  }
  for (uint32_t cxm : {0u, 32u, 0x5801u, 0xffffffffu}) {
    const ChipInfo& chip = chip_info(Chip::Bcm2712C0);
    HvsModel m(chip);
    m.regs.poke(reg::kScaler6CxmSize, cxm);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::BadDlistSize);
    CHECK(m.regs.write_count() == 0);
  }
  {
    // Room for the first kernel only: the pair fails and gives the first back.
    const ChipInfo& chip = chip_info(Chip::Bcm2712C0);
    HvsModel m(chip);
    m.regs.poke(reg::kScaler6CxmSize, 32 + 11 + 5);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::RaspberryPi) == HvsStatus::OutOfDlistMemory);
    CHECK(hvs.dlist().allocation_count() == 0);
    m.regs.poke(reg::kScaler6CxmSize, 32 + 5);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::OutOfDlistMemory);
    m.regs.poke(reg::kScaler6CxmSize, 32 + 11);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);   // exactly enough
    CHECK(hvs.dlist().free_words() == 0);
    // A resume after a failed bring-up runs the whole bring-up.
    Hvs fresh(m.regs, chip);
    CHECK(fresh.resume() == HvsStatus::Ok);
  }
  CHECK(hvs_status_name(HvsStatus::BadDlistSize)[0] != '?');
}

void muxes() {
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2711);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    CHECK(hvs.set_output_mux(4, uint8_t{1}, false));
    CHECK(reg::kScalerDispeolnDsp4Mux.take(m.regs.peek(reg::kScalerDispeoln)) == 1);
    CHECK(*hvs.fifo_of_output(4) == 1);
    CHECK(hvs.set_output_mux(5, Optional<uint8_t>(), false));
    CHECK(reg::kScalerDispditherDsp5Mux.take(m.regs.peek(reg::kScalerDispdither)) == 3 && !hvs.fifo_of_output(5));
    CHECK(hvs.set_output_mux(3, uint8_t{0}, false) && *hvs.fifo_of_output(3) == 0);
    CHECK(hvs.set_output_mux(2, uint8_t{2}, true) && reg::kScalerDispectrlDsp2Mux.take(m.regs.peek(reg::kScalerDispectrl)) == 0);
    CHECK(*hvs.fifo_of_output(2) == 2);
    CHECK(hvs.set_output_mux(2, Optional<uint8_t>(), true) && reg::kScalerDispectrlDsp2Mux.take(m.regs.peek(reg::kScalerDispectrl)) == 1);
    CHECK(!hvs.fifo_of_output(2));
    m.regs.clear_log();
    CHECK(hvs.set_output_mux(0, uint8_t{0}, false) && !hvs.set_output_mux(0, uint8_t{1}, false) && !hvs.set_output_mux(6, uint8_t{0}, false));
    CHECK(!hvs.set_output_mux(4, uint8_t{3}, false));
    CHECK(m.regs.write_count() == 0);
    CHECK(*hvs.fifo_of_output(1) == 1 && !hvs.fifo_of_output(9));
    // The other bits of DISPCTRL survive the mux write.
    CHECK((m.regs.peek(reg::kScalerDispctrl) & reg::kScalerDispctrlEnable) != 0);
  }
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2835);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    CHECK(hvs.set_output_mux(2, uint8_t{2}, false) && reg::kScalerDispctrlDsp3Mux.take(m.regs.peek(reg::kScalerDispctrl)) == 2);
    CHECK(hvs.set_output_mux(2, uint8_t{2}, true) && reg::kScalerDispctrlDsp3Mux.take(m.regs.peek(reg::kScalerDispctrl)) == 3);
    m.regs.clear_log();
    CHECK(hvs.set_output_mux(1, uint8_t{1}, false) && !hvs.set_output_mux(1, uint8_t{0}, false) && hvs.set_output_mux(2, Optional<uint8_t>(), false));
    CHECK(m.regs.write_count() == 0);
  }
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2712D0);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    CHECK(hvs.set_output_mux(4, uint8_t{1}, true) && reg::kScaler6ControlDsp1Target.take(m.regs.peek(reg::kScaler6Control)) == 2);
    CHECK(hvs.set_output_mux(1, uint8_t{1}, false) && reg::kScaler6ControlDsp1Target.take(m.regs.peek(reg::kScaler6Control)) == 0);
    CHECK((m.regs.peek(reg::kScaler6Control) & reg::kScaler6ControlHvsEn) != 0);
    CHECK(!hvs.set_output_mux(1, uint8_t{0}, false) && !hvs.set_output_mux(5, uint8_t{0}, false));
    CHECK(*hvs.fifo_of_output(3) == 1 && *hvs.fifo_of_output(2) == 2 && !hvs.fifo_of_output(5));
  }
}

void fifo_assignment() {
  using C = FifoRequest::Change;
  {
    // BCM2711: PV0 keeps FIFO 0; HDMI1 (output 5) listed before HDMI0 (output 4) still loses to it in output order.
    FifoRequest r[] = {{5, 0b111, C::Enable, -1, false}, {0, 0b001, C::Keep, 0, false}, {4, 0b111, C::Enable, -1, false}};
    CHECK(assign_fifos(r));
    CHECK(r[2].fifo == 1 && r[0].fifo == 2 && r[1].fifo == 0);
    CHECK(r[0].changed && r[2].changed && !r[1].changed);
  }
  {
    // A disable frees its FIFO for an enable in the same commit.
    FifoRequest r[] = {{0, 0b001, C::Disable, 0, false}, {3, 0b111, C::Enable, -1, false}, {4, 0b111, C::Keep, 1, false}, {5, 0b111, C::Keep, 2, false}};
    CHECK(assign_fifos(r));
    CHECK(r[0].fifo == -1 && r[0].changed && r[1].fifo == 0 && r[1].changed && !r[2].changed && !r[3].changed);
  }
  {
    // No FIFO left: refused, nothing changed.
    FifoRequest r[] = {{3, 0b111, C::Enable, -1, false}, {4, 0b111, C::Enable, -1, false}, {5, 0b111, C::Enable, -1, false}, {0, 0b001, C::Enable, -1, false}};
    CHECK(!assign_fifos(r));
    CHECK(r[0].fifo == -1 && !r[0].changed && r[3].fifo == -1);
  }
  {
    // Output 0 comes first in output order, so it gets FIFO 0 and output 3 the next free one.
    FifoRequest s[] = {{3, 0b111, C::Enable, -1, false}, {0, 0b001, C::Enable, -1, false}};
    CHECK(assign_fifos(s) && s[1].fifo == 0 && s[0].fifo == 1);
  }
  {
    // Inconsistent input: two CRTCs holding FIFO 1, a FIFO number out of range.
    FifoRequest r[] = {{4, 0b111, C::Keep, 1, false}, {5, 0b111, C::Keep, 1, false}};
    CHECK(!assign_fifos(r));
    FifoRequest t[] = {{4, 0b111, C::Keep, 3, false}};
    CHECK(!assign_fifos(t));
    CHECK(assign_fifos(ArrayView<FifoRequest>()));
  }
}

void channels() {
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2835);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    m.regs.clear_log();
    CHECK(hvs.enable_channel(1, 0x100, {1920, 1080, false, false}));
    CHECK(m.regs.wrote_in_order({{0x24, 0x100}, {0x50, 0}, {0x50, 0x40000000}, {0x50, 0}, {0x50, 0x80780438}, {0x54, 0xa0000000}, {0x78, 0x80000300}}));
    const std::vector<uint64_t> gamma = m.regs.writes_to(reg::kScalerGamdata);
    CHECK(gamma.size() == 768 && gamma[0] == 0 && gamma[255] == 255 && gamma[256] == 0 && gamma[767] == 255);
    CHECK(hvs.channel_enabled(1));
    // Interlaced writeback on FIFO 2.
    m.regs.clear_log();
    CHECK(hvs.enable_channel(2, 0x200, {720, 288, true, true}));
    CHECK(m.regs.peek(0x60) == (0x80000000u | (1u << 29) | (720u << 12) | 288));
    CHECK(m.regs.peek(0x64) == 0xe0000000u);   // AUTOHS | INTERLACE | GAMMA
    // Refused without a write: size beyond 12 bits, FIFO 3, zero size, head outside the SRAM.
    m.regs.clear_log();
    CHECK(!hvs.enable_channel(0, 0x100, {4096, 100, false, false}));
    CHECK(!hvs.enable_channel(3, 0x100, {100, 100, false, false}));
    CHECK(!hvs.enable_channel(0, 0x100, {0, 100, false, false}));
    CHECK(!hvs.enable_channel(0, 4096, {100, 100, false, false}));
    CHECK(m.regs.write_count() == 0);
    // Disable: RESET then 0; the model reports idle.
    CHECK(hvs.disable_channel(1));
    CHECK(m.regs.wrote_exactly({{0x50, 0x40000000}, {0x50, 0}}));
    m.regs.clear_log();
    CHECK(hvs.disable_channel(1));   // already off: no write
    CHECK(m.regs.write_count() == 0);
    m.regs.poke(reg::scaler_dispstatx(0), reg::kScalerDispstatxEmpty | reg::kScalerDispstatxFull);
    CHECK(!hvs.disable_channel(0));
    m.regs.poke(reg::scaler_dispstatx(0), reg::kScalerDispstatxModeRun << 30 | reg::kScalerDispstatxEmpty);
    CHECK(!hvs.disable_channel(0));
    CHECK(!hvs.disable_channel(3));
  }
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2711);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    m.regs.poke(reg::scaler_dispbkgndx(0), reg::kScaler5DispbkgndBck2bck | 0x123456);
    m.regs.clear_log();
    CHECK(hvs.enable_channel(0, 0x40, {4096, 2160, true, false}));
    CHECK(m.regs.peek(0x40) == (0x80000000u | (4096u << 16) | 2160));
    CHECK(m.regs.peek(0x44) == (reg::kScalerDispbkgndInterlace | 0x123456));
    CHECK(m.regs.writes_to(reg::kScalerGamdata).empty());   // no gamma LUT on GEN5
    CHECK(hvs.enable_channel(0, 0x40, {100, 100, false, true}) && (m.regs.peek(0x40) & (1u << 15)));
    CHECK(!hvs.enable_channel(0, 0x40, {8192, 100, false, false}));
  }
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2712C0);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    m.regs.clear_log();
    CHECK(hvs.enable_channel(2, 0x300, {1920, 1080, true, false}));
    CHECK(m.regs.wrote_exactly({{0x7c, 0x300}, {0x70, 0x40000000}, {0x74, 1}, {0x70, 0x80000000u | (1919u << 16) | 1079}}));
    m.regs.clear_log();
    CHECK(!hvs.enable_channel(2, 4096, {1920, 1080, false, false}));   // HEADE is 12 bits
    CHECK(!hvs.enable_channel(2, 0x300, {8193, 1080, false, false}));
    CHECK(m.regs.write_count() == 0);
    CHECK(hvs.disable_channel(2));
    CHECK(m.regs.wrote_exactly({{0x70, 0xc0000000u | (1919u << 16) | 1079}, {0x70, 0x40000000u | (1919u << 16) | 1079}}));
    CHECK(!hvs.channel_enabled(2));
  }
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2712D0);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    CHECK(hvs.enable_channel(1, 0x50, {640, 480, false, true}));
    CHECK(m.regs.peek(0x150) == 0x50 && m.regs.peek(0x140) == (0x80000000u | (1u << 15) | (639u << 16) | 479));
    CHECK(hvs.channel_enabled(1));
  }
}

void flips_and_background() {
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2711);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    hvs.set_list_head(1, 0x200);
    CHECK(m.regs.peek(reg::kScalerDisplist1) == 0x200);
    m.regs.poke(reg::kScalerDisplact1, 0x100);
    CHECK(!hvs.flip_done(1, 0x200));
    m.regs.poke(reg::kScalerDisplact1, 0x200);
    CHECK(hvs.flip_done(1, 0x200));
    hvs.set_background_fill(2, false);   // GEN4/GEN5 fill always
    CHECK(m.regs.peek(reg::kScalerDispbkgnd2) & reg::kScalerDispbkgndFill);
  }
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2712D0);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    m.regs.poke(0x110, 0xabc00000);   // other LPTRS bits survive
    hvs.set_list_head(0, 0x123);
    CHECK(m.regs.peek(0x110) == 0xabc00123);
    m.regs.poke(0x11c, 0xfff0123);
    CHECK(hvs.active_list(0) == 0x123 && hvs.flip_done(0, 0x123));
    m.regs.poke(0x108, 0xffffffff);
    m.regs.poke(0x10c, 0xffffffff);
    hvs.set_background_fill(0, true);
    CHECK((m.regs.peek(0x104) & 0x100) && m.regs.peek(0x108) == 0 && m.regs.peek(0x10c) == 0);
    hvs.set_background_fill(0, false);
    CHECK(!(m.regs.peek(0x104) & 0x100));
  }
  {
    const ChipInfo& chip = chip_info(Chip::Bcm2712C0);
    HvsModel m(chip);
    Hvs hvs(m.regs, chip);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    m.regs.poke(0x58, 0xffffffff);
    hvs.set_background_fill(1, true);
    CHECK((m.regs.peek(0x54) & 0x100) && m.regs.peek(0x58) == 0);
    CHECK(m.regs.writes_to(0x5c).empty());   // C0 has one BGND word
  }
}

void colour() {
  CHECK(gamma_entry(0) == 0 && gamma_entry(65535) == 255 && gamma_entry(32768) == 128 && gamma_entry(257) == 1 && gamma_entry(128) == 0 &&
        gamma_entry(129) == 1);
  const ChipInfo& chip = chip_info(Chip::Bcm2835);
  HvsModel m(chip);
  Hvs hvs(m.regs, chip);
  CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
  uint16_t r[256], g[256], b[256];
  for (uint32_t i = 0; i < 256; ++i) {
    r[i] = static_cast<uint16_t>(65535 - i * 257);
    g[i] = static_cast<uint16_t>(i * 257);
    b[i] = 0x8000;
  }
  m.regs.clear_log();
  CHECK(hvs.load_gamma(2, r, g, b));
  const std::vector<uint64_t> data = m.regs.writes_to(reg::kScalerGamdata);
  CHECK(m.regs.peek(reg::kScalerGamaddr) == (0x80000000u | 1536));
  CHECK(data.size() == 768 && data[0] == 255 && data[255] == 0 && data[256] == 0 && data[511] == 255 && data[512] == 128);
  m.regs.clear_log();
  CHECK(!hvs.load_gamma(2, ArrayView<const uint16_t>(r, 255), g, b));
  CHECK(!hvs.load_gamma(3, r, g, b));
  CHECK(m.regs.write_count() == 0);
  hvs.set_gamma_enabled(0, true);
  CHECK(m.regs.peek(reg::kScalerDispbkgnd0) & reg::kScalerDispbkgndGamma);
  hvs.set_gamma_enabled(0, false);
  CHECK(!(m.regs.peek(reg::kScalerDispbkgnd0) & reg::kScalerDispbkgndGamma));

  // CTM coefficients.
  constexpr uint64_t kOne = uint64_t{1} << 32, kNeg = uint64_t{1} << 63;
  CHECK(*ctm_coefficient(kOne) == 0x1ff && *ctm_coefficient(0) == 0 && *ctm_coefficient(kNeg | (kOne / 2)) == 0x300);
  CHECK(*ctm_coefficient(kOne / 4) == 0x80);
  CHECK(!ctm_coefficient(kOne + 1) && !ctm_coefficient(kNeg | (kOne * 2)));
  const uint64_t identity[9] = {kOne, 0, 0, 0, kOne, 0, 0, 0, kOne};
  const uint64_t swap_rb[9] = {0, 0, kOne, 0, kOne, 0, kOne, 0, 0};
  const uint64_t too_big[9] = {kOne * 2, 0, 0, 0, kOne, 0, 0, 0, kOne};
  CHECK(hvs.set_ctm(1, identity));
  CHECK(m.regs.wrote_in_order({{0x8c, 0x1ff00000}, {0x88, 0x7fc00}, {0x84, 0x1ff}, {0x80, 2u << 24}}));
  CHECK(!hvs.set_ctm(0, identity));   // FIFO 1 has it
  CHECK(hvs.set_ctm(1, swap_rb));
  // Output red = input blue: B_TO_R (OLEDCOEF0 [29:20]) = m[2]; output blue = input red: R_TO_B (OLEDCOEF2 [9:0]) = m[6].
  CHECK(m.regs.peek(0x84) == ((0x1ffu << 20) | 0) && m.regs.peek(0x8c) == 0x1ff && m.regs.peek(0x88) == (0x1ffu << 10));
  m.regs.clear_log();
  CHECK(!hvs.set_ctm(1, too_big) && !hvs.set_ctm(1, ArrayView<const uint64_t>(identity, 8)));
  CHECK(m.regs.write_count() == 0);
  hvs.disable_ctm(0);   // not the owner: nothing
  CHECK(m.regs.write_count() == 0);
  hvs.disable_ctm(1);
  CHECK(m.regs.wrote_exactly({{0x80, 0}}) && !hvs.ctm_fifo());
  CHECK(hvs.set_ctm(0, identity) && *hvs.ctm_fifo() == 0);
  // GEN5 has neither (Linux: GEN4 only).
  HvsModel m5(chip_info(Chip::Bcm2711));
  Hvs hvs5(m5.regs, chip_info(Chip::Bcm2711));
  CHECK(hvs5.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
  CHECK(!hvs5.set_ctm(0, identity) && !hvs5.load_gamma(0, r, g, b));
}

void underrun() {
  const ChipInfo& chip = chip_info(Chip::Bcm2711);
  HvsModel m(chip);
  Hvs hvs(m.regs, chip);
  CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
  hvs.unmask_underrun(0);
  hvs.unmask_underrun(2);
  CHECK((m.regs.peek(reg::kScalerDispctrl) & ((1u << 9) | (1u << 13) | (1u << 17))) == ((1u << 9) | (1u << 17)));
  // Channel 0 and 1 underrun (1's interrupt is off), channel 2 end of frame.
  m.regs.poke(reg::kScalerDispstat, reg::scaler_dispstat_euflow(0) | reg::scaler_dispstat_euflow(1) | reg::scaler_dispstat_eof(2) | reg::kScalerDispstatIrqdma);
  m.regs.clear_log();
  CHECK(hvs.handle_interrupt() == 1);
  CHECK((m.regs.peek(reg::kScalerDispctrl) & (1u << 9)) == 0 && (m.regs.peek(reg::kScalerDispctrl) & (1u << 17)) != 0);
  // Only the per-channel groups are acknowledged; the global DMA bit stays.
  CHECK(m.regs.writes_to(reg::kScalerDispstat).size() == 1 &&
        m.regs.writes_to(reg::kScalerDispstat)[0] == (reg::scaler_dispstat_euflow(0) | reg::scaler_dispstat_euflow(1) | reg::scaler_dispstat_eof(2)));
  CHECK(m.regs.peek(reg::kScalerDispstat) == reg::kScalerDispstatIrqdma);
  CHECK(hvs.underrun_count(0) == 1 && hvs.underrun_count(1) == 0 && hvs.underrun_count(5) == 0);
  // A second underrun while masked is not counted.
  m.regs.poke(reg::kScalerDispstat, reg::scaler_dispstat_euflow(0));
  CHECK(hvs.handle_interrupt() == 0 && hvs.underrun_count(0) == 1);
  // Nothing pending: no write.
  m.regs.clear_log();
  CHECK(hvs.handle_interrupt() == 0 && m.regs.write_count() == 0);
  // After a flip: EUFLOW written (write-one-to-clear), the enable back.
  m.regs.poke(reg::kScalerDispstat, reg::scaler_dispstat_euflow(0));
  hvs.unmask_underrun(0);
  CHECK(m.regs.peek(reg::kScalerDispstat) == 0 && (m.regs.peek(reg::kScalerDispctrl) & (1u << 9)));
  hvs.mask_underrun(2);
  CHECK(!(m.regs.peek(reg::kScalerDispctrl) & (1u << 17)));
  // GEN4 bit positions: 13 + x.
  HvsModel m4(chip_info(Chip::Bcm2835));
  Hvs hvs4(m4.regs, chip_info(Chip::Bcm2835));
  CHECK(hvs4.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
  hvs4.unmask_underrun(1);
  CHECK(m4.regs.peek(reg::kScalerDispctrl) & (1u << 14));
  m4.regs.poke(reg::kScalerDispstat, reg::scaler_dispstat_euflow(1));
  CHECK(hvs4.handle_interrupt() == 2 && !(m4.regs.peek(reg::kScalerDispctrl) & (1u << 14)));
  // GEN6: no HVS interrupt.
  HvsModel m6(chip_info(Chip::Bcm2712C0));
  Hvs hvs6(m6.regs, chip_info(Chip::Bcm2712C0));
  CHECK(hvs6.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
  m6.regs.clear_log();
  hvs6.mask_underrun(0);
  hvs6.unmask_underrun(0);
  CHECK(hvs6.handle_interrupt() == 0 && m6.regs.accesses().empty());
}

void scanout() {
  const ChipInfo& chip = chip_info(Chip::Bcm2711);
  HvsModel m(chip);
  Hvs hvs(m.regs, chip);
  CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
  // COB 0: (44416 & ~3) - (24608 & ~3) + 4 = 19812; 1920 wide: 10 lines.
  CHECK(hvs.cob_size(0) == 19812);
  const ScanoutMode mode{1920, 2200, 1080, 1125, false};
  m.regs.poke(reg::scaler_dispstatx(0), 500);
  ScanoutPosition p = hvs.scanout_position(0, mode, false);
  CHECK(p.valid && !p.in_vblank && p.vpos == 489 && p.hpos == 0);
  m.regs.poke(reg::scaler_dispstatx(0), 10);
  p = hvs.scanout_position(0, mode, false);
  CHECK(p.valid && p.in_vblank && p.vpos == 0);
  p = hvs.scanout_position(0, mode, true);
  CHECK(p.vpos == -45);
  m.regs.poke(reg::scaler_dispstatx(0), 11);
  CHECK(hvs.scanout_position(0, mode, false).vpos == 0 && !hvs.scanout_position(0, mode, false).in_vblank);
  // Interlaced, second field: LINE 500 -> 250, odd frame counter -> hpos = htotal / 2.
  m.regs.poke(reg::scaler_dispstatx(0), 500);
  m.regs.poke(reg::kScalerDispstat1, 3u << 20);
  CHECK(hvs.frame_count(0) == 3);
  p = hvs.scanout_position(0, {1920, 2200, 540, 562, true}, false);
  CHECK(p.valid && p.vpos == 250 - 11 && p.hpos == 1100);
  // Low bits of the COB ignored.
  m.regs.poke(reg::kScalerDispbase1, (1003u << 16) | 3);
  CHECK(hvs.cob_size(1) == 1004);
  // A COB smaller than a line: no estimate; an inverted one: none either.
  CHECK(!hvs.scanout_position(1, {2000, 2200, 1080, 1125, false}, false).valid);
  m.regs.poke(reg::kScalerDispbase1, (10u << 16) | 100);
  CHECK(hvs.cob_size(1) == 0 && !hvs.scanout_position(1, mode, false).valid);
  CHECK(!hvs.scanout_position(0, {0, 0, 0, 0, false}, false).valid && !hvs.scanout_position(3, mode, false).valid);
  // Frame counters on every generation.
  m.regs.poke(reg::kScalerDispstat1, (5u << 14));
  m.regs.poke(reg::kScalerDispstat2, (63u << 14));
  CHECK(hvs.frame_count(1) == 5 && hvs.frame_count(2) == 63);
  HvsModel m4(chip_info(Chip::Bcm2835));
  Hvs hvs4(m4.regs, chip_info(Chip::Bcm2835));
  m4.regs.poke(reg::kScalerDispstat1, (7u << 18) | (9u << 12));
  m4.regs.poke(reg::kScalerDispstat2, 33u << 12);
  CHECK(hvs4.frame_count(0) == 7 && hvs4.frame_count(1) == 9 && hvs4.frame_count(2) == 33);
  HvsModel m6(chip_info(Chip::Bcm2712D0));
  Hvs hvs6(m6.regs, chip_info(Chip::Bcm2712D0));
  CHECK(hvs6.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
  m6.regs.poke(0x158, (17u << 16) | 1500);
  CHECK(hvs6.frame_count(1) == 17);
  // COB 1 on BCM2712: 19200 - 3856 + 4 = 15348; 3840 wide: 3 lines; YLINE 1500 -> 1496.
  p = hvs6.scanout_position(1, {3840, 4400, 2160, 2250, false}, false);
  CHECK(p.valid && p.vpos == 1496);
}

}  // namespace

int main() {
  bring_up_gen4();
  bring_up_gen5();
  bring_up_gen6();
  bring_up_failures();
  muxes();
  fifo_assignment();
  channels();
  flips_and_background();
  colour();
  underrun();
  scanout();
  if (g_failed) {
    printf("Vc4DisplayHvsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayHvsTest: all passed\n");
  return 0;
}
