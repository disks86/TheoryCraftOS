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

// Display interrupts (DisplayLegacy.md section 14), hotplug (12.18) and the frame counters (14.5) against register models whose
// IIRs, PIPESTAT status bits and hotplug status bits are write-one-to-clear: install values of every layout, the order of each handler
// (PIPESTAT status then enables, VLV_IER saved and zeroed, the south IIR before the north one, the Broadwell master), the hotplug clear
// loop and its bound, long/short decoding, underruns reported once, ERR_INT/SERR_INT masking, Gen2 16-bit access, EIR stuck bits,
// the GT hand-off, the split frame counter retry, storm handling, argument checks, and a two-thread run of the handler against
// enable/disable calls (the shadow-publishing writes).
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInterrupts.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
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

struct FakeGt final : IGtInterrupts {
  std::vector<uint32_t> calls;
  bool answer = false;
  bool gt_interrupt(uint32_t value) override {
    calls.push_back(value);
    return answer;
  }
};

constexpr uint64_t kGen2Ier = 0x20A0, kGen2Iir = 0x20A4, kGen2Imr = 0x20A8, kGen2Eir = 0x20B0, kGen2Emr = 0x20B4;

// Index of the first write to `offset` with `value` after position `from`, or -1.
long find_write(const RegisterModel& m, uint64_t offset, uint64_t value, long from = 0) {
  const auto w = m.writes();
  for (long i = from; i < static_cast<long>(w.size()); ++i) {
    if (w[i].offset == offset && w[i].value == value) return i;
  }
  return -1;
}
long find_any_write(const RegisterModel& m, uint64_t offset, long from = 0) {
  const auto w = m.writes();
  for (long i = from; i < static_cast<long>(w.size()); ++i) {
    if (w[i].offset == offset) return i;
  }
  return -1;
}

// IIR-type registers: every bit write-one-to-clear. PIPESTAT: status 15:0 and bit 31 write-one-to-clear, enables plain.
void model_gmch(Rig& rig, uint64_t pipestat_base = 0x70024) {
  rig.mmio.define(kGen2Iir).write_one_to_clear();
  rig.mmio.define(kGen2Eir).write_one_to_clear();
  rig.mmio.define(pipestat_base).write_one_to_clear(0x8000FFFFu);
  rig.mmio.define(pipestat_base + 0x1000).write_one_to_clear(0x8000FFFFu);
}

}  // namespace

static void test_layouts() {
  CHECK(interrupt_layout(Platform::I830) == InterruptLayout::Gmch);
  CHECK(interrupt_layout(Platform::GM45) == InterruptLayout::Gmch);
  CHECK(interrupt_layout(Platform::Valleyview) == InterruptLayout::Vlv);
  CHECK(interrupt_layout(Platform::Cherryview) == InterruptLayout::Vlv);
  CHECK(interrupt_layout(Platform::Ironlake) == InterruptLayout::Ilk);
  CHECK(interrupt_layout(Platform::SandyBridge) == InterruptLayout::Ilk);
  CHECK(interrupt_layout(Platform::IvyBridge) == InterruptLayout::Ivb);
  CHECK(interrupt_layout(Platform::Haswell) == InterruptLayout::Ivb);
  CHECK(interrupt_layout(Platform::Broadwell) == InterruptLayout::Bdw);
}

