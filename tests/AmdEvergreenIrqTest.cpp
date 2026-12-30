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

// Interrupts (docs/Hardware/AMD/EvergreenNorthernIslands.md 14, R600R700.md 14.1): the IH ring set-up register by register and its
// refusals; the source enables of 14.1 on the Evergreen and Cayman paths (the banked CP_INT_CNTL, both DMA traps, VBLANK, page flip,
// HPD, audio, thermal through CG_THERMAL_INT or, on Aruba, TN_CG_THERMAL_INT_CTRL), the "only when it differs" rule, the posting read, and the
// disable list; the display acknowledgement of 14.2; every source id of 14.3 through the fast routine with and without write-back, the
// overflow rule, ring wrap, the VM fault decode and clear (9.4), the deferred work; and two cores draining the ring while a producer
// fills it.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenIrq.hpp"

using namespace hardware;
using namespace hardware::amd_evergreen;
using amd_radeon::IrqSource;
using amd_radeon::RingIndex;
using drivertest::FakeAmdEvergreenGpu;
using V = std::vector<uint64_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}
constexpr uint16_t kCypress = 0x6898, kBarts = 0x6738, kSumo = 0x9640, kCayman = 0x6718, kAruba = 0x9900;

struct Events final : amd_radeon::IAmdRadeonIrqEvents {
  uint32_t hotplug_pins = 0, short_pulse_pins = 0, audio = 0, thermal_calls = 0;
  void hotplug(uint32_t pins) override { hotplug_pins |= pins; }
  void dp_short_pulse(uint32_t pins) override { short_pulse_pins |= pins; }
  void audio_format(uint32_t encoders) override { audio |= encoders; }
  void thermal() override { ++thermal_calls; }
};

struct NullIrqHardware final : amd_radeon::IAmdRadeonIrqHardware {
  void set_enables(uint64_t) override {}
  void clear_all() override {}
};

void test_ih_setup() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  gpu.mmio.poke(0x5468, 0xFFFFFFFFu);
  gpu.mmio.poke(0x3E18, 0x1);
  gpu.mmio.poke(0x3E00, 0x1);
  ih_disable(gpu.hw);
  CHECK(gpu.mmio.peek(0x3E18) == 0 && gpu.mmio.peek(0x3E00) == 0 && gpu.mmio.writes_to(0x3E08) == V{0} && gpu.mmio.writes_to(0x3E0C) == V{0});
  IhSetup s;
  s.ring_address = 0x12'2001'0000ull;
  s.writeback_address = 0x12'2000'0000ull;
  s.dummy_page_address = 0x12'2003'0000ull;
  const uint64_t from = gpu.mmio.write_count();
  CHECK(ih_program(gpu.hw, s));
  CHECK(gpu.mmio.wrote_exactly({{0x546C, 0x12200300}, {0x5468, 0xFFFFFFF6u}, {0x3E04, 0x12200100}, {0x3E00, 0x8001011Cu},
                                {0x3E14, 0x20000800}, {0x3E10, 0x12}, {0x3E08, 0}, {0x3E0C, 0}, {0x3E18, 0x01080000}},
                               from));
  CHECK(!ih_enabled(gpu.hw));
  ih_enable(gpu.hw);
  CHECK(ih_enabled(gpu.hw) && gpu.mmio.peek(0x3E18) == 0x01080001u && gpu.mmio.peek(0x3E00) == 0x8001011Du);
  s.msi = true;
  s.writeback = false;
  s.ring_bytes = 4096;
  CHECK(ih_program(gpu.hw, s) && gpu.mmio.peek(0x3E18) == 0x01080010u && gpu.mmio.peek(0x3E00) == 0x80010014u);
  const uint64_t before = gpu.mmio.write_count();
  IhSetup bad = s;
  bad.ring_bytes = 3000;
  CHECK(!ih_program(gpu.hw, bad));
  bad.ring_bytes = 512u << 10;
  CHECK(!ih_program(gpu.hw, bad));
  bad = s;
  bad.ring_address += 0x40;
  CHECK(!ih_program(gpu.hw, bad));
  bad = s;
  bad.dummy_page_address += 8;
  CHECK(!ih_program(gpu.hw, bad));
  CHECK(gpu.mmio.write_count() == before);
}

