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

// R600/R700 interrupts (R600R700/AmdR600Irq) against a register model: the IH ring set-up of 14.1 register by register (with and
// without write-back, with and without MSI), disable, the source enables of 14.2 for every source on DCE2, DCE3 and DCE3.2 chips
// and R600 without a thermal interrupt, clear-all keeping only the HPD polarity, the RadeonKmsCore reference counts driving them,
// processing records of every source id of 14.3 with the display acknowledge, spurious records, unknown ids, ring wrap, overflow,
// the hot-plug pins (enable values, sense, polarity), and two threads processing at once.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Irq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using amd_radeon::IrqSource;
using amd_radeon::RingIndex;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kRingGpu = 0x40000000ull;
constexpr uint64_t kWbGpu = 0x1'4010'0000ull;
constexpr uint32_t kRingBytes = 65536;
using V = std::vector<uint64_t>;

struct alignas(4096) Page {
  uint8_t bytes[4096] = {};
};

struct Sink final : IAmdR600IrqSink {
  std::vector<std::string> events;
  std::atomic<uint32_t> count{0};
  bool record = true;
  void add(const std::string& e) {
    ++count;
    if (record) events.push_back(e);
  }
  void fence(RingIndex ring) override { add("fence" + std::to_string(static_cast<int>(ring))); }
  void vblank(uint32_t crtc) override { add("vblank" + std::to_string(crtc)); }
  void vline(uint32_t crtc) override { add("vline" + std::to_string(crtc)); }
  void page_flip(uint32_t crtc) override { add("flip" + std::to_string(crtc)); }
  void hotplug(uint32_t pin) override { add("hpd" + std::to_string(pin)); }
  void audio_format(uint32_t block) override { add("audio" + std::to_string(block)); }
  void thermal(bool high) override { add(high ? "thermal-high" : "thermal-low"); }
  void gui_idle() override { add("idle"); }
};

struct Board {
  FakeDriverTime time;
  RegisterModel bar{"bar2", 0x10000};
  std::vector<uint32_t> ring = std::vector<uint32_t>(kRingBytes / 4, 0);
  Page page;
  AmdR600Chip chip;
  AmdR600Mmio mmio;
  AmdR600Writeback writeback;
  AmdR600Irq irq;
  uint32_t wptr = 0;
  Board(const AmdR600Chip& c, bool with_writeback) : chip(c), mmio(bar, chip, time), irq(mmio, writeback) {
    if (with_writeback) {
      writeback.cpu = ByteView(page.bytes, sizeof(page.bytes));
      writeback.gpu = kWbGpu;
    }
  }
  // The chip writes a record and moves its write pointer (register and write-back word).
  void post(uint32_t source, uint32_t data) {
    ring[wptr / 4] = source | 0xABCD00u;   // the high bits of word 0 are not part of the id
    ring[wptr / 4 + 1] = data | 0xF0000000u;
    wptr = (wptr + 16) & (kRingBytes - 1);
    publish(wptr);
  }
  void publish(uint32_t value) {
    bar.poke(r6::kIhRbWptr, value);
    for (int i = 0; i < 4; ++i) page.bytes[2048 + i] = static_cast<uint8_t>(value >> (8 * i));
  }
};