static void test_gmch_install_and_vblank() {
  Rig rig(Platform::I965GM, Pch::None, true);
  model_gmch(rig);
  rig.mmio.poke(0x61110, 0x20000000u);   // firmware left port B hotplug on
  FakeGt gt;
  InterruptConfig config;
  config.gt = &gt;
  config.gmch_gt_bits = 1u << 1;   // render user interrupt
  config.asle = true;
  DisplayInterrupts irq(rig.io, config);
  irq.install();
  // Always on: pipe A/B events, master error, port interrupt, ASLE (mobile, OpRegion), the GT bit.
  const uint32_t always = (1u << 6) | (1u << 4) | (1u << 15) | (1u << 17) | (1u << 0) | (1u << 1);
  CHECK(rig.mmio.peek(kGen2Imr) == (~always & 0xFFFFFFFFu));
  CHECK((rig.mmio.peek(kGen2Ier) & always) == always);
  // IIR cleared twice, PIPESTAT cleared, hotplug off.
  CHECK(rig.mmio.writes_to(kGen2Iir).size() == 2);
  CHECK(find_write(rig.mmio, 0x70024, 0x8000FFFFu) >= 0 && find_write(rig.mmio, 0x71024, 0x8000FFFFu) >= 0);
  CHECK(rig.mmio.peek(0x61110) == 0);
  // PIPESTAT: GMBUS on pipe A, legacy backlight on pipes A and B (Gen4).
  CHECK(rig.mmio.peek(0x70024) == ((1u << 27) | (1u << 22)));
  CHECK(rig.mmio.peek(0x71024) == (1u << 22));

  // Vblank on pipe B: start of vblank (enable 18) with its stale status (2) cleared in the same write.
  rig.mmio.poke(0x71024, (1u << 22) | (1u << 2));
  rig.mmio.clear_log();
  CHECK(irq.enable_pipe_events(1, kPipeVblank) == DisplayStatus::Ok);
  CHECK(rig.mmio.writes_to(0x71024).size() == 1 && rig.mmio.writes_to(0x71024)[0] == ((1u << 22) | (1u << 18) | (1u << 2)));
  CHECK(rig.mmio.peek(0x71024) == ((1u << 22) | (1u << 18)));
  CHECK(irq.enabled_pipe_events(1) == kPipeVblank);

  // The interrupt: pipe B event, start-of-vblank status and a GT bit.
  rig.mmio.poke(0x71024, rig.mmio.peek(0x71024) | (1u << 2));
  rig.mmio.poke(kGen2Iir, (1u << 4) | (1u << 1));
  rig.mmio.clear_log();
  DisplayEvents ev;
  CHECK(irq.handle(&ev));
  CHECK(ev.pipe[1] == kPipeVblank && ev.pipe[0] == 0 && ev.device == 0);
  // Status write (enables 0), then the enables, then the IIR.
  const long status_write = find_write(rig.mmio, 0x71024, 1u << 2);
  const long enable_write = find_write(rig.mmio, 0x71024, (1u << 22) | (1u << 18), status_write);
  const long iir_write = find_write(rig.mmio, kGen2Iir, (1u << 4) | (1u << 1), enable_write);
  CHECK(status_write >= 0 && enable_write > status_write && iir_write > enable_write);
  CHECK(rig.mmio.peek(kGen2Iir) == 0 && (rig.mmio.peek(0x71024) & 0xFFFF) == 0);
  CHECK(gt.calls.size() == 1 && gt.calls[0] == (1u << 1));
  CHECK(irq.vblank_count(1) == 1 && irq.vblank_count(0) == 0);
  const DisplayEvents taken = irq.take_events();
  CHECK(taken.pipe[1] == kPipeVblank);
  CHECK(!irq.take_events().any());

  // Not ours.
  CHECK(!irq.handle(&ev) && !ev.any());

  // GMBUS and legacy backlight through PIPESTAT A; ASLE through the IIR.
  rig.mmio.poke(0x70024, rig.mmio.peek(0x70024) | (1u << 11) | (1u << 6));
  rig.mmio.poke(kGen2Iir, (1u << 6) | 1u);
  CHECK(irq.handle(&ev));
  CHECK(ev.device == (kEventGmbus | kEventAsle));

  // Disable: the enable goes away, a status that latched before is dropped.
  CHECK(irq.disable_pipe_events(1, kPipeVblank) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0x71024) == (1u << 22));
}

static void test_gmch_underrun_and_error() {
  Rig rig(Platform::G45);
  model_gmch(rig);
  DisplayInterrupts irq(rig.io, {});
  irq.install();
  CHECK(irq.underrun_reporting(0));
  rig.mmio.poke(0x70024, rig.mmio.peek(0x70024) | (1u << 31));
  rig.mmio.poke(kGen2Iir, 1u << 6);
  DisplayEvents ev;
  CHECK(irq.handle(&ev) && ev.pipe[0] == kPipeFifoUnderrun);
  CHECK((rig.mmio.peek(0x70024) & (1u << 31)) == 0);   // status cleared
  CHECK(!irq.underrun_reporting(0));
  // A second underrun is cleared but not reported.
  rig.mmio.poke(0x70024, rig.mmio.peek(0x70024) | (1u << 31));
  rig.mmio.poke(kGen2Iir, 1u << 6);
  CHECK(irq.handle(&ev) && ev.pipe[0] == 0);
  // On again: stale status cleared by the write.
  rig.mmio.poke(0x70024, rig.mmio.peek(0x70024) | (1u << 31));
  CHECK(irq.set_underrun_reporting(0, true) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(0x70024) & (1u << 31)) == 0 && irq.underrun_reporting(0));

  // Master error: EIR read and cleared; a bit that stays set is masked in EMR.
  rig.mmio.define(kGen2Eir).write_one_to_clear(0x1u);   // bit 4 is stuck
  rig.mmio.poke(kGen2Eir, 0x11u);
  rig.mmio.poke(kGen2Emr, 0x100u);
  rig.mmio.poke(kGen2Iir, 1u << 15);
  CHECK(irq.handle(&ev));
  CHECK((ev.device & kEventMasterError) != 0 && ev.error_status == 0x11u);
  CHECK(rig.mmio.peek(kGen2Emr) == 0x110u);
  CHECK(irq.take_events().error_status == 0x11u);
}

