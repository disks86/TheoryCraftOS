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

// PFIFO of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md sections 10 and 14): the initialisation writes of every RAMFC form, the RAMFC
// entry of a new channel in both layouts, stop with the register save and with the hardware's own saved entry kept, the Curie
// engine-context binding, pause with its timeout, USERD, and the interrupt half (RUNOUT, the software object's PAGE_FLIP, unknown bits).
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNv30Vram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Fifo.hpp"

using namespace hardware::nv_nv30;
namespace mf = hardware::nv_memfifo;

namespace {

constexpr uint64_t kVram = 64ull << 20;

struct Board {
  explicit Board(uint8_t chipset) : chip(nv30test::chip(chipset)), vram(kVram, chip.ramin_reversal_unit), instmem(arena) {
    bar0.hook = &vram;
    bar0.registers.define(0x002100).write_one_to_clear();
    Nv30InstmemConfig config;
    config.vram_bytes = kVram;
    config.pbus_units = 0x0300;
    CHECK(instmem.initialize(chip, bar0, config) == Nv30Status::Ok);
    CHECK(objects.initialize(chip, instmem) == Nv30Status::Ok);
    bar0.registers.clear_log();
  }
  Nv30Chip chip;
  drivertest::DmaArena arena;
  nv30test::Bar0Model bar0;
  nv30test::Nv30VramModel vram;
  drivertest::FakeDriverTime time;
  Nv30Instmem instmem;
  Nv30Objects objects;
  Nv30Fifo fifo;
};

void init_rankine() {
  Board b(0x34);
  CHECK(b.fifo.initialize(b.chip, b.bar0, b.instmem, b.objects) == Nv30Status::Ok);
  // Section 10 steps 1-6, Rankine: RAMFC = 0x18000 >> 8 | 0x10000 (64-byte entries), RAMRO 0x18800 >> 8.
  CHECK(b.bar0.registers.wrote_exactly({{0x002040, 0xff}, {0x002044, 0x0101ffff}, {0x002210, 0x03030100}, {0x002218, 0x188},
                                        {0x002214, 0x00010180}, {0x003204, 31}, {0x002100, 0xffffffff}, {0x002140, 0xffffffff},
                                        {0x003200, 1}, {0x003250, 1}, {0x002500, 1}}));
  CHECK(b.fifo.userd(5).value() == 0x850000);
  CHECK(!b.fifo.userd(31).has_value());   // 31 is the "no channel" id
  CHECK(b.fifo.ramfc_entry(2).value() == 0x18000 + 2 * 64);
}

void init_curie() {
  {
    Board b(0x40);
    CHECK(b.fifo.initialize(b.chip, b.bar0, b.instmem, b.objects) == Nv30Status::Ok);
    CHECK(b.bar0.registers.wrote_exactly({{0x002040, 0xff}, {0x002044, 0x2101ffff}, {0x002058, 1}, {0x002210, 0x03030100}, {0x002218, 0x180},
                                          {0x002220, 0x00030002}, {0x003204, 31}, {0x002100, 0xffffffff}, {0x002140, 0xffffffff},
                                          {0x003200, 1}, {0x003250, 1}, {0x002500, 1}}));
    CHECK(b.fifo.userd(5).value() == 0xc05000);
  }
  {
    Board b(0x47);
    CHECK(b.fifo.initialize(b.chip, b.bar0, b.instmem, b.objects) == Nv30Status::Ok);
    CHECK(b.bar0.registers.wrote_in_order({{0x002230, 1}, {0x002220, 0x00030002}}));
  }
  {
    Board b(0x44);
    CHECK(b.fifo.initialize(b.chip, b.bar0, b.instmem, b.objects) == Nv30Status::Ok);
    const uint32_t ramfc = static_cast<uint32_t>((kVram - 512 * 1024 + 0x20000) >> 16) | 0x00030000u;
    CHECK(b.bar0.registers.wrote_in_order({{0x002230, 0}, {0x002220, ramfc}}));
  }
}

void channel_rankine() {
  Board b(0x30);
  CHECK(b.fifo.initialize(b.chip, b.bar0, b.instmem, b.objects) == Nv30Status::Ok);
  const Optional<uint32_t> push = b.objects.create_dma(0x3d, mf::NvMemFifoDmaTarget::Pci, mf::NvMemFifoDmaAccess::ReadWrite, 0x100000, 0xffff);
  CHECK(push.has_value());
  CHECK(b.fifo.start_channel(3, push.value(), 0x80, false) == Nv30Status::Ok);
  const uint32_t e = 0x18000 + 3 * 64;
  // Rankine entry: PUT, GET, REF, DMA_INSTANCE (15:0), DMA_STATE, DMA_FETCH 0x00086078 at 0x14.
  CHECK(b.vram.instance(e + 0x00) == 0x80 && b.vram.instance(e + 0x04) == 0x80);
  CHECK(b.vram.instance(e + 0x0c) == (push.value() >> 4));
  CHECK(b.vram.instance(e + 0x14) == 0x00086078);
  CHECK((b.bar0.registers.peek(0x002504) & (1u << 3)) != 0);
  // Not the loaded channel: the entry PFIFO saved last is kept, only MODE is cleared.
  b.bar0.registers.poke(0x003204, 31);
  b.vram.set_instance(e + 0x04, 0x400);   // PFIFO consumed up to 0x400 and saved it
  CHECK(b.fifo.stop_channel(3, false) == Nv30Status::Ok);
  CHECK(b.vram.instance(e + 0x04) == 0x400);
  CHECK((b.bar0.registers.peek(0x002504) & (1u << 3)) == 0);
  CHECK(b.bar0.registers.peek(0x002500) == 1);
  // The loaded channel: the live registers go into its entry.
  CHECK(b.fifo.start_channel(3, push.value(), 0x80, true) == Nv30Status::Ok);
  CHECK(b.vram.instance(e + 0x14) == 0x80086078u);
  b.bar0.registers.poke(0x003204, 3);
  b.bar0.registers.poke(0x003240, 0x600);   // DMA_PUT
  b.bar0.registers.poke(0x003244, 0x5c0);   // DMA_GET
  CHECK(b.fifo.stop_channel(3, false) == Nv30Status::Ok);
  CHECK(b.vram.instance(e + 0x00) == 0x600 && b.vram.instance(e + 0x04) == 0x5c0);
  CHECK(b.bar0.registers.peek(0x003204) == 31);
  // Free: the entry is zeroed.
  CHECK(b.fifo.stop_channel(3, true) == Nv30Status::Ok);
  CHECK(b.vram.instance(e + 0x00) == 0 && b.vram.instance(e + 0x0c) == 0);
  CHECK(b.fifo.start_channel(31, push.value(), 0, false) == Nv30Status::BadArgument);
  CHECK(b.fifo.start_channel(1, push.value() + 4, 0, false) == Nv30Status::BadArgument);   // the object must be 16-byte aligned
  CHECK(b.fifo.bind_context(1, mf::NvMemFifoNv40Context::Graphics, 0x20000) == Nv30Status::Unsupported);
}

void channel_curie() {
  Board b(0x4b);
  CHECK(b.fifo.initialize(b.chip, b.bar0, b.instmem, b.objects) == Nv30Status::Ok);
  const Optional<uint32_t> push = b.objects.create_dma(0x3d, mf::NvMemFifoDmaTarget::Vram, mf::NvMemFifoDmaAccess::ReadWrite, 0, 0xffffff);
  CHECK(b.fifo.start_channel(7, push.value(), 0x80, false) == Nv30Status::Ok);
  const uint32_t e = 0x20000 + 7 * 128;
  CHECK(b.vram.instance(e + 0x0c) == (push.value() >> 4));
  CHECK(b.vram.instance(e + 0x18) == 0x30086078u);
  CHECK(b.vram.instance(e + 0x3c) == 0x0001ffffu);
  // Binding a context, channel loaded: 0x0032e0 directly, RAMFC + 0x38 too, CACHES restored.
  b.bar0.registers.poke(0x003204, 7);
  b.bar0.registers.poke(0x002500, 1);
  CHECK(b.fifo.bind_context(7, mf::NvMemFifoNv40Context::Graphics, 0x100000) == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(0x0032e0) == 0x10000);
  CHECK(b.vram.instance(e + 0x38) == 0x10000);
  CHECK(b.bar0.registers.wrote_in_order({{0x002500, 0}, {0x0032e0, 0x10000}, {0x002500, 1}}));
  // The RAMFC word reaches instance memory while CACHES is still 0.
  const std::vector<drivertest::RegisterModel::Write> writes = b.bar0.registers.writes();
  CHECK(!writes.empty() && writes.back().offset == 0x002500 && writes.back().value == 1);
  // Not loaded: only RAMFC.
  b.bar0.registers.poke(0x003204, 31);
  b.bar0.registers.clear_log();
  CHECK(b.fifo.bind_context(7, mf::NvMemFifoNv40Context::Mpeg, 0x110000) == Nv30Status::Ok);
  CHECK(b.bar0.registers.writes_to(0x00330c).empty());
  CHECK(b.vram.instance(e + 0x54) == 0x11000);
  CHECK(b.fifo.bind_context(7, mf::NvMemFifoNv40Context::Graphics, 0x100008) == Nv30Status::BadArgument);
  // NV40 has no MPEG context (its engine has none per channel).
  Board n(0x40);
  CHECK(n.fifo.initialize(n.chip, n.bar0, n.instmem, n.objects) == Nv30Status::Ok);
  CHECK(n.fifo.bind_context(2, mf::NvMemFifoNv40Context::Mpeg, 0x100000) == Nv30Status::Unsupported);
}

void pause_resume() {
  Board b(0x36);
  CHECK(b.fifo.initialize(b.chip, b.bar0, b.instmem, b.objects) == Nv30Status::Ok);
  // HASH_FAILED: the pending CACHE_ERROR is cleared.
  b.bar0.registers.poke(0x003250, 0x11);
  b.bar0.registers.clear_log();
  CHECK(b.fifo.pause(b.time) == Nv30Status::Ok);
  CHECK(b.bar0.registers.wrote_in_order({{0x002500, 0}, {0x003250, 0x10}, {0x002100, 1}, {0x003258, 0}}));
  CHECK(b.fifo.resume() == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(0x002500) == 1 && (b.bar0.registers.peek(0x003250) & 1) == 1);
  // HASH_BUSY never clears: 2 s, Timeout, PFIFO left paused.
  b.bar0.registers.define(0x003250).on_read([](uint64_t v) { return v | 0x1000; });
  CHECK(b.fifo.pause(b.time) == Nv30Status::Timeout);
  CHECK(b.time.total_delay_us() >= 2'000'000);
  CHECK(b.bar0.registers.peek(0x002500) == 0);
}

void interrupts() {
  Board b(0x41);
  CHECK(b.fifo.initialize(b.chip, b.bar0, b.instmem, b.objects) == Nv30Status::Ok);
  Nv30SoftwareObjects software;
  CHECK(software.add(4, 0x6e));
  Nv30FifoReport report;
  // Nothing pending.
  CHECK(!b.fifo.interrupt(&software, &report));
  // RUNOUT: acknowledged, still enabled.
  b.bar0.registers.poke(0x002100, kNv30PfifoRunout);
  b.bar0.registers.poke(0x003204, 4);
  CHECK(b.fifo.interrupt(&software, &report));
  CHECK(report.runout == kNv30PfifoRunout && report.runout_channel == 4);
  CHECK(b.bar0.registers.peek(0x002100) == 0);
  CHECK(b.bar0.registers.peek(0x002140) == 0xffffffffu);
  // SET_OBJECT of the software object on subchannel 1, then PAGE_FLIP on it: both through CACHE_ERROR (Curie CACHE1 at 0x090000).
  const auto cache_error = [&](uint32_t get, uint32_t subchannel, uint32_t method, uint32_t data) {
    b.bar0.registers.poke(0x003270, get);
    const uint32_t index = (get & 0x7ff) >> 2;
    b.bar0.registers.poke(0x090000 + 8 * index, (subchannel << 13) | method);
    b.bar0.registers.poke(0x090004 + 8 * index, data);
    b.bar0.registers.poke(0x002100, 1);
    b.bar0.registers.poke(0x003250, 0x101);
    CHECK(b.fifo.interrupt(&software, &report));
    CHECK(report.fifo.cache_error);
  };
  b.bar0.registers.poke(0x003280, 0x00000010);   // subchannel 1 bound to PGRAPH before
  cache_error(0x40, 1, 0x0000, 0x6e);
  CHECK(report.fifo.cache.handled);
  CHECK((b.bar0.registers.peek(0x003280) & 0xf0) == 0);   // the subchannel's engine nibble is software now
  CHECK(b.bar0.registers.peek(0x003270) == 0x44);         // CACHE1 stepped past the method
  cache_error(0x44, 1, kNv30MethodPageFlip, 0x1234);
  CHECK(report.fifo.cache.handled && report.fifo.cache.channel == 4);
  uint32_t data = 0;
  CHECK(software.take_page_flips(4, &data) == 1 && data == 0x1234);
  CHECK(software.take_page_flips(4, &data) == 0);
  // A method the NV10 software class does not have, and a software method on a subchannel that is not the software object's: reported.
  cache_error(0x48, 1, 0x0504, 0);
  CHECK(!report.fifo.cache.handled);
  cache_error(0x4c, 2, kNv30MethodPageFlip, 0);
  CHECK(!report.fifo.cache.handled);
  // SET_OBJECT of an unknown handle on subchannel 1 takes the subchannel away from the software object.
  cache_error(0x50, 1, 0x0000, 0x77);
  CHECK(!report.fifo.cache.handled);
  cache_error(0x54, 1, kNv30MethodPageFlip, 0);
  CHECK(!report.fifo.cache.handled);
  software.remove(4, 0x6e);
  cache_error(0x58, 1, 0x0000, 0x6e);
  CHECK(!report.fifo.cache.handled);
  // An unknown bit is acknowledged and disabled.
  b.bar0.registers.poke(0x002100, 1u << 16);
  CHECK(b.fifo.interrupt(&software, &report));
  CHECK(report.fifo.masked == (1u << 16));
  CHECK((b.bar0.registers.peek(0x002140) & (1u << 16)) == 0);
  // DMA_PUSHER with GET != PUT: the rest is dropped.
  b.bar0.registers.poke(0x002100, 1u << 12);
  b.bar0.registers.poke(0x003228, 4u << 29);
  b.bar0.registers.poke(0x003240, 0x200);
  b.bar0.registers.poke(0x003244, 0x100);
  CHECK(b.fifo.interrupt(&software, &report));
  CHECK(report.fifo.dma_pusher && report.fifo.pusher.error == mf::NvMemFifoDmaPusherError::InvalidCommand);
  CHECK(b.bar0.registers.peek(0x003244) == 0x200);
  // A device that fell off the bus.
  b.bar0.set_dead(true);
  CHECK(!b.fifo.interrupt(&software, &report));
  CHECK(report.fifo.device_gone);
}

void software_objects() {
  Nv30SoftwareObjects software;
  CHECK(!software.add(32, 1));
  CHECK(!software.add(0, 0));
  for (uint32_t k = 1; k <= kNv30SoftwareHandles; ++k) CHECK(software.add(0, k));
  CHECK(software.add(0, 1));    // already there
  CHECK(!software.add(0, 99));  // full
  software.clear_channel(0);
  CHECK(software.add(0, 99));
}

}  // namespace

int main() {
  init_rankine();
  init_curie();
  channel_rankine();
  channel_curie();
  pause_resume();
  interrupts();
  software_objects();
  return nv30test::report("Nv30FifoTest");
}