void test_init_enable_disable() {
  Board b(AmdR600Chip::for_tests(Family::RV770, 0x9440), true);
  CHECK(!b.irq.enable(0x1000, false));   // no ring yet
  CHECK(!b.irq.init(ArrayView<uint32_t>(b.ring.data(), 512), kRingGpu));
  CHECK(!b.irq.init(ArrayView<uint32_t>(b.ring.data(), 3000), kRingGpu));
  CHECK(!b.irq.init(ArrayView<uint32_t>(b.ring.data(), b.ring.size()), kRingGpu + 0x10));
  CHECK(b.irq.init(ArrayView<uint32_t>(b.ring.data(), b.ring.size()), kRingGpu));
  b.bar.poke(r6::kIhCntl, 1);
  b.bar.poke(r6::kIhRbCntl, 1);
  b.irq.disable();
  CHECK(b.bar.peek(r6::kIhCntl) == 0 && b.bar.peek(r6::kIhRbCntl) == 0 && !b.irq.enabled());
  CHECK(b.bar.writes_to(r6::kIhRbRptr) == V({0}) && b.bar.writes_to(r6::kIhRbWptr) == V({0}));
  CHECK(b.bar.peek(r6::kCpIntCntl) == ((1u << 19) | (1u << 20)) && b.bar.peek(r6::kDxmodeIntMask) == 0);
  b.bar.clear_log();
  b.bar.poke(r6::kInterruptCntl, 0xFF);
  CHECK(b.irq.enable(0x12345600ull, false));
  CHECK(b.bar.writes_to(r6::kInterruptCntl2) == V({0x123456}) && b.bar.peek(r6::kInterruptCntl) == 0xF6u);
  CHECK(b.bar.writes_to(r6::kIhRbBase) == V({kRingGpu >> 8}));
  const uint32_t cntl = (1u << 16) | (1u << 31) | (14u << 1) | (1u << 8);
  CHECK(b.bar.writes_to(r6::kIhRbCntl).front() == cntl);
  CHECK(b.bar.writes_to(r6::kIhRbWptrAddrLo) == V({static_cast<uint32_t>(kWbGpu + 2048)}) && b.bar.writes_to(r6::kIhRbWptrAddrHi) == V({1}));
  const uint32_t ih_cntl = (0x10u << 15) | (0x10u << 20);
  CHECK(b.bar.writes_to(r6::kIhCntl).front() == ih_cntl);
  CHECK(b.bar.peek(r6::kIhCntl) == (ih_cntl | 1u) && b.bar.peek(r6::kIhRbCntl) == (cntl | 1u) && b.irq.enabled());
  CHECK(b.bar.wrote_in_order({{r6::kIhRbBase, kRingGpu >> 8}, {r6::kIhRbCntl, cntl}, {r6::kIhRbRptr, 0}, {r6::kIhCntl, ih_cntl},
                              {r6::kCpIntCntl, (1u << 19) | (1u << 20)}, {r6::kIhCntl, ih_cntl | 1u}, {r6::kIhRbCntl, cntl | 1u}}));
  // MSI and no write-back.
  Board m(AmdR600Chip::for_tests(Family::RV610, 0x94C1), false);
  CHECK(m.irq.init(ArrayView<uint32_t>(m.ring.data(), 1024), kRingGpu));
  CHECK(m.irq.enable(0, true));
  CHECK(m.bar.writes_to(r6::kIhRbCntl).front() == ((1u << 16) | (1u << 31) | (10u << 1)));
  CHECK(m.bar.writes_to(r6::kIhRbWptrAddrLo).empty());
  CHECK(m.bar.writes_to(r6::kIhCntl).front() == (ih_cntl | (1u << 4)));
}

uint64_t bits(std::initializer_list<IrqSource> sources) {
  uint64_t v = 0;
  for (IrqSource s : sources) v |= amd_radeon::irq_bit(s);
  return v;
}

