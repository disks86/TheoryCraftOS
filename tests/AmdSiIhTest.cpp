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

// Host test of the interrupt handler block (docs/Hardware/AMD/SouthernSeaIslands.md section 14) against FakeAmdSiGpu, FakeAmdSiVram and
// DmaArena memory. The IH side of the test is a small model written from 14.1: it finds the ring through IH_RB_BASE and the GART table the
// VM registers point at (as the hardware does with MC_VMID 0), writes 16-byte entries there, advances IH_RB_WPTR (or the write-back mirror
// at IH_RB_WPTR_ADDR) and sets RB_OVERFLOW when it laps the read pointer. Covered: the set-up order, entry and source decoding (14.2),
// handling with and without the mirror, wrap-around, overflow recovery, one CPU at a time with several threads calling in, the enables and
// the "disable all" sequence of 14.3, and create() failing at every allocation with everything given back.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiIh.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::FakeAmdSiVram;
using amdsitest::Gen;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramMc = 0x0;
constexpr uint64_t kGartStart = 0x100000000ull;
constexpr uint64_t kDummyBus = 0x7000;

struct Rig {
  explicit Rig(Gen gen, Chip chip) : gpu(gen), access(gpu.bar, gen == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time), vm(access, chip),
                                     window(kVramMc, 4 << 20), vram(window, kVramMc, 1ull << 30), gart(vram, vm), info(chip_info(chip)) {
    if (!vram.reset(0x10000) || !gart.create(kGartStart, 64 << 20)) abort();
    // What VM enabling leaves for context 0: the table base and the range (the model translates through them).
    gpu.bar.poke(0x153C, gart.table() >> 12);
    gpu.bar.poke(0x155C, kGartStart >> 12);
  }
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiVm vm;
  FakeAmdSiVram window;
  AmdSiVram vram;
  AmdSiGart gart;
  const ChipInfo& info;
  drivertest::DmaArena arena;
};

// --- The IH model ---------------------------------------------------------------------------------------------------------------------
struct IhModel {
  // IH_WPTR_OVERFLOW_CLEAR (IH_RB_CNTL bit 31) written as 1 clears RB_OVERFLOW in the write pointer.
  explicit IhModel(Rig& r) : rig(r) {
    rig.gpu.bar.define(0x3E00).on_write([this](uint64_t value) {
      if ((value & (1u << 31)) && overflow) {
        overflow = false;
        ++overflow_clears;
        publish();
      }
    });
  }
  // Context 0: GPU address -> bus address through the flat table.
  uint8_t* translate(uint64_t gpu) {
    const uint64_t table = rig.gpu.bar.peek(0x153C) << 12;
    const uint64_t start = rig.gpu.bar.peek(0x155C) << 12;
    const uint64_t entry = rig.window.peek64(table + ((gpu - start) >> 12) * 8);
    if ((entry & 1) == 0) return nullptr;
    return hardware::driver::dma_pointer((entry & 0xFFFFFFF000ull) | (gpu & 0xFFF));
  }
  uint32_t ring_bytes() const { return 4u << ((rig.gpu.bar.peek(0x3E00) >> 1) & 0x1F); }
  bool enabled() const { return (rig.gpu.bar.peek(0x3E00) & 1) && (rig.gpu.bar.peek(0x3E18) & 1); }
  // Writes one entry at the write pointer; true unless the ring is disabled or unmapped.
  bool post(uint32_t source, uint32_t data, uint32_t word2) {
    if (!enabled()) return false;
    const uint64_t base = rig.gpu.bar.peek(0x3E04) << 8;
    const uint32_t size = ring_bytes();
    uint8_t* slot = translate(base + wptr);
    if (!slot) return false;
    const uint32_t words[4] = {source, data, word2, 0xDEADBEEF};
    memcpy(slot, words, sizeof(words));
    wptr = (wptr + 16) & (size - 1);
    const uint32_t rptr = static_cast<uint32_t>(rig.gpu.bar.peek(0x3E08));
    if (wptr == rptr) overflow = true;   // lapped the reader: entries are lost
    publish();
    return true;
  }
  void publish() {
    const uint32_t value = wptr | (overflow ? 1u : 0u);
    rig.gpu.bar.poke(0x3E0C, value);
    if (rig.gpu.bar.peek(0x3E00) & (1u << 8)) {
      const uint64_t mirror = (rig.gpu.bar.peek(0x3E10) << 32) | rig.gpu.bar.peek(0x3E14);
      uint8_t* at = translate(mirror);
      // The device's write of the mirror after the entries: a release store, matching the driver's acquire load.
      if (at) __atomic_store_n(reinterpret_cast<uint32_t*>(at), value, __ATOMIC_RELEASE);
    }
  }
  Rig& rig;
  uint32_t wptr = 0;
  bool overflow = false;
  int overflow_clears = 0;
};