uint64_t bits(std::initializer_list<IrqSource> sources) {
  uint64_t out = 0;
  for (const IrqSource s : sources) out |= amd_radeon::irq_bit(s);
  return out;
}

void enable_ih(FakeAmdEvergreenGpu& gpu) {
  gpu.mmio.poke(0x3E18, 1);
  gpu.mmio.poke(0x3E00, 1);
}

void test_enables_evergreen() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  AmdEvergreenIrqHardware irq(gpu.hw);
  enable_ih(gpu);
  const uint64_t wanted = bits({amd_radeon::irq_ring(RingIndex::Gfx), amd_radeon::irq_ring(RingIndex::Dma0), amd_radeon::irq_vblank(0),
                                amd_radeon::irq_pflip(1), amd_radeon::irq_hpd(2), amd_radeon::irq_dp_short_pulse(3),
                                amd_radeon::irq_afmt(0), IrqSource::Thermal});
  const uint32_t reads_before = gpu.mmio.read_count(0xE50);
  irq.set_enables(wanted);
  CHECK(gpu.mmio.peek(0xC124) == ((1u << 19) | (1u << 20) | (1u << 31) | (1u << 26)));
  CHECK(gpu.mmio.peek(0xD02C) == 1 && gpu.mmio.writes_to(0xD82C).empty());
  CHECK(gpu.mmio.writes_to(0x8060) == V{0});
  CHECK(gpu.mmio.peek(0x6B40) == 1 && gpu.mmio.peek(0x6B40 + 0xC00) == 1 && gpu.mmio.writes_to(0x6B40 + 0x9800).empty());
  for (const uint32_t off : {0x0u, 0xC00u, 0x9800u, 0xA400u, 0xB000u, 0xBC00u}) CHECK(gpu.mmio.peek(0x685C + off) == 1);
  CHECK(gpu.mmio.peek(0x6038) == ((1u << 16) | (1u << 24)) && gpu.mmio.peek(0x6044) == ((1u << 16) | (1u << 24)));
  CHECK(gpu.mmio.writes_to(0x6020).empty() && gpu.mmio.writes_to(0x605C).empty());
  CHECK(gpu.mmio.peek(0x712C) == (1u << 28) && gpu.mmio.writes_to(0x712C + 0xC00).empty());
  CHECK(gpu.mmio.peek(0x734) == ((1u << 24) | (1u << 25)));
  CHECK(gpu.mmio.read_count(0xE50) == reads_before + 1);   // posting read

  // The same enables again: only CP_INT_CNTL, the DMA read-modify-write and GRBM_INT_CNTL are written.
  const uint64_t from = gpu.mmio.write_count();
  irq.set_enables(wanted);
  for (uint64_t i = from; i < gpu.mmio.write_count(); ++i) {
    const uint64_t off = gpu.mmio.writes()[i].offset;
    CHECK(off == 0xC124 || off == 0xD02C || off == 0x8060);
  }
  // Fences no longer waited for, vblank off.
  irq.set_enables(bits({amd_radeon::irq_pflip(1)}));
  CHECK(gpu.mmio.peek(0xC124) == ((1u << 19) | (1u << 20)) && gpu.mmio.peek(0xD02C) == 0 && gpu.mmio.peek(0x6B40) == 0);
  CHECK(gpu.mmio.peek(0x6B40 + 0xC00) == 1 && gpu.mmio.peek(0x6038) == 0 && gpu.mmio.peek(0x712C) == 0 && gpu.mmio.peek(0x734) == 0);

  // With the IH off the routine disables everything instead.
  gpu.mmio.poke(0x3E00, 0);
  gpu.mmio.poke(0x6020, (1u << 16) | (1u << 8) | (1u << 24));
  irq.set_enables(wanted);
  CHECK(gpu.mmio.peek(0xC124) == ((1u << 19) | (1u << 20)) && gpu.mmio.peek(0x685C) == 0 && gpu.mmio.peek(0x6020) == (1u << 8));
  CHECK(gpu.mmio.writes_to(0xEA0).back() == 0 && gpu.mmio.writes_to(0x66C8) == V{0} && gpu.mmio.writes_to(0x67C8) == V{0});

  // Fusion has two AFMT blocks and two CRTCs.
  FakeAmdEvergreenGpu sumo(chip(kSumo));
  AmdEvergreenIrqHardware sumo_irq(sumo.hw);
  enable_ih(sumo);
  sumo_irq.set_enables(bits({amd_radeon::irq_afmt(1), amd_radeon::irq_vblank(1)}));
  CHECK(sumo.mmio.peek(0x712C + 0xC00) == (1u << 28) && sumo.mmio.peek(0x6B40 + 0xC00) == 1);
  CHECK(sumo.mmio.writes_to(0x685C + 0x9800).empty());
}