void test_enables(Family family, uint16_t device) {
  Board b(AmdR600Chip::for_tests(family, device), true);
  const AmdR600Chip& chip = b.chip;
  const uint32_t pins = hpd_pin_count(chip);
  CHECK(pins == (chip.display() == AmdR600Display::Dce2 ? 3u : 6u));
  for (uint32_t p = 0; p < pins; ++p) {
    AmdR600HpdPin pin;
    CHECK(hpd_pin(chip, p, &pin));
    b.bar.poke(pin.int_control, kHpdIntPolarity | kHpdIntEnable | kHpdIntAck);
  }
  AmdR600HpdPin none;
  CHECK(!hpd_pin(chip, pins, &none));
  const uint32_t thermal = chip.r7xx() ? 0x734u : 0x7F8u;
  b.bar.poke(r6::kDmaCntl, 0x10);
  b.irq.clear_all();
  CHECK(b.bar.peek(r6::kDmaCntl) == 0x10 && b.bar.peek(r6::kGrbmIntCntl) == 0);
  for (uint32_t p = 0; p < pins; ++p) {
    AmdR600HpdPin pin;
    CHECK(hpd_pin(chip, p, &pin) && b.bar.peek(pin.int_control) == kHpdIntPolarity);
  }
  const bool dce2 = chip.display() == AmdR600Display::Dce2;
  CHECK(b.bar.writes_to(dce2 ? 0x7838 : 0x7038) == V({0}) && b.bar.writes_to(dce2 ? 0x7A38 : 0x7138) == V({0}));
  if (chip.is(Family::R600)) {
    CHECK(b.bar.writes_to(0x7F8).empty() && b.bar.writes_to(0x734).empty());
  } else {
    CHECK(b.bar.peek(thermal) == ((1u << 24) | (1u << 25)));
  }
  // Everything on.
  b.bar.clear_log();
  const uint64_t all = bits({amd_radeon::irq_ring(RingIndex::Gfx), amd_radeon::irq_ring(RingIndex::Dma0), amd_radeon::irq_vblank(0),
                             amd_radeon::irq_vblank(1), amd_radeon::irq_hpd(0), amd_radeon::irq_hpd(pins - 1), amd_radeon::irq_afmt(0),
                             amd_radeon::irq_afmt(1), IrqSource::Thermal, IrqSource::GuiIdle});
  b.irq.set_enables(all);
  CHECK(b.bar.peek(r6::kCpIntCntl) == ((1u << 19) | (1u << 20) | (1u << 31) | (1u << 26)));
  CHECK(b.bar.peek(r6::kDmaCntl) == 0x11 && b.bar.peek(r6::kDxmodeIntMask) == 0x101);
  CHECK(b.bar.peek(r6::kD1grphInterruptControl) == 1 && b.bar.peek(r6::kD2grphInterruptControl) == 1);
  AmdR600HpdPin first, last, middle;
  CHECK(hpd_pin(chip, 0, &first) && hpd_pin(chip, pins - 1, &last) && hpd_pin(chip, 1, &middle));
  CHECK(b.bar.peek(first.int_control) == (kHpdIntPolarity | kHpdIntEnable) && b.bar.peek(last.int_control) == (kHpdIntPolarity | kHpdIntEnable));
  CHECK(b.bar.peek(middle.int_control) == kHpdIntPolarity);
  CHECK((b.bar.peek(0x7408) & (1u << 28)) != 0 && (b.bar.peek(dce2 ? 0x7708 : 0x7808) & (1u << 28)) != 0);
  if (!chip.is(Family::R600)) CHECK(b.bar.peek(thermal) == 0);
  CHECK(b.bar.peek(r6::kGrbmIntCntl) == (1u << 19) && b.bar.read_count(r6::kSrbmStatus) == 1);
  // Only the vertical blank of CRTC 2.
  b.irq.set_enables(bits({amd_radeon::irq_vblank(1)}));
  CHECK(b.bar.peek(r6::kCpIntCntl) == ((1u << 19) | (1u << 20)) && b.bar.peek(r6::kDmaCntl) == 0x10 && b.bar.peek(r6::kDxmodeIntMask) == 0x100);
  CHECK(b.bar.peek(r6::kD1grphInterruptControl) == 1 && b.bar.peek(r6::kGrbmIntCntl) == 0);
  if (!chip.is(Family::R600)) CHECK(b.bar.peek(thermal) == ((1u << 24) | (1u << 25)));
}

void test_hpd_pins() {
  for (Family family : {Family::RV670, Family::RV620, Family::RV730}) {
    Board b(AmdR600Chip::for_tests(family, 0x1234), false);
    const AmdR600Display display = b.chip.display();
    const uint32_t want = display == AmdR600Display::Dce2 ? 1u : (0x9C4u | (0xFAu << 16) | (display == AmdR600Display::Dce32 ? 1u << 28 : 0u));
    CHECK(hpd_enable_value(b.chip) == want);
    AmdR600HpdPin pin;
    CHECK(hpd_pin(b.chip, 2, &pin));
    CHECK(pin.control == (display == AmdR600Display::Dce2 ? 0x7D24u : 0x7D20u));
    CHECK(pin.int_status == (display == AmdR600Display::Dce2 ? 0x7D28u : 0x7D18u));
    CHECK(pin.int_control == (display == AmdR600Display::Dce2 ? 0x7D2Cu : 0x7D1Cu));
    // Disconnected: polarity set (catch the connect). Connected: polarity clear.
    CHECK(hpd_enable(b.mmio, 2, true) && b.bar.peek(pin.control) == want && b.bar.peek(pin.int_control) == kHpdIntPolarity);
    CHECK(!hpd_sense(b.mmio, 2));
    b.bar.poke(pin.int_status, kHpdSense);
    CHECK(hpd_sense(b.mmio, 2) && hpd_set_polarity(b.mmio, 2) && b.bar.peek(pin.int_control) == 0);
    CHECK(hpd_enable(b.mmio, 2, false) && b.bar.peek(pin.control) == 0);
    CHECK(!hpd_enable(b.mmio, 6, true) && !hpd_sense(b.mmio, 6) && !hpd_set_polarity(b.mmio, 6));
  }
}