static void test_gen2_narrow() {
  Rig rig(Platform::I85x, Pch::None, true);
  for (uint64_t r : {kGen2Ier, kGen2Iir, kGen2Imr, kGen2Eir, kGen2Emr}) rig.mmio.define(r).width(2);
  rig.mmio.define(kGen2Iir).width(2).write_one_to_clear();
  rig.mmio.define(0x70024).write_one_to_clear(0x8000FFFFu);
  rig.mmio.define(0x71024).write_one_to_clear(0x8000FFFFu);
  DisplayInterrupts irq(rig.io, {});
  irq.install();
  CHECK(rig.mmio.violations().empty());
  CHECK(rig.mmio.peek(kGen2Imr) == (0xFFFFu & ~((1u << 6) | (1u << 4) | (1u << 15))));
  // Gen2 has no frame counter: vblank interrupts are counted.
  CHECK(irq.enable_pipe_events(0, kPipeVblank | kPipeFlipPending) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(kGen2Imr) & (1u << 11)) == 0);   // plane A flip pending unmasked
  CHECK(rig.mmio.peek(0x70024) == (1u << 17));          // vblank enable (Gen2/Gen3 status bit 1)
  for (int i = 0; i < 3; ++i) {
    rig.mmio.poke(0x70024, rig.mmio.peek(0x70024) | (1u << 1));
    rig.mmio.poke(kGen2Iir, (1u << 6) | (1u << 11));
    DisplayEvents ev;
    CHECK(irq.handle(&ev) && ev.pipe[0] == (kPipeVblank | kPipeFlipPending));
  }
  const FrameCounter c = irq.frame_counter(0);
  CHECK(c.software && c.value == 3 && c.bits == 32);
  CHECK(rig.mmio.violations().empty());
  // Gen2/Gen3 cannot report VLV or PCH events.
  CHECK(irq.enable_pipe_events(0, kPipePrimaryFlipDone) == DisplayStatus::InvalidArgument);
  CHECK(irq.enable_pipe_events(2, kPipeVblank) == DisplayStatus::InvalidArgument);
  CHECK(irq.enable_pipe_events(0, kPipeFifoUnderrun) == DisplayStatus::InvalidArgument);
  CHECK(irq.set_pch_underrun_reporting(0, true) == DisplayStatus::WrongPlatform);
  CHECK(irq.hotplug_pins_supported() == 0);
  CHECK(irq.set_hotplug_pins(1u << kHotplugCrt) == DisplayStatus::InvalidArgument);
  bool odd = false;
  CHECK(irq.field(0, &odd) == DisplayStatus::WrongPlatform);
  bool done = false;
  CHECK(irq.flip_done(0, 0x1000, &done) == DisplayStatus::WrongPlatform);
}

static void test_gmch_hotplug() {
  Rig rig(Platform::GM45, Pch::None, true);
  model_gmch(rig);
  rig.mmio.define(0x61114).write_one_to_clear(0x7E0CFCu).read_only(0x38000300u);   // events; live status (29:27), monitor (9:8)
  rig.mmio.poke(0x14D68, 0x30u);
  DisplayInterrupts irq(rig.io, {});
  irq.install();
  const uint16_t supported = irq.hotplug_pins_supported();
  CHECK(supported == ((1u << kHotplugB) | (1u << kHotplugC) | (1u << kHotplugD) | (1u << kHotplugCrt) | (1u << kHotplugTv) |
                      (1u << kHotplugSdvoB) | (1u << kHotplugSdvoC)));
  CHECK(irq.set_hotplug_pins((1u << kHotplugB) | (1u << kHotplugCrt)) == DisplayStatus::Ok);
  // Port B, CRT with activation period 64 (G4x). GM45 is not G45: no band-gap write.
  CHECK(rig.mmio.peek(0x61110) == (0x20000000u | 0x200u | 0x100u));
  CHECK(rig.mmio.peek(0x14D68) == 0x30u);

  // Port B long pulse, AUX C done, a live status bit; a CRT event latches while the first clear is written.
  rig.mmio.poke(0x61114, 0x20000000u | 0x40000u | 0x20u);
  bool once = true;
  rig.mmio.define(0x61114).write_one_to_clear(0x7E0CFCu).read_only(0x38000300u).on_write([&](uint64_t) {
    if (once) {
      once = false;
      rig.mmio.poke_bits(0x61114, 0x800u);
    }
  });
  rig.mmio.poke(kGen2Iir, 1u << 17);
  DisplayEvents ev;
  CHECK(irq.handle(&ev));
  CHECK(ev.hotplug_long == ((1u << kHotplugB) | (1u << kHotplugCrt)) && ev.hotplug_short == 0);
  CHECK((ev.device & (kEventAuxC | kEventHotplug)) == (kEventAuxC | kEventHotplug));
  CHECK(rig.mmio.peek(0x61114) == 0x20000000u);   // live status stays, the loop ended
  // Short pulse on port B; an event on a pin not asked for is not reported.
  rig.mmio.poke(0x61114, 0x20000u | 0x80000u);
  rig.mmio.poke(kGen2Iir, 1u << 17);
  CHECK(irq.handle(&ev) && ev.hotplug_short == (1u << kHotplugB) && ev.hotplug_long == 0);
  // A status that never clears: at most 10 reads.
  rig.mmio.define(0x61114).write_one_to_clear(0x7E0CFCu).read_only(0x38000300u).on_write([&](uint64_t) { rig.mmio.poke_bits(0x61114, 0x40000u); });
  rig.mmio.poke(0x61114, 0x40000u);
  rig.mmio.poke(kGen2Iir, 1u << 17);
  const uint64_t reads_before = rig.mmio.read_count(0x61114);
  CHECK(irq.handle(&ev));
  CHECK(rig.mmio.read_count(0x61114) - reads_before == 10);

  // G45: the band-gap workaround with a port pin.
  Rig g45(Platform::G45);
  model_gmch(g45);
  g45.mmio.poke(0x14D68, 0x30u);
  DisplayInterrupts irq45(g45.io, {});
  irq45.install();
  CHECK(irq45.set_hotplug_pins(1u << kHotplugC) == DisplayStatus::Ok);
  CHECK(g45.mmio.peek(0x14D68) == 0x3Du);
  CHECK(irq45.set_hotplug_pins(1u << kHotplugTv) == DisplayStatus::InvalidArgument);   // desktop G45 has no TV

  // i945GM: CRT compare voltage 50, SDVO status at 7:6.
  Rig i945(Platform::I945GM, Pch::None, true);
  model_gmch(i945);
  i945.mmio.define(0x61114).write_one_to_clear(0xFFFFu);
  DisplayInterrupts irq945(i945.io, {});
  irq945.install();
  CHECK(irq945.set_hotplug_pins((1u << kHotplugCrt) | (1u << kHotplugSdvoC)) == DisplayStatus::Ok);
  CHECK(i945.mmio.peek(0x61110) == (0x200u | 0x20u | 0x2000000u));
  i945.mmio.poke(0x61114, 0x80u);
  i945.mmio.poke(kGen2Iir, 1u << 17);
  CHECK(irq945.handle(&ev) && ev.hotplug_long == (1u << kHotplugSdvoC));
}