struct Collected {
  std::vector<IhEvent> events;
  static void handler(void* context, const IhEvent& event) { static_cast<Collected*>(context)->events.push_back(event); }
};

void test_decode() {
  const IhEntry e = decode_ih_entry(0xFFFFFF00 | 181, 0xF0000000 | 0x123, (0x1234u << 16) | (5u << 8) | 0x4B);
  CHECK_EQ(e.source_id, 181);
  CHECK_EQ(e.source_data, 0x123);
  CHECK_EQ(e.ring_id, 0x4B);
  CHECK_EQ(e.vmid, 5);
  CHECK_EQ(e.pasid, 0x1234);
  // GFX7 end of pipe: engine (ring & 0x60) >> 5, pipe (ring & 0x18) >> 3, queue ring & 7.
  IhEvent v = decode_ih_event(Generation::Gfx7, e);
  CHECK(v.source == IhSource::EndOfPipe);
  CHECK_EQ(v.engine, 2);
  CHECK_EQ(v.pipe, 1);
  CHECK_EQ(v.queue, 3);
  // GFX6: ring 0-2 only.
  CHECK(decode_ih_event(Generation::Gfx6, decode_ih_entry(181, 0, 2)).source == IhSource::EndOfPipe);
  CHECK_EQ(decode_ih_event(Generation::Gfx6, decode_ih_entry(181, 0, 2)).ring, 2);
  CHECK(decode_ih_event(Generation::Gfx6, decode_ih_entry(181, 0, 3)).source == IhSource::Unknown);
  struct Case {
    Generation gen;
    uint32_t id, data, ring;
    IhSource source;
    uint8_t crtc, pad, ring_out, engine, queue;
  };
  const Case cases[] = {
      {Generation::Gfx6, 1, 0, 0, IhSource::VerticalBlank, 0, 0, 0, 0, 0},
      {Generation::Gfx6, 6, 1, 0, IhSource::VerticalLine, 5, 0, 0, 0, 0},
      {Generation::Gfx6, 3, 2, 0, IhSource::Unknown, 0, 0, 0, 0, 0},
      {Generation::Gfx7, 8, 0, 0, IhSource::PageFlip, 0, 0, 0, 0, 0},
      {Generation::Gfx7, 18, 0, 0, IhSource::PageFlip, 5, 0, 0, 0, 0},
      {Generation::Gfx7, 9, 0, 0, IhSource::Unknown, 0, 0, 0, 0, 0},
      {Generation::Gfx6, 42, 3, 0, IhSource::Hotplug, 0, 3, 0, 0, 0},
      {Generation::Gfx6, 42, 11, 0, IhSource::HotplugRx, 0, 5, 0, 0, 0},
      {Generation::Gfx6, 42, 12, 0, IhSource::Unknown, 0, 0, 0, 0, 0},
      {Generation::Gfx6, 96, 0, 0, IhSource::SrbmReadError, 0, 0, 0, 0, 0},
      {Generation::Gfx7, 124, 0, 0, IhSource::Uvd, 0, 0, 0, 0, 0},
      {Generation::Gfx6, 146, 0, 0, IhSource::VmFault, 0, 0, 0, 0, 0},
      {Generation::Gfx7, 147, 0, 0, IhSource::VmFault, 0, 0, 0, 0, 0},
      {Generation::Gfx7, 167, 1, 0, IhSource::Vce, 0, 0, 0, 0, 1},
      {Generation::Gfx6, 167, 1, 0, IhSource::Unknown, 0, 0, 0, 0, 0},
      {Generation::Gfx6, 178, 0, 0, IhSource::CpRing, 0, 0, 2, 0, 0},
      {Generation::Gfx7, 177, 0, 0, IhSource::CpRing, 0, 0, 0, 0, 0},
      {Generation::Gfx7, 178, 0, 0, IhSource::Unknown, 0, 0, 0, 0, 0},
      {Generation::Gfx7, 184, 0, 0x40, IhSource::PrivilegedRegister, 0, 0, 0, 2, 0},
      {Generation::Gfx6, 185, 0, 0x40, IhSource::PrivilegedInstruction, 0, 0, 0, 0, 0},
      {Generation::Gfx6, 224, 0, 0, IhSource::DmaTrap, 0, 0, 0, 0, 0},
      {Generation::Gfx6, 244, 0, 0, IhSource::DmaTrap, 0, 0, 0, 1, 0},
      {Generation::Gfx7, 244, 0, 0, IhSource::Unknown, 0, 0, 0, 0, 0},
      {Generation::Gfx7, 224, 0, 0x9, IhSource::DmaTrap, 0, 0, 0, 1, 2},
      {Generation::Gfx6, 230, 0, 0, IhSource::ThermalLowToHigh, 0, 0, 0, 0, 0},
      {Generation::Gfx7, 231, 0, 0, IhSource::ThermalHighToLow, 0, 0, 0, 0, 0},
      {Generation::Gfx6, 233, 0, 0, IhSource::GuiIdle, 0, 0, 0, 0, 0},
      {Generation::Gfx7, 241, 0, 0x6, IhSource::SdmaIllegal, 0, 0, 0, 2, 1},
      {Generation::Gfx7, 247, 0, 0x1, IhSource::SdmaIllegal, 0, 0, 0, 1, 0},
      {Generation::Gfx6, 241, 0, 0x1, IhSource::Unknown, 0, 0, 0, 0, 0},
      {Generation::Gfx6, 200, 0, 0, IhSource::Unknown, 0, 0, 0, 0, 0},
  };
  for (const Case& c : cases) {
    const IhEvent ev = decode_ih_event(c.gen, decode_ih_entry(c.id, c.data, c.ring));
    if (ev.source != c.source || ev.crtc != c.crtc || ev.pad != c.pad || ev.ring != c.ring_out || ev.engine != c.engine || ev.queue != c.queue) {
      printf("FAILED decode of source %u data %u ring 0x%x: %s\n", c.id, c.data, c.ring, ih_source_name(ev.source));
      ++g_failed;
    }
  }
  CHECK(strcmp(ih_source_name(IhSource::VmFault), "VM fault") == 0);
}