void test_process() {
  Board b(AmdR600Chip::for_tests(Family::RV770, 0x9440), true);
  CHECK(b.irq.init(ArrayView<uint32_t>(b.ring.data(), b.ring.size()), kRingGpu));
  Sink sink;
  CHECK(b.irq.process(sink) == 0);   // not enabled
  CHECK(b.irq.enable(0, true));
  CHECK(b.irq.process(sink) == 0);   // nothing written
  // Latched display status for every display source.
  b.bar.poke(r6::kD1modeVblankStatus, 1);
  b.bar.poke(r6::kD2modeVlineStatus, 1);
  b.bar.poke(r6::kD2grphInterruptStatus, 1);
  AmdR600HpdPin pin4;
  CHECK(hpd_pin(b.chip, 4, &pin4));
  b.bar.poke(pin4.int_status, kHpdIntStatus | kHpdSense);
  b.bar.poke(pin4.int_control, kHpdIntPolarity | kHpdIntEnable);
  b.bar.poke(0x7804, 1u << 29);   // HDMI1 format change pending
  b.post(1, 0);      // vblank 0
  b.post(5, 1);      // vline 1
  b.post(11, 0);     // flip 1
  b.post(19, 10);    // HPD5 -> pin 4
  b.post(21, 5);     // HDMI block 1
  b.post(124, 0);
  b.post(176, 0);
  b.post(177, 0);
  b.post(178, 0);
  b.post(181, 0);
  b.post(224, 0);
  b.post(230, 0);
  b.post(231, 0);
  b.post(233, 0);
  b.post(1, 0);      // a second vblank 0 without a latched bit: spurious
  b.post(9, 0);      // flip 0 without a latched bit: spurious
  b.post(77, 0);     // unknown
  b.post(19, 3);     // HPD data without a pin
  b.post(1, 7);      // CRTC data that is neither vblank nor vline
  b.bar.clear_log();
  CHECK(b.irq.process(sink) == 19);
  const std::vector<std::string> want = {"vblank0", "vline1", "flip1", "hpd4", "audio1", "fence5", "fence0", "fence0", "fence0",
                                         "fence0", "fence3", "thermal-high", "thermal-low", "idle"};
  CHECK(sink.events == want);
  const AmdR600IrqStats s = b.irq.stats();
  CHECK(s.records == 19 && s.spurious == 2 && s.unknown == 3 && s.overflows == 0);
  // The acknowledge writes, the rptr after every record, and the HPD polarity flipped (connected: clear).
  CHECK(b.bar.writes_to(r6::kD1modeVblankStatus) == V({1u << 4}) && b.bar.writes_to(r6::kD2modeVlineStatus) == V({1u << 4}));
  CHECK(b.bar.writes_to(r6::kD2grphInterruptStatus) == V({1u << 8}) && b.bar.writes_to(r6::kD1grphInterruptStatus).empty());
  CHECK((b.bar.peek(pin4.int_control) & kHpdIntAck) != 0 && (b.bar.peek(pin4.int_control) & kHpdIntPolarity) == 0);
  CHECK((b.bar.peek(0x7808) & (1u << 29)) != 0);
  const std::vector<uint64_t> rptrs = b.bar.writes_to(r6::kIhRbRptr);
  CHECK(rptrs.size() == 19 && rptrs.front() == 16 && rptrs.back() == 19 * 16 && b.irq.rptr() == 19 * 16);
  CHECK(b.bar.read_count(r6::kIhRbWptr) == 0);   // MSI with write-back: the register is not read

  // Wrap: records across the end of the ring.
  b.wptr = b.irq.rptr();
  while (b.wptr != kRingBytes - 16) {
    b.post(233, 0);
  }
  sink.events.clear();
  CHECK(b.irq.process(sink) == (kRingBytes - 16 - 19 * 16) / 16);
  b.post(181, 0);
  b.post(224, 0);
  sink.events.clear();
  CHECK(b.irq.process(sink) == 2 && b.irq.rptr() == 16 && sink.events == std::vector<std::string>({"fence0", "fence3"}));

  // Overflow: continue after the oldest record that was not overwritten, and clear the flag.
  b.wptr = 0x200;
  b.ring[(0x210) / 4] = 224;
  b.ring[(0x210) / 4 + 1] = 0;
  for (uint32_t at = 0x220; at != 0x200; at = (at + 16) & (kRingBytes - 1)) {
    b.ring[at / 4] = 233;
    b.ring[at / 4 + 1] = 0;
  }
  b.publish(0x200 | 1);
  // The chip drops the overflow flag when IH_WPTR_OVERFLOW_CLEAR is written.
  b.bar.define(r6::kIhRbCntl).on_write([&b](uint64_t v) {
    if (v & (1u << 31)) b.publish(b.wptr);
  });
  b.bar.clear_log();
  sink.events.clear();
  sink.record = false;
  sink.count = 0;
  CHECK(b.irq.process(sink) == kRingBytes / 16 - 1);
  CHECK(b.irq.stats().overflows == 1 && b.irq.rptr() == 0x200);
  CHECK((b.bar.peek(r6::kIhRbCntl) & (1u << 31)) != 0);
  sink.record = true;
}