static void test_vlv_chv_handler() {
  for (const Platform platform : {Platform::Valleyview, Platform::Cherryview}) {
    const bool chv = platform == Platform::Cherryview;
    Rig rig(platform);
    const uint64_t master = chv ? 0x44200 : 0x4400C;
    rig.mmio.define(0x1820A4).write_one_to_clear();
    for (uint64_t p : {0x1F0024ull, 0x1F1024ull, 0x1F4024ull}) rig.mmio.define(p).write_one_to_clear(0x8000FFFFu);
    FakeGt gt;
    InterruptConfig config;
    config.gt = &gt;
    DisplayInterrupts irq(rig.io, config);
    irq.install();
    CHECK(rig.mmio.peek(master) == 0x80000000u);
    const uint32_t events = (1u << 6) | (1u << 4) | (chv ? (1u << 9) : 0) | (1u << 17);
    CHECK(rig.mmio.peek(0x1820A8) == ~events);
    CHECK(rig.mmio.peek(0x1F0024) == (1u << 27));   // GMBUS
    CHECK(irq.pipes() == (chv ? 3 : 2));

    CHECK(irq.enable_pipe_events(0, kPipePrimaryFlipDone | kPipeSpriteFlipDone | kPipeSprite1FlipDone) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x1F0024) == ((1u << 27) | (1u << 26) | (1u << 22) | (1u << 30)));
    rig.mmio.poke(0x1F0024, rig.mmio.peek(0x1F0024) | (1u << 10) | (1u << 15));
    rig.mmio.poke(0x1820A4, (1u << 6) | (1u << 18));
    if (chv) rig.mmio.poke(0x44200, 0x80000001u);
    const uint32_t ier = rig.mmio.peek(0x1820A0);
    rig.mmio.clear_log();
    DisplayEvents ev;
    CHECK(irq.handle(&ev));
    CHECK(ev.pipe[0] == (kPipePrimaryFlipDone | kPipeSprite1FlipDone) && (ev.device & kEventMipiA) != 0);
    // master 0, IER 0, GT, PIPESTAT, IIR, IER restored, master on.
    const long m0 = find_write(rig.mmio, master, 0);
    const long ier0 = find_write(rig.mmio, 0x1820A0, 0, m0);
    const long ps = find_any_write(rig.mmio, 0x1F0024, ier0);
    const long iir = find_write(rig.mmio, 0x1820A4, (1u << 6) | (1u << 18), ps);
    const long ier1 = find_write(rig.mmio, 0x1820A0, ier, iir);
    const long m1 = find_write(rig.mmio, master, 0x80000000u, ier1);
    CHECK(m0 >= 0 && ier0 > m0 && ps > ier0 && iir > ps && ier1 > iir && m1 > ier1);
    CHECK(gt.calls.size() == 1 && gt.calls[0] == (chv ? 1u : 0u));
    CHECK(rig.mmio.peek(0x1820A0) == ier);
    // Valleyview has no SDVO or TV; ports B and C and the CRT.
    const uint16_t pins = irq.hotplug_pins_supported();
    CHECK(pins == (chv ? ((1u << kHotplugB) | (1u << kHotplugC) | (1u << kHotplugD))
                       : ((1u << kHotplugB) | (1u << kHotplugC) | (1u << kHotplugCrt))));
    CHECK(irq.set_hotplug_pins(1u << kHotplugC) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x1E1110) == 0x10000000u);
    // A GT-only interrupt is ours.
    gt.answer = true;
    CHECK(irq.handle(&ev) && !ev.any());
  }
}