void test_enables_cayman_and_aruba() {
  FakeAmdEvergreenGpu gpu(chip(kCayman));
  AmdEvergreenIrqHardware irq(gpu.hw);
  enable_ih(gpu);
  const uint64_t from = gpu.mmio.write_count();
  irq.set_enables(bits({amd_radeon::irq_ring(RingIndex::Cp2), amd_radeon::irq_ring(RingIndex::Dma1)}));
  std::vector<drivertest::RegisterModel::Write> cp;
  for (uint64_t i = from; i < gpu.mmio.write_count(); ++i) {
    const auto w = gpu.mmio.writes()[i];
    if (w.offset == 0xE44 || w.offset == 0xC124) cp.push_back(w);
  }
  const uint64_t busy_empty = (1u << 19) | (1u << 20);
  CHECK(cp.size() == 6 && cp[0].value == 0 && cp[1].value == busy_empty && cp[2].value == 1 && cp[3].value == 0 && cp[4].value == 2 &&
        cp[5].value == (1u << 26));
  CHECK(gpu.mmio.peek(0xD82C) == 1 && gpu.mmio.peek(0xD02C) == 0);
  irq.clear_all();
  CHECK(gpu.mmio.peek(0xD82C) == 0 && gpu.mmio.writes_to(0x66C8).empty());   // DCE5: one DAC

  FakeAmdEvergreenGpu aruba(chip(kAruba));
  AmdEvergreenIrqHardware aruba_irq(aruba.hw);
  enable_ih(aruba);
  aruba.mmio.poke(0x738, 0x0000A5A5);
  aruba_irq.set_enables(bits({IrqSource::Thermal}));
  CHECK(aruba.mmio.peek(0x738) == (0x0000A5A5u | (1u << 24) | (1u << 25)) && aruba.mmio.writes_to(0x734).empty());
  CHECK(aruba.mmio.writes_to(0x200).empty());   // not through the SMC window
  const size_t writes = aruba.mmio.writes_to(0x738).size();
  aruba_irq.set_enables(bits({IrqSource::Thermal}));
  CHECK(aruba.mmio.writes_to(0x738).size() == writes);   // unchanged: not written
  aruba_irq.set_enables(0);
  CHECK(aruba.mmio.peek(0x738) == 0x0000A5A5u);

  FakeAmdEvergreenGpu barts(chip(kBarts));
  AmdEvergreenIrqHardware barts_irq(barts.hw);
  barts_irq.clear_all();
  CHECK(barts.mmio.writes_to(0x66C8).empty() && barts.mmio.writes_to(0x67C8) == V{0});
}