void test_setup(bool writeback, bool msi) {
  Rig rig(Gen::Gfx6, Chip::Tahiti);
  AmdSiIh ih(rig.access, rig.info);
  CHECK(!ih.enable(msi));   // nothing created
  CHECK(ih.create(rig.arena, rig.gart, AmdSiIh::kDefaultRingBytes, writeback, kDummyBus));
  rig.gpu.bar.poke(0x5468, 0xFF);   // INTERRUPT_CNTL: bits 0 and 3 are cleared, the rest kept
  const uint64_t from = rig.gpu.bar.write_count();
  CHECK(ih.enable(msi));
  std::vector<Write> w = {
      {0x3E18, 0}, {0x3E00, 0}, {0x3E08, 0}, {0x3E0C, 0},                  // 1
      {0x546C, kDummyBus >> 8}, {0x5468, 0xF6},                            // 3
      {0x3E04, ih.ring_gpu() >> 8},                                        // 4
      {0x3E00, (1u << 16) | (1u << 31) | (14u << 1) | (writeback ? 1u << 8 : 0)},   // 5: 64 KiB = 2^14 dwords
  };
  if (writeback) {
    w.push_back({0x3E14, ih.writeback_gpu() & 0xFFFFFFFC});
    w.push_back({0x3E10, (ih.writeback_gpu() >> 32) & 0xFF});
  }
  w.push_back({0x3E08, 0});                                                // 6
  w.push_back({0x3E0C, 0});
  w.push_back({0x3E18, 0x01080000u | (msi ? 1u << 4 : 0)});               // 7
  w.push_back({0x3E18, 0x01080001u | (msi ? 1u << 4 : 0)});               // 8
  w.push_back({0x3E00, (1u << 16) | (1u << 31) | (14u << 1) | (writeback ? 1u << 8 : 0) | 1});
  CHECK(rig.gpu.bar.wrote_exactly(w, from));
  CHECK(ih.ring_gpu() >= kGartStart);
  CHECK(ih.enabled());
  // The ring and the mirror are mapped in the GART at the bus addresses of the memory the IH reads.
  uint64_t entry = 0;
  CHECK(rig.gart.entry(ih.ring_gpu(), &entry));
  CHECK_EQ(entry & 0xFFFFFFF000ull, hardware::driver::dma_bus_address(ih.ring_memory().data()));
  ih.destroy();
  CHECK_EQ(rig.gpu.bar.peek(0x3E00) & 1, 0);
  CHECK_EQ(rig.gpu.bar.peek(0x3E18) & 1, 0);
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
}