static void test_ilk_handler() {
  Rig rig(Platform::Ironlake, Pch::IbexPeak);
  rig.mmio.define(0x44008).write_one_to_clear();
  rig.mmio.define(0xC4008).write_one_to_clear();
  rig.mmio.define(0xC4030).write_one_to_clear(0x00030303u);
  rig.mmio.define(0x44030).write_one_to_clear(0x3u);
  FakeGt gt;
  InterruptConfig config;
  config.gt = &gt;
  DisplayInterrupts irq(rig.io, config);
  irq.install();
  // DEIER: master and every source; DEIMR: PCH, AUX A, poison, underruns.
  CHECK((rig.mmio.peek(0x4400C) & 0x80000000u) != 0);
  CHECK(rig.mmio.peek(0x44004) == ~((1u << 21) | (1u << 20) | (1u << 23) | 1u | (1u << 8)));
  // SDE: GMBUS, AUX, poison, transcoder underruns.
  CHECK(rig.mmio.peek(0xC4004) == ~((1u << 24) | (7u << 13) | (1u << 19) | 1u | (1u << 3)));
  CHECK(irq.hotplug_pins_supported() == ((1u << kHotplugA) | (1u << kHotplugB) | (1u << kHotplugC) | (1u << kHotplugD) |
                                         (1u << kHotplugCrt) | (1u << kHotplugSdvoB)));
  rig.mmio.poke(0xE1100, 0x80000000u);
  CHECK(irq.set_hotplug_pins((1u << kHotplugA) | (1u << kHotplugB) | (1u << kHotplugCrt)) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0xC4030) == 0x10u);
  CHECK(rig.mmio.peek(0x44030) == 0x10u);
  CHECK(rig.mmio.peek(0xE1100) == (0x80000000u | 0x00F40000u));   // DAC kept, 12.11 hotplug configuration
  CHECK((rig.mmio.peek(0xC4004) & ((1u << 8) | (1u << 11))) == 0 && (rig.mmio.peek(0xC4004) & (1u << 9)) != 0);
  CHECK((rig.mmio.peek(0x44004) & (1u << 19)) == 0);

  CHECK(irq.enable_pipe_events(1, kPipeVblank | kPipeEvenField) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(0x44004) & ((1u << 15) | (1u << 14))) == 0);
  CHECK(irq.enable_pipe_events(2, kPipeVblank) == DisplayStatus::InvalidArgument);

  // PCH event with a port B long pulse and a transcoder A underrun; pipe B vblank; port A short pulse.
  rig.mmio.poke(0xC4030, 0x10u | 0x2u);
  rig.mmio.poke(0x44030, 0x10u | 0x1u);
  rig.mmio.poke(0xC4008, (1u << 8) | 1u);
  rig.mmio.poke(0x44008, (1u << 21) | (1u << 15) | (1u << 19));
  const uint32_t deier = rig.mmio.peek(0x4400C);
  rig.mmio.clear_log();
  DisplayEvents ev;
  CHECK(irq.handle(&ev));
  CHECK(ev.pipe[1] == kPipeVblank);
  CHECK(ev.hotplug_long == (1u << kHotplugB) && ev.hotplug_short == (1u << kHotplugA));
  CHECK(ev.pch_underrun == 1);
  CHECK(rig.mmio.peek(0xC4030) == 0x10u && rig.mmio.peek(0x44030) == 0x10u);   // status cleared, enables kept
  // Order: DEIER without master, SDEIER 0, SDEIIR, DEIIR, DEIER and SDEIER restored.
  const long de0 = find_write(rig.mmio, 0x4400C, deier & ~0x80000000u);
  const long sde0 = find_write(rig.mmio, 0xC400C, 0, de0);
  const long sdeiir = find_any_write(rig.mmio, 0xC4008, sde0);
  const long deiir = find_any_write(rig.mmio, 0x44008, sdeiir);
  const long de1 = find_write(rig.mmio, 0x4400C, deier, deiir);
  CHECK(de0 >= 0 && sde0 > de0 && sdeiir > sde0 && deiir > sdeiir && de1 > deiir);
  CHECK(gt.calls.size() == 1);
  // The PCH underrun was reported once: its bit is now masked.
  CHECK((rig.mmio.peek(0xC4004) & 1u) != 0);
  CHECK(irq.set_pch_underrun_reporting(0, true) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(0xC4004) & 1u) == 0);
  CHECK(irq.set_pch_underrun_reporting(2, true) == DisplayStatus::InvalidArgument);

  // CPU underrun on pipe A: reported, then masked.
  rig.mmio.poke(0x44008, 1u);
  CHECK(irq.handle(&ev) && ev.pipe[0] == kPipeFifoUnderrun);
  CHECK((rig.mmio.peek(0x44004) & 1u) != 0);
  rig.mmio.poke(0x44008, 1u);   // stale latch
  CHECK(irq.set_underrun_reporting(0, true) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(0x44004) & 1u) == 0 && rig.mmio.peek(0x44008) == 0);
  // GSE only with an OpRegion.
  CHECK((rig.mmio.peek(0x44004) & (1u << 18)) != 0);
  // Not ours.
  CHECK(!irq.handle(&ev) || gt.answer);
}

