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

// Vc4DisplayL2Intc against a register model of a brcm,l2-intc (Vc4Display.md section 4): quiesce, mask/unmask through the write-one registers, pending
// = STATUS & ~MASK_STATUS acknowledged before handling, a line that is not this controller's, the input tables of BCM2711 and BCM2712 aon_intr and the
// BCM2712 disp_intr decoding (end of frame per channel, MOP, MOPLET). Four threads raise and take inputs at once (no input lost or taken twice).
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayL2Intc.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// An edge-type l2-intc: STATUS latches raised inputs, CLEAR clears them, MASK_SET / MASK_CLEAR set and clear MASK_STATUS bits. Resets fully masked.
struct IntcModel {
  RegisterModel regs{"intc", kL2WindowBytes, nullptr, true};
  IntcModel() {
    regs.define(kL2CpuStatus).read_only();
    regs.define(0x04);
    regs.define(kL2CpuClear).clears(kL2CpuStatus);
    regs.define(kL2CpuMaskStatus).reset_value(0xffffffffu).read_only();
    regs.define(kL2CpuMaskSet).on_write([this](uint64_t v) { regs.poke_bits(kL2CpuMaskStatus, v); });
    regs.define(kL2CpuMaskClear).on_write([this](uint64_t v) { regs.poke_bits(kL2CpuMaskStatus, 0, v); });
  }
  void raise(uint32_t inputs) { regs.poke_bits(kL2CpuStatus, inputs); }
};

void basics() {
  IntcModel model;
  L2Intc intc(model.regs);
  CHECK(intc.window_ok());
  model.raise(0x5);
  intc.quiesce();
  CHECK(model.regs.wrote_exactly({{kL2CpuMaskSet, 0xffffffffu}, {kL2CpuClear, 0xffffffffu}}));
  CHECK(model.regs.peek(kL2CpuStatus) == 0 && intc.masked() == 0xffffffffu);

  // A masked input stays pending in STATUS but is not taken.
  model.raise(1u << 4);
  CHECK(intc.take_pending() == 0);
  intc.unmask((1u << 4) | (1u << 5));
  CHECK(intc.masked() == ~((1u << 4) | (1u << 5)));
  model.regs.clear_log();
  CHECK(intc.take_pending() == (1u << 4));
  CHECK(model.regs.wrote_exactly({{kL2CpuClear, 1u << 4}}));   // acknowledged
  CHECK(model.regs.peek(kL2CpuStatus) == 0);
  // Nothing pending: the line was another device's, and nothing is written.
  model.regs.clear_log();
  CHECK(intc.take_pending() == 0 && model.regs.writes().empty());
  intc.mask(1u << 4);
  model.raise(1u << 4);
  CHECK(intc.pending() == 0);
  CHECK(model.regs.read_count(0x04) == 0);
  CHECK(model.regs.violations().empty());

  RegisterModel small("small", 0x10);
  L2Intc short_window(small);
  CHECK(!short_window.window_ok());
}

void tables() {
  const Optional<HdmiIntcInputs> a0 = hdmi_intc_inputs(Chip::Bcm2711, 0);
  const Optional<HdmiIntcInputs> a1 = hdmi_intc_inputs(Chip::Bcm2711, 1);
  const Optional<HdmiIntcInputs> b0 = hdmi_intc_inputs(Chip::Bcm2712D0, 0);
  const Optional<HdmiIntcInputs> b1 = hdmi_intc_inputs(Chip::Bcm2712C0, 1);
  CHECK(a0 && a1 && b0 && b1);
  CHECK(!hdmi_intc_inputs(Chip::Bcm2835, 0) && !hdmi_intc_inputs(Chip::Bcm2837, 0) && !hdmi_intc_inputs(Chip::Bcm2711, 2));
  CHECK(a0->all_mask() == 0x3f && a1->all_mask() == 0xfc0);
  CHECK(a1->cec_tx == 8 && a1->cec_rx == 7 && a1->cec_low == 6 && *a1->wakeup == 9 && a1->hpd_connected == 10 && a1->hpd_removed == 11);
  CHECK(!b0->wakeup && b0->all_mask() == ((1u << 1) | (1u << 2) | (1u << 3) | (1u << 7) | (1u << 8)));
  CHECK(b1->all_mask() == (0x1fu << 11));

  HdmiIntcEvents e = hdmi_intc_events(*a1, (1u << 8) | (1u << 11) | (1u << 3));
  CHECK(e.cec_tx && !e.cec_rx && !e.cec_low && !e.wakeup && e.hotplug);
  e = hdmi_intc_events(*a0, 1u << 3);
  CHECK(e.wakeup && !e.hotplug && e.any());
  e = hdmi_intc_events(*b0, 1u << 3);
  CHECK(e.cec_low && !e.wakeup);
  e = hdmi_intc_events(*b0, 1u << 0);
  CHECK(!e.any());

  DispIntcEvents d = disp_intc_events((1u << 2) | (1u << 16) | 1u);
  CHECK(d.end_of_frame == 0x5 && d.moplet && !d.mop);
  d = disp_intc_events((1u << 9) | (1u << 1));
  CHECK(d.end_of_frame == 0x2 && d.mop && !d.moplet);
  CHECK(disp_intr_eof_inputs(0x7) == kDispIntrEofMask && disp_intr_eof_inputs(0x2) == (1u << 9) && disp_intr_eof_inputs(0) == 0);
}

void threads() {
  // One interrupt routine (a line is handled on one core at a time) takes inputs 0..15 while a raiser raises them and a third thread masks and unmasks
  // inputs 16..31 through the write-one registers: no input is lost or taken twice, and the routine never disturbs the mask.
  IntcModel model;
  L2Intc intc(model.regs);
  intc.quiesce();
  intc.unmask(0xffffu);
  std::atomic<uint32_t> taken[16] = {};
  std::atomic<bool> stop{false};
  constexpr uint32_t kRaises = 4000;
  std::thread raiser([&] {
    for (uint32_t i = 0; i < kRaises; ++i) {
      const uint32_t input = i % 16;
      while (model.regs.peek(kL2CpuStatus) & (1u << input)) std::this_thread::yield();   // one latched edge per input
      model.raise(1u << input);
    }
  });
  std::thread masker([&] {
    for (uint32_t i = 0; !stop.load(); ++i) {
      intc.mask(1u << (16 + i % 16));
      intc.unmask(1u << (16 + (i + 7) % 16));
    }
  });
  std::thread handler([&] {
    while (!stop.load()) {
      const uint32_t p = intc.take_pending();
      for (uint32_t b = 0; b < 16; ++b)
        if (p & (1u << b)) taken[b].fetch_add(1);
    }
  });
  raiser.join();
  while (model.regs.peek(kL2CpuStatus) != 0) std::this_thread::yield();
  stop.store(true);
  handler.join();
  masker.join();
  uint32_t total = 0;
  for (auto& t : taken) total += t.load();
  CHECK(total == kRaises);
  for (uint32_t b = 0; b < 16; ++b) CHECK(taken[b].load() == kRaises / 16);
  CHECK((intc.masked() & 0xffffu) == 0);
}

}  // namespace

int main() {
  basics();
  tables();
  threads();
  if (g_failed) {
    printf("Vc4DisplayL2IntcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayL2IntcTest: all passed\n");
  return 0;
}