void test_handling(bool writeback) {
  Rig rig(Gen::Gfx7, Chip::Bonaire);
  AmdSiIh ih(rig.access, rig.info);
  CHECK(ih.create(rig.arena, rig.gart, AmdSiIh::kMinRingBytes, writeback, kDummyBus));   // 256 entries
  CHECK(ih.enable(true));
  IhModel model(rig);
  Collected got;
  CHECK_EQ(ih.process(&Collected::handler, &got), 0);
  CHECK(model.post(181, 0, 0x23));
  CHECK(model.post(224, 0, 0x1));
  CHECK(model.post(42, 7, 0));
  CHECK_EQ(ih.process(&Collected::handler, &got), 3);
  CHECK_EQ(got.events.size(), 3);
  CHECK(got.events[0].source == IhSource::EndOfPipe);
  CHECK_EQ(got.events[0].engine, 1);
  CHECK_EQ(got.events[0].queue, 3);
  CHECK(got.events[1].source == IhSource::DmaTrap);
  CHECK_EQ(got.events[1].engine, 1);
  CHECK(got.events[2].source == IhSource::HotplugRx);
  CHECK_EQ(got.events[2].pad, 1);
  CHECK_EQ(rig.gpu.bar.peek(0x3E08), 48);   // the read pointer written back
  // Wrap-around: 300 entries in rounds of 100 (the ring holds 256).
  got.events.clear();
  for (int round = 0; round < 3; ++round) {
    for (uint32_t i = 0; i < 100; ++i) CHECK(model.post(233, i, 0));
    CHECK_EQ(ih.process(&Collected::handler, &got), 100);
  }
  CHECK_EQ(got.events.size(), 300);
  CHECK_EQ(got.events[299].entry.source_data, 99);
  CHECK_EQ(rig.gpu.bar.peek(0x3E08), (48 + 300 * 16) % 4096);
  CHECK_EQ(ih.overflows(), 0);
  // Overflow: 300 entries without processing; the reader carries on from wptr + 16 and clears the overflow.
  got.events.clear();
  for (uint32_t i = 0; i < 300; ++i) {
    (void)model.post(230, i, 0);
  }
  CHECK(model.overflow);
  CHECK_EQ(ih.process(&Collected::handler, &got), 255);   // a full ring minus the slot at the write pointer
  CHECK_EQ(ih.overflows(), 1);
  CHECK_EQ(model.overflow_clears, 1);                      // IH_WPTR_OVERFLOW_CLEAR written
  CHECK_EQ(got.events.back().entry.source_data, 299);
  CHECK_EQ(got.events.front().entry.source_data, 300 - 255);
  got.events.clear();
  CHECK(model.post(96, 0, 0));
  CHECK_EQ(ih.process(&Collected::handler, &got), 1);
  CHECK(got.events[0].source == IhSource::SrbmReadError);
  // A disabled ring handles nothing.
  ih.disable();
  CHECK_EQ(ih.process(&Collected::handler, &got), 0);
  CHECK_EQ(rig.gpu.bar.violations().size(), 0);
}

void test_threads() {
  Rig rig(Gen::Gfx6, Chip::Pitcairn);
  AmdSiIh ih(rig.access, rig.info);
  CHECK(ih.create(rig.arena, rig.gart, AmdSiIh::kDefaultRingBytes, true, kDummyBus));
  CHECK(ih.enable(true));
  IhModel model(rig);
  struct Count {
    std::atomic<uint32_t> n{0};
    std::atomic<int> inside{0};
    std::atomic<bool> overlap{false};
    static void handler(void* context, const IhEvent&) {
      Count* c = static_cast<Count*>(context);
      if (c->inside.fetch_add(1) != 0) c->overlap = true;
      c->n.fetch_add(1);
      c->inside.fetch_sub(1);
    }
  } count;
  std::atomic<bool> done{false};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&]() {
      while (!done.load()) (void)ih.process(&Count::handler, &count);
      (void)ih.process(&Count::handler, &count);
    });
  }
  // The producer keeps the ring from overflowing: at most 1000 entries ahead of what was handled.
  for (uint32_t i = 0; i < 20000; ++i) {
    while (i - count.n.load() > 1000) std::this_thread::yield();
    (void)model.post(181, 0, 0);
  }
  while (count.n.load() < 20000) std::this_thread::yield();
  done = true;
  for (auto& t : threads) t.join();
  CHECK_EQ(count.n.load(), 20000);
  CHECK(!count.overlap.load());   // one CPU at a time
  CHECK_EQ(ih.overflows(), 0);
}

