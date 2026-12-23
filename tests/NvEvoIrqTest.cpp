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

// The display interrupt path of the NvEvo unit (DisplayEvo.md section 4, 14, 14.5) without threads (tests/KernelStubs.cpp: DeferredWork
// runs only when pumped): the PMC bits per generation, the fast routine on a fake interrupt line (display bit 26, GPIO/AUX bit 21, a
// line that is not the display's), the deferred routine handing vblank, supervisor, exceptions, GPIO edges and AUX events to the sink,
// polling with no line, a device that fell off the bus, and the exception ring running over.
#include <stdio.h>
#include <vector>
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoIrq.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeInterruptLines;
using drivertest::RegisterModel;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

struct Sink final : INvEvoEventSink {
  void on_display_events(const NvEvoEvents& events) override { seen.push_back(events); }
  std::vector<NvEvoEvents> seen;
};

// An EVO2 display whose top-level status (0x610088) follows the per-source registers, as on the hardware (14.3).
void evo2_model(RegisterModel& bar) {
  bar.define(0x61008c).write_one_to_clear();
  bar.define(0x61009c).write_one_to_clear();
  bar.define(0x6100ac).write_one_to_clear();
  for (uint32_t h = 0; h < 4; ++h) bar.define(0x6100bc + h * 0x800).write_one_to_clear();
  bar.define(0x610088).on_read([&bar](uint64_t) -> uint64_t {
    uint64_t v = 0;
    if (bar.peek(0x61008c)) v |= 1;
    if (bar.peek(0x61009c)) v |= 2;
    if (bar.peek(0x6100ac) & 7) v |= 1u << 20;
    for (uint32_t h = 0; h < 4; ++h) {
      if (bar.peek(0x6100bc + h * 0x800)) v |= 0x01000000u << h;
    }
    return v;
  });
}

void pmc_bits() {
  CHECK(nv_evo_pmc_bits(chip(0x04)).display == 0x01010000u && nv_evo_pmc_bits(chip(0x04)).gpio_aux == 0);
  CHECK(nv_evo_pmc_bits(chip(0x20)).display == 0x03010000u);
  CHECK(nv_evo_pmc_bits(chip(0x50)).display == 0x04000000u && nv_evo_pmc_bits(chip(0x50)).gpio_aux == 0x00200000u);
  CHECK(nv_evo_pmc_bits(chip(0x172)).display == 0x04000000u);
  CHECK(nv_evo_pmc_bits(chip(0x170)).display == 0);
}

void line_and_deferred() {
  RegisterModel bar("bar0", 0x1000000);
  evo2_model(bar);
  const NvEvoChip c = chip(0xd9);
  Sink sink;
  NvEvoIrq irq(bar, c, NvEvoInterruptContext{0xf, false}, nullptr, nullptr, sink);
  CHECK(!irq.start("nvevo"));   // no threads under KernelStubs: pumped
  FakeInterruptLines lines;
  CHECK(lines.attach(5, true, true, &NvEvoIrq::fast_routine, &irq, "nvevo"));
  // Not the display's: PMC has no display bit; nothing is read beyond PMC.
  bar.poke(0x000100, 0x00000100u);
  CHECK(!lines.raise(5));
  CHECK(bar.read_count(0x610088) == 0);
  // Head 2 vblank.
  bar.poke(0x000100, 0x04000000u);
  bar.poke(0x6100bc + 2 * 0x800, 1);
  CHECK(lines.raise(5));
  CHECK(bar.peek(0x6100bc + 2 * 0x800) == 0);   // acknowledged in the fast routine
  CHECK(sink.seen.empty());                     // the sink runs only in the deferred routine
  CHECK(irq.pump());
  CHECK(sink.seen.size() == 1 && sink.seen[0].vblank_heads == 0x4 && sink.seen[0].supervisor == 0);
  CHECK(!irq.pump());
  // Two interrupts before the deferred routine runs fold into one run: vblank heads 0 and 1, supervisor stage 2, an exception.
  bar.poke(0x6100bc, 1);
  CHECK(lines.raise(5));
  bar.poke(0x6100bc + 0x800, 1);
  bar.poke(0x6100ac, 0x2);
  bar.poke(0x61009c, 1u << 3);
  bar.poke(0x6101f0 + 3 * 12, 0x00003084u);
  CHECK(lines.raise(5));
  CHECK(irq.pump());
  CHECK(sink.seen.size() == 2);
  const NvEvoEvents& e = sink.seen[1];
  CHECK(e.vblank_heads == 0x3 && e.supervisor == 2 && e.exception_count == 1 && e.exceptions[0].chid == 3 && e.exceptions[0].method == 0x84);
  CHECK(bar.peek(0x6100ac) == 0 && bar.peek(0x61009c) == 0);
  // A raise with nothing pending in the display registers: claimed by nobody, no deferred run.
  CHECK(!lines.raise(5));
  CHECK(!irq.pump());
  lines.detach(5, &NvEvoIrq::fast_routine, &irq);
  irq.stop();
}

