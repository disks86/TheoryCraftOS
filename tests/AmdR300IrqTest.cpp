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

// Interrupts of R300-R500 and RS4xx-RS7xx (AMD/R300/AmdR300Irq) against docs/Hardware/AMD/R300.md 14 and 12.3: the legacy and AVIVO
// handlers against status registers that behave as the document says (write-one-to-clear, per-source acknowledges), the enable and
// disable sequences, the three MSI re-arm forms, hot-plug sense and polarity, a device that reads all ones, a source that never
// clears, the events reaching RadeonKmsCore's AmdRadeonIrq and the fence work, and the shared-control protocol under two threads.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Irq.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
namespace ar = hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id) {
  AmdR300Chip chip;
  BusFacts bus;
  bus.pcie_capability = true;
  if (!AmdR300Chip::identify(id, bus, &chip)) CHECK(false);
  return chip;
}

// The interrupt registers of 14 as the document describes them.
struct Rig {
  explicit Rig(uint16_t id) : chip(make(id)), model("mmio", 0x10000), spaces(model, FakeMc::None, chip.pcie_index_mask()), access(model, chip, time) {
    model.define(irq_reg::kGenIntStatus).write_one_to_clear();
    if (chip.avivo_interrupts()) {
      // GEN_INT_STATUS bit 0 reads set while a handled display source is pending.
      model.define(irq_reg::kGenIntStatus).on_read([this](uint64_t value) -> uint64_t {
        return (value & ~uint64_t{1}) | ((model.peek(irq_reg::kDispInterruptStatus) & irq_reg::kDispHandled) != 0 ? 1 : 0);
      });
      model.define(irq_reg::kDispInterruptStatus).read_only();
      model.define(irq_reg::kD1ModeVblankStatus).on_write([this](uint64_t v) { if (v & irq_reg::kVblankAck) model.poke_bits(irq_reg::kDispInterruptStatus, 0, irq_reg::kDispD1Vblank); });
      model.define(irq_reg::kD2ModeVblankStatus).on_write([this](uint64_t v) { if (v & irq_reg::kVblankAck) model.poke_bits(irq_reg::kDispInterruptStatus, 0, irq_reg::kDispD2Vblank); });
      model.define(irq_reg::kDcHpd1IntControl).on_write([this](uint64_t v) {
        if (v & irq_reg::kHpdAck) model.poke_bits(irq_reg::kDispInterruptStatus, 0, irq_reg::kDispHpd1), model.poke_bits(irq_reg::kDcHpd1IntControl, 0, irq_reg::kHpdAck);
      });
      model.define(irq_reg::kDcHpd2IntControl).on_write([this](uint64_t v) {
        if (v & irq_reg::kHpdAck) model.poke_bits(irq_reg::kDispInterruptStatus, 0, irq_reg::kDispHpd2), model.poke_bits(irq_reg::kDcHpd2IntControl, 0, irq_reg::kHpdAck);
      });
      model.define(irq_reg::kHdmi0AudioPacketControl).on_write([this](uint64_t v) {
        if (v & irq_reg::kHdmiAudioAck) model.poke_bits(irq_reg::kHdmi0Status, 0, irq_reg::kHdmiAudioTrigger), model.poke_bits(irq_reg::kHdmi0AudioPacketControl, 0, irq_reg::kHdmiAudioAck);
      });
    }
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
};

struct Events final : ar::IAmdRadeonIrqEvents {
  std::atomic<uint32_t> hotplug_pins{0}, audio{0};
  void hotplug(uint32_t pins) override { hotplug_pins.fetch_or(pins); }
  void dp_short_pulse(uint32_t) override {}
  void audio_format(uint32_t encoders) override { audio.fetch_or(encoders); }
  void thermal() override {}
};

uint64_t all_supported() {
  return ar::irq_bit(ar::irq_ring(ar::RingIndex::Gfx)) | ar::irq_bit(ar::irq_vblank(0)) | ar::irq_bit(ar::irq_pflip(1)) |
         ar::irq_bit(ar::irq_hpd(0)) | ar::irq_bit(ar::irq_hpd(1)) | ar::irq_bit(ar::irq_afmt(0));
}

void test_legacy_enable_disable() {
  Rig rig(0x4E44);   // R300
  AmdR300Irq irq(rig.access);
  CHECK((irq.supported_sources() & ar::irq_bit(ar::irq_afmt(0))) == 0);
  CHECK((irq.supported_sources() & ar::irq_bit(ar::IrqSource::GuiIdle)) == 0);
  rig.model.clear_log();
  irq.set_enables(all_supported() | ar::irq_bit(ar::IrqSource::GuiIdle));   // GUI idle has no enable in 14: ignored
  const uint32_t expected = irq_reg::kSwInt | irq_reg::kCrtc1Vblank | irq_reg::kCrtc2Vblank | irq_reg::kFp1Detect | irq_reg::kFp2Detect;
  CHECK(rig.model.wrote_exactly({{irq_reg::kGenIntCntl, expected}}));
  CHECK(rig.model.read_count(irq_reg::kGenIntCntl) == 1);   // the posting read
  CHECK(irq.enabled_cntl() == expected);
  // Only the software interrupt.
  rig.model.clear_log();
  irq.set_enables(ar::irq_bit(ar::irq_ring(ar::RingIndex::Gfx)));
  CHECK(rig.model.wrote_exactly({{irq_reg::kGenIntCntl, irq_reg::kSwInt}}));

  // Disable: 0, 1 ms, the handled pending bits written back (bit 19 is not one of them).
  rig.model.poke(irq_reg::kGenIntStatus, irq_reg::kSwInt | irq_reg::kCrtc1Vblank | (1u << 19));
  rig.model.clear_log();
  const uint64_t before = rig.time.total_delay_us();
  irq.clear_all();
  CHECK(rig.model.wrote_exactly({{irq_reg::kGenIntCntl, 0}, {irq_reg::kGenIntStatus, irq_reg::kSwInt | irq_reg::kCrtc1Vblank}}));
  CHECK(rig.time.total_delay_us() - before == 1000);
  CHECK(rig.model.peek(irq_reg::kGenIntStatus) == (1u << 19));
  CHECK(irq.enabled_cntl() == 0);
  CHECK(rig.model.violations().empty());
}


int fence_runs = 0;
void on_fence(void*) { __atomic_fetch_add(&fence_runs, 1, __ATOMIC_ACQ_REL); }

void test_legacy_handler() {
  Rig rig(0x4E44);   // R300: MSI re-arm through MSI_REARM_EN
  Events events;
  AmdR300Irq irq(rig.access);
  ar::AmdRadeonIrq common(irq, events);
  driver::DeferredWork fence_work;
  fence_work.start("fence", &on_fence, nullptr);   // host threads: it runs in a thread; the pump below covers both cases
  irq.connect(&common, &fence_work);

  // Nothing pending: not ours, nothing written.
  rig.model.clear_log();
  IrqRun run;
  CHECK(!irq.service(&run) && !run.ours && run.passes == 0);
  CHECK(rig.model.write_count() == 0);
  // An unhandled source only (bit 19): acknowledged, but not ours.
  rig.model.poke(irq_reg::kGenIntStatus, 1u << 19);
  CHECK(!irq.service(&run));
  CHECK(rig.model.writes_to(irq_reg::kGenIntStatus) == std::vector<uint64_t>{1u << 19});
  CHECK(rig.model.peek(irq_reg::kGenIntStatus) == 0);

  // Every handled source at once, and bit 19 with them: the whole value is written back.
  rig.model.clear_log();
  const uint32_t pending = irq_reg::kSwInt | irq_reg::kCrtc1Vblank | irq_reg::kCrtc2Vblank | irq_reg::kFp1Detect | irq_reg::kFp2Detect | (1u << 19);
  rig.model.poke(irq_reg::kGenIntStatus, pending);
  CHECK(irq.service(&run) && run.ours && run.fence && run.vblank_crtcs == 3 && run.hotplug_pins == 3 && !run.audio && run.passes == 1);
  CHECK(rig.model.wrote_exactly({{irq_reg::kGenIntStatus, pending}}));
  CHECK(irq.vblank_count(0) == 1 && irq.vblank_count(1) == 1 && irq.fence_interrupts() == 1);
  CHECK(irq.take_vblanks() == 3 && irq.take_vblanks() == 0);
  CHECK(irq.take_fence() && !irq.take_fence());
  (void)common.pump();
  CHECK(events.hotplug_pins.load() == 3);
  for (int i = 0; i < 1000 && __atomic_load_n(&fence_runs, __ATOMIC_ACQUIRE) == 0; ++i) {
    (void)fence_work.pump();
    std::this_thread::yield();
  }
  CHECK(__atomic_load_n(&fence_runs, __ATOMIC_ACQUIRE) >= 1);

  // A source that rises again while the handler runs: a second pass.
  rig.model.define(irq_reg::kGenIntStatus).script({irq_reg::kSwInt, irq_reg::kCrtc1Vblank, 0});
  CHECK(irq.service(&run) && run.passes == 2 && run.fence && run.vblank_crtcs == 1);
  // A source that never clears: bounded, counted as a storm.
  rig.model.define(irq_reg::kGenIntStatus).write_one_to_clear(0);
  rig.model.poke(irq_reg::kGenIntStatus, irq_reg::kCrtc2Vblank);
  CHECK(irq.service(&run) && run.passes == AmdR300Irq::kMaxPasses && irq.storms() == 1);
  rig.model.define(irq_reg::kGenIntStatus).write_one_to_clear();
  rig.model.poke(irq_reg::kGenIntStatus, 0);

  // MSI: every run ends with MSI_REARM_EN bit 0, even one that was not ours.
  irq.set_msi(true);
  rig.model.clear_log();
  CHECK(!irq.service());
  CHECK(rig.model.wrote_exactly({{irq_reg::kMsiRearmEn, 1}}));
  rig.model.poke(irq_reg::kGenIntStatus, irq_reg::kSwInt);
  rig.model.clear_log();
  CHECK(irq.service());
  CHECK(rig.model.wrote_exactly({{irq_reg::kGenIntStatus, irq_reg::kSwInt}, {irq_reg::kMsiRearmEn, 1}}));

  // A device that reads all ones: claimed once, marked lost, no re-arm, nothing written.
  rig.model.set_dead(true);
  rig.model.clear_log();
  CHECK(irq.service(&run) && run.device_lost && irq.device_lost());
  CHECK(rig.model.write_count() == 0);
  rig.model.set_dead(false);
  fence_work.stop();
  CHECK(rig.model.violations().empty());
}

void test_msi_forms() {
  {
    Rig rig(0x5954);   // RS480: AIC_CNTL bit 3 cleared, then set
    AmdR300Irq irq(rig.access);
    irq.set_msi(true);
    rig.model.poke(irq_reg::kAicCntl, 0x9);   // translate enable and the re-arm bit set
    rig.model.clear_log();
    (void)irq.service();
    CHECK(rig.model.wrote_exactly({{irq_reg::kAicCntl, 0x1}, {irq_reg::kAicCntl, 0x9}}));
  }
  {
    Rig rig(0x791E);   // RS690: BUS_CNTL bit 20 cleared, then set
    AmdR300Irq irq(rig.access);
    irq.set_msi(true);
    rig.model.poke(irq_reg::kBusCntl, 0x40);
    rig.model.clear_log();
    (void)irq.service();
    CHECK(rig.model.wrote_exactly({{irq_reg::kBusCntl, 0x40}, {irq_reg::kBusCntl, 0x40 | irq_reg::kRs600MsiRearm}}));
  }
  {
    Rig rig(0x7140);   // RV515: MSI_REARM_EN
    AmdR300Irq irq(rig.access);
    irq.set_msi(true);
    rig.model.clear_log();
    (void)irq.service();
    CHECK(rig.model.wrote_exactly({{irq_reg::kMsiRearmEn, 1}}));
    irq.set_msi(false);
    rig.model.clear_log();
    (void)irq.service();
    CHECK(rig.model.write_count() == 0);
  }
}

void test_avivo_enable_disable() {
  Rig rig(0x791E);   // RS690: HDMI block
  AmdR300Irq irq(rig.access);
  rig.model.poke(irq_reg::kDcHpd1IntControl, irq_reg::kHpdPolarity);   // the BIOS left a polarity
  rig.model.poke(irq_reg::kHdmi0AudioPacketControl, 0x11);             // and audio fields
  irq.capture_controls();
  CHECK(irq.hpd_control_shadow(0) == irq_reg::kHpdPolarity);
  CHECK((irq.supported_sources() & ar::irq_bit(ar::irq_afmt(0))) != 0);
  rig.model.clear_log();
  irq.set_enables(all_supported());
  CHECK(rig.model.wrote_exactly({{irq_reg::kGenIntCntl, irq_reg::kSwInt},
                                 {irq_reg::kDxModeIntMask, irq_reg::kD1VblankEnable | irq_reg::kD2VblankEnable},
                                 {irq_reg::kDcHpd1IntControl, irq_reg::kHpdPolarity | irq_reg::kHpdEnable},
                                 {irq_reg::kDcHpd2IntControl, irq_reg::kHpdEnable},
                                 {irq_reg::kHdmi0AudioPacketControl, 0x11 | irq_reg::kHdmiAudioIntEnable}}));
  CHECK(rig.model.read_count(irq_reg::kGenIntCntl) == 1);
  // Hot-plug 1 off: its enable cleared, the polarity kept.
  rig.model.clear_log();
  irq.set_enables(ar::irq_bit(ar::irq_hpd(1)));
  CHECK(rig.model.wrote_exactly({{irq_reg::kGenIntCntl, 0}, {irq_reg::kDxModeIntMask, 0},
                                 {irq_reg::kDcHpd1IntControl, irq_reg::kHpdPolarity},
                                 {irq_reg::kDcHpd2IntControl, irq_reg::kHpdEnable},
                                 {irq_reg::kHdmi0AudioPacketControl, 0x11}}));
  // Disable: HDMI enable off, GEN_INT_CNTL and DxMODE_INT_MASK 0, 1 ms, one acknowledge pass; the hot-plug enables stay.
  irq.set_enables(all_supported());
  rig.model.poke(irq_reg::kDispInterruptStatus, irq_reg::kDispD1Vblank | irq_reg::kDispHpd2);
  rig.model.poke(irq_reg::kHdmi0Status, irq_reg::kHdmiAudioTrigger);
  rig.model.poke(irq_reg::kGenIntStatus, irq_reg::kSwInt);
  rig.model.clear_log();
  const uint64_t before = rig.time.total_delay_us();
  irq.clear_all();
  CHECK(rig.time.total_delay_us() - before == 1000);
  CHECK(rig.model.wrote_exactly({{irq_reg::kHdmi0AudioPacketControl, 0x11},
                                 {irq_reg::kGenIntCntl, 0},
                                 {irq_reg::kDxModeIntMask, 0},
                                 {irq_reg::kD1ModeVblankStatus, irq_reg::kVblankAck},
                                 {irq_reg::kDcHpd2IntControl, irq_reg::kHpdEnable | irq_reg::kHpdAck},
                                 {irq_reg::kHdmi0AudioPacketControl, 0x11 | irq_reg::kHdmiAudioAck},
                                 {irq_reg::kGenIntStatus, irq_reg::kSwInt | irq_reg::kAvivoDisplayInt}}));
  CHECK(rig.model.peek(irq_reg::kDispInterruptStatus) == 0 && rig.model.peek(irq_reg::kHdmi0Status) == 0 && rig.model.peek(irq_reg::kGenIntStatus) == 0);
  CHECK((rig.model.peek(irq_reg::kDcHpd1IntControl) & irq_reg::kHpdEnable) != 0);
  CHECK(rig.model.violations().empty());
}

void test_avivo_handler() {
  Rig rig(0x791E);
  Events events;
  AmdR300Irq irq(rig.access);
  ar::AmdRadeonIrq common(irq, events);
  irq.connect(&common, nullptr);
  irq.capture_controls();
  irq.set_enables(all_supported());

  // Vertical blank of both CRTCs, both pins, audio and a fence in one run.
  rig.model.poke(irq_reg::kDispInterruptStatus, irq_reg::kDispD1Vblank | irq_reg::kDispD2Vblank | irq_reg::kDispHpd1 | irq_reg::kDispHpd2 | (1u << 16));
  rig.model.poke(irq_reg::kHdmi0Status, irq_reg::kHdmiAudioTrigger);
  rig.model.poke(irq_reg::kGenIntStatus, irq_reg::kSwInt);
  rig.model.clear_log();
  IrqRun run;
  CHECK(irq.service(&run) && run.fence && run.vblank_crtcs == 3 && run.hotplug_pins == 3 && run.audio && run.passes == 1);
  CHECK(rig.model.wrote_exactly({{irq_reg::kD1ModeVblankStatus, irq_reg::kVblankAck},
                                 {irq_reg::kD2ModeVblankStatus, irq_reg::kVblankAck},
                                 {irq_reg::kDcHpd1IntControl, irq_reg::kHpdEnable | irq_reg::kHpdAck},
                                 {irq_reg::kDcHpd2IntControl, irq_reg::kHpdEnable | irq_reg::kHpdAck},
                                 {irq_reg::kHdmi0AudioPacketControl, irq_reg::kHdmiAudioIntEnable | irq_reg::kHdmiAudioAck},
                                 {irq_reg::kGenIntStatus, irq_reg::kSwInt | irq_reg::kAvivoDisplayInt}}));
  // The DAC auto-detect bit (16) is not a handled source and stays.
  CHECK(rig.model.peek(irq_reg::kDispInterruptStatus) == (1u << 16));
  CHECK((rig.model.peek(irq_reg::kDcHpd1IntControl) & irq_reg::kHpdEnable) != 0);
  CHECK(common.pump() && events.hotplug_pins.load() == 3 && events.audio.load() == 1);
  CHECK(irq.take_fence() && irq.take_vblanks() == 3);

  // Only a display source the handler does not acknowledge (DAC auto-detect) pending: not ours.
  rig.model.poke(irq_reg::kDispInterruptStatus, 1u << 16);
  rig.model.poke(irq_reg::kHdmi0Status, 0);
  CHECK(!irq.service(&run));
  // A discrete R500 part has no HDMI block: HDMI0_STATUS is never read.
  Rig r500(0x7140);
  AmdR300Irq irq500(r500.access);
  r500.model.poke(irq_reg::kHdmi0Status, irq_reg::kHdmiAudioTrigger);
  r500.model.poke(irq_reg::kGenIntStatus, irq_reg::kSwInt);
  CHECK(irq500.service(&run) && run.fence && !run.audio);
  CHECK(r500.model.read_count(irq_reg::kHdmi0Status) == 0);
  // All ones.
  r500.model.set_dead(true);
  CHECK(irq500.service(&run) && run.device_lost);
  r500.model.set_dead(false);
  CHECK(rig.model.violations().empty() && r500.model.violations().empty());
}

void test_hotplug() {
  {
    Rig rig(0x4E44);   // legacy: FP_GEN_CNTL bit 8 sense, bit 9 polarity
    AmdR300Irq irq(rig.access);
    bool connected = true;
    rig.model.poke(irq_reg::kFpGenCntl, 0x5);
    CHECK(irq.hpd_sense(0, &connected) && !connected);
    CHECK(irq.hpd_arm(0, &connected) && !connected);
    CHECK(rig.model.peek(irq_reg::kFpGenCntl) == (0x5 | irq_reg::kFpDetectIntPolarity));   // disconnected: interrupt on connect
    rig.model.poke(irq_reg::kFp2GenCntl, irq_reg::kFpDetectSense | irq_reg::kFpDetectIntPolarity);
    CHECK(irq.hpd_arm(1, &connected) && connected);
    CHECK(rig.model.peek(irq_reg::kFp2GenCntl) == irq_reg::kFpDetectSense);                // connected: interrupt on disconnect
    CHECK(!irq.hpd_sense(2, &connected) && !irq.hpd_arm(2));
  }
  {
    Rig rig(0x7140);   // AVIVO: INT_STATUS bit 1 sense, INT_CONTROL bit 8 polarity, CONTROL bit 0 pad enable
    AmdR300Irq irq(rig.access);
    irq.capture_controls();
    bool connected = false;
    rig.model.poke(irq_reg::kDcHpd2IntStatus, irq_reg::kHpdSense);
    rig.model.poke(irq_reg::kDcHpd2IntControl, irq_reg::kHpdPolarity | irq_reg::kHpdEnable);
    irq.capture_controls();
    CHECK(irq.hpd_arm(1, &connected) && connected);
    CHECK(rig.model.peek(irq_reg::kDcHpd2IntControl) == irq_reg::kHpdEnable);
    CHECK(rig.model.peek(irq_reg::kDcHpd2Control) == irq_reg::kHpdPadEnable);
    CHECK(irq.hpd_arm(0, &connected) && !connected);
    CHECK(rig.model.peek(irq_reg::kDcHpd1IntControl) == irq_reg::kHpdPolarity && irq.hpd_control_shadow(0) == irq_reg::kHpdPolarity);
    CHECK(rig.model.violations().empty());
  }
}

// One thread toggles the hot-plug enable while another core keeps acknowledging hot-plug interrupts: the enable written last by the
// thread is what the register holds at the end (the acknowledge never writes back a stale enable).
void test_shared_control_threads() {
  Rig rig(0x793F);   // RS600
  AmdR300Irq irq(rig.access);
  irq.capture_controls();
  std::atomic<bool> stop{false};
  std::thread handler([&] {
    while (!stop.load()) {
      rig.model.poke_bits(irq_reg::kDispInterruptStatus, irq_reg::kDispHpd1);
      (void)irq.service();
      rig.model.clear_log();
    }
  });
  bool last = false;
  for (uint32_t i = 0; i < 4000; ++i) {
    last = (i & 1) == 0;
    irq.set_enables(last ? ar::irq_bit(ar::irq_hpd(0)) : 0);
    CHECK(((irq.hpd_control_shadow(0) & irq_reg::kHpdEnable) != 0) == last);
  }
  stop = true;
  handler.join();
  CHECK(((rig.model.peek(irq_reg::kDcHpd1IntControl) & irq_reg::kHpdEnable) != 0) == last);
  CHECK((rig.model.peek(irq_reg::kDcHpd1IntControl) & ~irq_reg::kHpdAck) == irq.hpd_control_shadow(0));
  CHECK(rig.model.violations().empty());
}

}  // namespace

int main() {
  test_legacy_enable_disable();
  test_legacy_handler();
  test_msi_forms();
  test_avivo_enable_disable();
  test_avivo_handler();
  test_hotplug();
  test_shared_control_threads();
  if (g_failed != 0) {
    printf("AmdR300IrqTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300IrqTest: all passed\n");
  return 0;
}