void test_enables() {
  {
    Rig rig(Gen::Gfx6, Chip::Tahiti);
    AmdSiIh ih(rig.access, rig.info);
    struct Display final : IAmdSiDisplayStop {
      bool stop() override { return true; }
      void resume() override {}
      void disable_vga_renderer() override {}
      void mask_interrupts() override { ++masks; }
      int masks = 0;
    } display;
    rig.gpu.bar.poke(0xC1A8, 0xFFFFFFFF);
    rig.gpu.bar.poke(0xC1AC, 0x04180000);
    rig.gpu.bar.poke(0xD02C, 0x1F);
    rig.gpu.bar.poke(0xD82C, 0x1);
    for (uint32_t pad = 0; pad < 6; ++pad) rig.gpu.bar.poke(0x6020 + 0xC * pad, 0x01110101);
    ih.disable_all_sources(&display);
    CHECK_EQ(rig.gpu.bar.peek(0xC1A8), (1u << 19) | (1u << 20));
    CHECK_EQ(rig.gpu.bar.peek(0xC1AC), (1u << 19) | (1u << 20));   // TIME_STAMP (26) cleared
    CHECK_EQ(rig.gpu.bar.peek(0xD02C), 0x1E);
    CHECK_EQ(rig.gpu.bar.peek(0xD82C), 0);
    CHECK(rig.gpu.bar.wrote_in_order({{0x8060, 0}, {0xEA0, 0}}));
    for (uint32_t pad = 0; pad < 6; ++pad) CHECK_EQ(rig.gpu.bar.peek(0x6020 + 0xC * pad), 1u << 8);
    CHECK_EQ(display.masks, 1);
    // Enables.
    CHECK(ih.set_ring_fence_interrupt(2, true));
    CHECK_EQ(rig.gpu.bar.peek(0xC1B0), 1u << 26);
    CHECK(ih.set_ring_fence_interrupt(0, true));
    CHECK_EQ(rig.gpu.bar.peek(0xC1A8), (1u << 19) | (1u << 20) | (1u << 26));
    CHECK(ih.set_ring_fence_interrupt(0, false));
    CHECK_EQ(rig.gpu.bar.peek(0xC1A8), (1u << 19) | (1u << 20));
    CHECK(!ih.set_ring_fence_interrupt(3, true));
    CHECK(!ih.set_privileged_interrupts(true));
    CHECK(!ih.set_compute_fence_interrupt(1, 0, true));
    CHECK(ih.set_dma_trap(1, true));
    CHECK_EQ(rig.gpu.bar.peek(0xD82C), 1);
    CHECK(!ih.set_dma_trap(2, true));
    rig.gpu.bar.poke(0x708, 0x03001234);
    ih.set_thermal_interrupts(true, false);   // low-to-high unmasked, high-to-low masked
    CHECK_EQ(rig.gpu.bar.peek(0x708), 0x02001234);
    ih.set_srbm_read_error(true);
    CHECK_EQ(rig.gpu.bar.peek(0xEA0), 1);
    ih.acknowledge_srbm_read_error();
    CHECK_EQ(rig.gpu.bar.writes_to(0xEA8).back(), 1);
  }
  {
    Rig rig(Gen::Gfx7, Chip::Kaveri);   // two MECs: eight pipe registers
    AmdSiIh ih(rig.access, rig.info);
    for (uint32_t p = 0; p < 8; ++p) rig.gpu.bar.poke(0xC214 + 4 * p, 0xFFFFFFFF);
    rig.gpu.bar.poke(0xD010, 0x5);
    rig.gpu.bar.poke(0xD810, 0x1);
    ih.disable_all_sources(nullptr);
    for (uint32_t p = 0; p < 8; ++p) CHECK_EQ(rig.gpu.bar.peek(0xC214 + 4 * p), 0);
    CHECK_EQ(rig.gpu.bar.peek(0xD010), 4);
    CHECK_EQ(rig.gpu.bar.peek(0xD810), 0);
    CHECK(rig.gpu.bar.writes_to(0xC1AC).empty());   // GFX7 has one CP ring register
    CHECK(ih.set_privileged_interrupts(true));
    CHECK_EQ(rig.gpu.bar.peek(0xC1A8) & ((1u << 22) | (1u << 23)), (1u << 22) | (1u << 23));
    CHECK(ih.set_compute_fence_interrupt(2, 3, true));
    CHECK_EQ(rig.gpu.bar.peek(0xC230), 1u << 26);
    CHECK(ih.set_compute_fence_interrupt(1, 0, true));
    CHECK_EQ(rig.gpu.bar.peek(0xC214), 1u << 26);
    CHECK(!ih.set_compute_fence_interrupt(3, 0, true));
    CHECK(!ih.set_compute_fence_interrupt(1, 4, true));
    CHECK(!ih.set_ring_fence_interrupt(1, true));
    // Thermal on the APU: CG_THERMAL_INT_CTRL in the SMC space.
    rig.gpu.smc_poke(0xC2100028, 0x03000000);
    ih.set_thermal_interrupts(true, true);
    CHECK_EQ(rig.gpu.smc_peek(0xC2100028), 0);
  }
  {
    Rig rig(Gen::Gfx7, Chip::Hawaii);   // one MEC; discrete thermal in the SMC space
    AmdSiIh ih(rig.access, rig.info);
    CHECK(!ih.set_compute_fence_interrupt(2, 0, true));
    rig.gpu.smc_poke(0xC030000C, 0);
    ih.set_thermal_interrupts(false, false);
    CHECK_EQ(rig.gpu.smc_peek(0xC030000C), 0x03000000);
    ih.disable_all_sources(nullptr);
    CHECK(rig.gpu.bar.writes_to(0xC224).empty());   // no ME2 pipes
  }
  {  // Hainan: no display engine, no HPD pads.
    Rig rig(Gen::Gfx6, Chip::Hainan);
    AmdSiIh ih(rig.access, rig.info);
    ih.disable_all_sources(nullptr);
    CHECK(rig.gpu.bar.writes_to(0x6020).empty());
  }
}