void test_acknowledge() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  gpu.mmio.poke(0x60F4, (1u << 3) | (1u << 17));             // pipe 0: vblank, HPD1
  gpu.mmio.poke(0x60F8, (1u << 2) | (1u << 18));             // pipe 1: vline, HPD2 RX
  gpu.mmio.poke(0x6858 + 0xC00, 1);                          // CRTC 1 flip
  gpu.mmio.poke(0x7128, 1u << 28);                           // AFMT 0
  gpu.mmio.poke(0x6020, 1u << 16);
  gpu.mmio.poke(0x602C, 1u << 24);
  const DisplayInterrupts seen = acknowledge_display(gpu.hw);
  CHECK(seen.vblank == 1 && seen.vline == 2 && seen.pflip == 2 && seen.hpd == 1 && seen.hpd_rx == 2 && seen.afmt == 1);
  CHECK(gpu.mmio.writes_to(0x6858 + 0xC00) == V{0x100} && gpu.mmio.writes_to(0x6858).empty());
  CHECK(gpu.mmio.writes_to(0x6BBC) == V{0x10} && gpu.mmio.writes_to(0x6BB8 + 0xC00) == V{0x10});
  CHECK(gpu.mmio.writes_to(0x6020) == V{(1u << 16) | 1u} && gpu.mmio.writes_to(0x602C) == V{(1u << 24) | (1u << 20)});
  CHECK(gpu.mmio.writes_to(0x712C) == V{1u << 29});
  CHECK(gpu.mmio.read_count(0x6150) == 1);   // six pipes on Cypress

  FakeAmdEvergreenGpu sumo(chip(kSumo));
  (void)acknowledge_display(sumo.hw);
  CHECK(sumo.mmio.read_count(0x60F8) == 1 && sumo.mmio.read_count(0x60FC) == 0 && sumo.mmio.read_count(0x7128 + 0x9800) == 0);
}

void test_fault_names() {
  CHECK(strcmp(vm_fault_client_name(16), "CB") == 0 && strcmp(vm_fault_client_name(26), "VC") == 0);
  CHECK(strcmp(vm_fault_client_name(229), "DB_HTILE") == 0 && strcmp(vm_fault_client_name(27), "unknown") == 0);
  CHECK(strcmp(vm_fault_client_name(51), "RLC") == 0 && strcmp(vm_fault_client_name(114), "SH") == 0);
  CHECK(strcmp(vm_fault_client_name(178), "IH") == 0 && strcmp(vm_fault_client_name(0), "unknown") == 0);
  VmFault f;
  f.status = 0x5 | (112u << 12) | (1u << 24) | (3u << 25);
  CHECK(f.protections() == 5 && f.client() == 112 && f.write() && f.vmid() == 3);
}

struct IhBoard {
  explicit IhBoard(uint16_t device, uint32_t ring_bytes, bool with_writeback)
      : gpu(chip(device)), ring(ring_bytes / 4, 0), page(1024, 0), common(null_hw, events),
        ih(gpu.hw, ArrayView<uint32_t>(ring.data(), ring.size()),
           with_writeback ? ArrayView<uint32_t>(page.data(), page.size()) : ArrayView<uint32_t>(), common, nullptr) {}
  // Appends a record at the producer's position.
  void push(uint32_t source, uint32_t data) {
    ring[(at % (ring.size() * 4)) / 4] = source;
    ring[(at % (ring.size() * 4)) / 4 + 1] = data;
    at = (at + 16) % (ring.size() * 4);
  }
  void publish(bool writeback, uint32_t flags = 0) {
    if (writeback) page[2048 / 4] = at | flags;
    else gpu.mmio.poke(0x3E0C, at | flags);
  }
  FakeAmdEvergreenGpu gpu;
  std::vector<uint32_t> ring, page;
  Events events;
  NullIrqHardware null_hw;
  amd_radeon::AmdRadeonIrq common;
  AmdEvergreenIh ih;
  uint32_t at = 0;
};