void test_process_without_msi() {
  Board b(AmdR600Chip::for_tests(Family::RV670, 0x9501), false);
  CHECK(b.irq.init(ArrayView<uint32_t>(b.ring.data(), 1024), kRingGpu));
  CHECK(b.irq.enable(0, false));
  Sink sink;
  b.wptr = 0;
  b.ring[0] = 181;
  b.ring[4] = 19;   // HPD1 without the latched bit
  b.ring[5] = 0;
  b.bar.poke(r6::kIhRbWptr, 32);
  CHECK(b.irq.process(sink) == 2 && sink.events == std::vector<std::string>({"fence0"}) && b.irq.stats().spurious == 1);
  CHECK(b.bar.read_count(r6::kIhRbWptr) >= 2);
  b.irq.suspend();
  CHECK(!b.irq.enabled() && b.irq.process(sink) == 0 && b.irq.rptr() == 0);
}

void test_reference_counts() {
  Board b(AmdR600Chip::for_tests(Family::RV730, 0x9490), true);
  struct Events final : amd_radeon::IAmdRadeonIrqEvents {
    void hotplug(uint32_t) override {}
    void dp_short_pulse(uint32_t) override {}
    void audio_format(uint32_t) override {}
    void thermal() override {}
  } events;
  amd_radeon::AmdRadeonIrq irq(b.irq, events);
  irq.get(amd_radeon::irq_vblank(0));
  CHECK(b.bar.peek(r6::kDxmodeIntMask) == 0);   // not installed: nothing programmed
  (void)irq.install();
  CHECK(b.bar.peek(r6::kDxmodeIntMask) == 1);
  irq.get(amd_radeon::irq_ring(RingIndex::Dma0));
  CHECK((b.bar.peek(r6::kDmaCntl) & 1) == 1);
  irq.put(amd_radeon::irq_ring(RingIndex::Dma0));
  irq.put(amd_radeon::irq_vblank(0));
  CHECK(b.bar.peek(r6::kDxmodeIntMask) == 0 && (b.bar.peek(r6::kDmaCntl) & 1) == 0);
  irq.uninstall();
}

// Two CPUs taking the interrupt at once: every record is handled exactly once.
void test_two_threads() {
  Board b(AmdR600Chip::for_tests(Family::RV770, 0x9440), true);
  CHECK(b.irq.init(ArrayView<uint32_t>(b.ring.data(), b.ring.size()), kRingGpu));
  CHECK(b.irq.enable(0, true));
  Sink sink;
  sink.record = false;
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> handled{0};
  auto worker = [&] {
    while (!stop.load()) handled += b.irq.process(sink);
  };
  std::thread t1(worker), t2(worker);
  for (uint32_t i = 0; i < 2000; ++i) {
    b.ring[b.wptr / 4] = 224;
    b.ring[b.wptr / 4 + 1] = 0;
    const uint32_t next = (b.wptr + 16) & (kRingBytes - 1);
    b.wptr = next;
    __atomic_store_n(reinterpret_cast<uint32_t*>(b.page.bytes + 2048), next, __ATOMIC_RELEASE);
    while (i + 1 - handled.load() > 1000) std::this_thread::yield();   // keep room in the ring
  }
  while (handled.load() < 2000) std::this_thread::yield();
  stop = true;
  t1.join();
  t2.join();
  CHECK(handled.load() == 2000 && sink.count.load() == 2000);
}

}  // namespace

int main() {
  test_init_enable_disable();
  test_enables(Family::R600, 0x9400);
  test_enables(Family::RV670, 0x9501);
  test_enables(Family::RV620, 0x95C0);
  test_enables(Family::RV770, 0x9440);
  test_enables(Family::RV710, 0x9540);
  test_hpd_pins();
  test_process();
  test_process_without_msi();
  test_reference_counts();
  test_two_threads();
  if (g_failed) {
    printf("AmdR600IrqTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600IrqTest: all passed\n");
  return 0;
}