static void test_ivb_hsw_err_int() {
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  rig.mmio.define(0x44008).write_one_to_clear();
  rig.mmio.define(0xC4008).write_one_to_clear();
  rig.mmio.define(0x44040).write_one_to_clear();
  rig.mmio.define(0xC4040).write_one_to_clear();
  InterruptConfig config;
  config.asle = true;
  DisplayInterrupts irq(rig.io, config);
  irq.install();
  CHECK(rig.mmio.peek(0x44004) == ~((1u << 30) | (1u << 26) | (1u << 28) | (1u << 29)));
  CHECK(rig.mmio.peek(0xC4004) == ~((1u << 17) | (7u << 25) | (1u << 16)));
  CHECK(irq.supported_pipe_events() == (kPipeVblank | kPipePrimaryFlipDone | kPipeSpriteFlipDone | kPipeCrcDone));
  CHECK(irq.enable_pipe_events(2, kPipeVblank | kPipePrimaryFlipDone) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(0x44004) & ((1u << 10) | (1u << 13))) == 0);
  CHECK(irq.enable_pipe_events(0, kPipeVsync) == DisplayStatus::InvalidArgument);

  // ERR_INT: pipe B underrun and a pipe A CRC (not asked for: dropped), poison.
  rig.mmio.poke(0x44040, (1u << 3) | (1u << 2) | (1u << 31));
  rig.mmio.poke(0x44008, 1u << 30);
  DisplayEvents ev;
  CHECK(irq.handle(&ev));
  CHECK(ev.pipe[1] == kPipeFifoUnderrun && ev.pipe[0] == 0 && (ev.device & kEventPoison) != 0);
  CHECK(rig.mmio.peek(0x44040) == 0);
  CHECK((rig.mmio.peek(0x44004) & (1u << 30)) != 0);   // one pipe stopped reporting: DE_ERR_INT_IVB masked
  rig.mmio.poke(0x44040, 1u << 3);
  CHECK(irq.set_underrun_reporting(1, true) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0x44040) == 0 && (rig.mmio.peek(0x44004) & (1u << 30)) == 0);
  CHECK(irq.set_underrun_reporting(0, false) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(0x44004) & (1u << 30)) != 0);
  CHECK(irq.set_underrun_reporting(0, true) == DisplayStatus::Ok);
  CHECK(irq.enable_pipe_events(0, kPipeCrcDone) == DisplayStatus::Ok);
  rig.mmio.poke(0x44040, 1u << 2);
  rig.mmio.poke(0x44008, 1u << 30);
  CHECK(irq.handle(&ev) && ev.pipe[0] == kPipeCrcDone);

  // SERR_INT: transcoder C underrun; SDE_ERROR_CPT masked until every transcoder reports again.
  rig.mmio.poke(0xC4040, 1u << 6);
  rig.mmio.poke(0xC4008, 1u << 16);
  rig.mmio.poke(0x44008, 1u << 28);
  CHECK(irq.handle(&ev) && ev.pch_underrun == (1u << 2));
  CHECK((rig.mmio.peek(0xC4004) & (1u << 16)) != 0 && rig.mmio.peek(0xC4040) == 0);
  CHECK(irq.set_pch_underrun_reporting(2, true) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(0xC4004) & (1u << 16)) == 0);

  // Haswell: LPT-H has one PCH transcoder, the CRT, port A on the north side.
  Rig hsw(Platform::Haswell, Pch::LynxPointH);
  DisplayInterrupts h(hsw.io, {});
  h.install();
  CHECK(h.set_pch_underrun_reporting(1, true) == DisplayStatus::InvalidArgument);
  CHECK((h.hotplug_pins_supported() & (1u << kHotplugCrt)) != 0);
  CHECK(h.set_hotplug_pins(1u << kHotplugA) == DisplayStatus::Ok);
  CHECK((hsw.mmio.peek(0x44004) & (1u << 27)) == 0);
  Rig ult(Platform::Haswell, Pch::LynxPointLp, true, true);
  DisplayInterrupts u(ult.io, {});
  CHECK((u.hotplug_pins_supported() & (1u << kHotplugCrt)) == 0);
}