void test_sources(uint16_t device, bool writeback) {
  IhBoard b(device, 4096, writeback);
  const bool cayman = b.gpu.chip.cayman_path();
  CHECK(!b.ih.on_interrupt());   // nothing: not ours
  b.gpu.mmio.poke(0xE98, 0xABCD);
  b.gpu.mmio.poke(0x14FC, 0x1234);
  b.gpu.mmio.poke(0x14DC, (112u << 12) | (2u << 25));
  b.push(1, 0);      // vblank CRTC 0
  b.push(2, 1);      // vline CRTC 1
  b.push(3, 5);      // unknown data
  b.push(10, 0);     // flip CRTC 1
  b.push(18, 0);     // flip CRTC 5
  b.push(42, 2);     // HPD 3
  b.push(42, 7);     // HPD 2 RX
  b.push(44, 3);     // audio 3
  b.push(96, 0);     // SRBM read error
  b.push(124, 0);    // UVD
  b.push(146, 0);    // VM fault
  b.push(177, 0);    // CP IB1
  b.push(181, 2);    // EOP (ring 2 on Cayman)
  b.push(224, 0);    // DMA0
  b.push(244, 0);    // DMA1
  b.push(230, 0);    // thermal
  b.push(233, 0);    // GUI idle
  b.push(200, 0);    // unknown
  b.publish(writeback);
  CHECK(b.ih.on_interrupt());
  CHECK(b.gpu.mmio.peek(0x3E08) == b.at && b.ih.rptr() == b.at);
  CHECK(b.ih.take_vblank() == 1 && b.ih.take_vline() == 2 && b.ih.take_pflip() == ((1u << 1) | (1u << 5)));
  const uint32_t want_rings = (1u << static_cast<uint32_t>(RingIndex::Uvd)) | (1u << static_cast<uint32_t>(RingIndex::Gfx)) |
                              (1u << static_cast<uint32_t>(RingIndex::Dma0)) |
                              (cayman ? (1u << static_cast<uint32_t>(RingIndex::Cp2)) | (1u << static_cast<uint32_t>(RingIndex::Dma1)) : 0);
  CHECK(b.ih.take_rings() == want_rings && b.ih.take_rings() == 0);
  CHECK(b.ih.take_gui_idle() && !b.ih.take_gui_idle());
  CHECK(b.ih.unknown_sources() == (cayman ? 2u : 3u));   // data 5 of a CRTC, source 200, and DMA1 before Cayman
  CHECK(b.ih.srbm_read_errors() == 1 && b.ih.last_srbm_read_error() == 0xABCD && b.gpu.mmio.writes_to(0xEA8) == V{1});
  VmFault fault;
  CHECK(b.ih.take_vm_fault(&fault) && fault.page == 0x1234 && fault.client() == 112 && fault.vmid() == 2 && !b.ih.take_vm_fault(&fault));
  CHECK((b.gpu.mmio.peek(0x1434) & 1) == 1 && b.ih.vm_faults() == 1);
  CHECK(b.common.pump());
  CHECK(b.events.hotplug_pins == (1u << 2) && b.events.short_pulse_pins == (1u << 1) && b.events.audio == (1u << 3) &&
        b.events.thermal_calls == 1);
  CHECK(!b.ih.on_interrupt());

  // Wrap: records across the end of the ring.
  while (b.at != 4096 - 32) {
    b.push(200, 0);
  }
  b.publish(writeback);
  CHECK(b.ih.on_interrupt());
  b.push(224, 0);
  b.push(224, 0);
  b.push(1, 0);
  b.publish(writeback);
  CHECK(b.ih.on_interrupt() && b.ih.rptr() == 16 && b.ih.take_rings() == (1u << static_cast<uint32_t>(RingIndex::Dma0)));
  CHECK(b.ih.take_vblank() == 1);

  // Overflow: continue after the oldest valid record ((wptr + 16) & mask, so the whole ring) and set the clear bit.
  const uint32_t unknown_before = b.ih.unknown_sources();
  b.gpu.mmio.poke(0x3E00, 0);
  for (uint32_t i = 0; i < 4096 / 16; ++i) b.ring[i * 4] = 200, b.ring[i * 4 + 1] = 0;
  b.publish(writeback, 1);
  CHECK(b.ih.on_interrupt());
  CHECK(b.ih.overflows() == 1 && (b.gpu.mmio.peek(0x3E00) & (1u << 31)) != 0);
  CHECK(b.ih.unknown_sources() - unknown_before == 4096 / 16 - 1 && b.ih.rptr() == b.at);
}