void gpio_and_aux() {
  RegisterModel bar("bar0", 0x1000000);
  bar.define(0xdc00).write_one_to_clear();
  bar.define(0xdc80).write_one_to_clear();
  bar.define(0xdc60).write_one_to_clear();
  const NvEvoChip c = chip(0xe4);
  NvEvoGpio gpio(bar, c);
  NvEvoAuxInterrupts aux(bar, c);
  CHECK(gpio.init_interrupts() == NvEvoStatus::Ok && aux.init() == NvEvoStatus::Ok);
  CHECK(gpio.set_interrupt(4, true, true, true) == NvEvoStatus::Ok);
  CHECK(aux.set(1, aux_event::kPlug | aux_event::kIrq, true) == NvEvoStatus::Ok);
  Sink sink;
  NvEvoIrq irq(bar, c, NvEvoInterruptContext{0xf, false}, &gpio, &aux, sink);
  (void)irq.start("nvevo");
  // PMC bit 21: the GPIO/AUX block only; the display registers are not read.
  bar.poke(0xdc00, 0x00000010u);
  bar.poke(0xdc60, 0x00000050u);
  CHECK(irq.fast(0x00200000u));
  CHECK(bar.read_count(0x610088) == 0);
  CHECK(irq.pump());
  CHECK(sink.seen.size() == 1 && sink.seen[0].gpio.rising == 0x10 && sink.seen[0].aux.of(1) == (aux_event::kPlug | aux_event::kIrq));
  CHECK(bar.peek(0xdc00) == 0 && bar.peek(0xdc60) == 0);
  // Nothing pending on bit 21: not handled.
  CHECK(!irq.fast(0x00200000u));
  // A PMC status without our bits.
  CHECK(!irq.fast(0x00001000u));
}

void polling() {
  RegisterModel bar("bar0", 0x1000000);
  evo2_model(bar);
  bar.define(0xdc00).write_one_to_clear();
  const NvEvoChip c = chip(0xe4);
  NvEvoGpio gpio(bar, c);
  CHECK(gpio.set_interrupt(0, false, true, true) == NvEvoStatus::Ok);
  Sink sink;
  NvEvoIrq irq(bar, c, NvEvoInterruptContext{0xf, false}, &gpio, nullptr, sink);
  FakeInterruptLines lines;
  lines.refuse_attach = true;
  CHECK(!lines.attach(5, true, true, &NvEvoIrq::fast_routine, &irq, "nvevo"));
  (void)irq.start("nvevo");
  // No line: the owner's wait loop polls, without reading PMC.
  bar.poke(0x6100bc + 3 * 0x800, 1);
  bar.poke(0xdc00, 0x00010000u);
  irq.poll();
  CHECK(sink.seen.size() == 1 && sink.seen[0].vblank_heads == 0x8 && sink.seen[0].gpio.falling == 1);
  CHECK(bar.read_count(0x000100) == 0);
  irq.poll();
  CHECK(sink.seen.size() == 1);
}

void dead_device() {
  RegisterModel bar("bar0", 0x1000000);
  const NvEvoChip c = chip(0xd9);
  Sink sink;
  NvEvoIrq irq(bar, c, NvEvoInterruptContext{0xf, false}, nullptr, nullptr, sink);
  (void)irq.start("nvevo");
  bar.set_dead(true);
  CHECK(!NvEvoIrq::fast_routine(&irq));   // PMC reads all-ones: not claimed
  irq.poll();                              // the wait loop still finds out
  CHECK(sink.seen.size() == 1 && sink.seen[0].device_lost);
}

void ring_overflow() {
  RegisterModel bar("bar0", 0x1000000);
  evo2_model(bar);
  const NvEvoChip c = chip(0xd9);
  Sink sink;
  NvEvoIrq irq(bar, c, NvEvoInterruptContext{0xf, false}, nullptr, nullptr, sink);
  (void)irq.start("nvevo");
  // 40 exceptions (channel 1) before the deferred routine runs: the ring keeps 32, the sink gets 16 of them and counts the rest.
  for (int i = 0; i < 40; ++i) {
    bar.poke(0x61009c, 1u << 1);
    bar.poke(0x6101f0 + 12, 0x00001000u | static_cast<uint32_t>(i * 4));
    CHECK(irq.fast(0x04000000u));
  }
  CHECK(irq.dropped() == 8);
  CHECK(irq.pump());
  CHECK(sink.seen.size() == 1 && sink.seen[0].exception_count == NvEvoEvents::kMaxExceptions && sink.seen[0].exceptions_dropped == 40 - 16);
  CHECK(sink.seen[0].exceptions[0].method == 0 && sink.seen[0].exceptions[15].method == 15 * 4);
  CHECK(irq.dropped() == 0);
  // The ring is empty again: the next exception gets through.
  bar.poke(0x61009c, 1u << 1);
  bar.poke(0x6101f0 + 12, 0x00001000u | 0x100u);
  CHECK(irq.fast(0x04000000u) && irq.pump());
  CHECK(sink.seen.size() == 2 && sink.seen[1].exception_count == 1 && sink.seen[1].exceptions[0].method == 0x100);
}

void nv04() {
  RegisterModel bar("bar0", 0x1000000);
  bar.define(0x600100).write_one_to_clear();
  bar.define(0x602100).write_one_to_clear();
  const NvEvoChip c = chip(0x20);
  Sink sink;
  NvEvoIrq irq(bar, c, NvEvoInterruptContext{0x3, false}, nullptr, nullptr, sink);
  (void)irq.start("nvevo");
  bar.poke(0x602100, 1);
  CHECK(irq.fast(0x02000000u) && irq.pump());
  CHECK(sink.seen.size() == 1 && sink.seen[0].vblank_heads == 0x2);
  CHECK(!irq.fast(0x04000000u));   // bit 26 is not the NV04 display's
}

}  // namespace

int main() {
  pmc_bits();
  line_and_deferred();
  gpio_and_aux();
  polling();
  dead_device();
  ring_overflow();
  nv04();
  if (g_failed) {
    printf("NvEvoIrqTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoIrqTest: all passed\n");
  return 0;
}