static void test_bdw() {
  Rig rig(Platform::Broadwell, Pch::LynxPointH);
  for (uint64_t r : {0x44408ull, 0x44418ull, 0x44428ull, 0x44448ull, 0x44468ull, 0xC4008ull}) rig.mmio.define(r).write_one_to_clear();
  rig.mmio.define(0x44030).write_one_to_clear(0x3u);
  FakeGt gt;
  InterruptConfig config;
  config.gt = &gt;
  DisplayInterrupts irq(rig.io, config);
  irq.install();
  CHECK(rig.mmio.peek(0x44200) == 0x80000000u);
  CHECK(rig.mmio.peek(0x44404) == ~(0x80000000u | 0x700u) && rig.mmio.peek(0x44424) == ~(0x80000000u | 0x700u));
  CHECK(rig.mmio.peek(0x44444) == ~1u);
  CHECK(rig.mmio.peek(0x44464) == ~0u);
  CHECK(irq.enable_pipe_events(1, kPipeVblank | kPipeCrcError) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0x44414) == ~(0x80000000u | 0x700u | 1u | (1u << 29)));
  CHECK(irq.enable_pipe_events(1, kPipeEvenField) == DisplayStatus::InvalidArgument);
  CHECK(irq.set_hotplug_pins(1u << kHotplugA) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(0x44444) & (1u << 3)) == 0);

  // Master: pipe B, port, GT bit 0.
  rig.mmio.poke(0x44200, 0x80000000u | (1u << 17) | (1u << 20) | 1u);
  rig.mmio.poke(0x44418, 1u | 0x100u);
  rig.mmio.poke(0x44448, (1u << 3) | 1u);
  rig.mmio.poke(0x44030, 0x10u | 0x2u);
  DisplayEvents ev;
  CHECK(irq.handle(&ev));
  CHECK(ev.pipe[1] == (kPipeVblank | kPipePlaneFault));
  CHECK((ev.device & (kEventAuxA | kEventHotplug)) == (kEventAuxA | kEventHotplug) && ev.hotplug_long == (1u << kHotplugA));
  CHECK(rig.mmio.peek(0x44418) == 0 && rig.mmio.peek(0x44448) == 0 && rig.mmio.peek(0x44030) == 0x10u);
  CHECK(rig.mmio.writes_to(0x44200).back() == 0x80000000u);
  CHECK(gt.calls.size() == 1 && (gt.calls[0] & 1u) != 0);
  // An interrupt with nothing set: not ours, master enabled again.
  rig.mmio.poke(0x44200, 0x80000000u);
  rig.mmio.clear_log();
  CHECK(!irq.handle(&ev));
  CHECK(rig.mmio.writes_to(0x44200).size() == 2 && rig.mmio.writes_to(0x44200)[1] == 0x80000000u);
  // Underrun on pipe C: reported once, masked.
  rig.mmio.poke(0x44200, 0x80000000u | (1u << 18));
  rig.mmio.poke(0x44428, 0x80000000u);
  CHECK(irq.handle(&ev) && ev.pipe[2] == kPipeFifoUnderrun);
  CHECK((rig.mmio.peek(0x44424) & 0x80000000u) != 0);
  // Power well 2 came back: the pipe B/C groups are written again from the shadows.
  rig.mmio.poke(0x44414, 0xFFFFFFFFu);
  rig.mmio.poke(0x4441C, 0);
  irq.restore_pipe_groups(0x6);
  CHECK(rig.mmio.peek(0x44414) == ~(0x80000000u | 0x700u | 1u | (1u << 29)));
  CHECK(rig.mmio.peek(0x4441C) != 0);
  CHECK(rig.mmio.peek(0x44424) == ~0x700u);

  irq.uninstall();
  CHECK(rig.mmio.peek(0x44200) == 0 && irq.hotplug_pins() == 0 && rig.mmio.peek(0x44030) == 0);
}

static void test_counters() {
  // i945: 24-bit split counter with the high-low-high retry.
  Rig gen3(Platform::I945G);
  gen3.mmio.define(0x70040).script({0x12, 0x13, 0x13});
  gen3.mmio.define(0x70044).script({0xFF000000u, 0x01000000u});
  DisplayInterrupts g3(gen3.io, {});
  const FrameCounter c = g3.frame_counter(0);
  CHECK(!c.software && c.bits == 24 && c.value == 0x1301u);
  // G4x and later: 32-bit counter, field bit, live surface.
  Rig g4x(Platform::G45);
  g4x.mmio.poke(0x71040, 0xDEADBEEFu);
  g4x.mmio.poke(0x71000, 0x80000123u);
  g4x.mmio.poke(0x711AC, 0x40000u);
  DisplayInterrupts g(g4x.io, {});
  CHECK(g.frame_counter(1).value == 0xDEADBEEFu && g.frame_counter(1).bits == 32);
  CHECK(g.scanline(1) == 0x123);
  bool odd = false, done = false;
  CHECK(g.field(1, &odd) == DisplayStatus::Ok && odd);
  CHECK(g.flip_done(1, 0x40000, &done) == DisplayStatus::Ok && done);
  CHECK(g.flip_done(1, 0x80000, &done) == DisplayStatus::Ok && !done);
  CHECK(g.flip_done(2, 0, &done) == DisplayStatus::InvalidArgument);
  // The line for timestamps (12.13.4, 14.5): G4x from PIPEDSL; i965GM from the pixel counter (23:0 / htotal), from PIPEDSL once the TV
  // encoder drives the pipe (and the frame count is the counted vblanks then).
  uint32_t line = 0;
  CHECK(g.scanout_line(1, 0, &line) == DisplayStatus::Ok && line == 0x123);
  CHECK(g.scanout_line(2, 1000, &line) == DisplayStatus::InvalidArgument && g.scanout_line(0, 1000, nullptr) == DisplayStatus::InvalidArgument);
  Rig gm(Platform::I965GM, Pch::None, true);
  gm.mmio.poke(0x70044, 0x05000000u | (1000u * 300u + 17u));
  gm.mmio.poke(0x70040, 0x0002);
  gm.mmio.poke(0x70000, 42);
  DisplayInterrupts t(gm.io, {});
  CHECK(!t.uses_scanline_counter(0));
  CHECK(t.scanout_line(0, 1000, &line) == DisplayStatus::Ok && line == 300);
  CHECK(t.scanout_line(0, 0, &line) == DisplayStatus::InvalidArgument);
  CHECK(t.frame_counter(0).value == 0x0205u && !t.frame_counter(0).software);
  t.set_scanline_counter(0, true);
  CHECK(t.uses_scanline_counter(0) && !t.uses_scanline_counter(1));
  CHECK(t.scanout_line(0, 0, &line) == DisplayStatus::Ok && line == 42);
  CHECK(t.frame_counter(0).software && t.frame_counter(0).value == t.vblank_count(0));
  t.set_scanline_counter(5, true);   // no such pipe: ignored
  CHECK(!t.uses_scanline_counter(5));
  t.set_scanline_counter(0, false);
  CHECK(!t.uses_scanline_counter(0) && t.scanout_line(0, 1000, &line) == DisplayStatus::Ok && line == 300);
  // Valleyview: the pipe block moves with DB.
  Rig vlv(Platform::Valleyview);
  vlv.mmio.poke(0x1F0040, 77);
  DisplayInterrupts v(vlv.io, {});
  CHECK(v.frame_counter(0).value == 77);
}