void test_deferred_work() {
  IhBoard b(kCypress, 4096, true);
  driver::DeferredWork work;
  std::atomic<uint32_t> runs{0};
  struct Ctx {
    std::atomic<uint32_t>* runs;
    AmdEvergreenIh* ih;
    std::atomic<uint32_t> rings{0};
  } ctx{&runs, nullptr};
  AmdEvergreenIh ih(b.gpu.hw, ArrayView<uint32_t>(b.ring.data(), b.ring.size()), ArrayView<uint32_t>(b.page.data(), b.page.size()),
                    b.common, &work);
  ctx.ih = &ih;
  CHECK(work.start("eg-ih", [](void* c) {
    Ctx* x = static_cast<Ctx*>(c);
    x->rings.fetch_or(x->ih->take_rings());
    x->runs->fetch_add(1);
  }, &ctx));
  b.push(224, 0);
  b.publish(true);
  CHECK(ih.on_interrupt());
  for (int i = 0; i < 2000 && runs.load() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(runs.load() >= 1 && ctx.rings.load() == (1u << static_cast<uint32_t>(RingIndex::Dma0)));
  work.stop();
  // A record that needs no thread (hot-plug goes to RadeonKmsCore's layer) does not signal.
  const uint32_t before = runs.load();
  b.push(42, 0);
  b.publish(true);
  CHECK(ih.on_interrupt() && runs.load() == before);
}

void test_two_cores() {
  // A producer fills a 4 KiB ring (never more than it can hold); two cores call the fast routine; every record is decoded once.
  IhBoard b(kCypress, 4096, true);
  constexpr uint32_t kRecords = 20000;
  std::atomic<bool> done{false};
  auto consumer = [&] {
    while (!done.load(std::memory_order_acquire)) (void)b.ih.on_interrupt();
    (void)b.ih.on_interrupt();
  };
  std::thread c1(consumer), c2(consumer);
  uint32_t produced = 0;
  while (produced < kRecords) {
    const uint32_t used = (b.at - b.ih.rptr()) & 4095;
    if (used >= 4096 - 64) {
      std::this_thread::yield();
      continue;
    }
    __atomic_store_n(&b.ring[b.at / 4], 200u, __ATOMIC_RELAXED);
    __atomic_store_n(&b.ring[b.at / 4 + 1], 0u, __ATOMIC_RELAXED);
    b.at = (b.at + 16) & 4095;
    __atomic_store_n(&b.page[2048 / 4], b.at, __ATOMIC_RELEASE);
    ++produced;
  }
  while (b.ih.rptr() != b.at) std::this_thread::yield();
  done.store(true, std::memory_order_release);
  c1.join();
  c2.join();
  CHECK(b.ih.unknown_sources() == kRecords && b.ih.overflows() == 0);
}

}  // namespace

int main() {
  test_ih_setup();
  test_enables_evergreen();
  test_enables_cayman_and_aruba();
  test_acknowledge();
  test_fault_names();
  test_sources(kCypress, true);
  test_sources(kCypress, false);
  test_sources(kCayman, true);
  test_deferred_work();
  test_two_cores();
  if (g_failed) {
    printf("AmdEvergreenIrqTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenIrqTest: all passed\n");
  return 0;
}