void test_create_failures() {
  for (uint32_t fail = 0; fail < 2; ++fail) {
    Rig rig(Gen::Gfx6, Chip::Tahiti);
    AmdSiIh ih(rig.access, rig.info);
    rig.arena.fail_after(fail, true);
    CHECK(!ih.create(rig.arena, rig.gart, AmdSiIh::kDefaultRingBytes, true, kDummyBus));
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
    rig.arena.clear_failures();
    // The GART lost nothing: a full-size buffer still fits where the ring would have gone.
    const Optional<uint64_t> again = rig.gart.map_buffer(0x10000, 64 << 20, false);
    CHECK(again.has_value());
    CHECK(rig.gart.unmap_buffer(again.value()));
  }
  // The GART full: the ring is given back; then the mirror's map fails.
  {
    Rig rig(Gen::Gfx6, Chip::Tahiti);
    AmdSiIh ih(rig.access, rig.info);
    const Optional<uint64_t> all = rig.gart.map_buffer(0x10000, 64 << 20, false);
    CHECK(all.has_value());
    CHECK(!ih.create(rig.arena, rig.gart, AmdSiIh::kDefaultRingBytes, true, kDummyBus));
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
    CHECK(rig.gart.unmap_buffer(all.value()));
    const Optional<uint64_t> most = rig.gart.map_buffer(0x10000, (64 << 20) - AmdSiIh::kDefaultRingBytes, false);
    CHECK(most.has_value());
    CHECK(!ih.create(rig.arena, rig.gart, AmdSiIh::kDefaultRingBytes, true, kDummyBus));
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
    CHECK(ih.create(rig.arena, rig.gart, AmdSiIh::kDefaultRingBytes, false, kDummyBus));   // without the mirror it fits
  }
  // Bad arguments.
  Rig rig(Gen::Gfx6, Chip::Tahiti);
  AmdSiIh ih(rig.access, rig.info);
  CHECK(!ih.create(rig.arena, rig.gart, 3000, false, kDummyBus));
  CHECK(!ih.create(rig.arena, rig.gart, 512 * 1024, false, kDummyBus));
  CHECK(!ih.create(rig.arena, rig.gart, 4096, false, kDummyBus + 0x10));
  CHECK(!ih.create(rig.arena, rig.gart, 4096, false, 1ull << 40));
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
}

}  // namespace

int main() {
  test_decode();
  test_setup(false, false);
  test_setup(true, true);
  test_handling(false);
  test_handling(true);
  test_threads();
  test_enables();
  test_create_failures();
  if (g_failed) {
    printf("AmdSiIhTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiIhTest: all passed\n");
  return 0;
}