static void test_storms() {
  HotplugStormTracker storms;
  uint64_t t = 1000;
  uint16_t stormed = 0;
  for (uint32_t i = 0; i < 50; ++i) stormed |= storms.account(1u << kHotplugB, t + i * 1000);
  CHECK(stormed == 0);
  CHECK(storms.account(1u << kHotplugB, t + 60000) == (1u << kHotplugB));
  CHECK(storms.storming() == (1u << kHotplugB));
  // Events of a storming pin are not counted; a slow pin never storms.
  CHECK(storms.account(1u << kHotplugB, t + 70000) == 0);
  for (uint32_t i = 0; i < 100; ++i) CHECK(storms.account(1u << kHotplugC, t + i * 30000) == 0);
  CHECK(storms.reenable_due(t + 60000 + HotplugStormTracker::kReenableUs - 1) == 0);
  CHECK(storms.reenable_due(t + 60000 + HotplugStormTracker::kReenableUs) == (1u << kHotplugB));
  CHECK(storms.storming() == 0);

  // Through process_hotplug: a stormed pin is switched off in hardware and comes back after two minutes.
  Rig rig(Platform::G45);
  DisplayInterrupts irq(rig.io, {});
  irq.install();
  const uint16_t wanted = (1u << kHotplugB) | (1u << kHotplugCrt);
  CHECK(irq.set_hotplug_pins(wanted) == DisplayStatus::Ok);
  HotplugStormTracker tracker;
  HotplugReport report;
  DisplayEvents ev;
  ev.hotplug_long = 1u << kHotplugB;
  for (uint32_t i = 0; i < 50; ++i) {
    CHECK(process_hotplug(irq, tracker, ev, wanted, 1000 + i, &report) == DisplayStatus::Ok);
    CHECK(report.long_pins == (1u << kHotplugB) && report.stormed == 0);
  }
  CHECK(process_hotplug(irq, tracker, ev, wanted, 2000, &report) == DisplayStatus::Ok);
  CHECK(report.stormed == (1u << kHotplugB) && report.long_pins == 0 && report.poll == (1u << kHotplugB));
  CHECK(irq.hotplug_pins() == (1u << kHotplugCrt));
  CHECK((rig.mmio.peek(0x61110) & 0x20000000u) == 0 && (rig.mmio.peek(0x61110) & 0x200u) != 0);
  DisplayEvents none;
  CHECK(process_hotplug(irq, tracker, none, wanted, 2000 + HotplugStormTracker::kReenableUs, &report) == DisplayStatus::Ok);
  CHECK(report.long_pins == (1u << kHotplugB) && report.poll == 0);
  CHECK(irq.hotplug_pins() == wanted && (rig.mmio.peek(0x61110) & 0x20000000u) != 0);
}

// The handler on one thread, enable/disable on another: after both stop, PIPESTAT holds the enables of the last thread-side call and
// every vblank the handler saw was counted.
static void test_concurrent_shadow() {
  Rig rig(Platform::G45);
  model_gmch(rig);
  DisplayInterrupts irq(rig.io, {});
  irq.install();
  bool stop = false;
  std::thread handler([&] {
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
      rig.mmio.poke_bits(0x70024, 1u << 2);
      rig.mmio.poke_bits(kGen2Iir, 1u << 6);
      (void)irq.handle();
    }
  });
  for (int i = 0; i < 2000; ++i) {
    CHECK(irq.enable_pipe_events(0, kPipeVblank | kPipeVsync) == DisplayStatus::Ok);
    CHECK(irq.disable_pipe_events(0, kPipeVsync) == DisplayStatus::Ok);
    if (i % 2 == 1) CHECK(irq.disable_pipe_events(0, kPipeVblank) == DisplayStatus::Ok);
  }
  __atomic_store_n(&stop, true, __ATOMIC_RELEASE);
  handler.join();
  CHECK((rig.mmio.peek(0x70024) & 0xFFFF0000u) == (1u << 27));   // only GMBUS left on
  CHECK(irq.enabled_pipe_events(0) == 0);
  // A final run with vblank on: the register holds it.
  CHECK(irq.enable_pipe_events(0, kPipeVblank) == DisplayStatus::Ok);
  CHECK((rig.mmio.peek(0x70024) & 0xFFFF0000u) == ((1u << 27) | (1u << 18)));
}

int main() {
  test_layouts();
  test_gmch_install_and_vblank();
  test_gmch_underrun_and_error();
  test_gen2_narrow();
  test_gmch_hotplug();
  test_vlv_chv_handler();
  test_ilk_handler();
  test_ivb_hsw_err_int();
  test_bdw();
  test_counters();
  test_storms();
  test_concurrent_shadow();
  if (g_failed != 0) {
    printf("IntelDisplayLegacyInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyInterruptsTest: all passed\n");
  return 0;
}
