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

// PMPEG of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md sections 5, 13, 14, 15) against the register and VRAM models: the init
// sequence of each engine variant and its timeout, the single-context ownership, the NV44 per-channel contexts with their RAMFC binding
// and unload, the trap procedure for the three DMA methods and the object bind, the error report, reset and suspend.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNv30Vram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Mpeg.hpp"

using namespace hardware::nv_nv30;

namespace {

constexpr uint64_t kVram = 64ull << 20;

struct Board {
  explicit Board(uint8_t chipset) : chip(nv30test::chip(chipset)), vram(kVram, chip.ramin_reversal_unit), instmem(arena) {
    bar0.hook = &vram;
    bar0.registers.define(0x002100).write_one_to_clear();
    bar0.registers.define(0x00b100).write_one_to_clear();
    bar0.registers.poke(0x000200, 0xffffffff);
    Nv30InstmemConfig config;
    config.vram_bytes = kVram;
    config.pbus_units = 0x0300;
    CHECK(instmem.initialize(chip, bar0, config) == Nv30Status::Ok);
    CHECK(objects.initialize(chip, instmem) == Nv30Status::Ok);
    CHECK(fifo.initialize(chip, bar0, instmem, objects) == Nv30Status::Ok);
    bar0.registers.clear_log();
  }
  // A DMA object of three words placed in the object heap; returns its instance address.
  uint32_t dma_object(uint32_t word0, uint32_t word1, uint32_t word2) {
    const Optional<uint32_t> at = instmem.allocate(Nv30InstRegion::Objects, 16, 16);
    CHECK(at.has_value());
    const uint32_t words[4] = {word0, word1, word2, 0};
    CHECK(instmem.write_words(at.value(), ArrayView<const uint32_t>(words, 4)));
    return at.value();
  }
  // Raises a FIFO_ERR trap of `type`, `method`, `data`.
  void trap(uint32_t type, uint32_t method, uint32_t data) {
    bar0.registers.poke(0x00b100, 1u << 24);
    bar0.registers.poke(0x00b140, 0xffffffff);
    bar0.registers.poke(0x00b230, type);
    bar0.registers.poke(0x00b234, method);
    bar0.registers.poke(0x00b238, data);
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
  Nv30Mpeg mpeg;
};

void init_sequences() {
  // The engines of section 1: the NV31 and NV40 ones write the compatibility mode, the NV44 one does not.
  for (uint8_t chipset : {0x31, 0x34, 0x36, 0x40, 0x43}) {
    Board b(chipset);
    CHECK(b.mpeg.initialize(b.chip, b.bar0, b.instmem, b.time) == Nv30Status::Ok);
    CHECK(b.mpeg.ready());
    CHECK(b.bar0.registers.wrote_exactly({{0x00b0e0, 0x20}, {0x00b0e8, 0x20}, {0x00b32c, 0}, {0x00b314, 0x100}, {0x00b220, 0x31},
                                          {0x00b300, 0x02001ec1}, {0x00b32c, 1}, {0x00b100, 0xffffffff}, {0x00b140, 0xffffffff}}));
    CHECK(b.bar0.registers.read_count(0x00b200) >= 1);
    CHECK(b.bar0.registers.violations().empty());
  }
  for (uint8_t chipset : {0x44, 0x45, 0x46, 0x47, 0x4e, 0x68}) {
    Board b(chipset);
    CHECK(b.mpeg.initialize(b.chip, b.bar0, b.instmem, b.time) == Nv30Status::Ok);
    CHECK(b.bar0.registers.wrote_exactly({{0x00b0e0, 0x20}, {0x00b0e8, 0x20}, {0x00b32c, 0}, {0x00b314, 0x100}, {0x00b300, 0x02001ec1},
                                          {0x00b32c, 1}, {0x00b100, 0xffffffff}, {0x00b140, 0xffffffff}}));
  }
  // NV30 and NV35 have no PMPEG: nothing is written.
  for (uint8_t chipset : {0x30, 0x35}) {
    Board b(chipset);
    CHECK(b.mpeg.initialize(b.chip, b.bar0, b.instmem, b.time) == Nv30Status::Unsupported);
    CHECK(!b.mpeg.ready());
    CHECK(b.bar0.registers.write_count() == 0);
  }
  // The engine stays busy: Timeout after the document's 2 s, fetching off and interrupts masked again.
  {
    Board b(0x40);
    b.bar0.registers.poke(0x00b200, 1);
    CHECK(b.mpeg.initialize(b.chip, b.bar0, b.instmem, b.time) == Nv30Status::Timeout);
    CHECK(!b.mpeg.ready());
    CHECK(b.time.total_delay_us() >= kNv30WaitUs);
    CHECK(b.bar0.registers.writes_to(0x00b140).back() == 0);
    CHECK(b.bar0.registers.writes_to(0x00b32c).back() == 0);
    // Becomes idle later: the poll sees it.
    Board c(0x40);
    c.bar0.registers.poke(0x00b200, 1);
    c.time.at(500, [&] { c.bar0.registers.poke(0x00b200, 0); });
    CHECK(c.mpeg.initialize(c.chip, c.bar0, c.instmem, c.time) == Nv30Status::Ok);
  }
}

void ownership() {
  Board b(0x31);
  CHECK(b.mpeg.claim(1) == Nv30Status::Unsupported);   // not initialised
  CHECK(b.mpeg.initialize(b.chip, b.bar0, b.instmem, b.time) == Nv30Status::Ok);
  CHECK(b.mpeg.owner() == kNv30Channels);
  CHECK(b.mpeg.claim(3) == Nv30Status::Ok);
  CHECK(b.mpeg.claim(3) == Nv30Status::Ok);    // the owner again
  CHECK(b.mpeg.claim(4) == Nv30Status::Busy);
  CHECK(b.mpeg.claim(31) == Nv30Status::BadArgument);
  b.mpeg.release(4);                           // not the owner: nothing changes
  CHECK(b.mpeg.owner() == 3);
  b.mpeg.release(3);
  CHECK(b.mpeg.claim(4) == Nv30Status::Ok);
  uint32_t instance = 0;
  CHECK(b.mpeg.create_context(4, b.fifo, &instance) == Nv30Status::Unsupported);   // NV31: no per-channel context
  Board n(0x44);
  CHECK(n.mpeg.initialize(n.chip, n.bar0, n.instmem, n.time) == Nv30Status::Ok);
  CHECK(n.mpeg.claim(1) == Nv30Status::Unsupported);   // NV44: every channel has its own context
}

void contexts() {
  Board b(0x46);
  CHECK(b.mpeg.initialize(b.chip, b.bar0, b.instmem, b.time) == Nv30Status::Ok);
  uint32_t at = 0;
  CHECK(b.mpeg.create_context(5, b.fifo, &at) == Nv30Status::Ok);
  CHECK(at >= kNv30CurieContextsStart && (at & 0xf) == 0);
  for (uint32_t offset = 0; offset < kNv30MpegContextBytes; offset += 4) {
    CHECK(b.vram.instance(at + offset) == (offset == 0x78 ? 0x02001ec1u : 0u));
  }
  const Optional<uint32_t> ramfc = b.fifo.ramfc_entry(5);
  CHECK(ramfc.has_value() && b.vram.instance(ramfc.value() + 0x54) == at >> 4);
  CHECK(b.mpeg.create_context(31, b.fifo, &at) == Nv30Status::BadArgument);
  CHECK(b.mpeg.create_context(5, b.fifo, nullptr) == Nv30Status::BadArgument);
  // Loaded in the engine: fetching off, the valid bit cleared, fetching on, then RAMFC + 0x54 cleared.
  b.bar0.registers.poke(0x00b318, 0x80000000u | at >> 4);
  b.bar0.registers.poke(0x00b32c, 1);
  b.bar0.registers.clear_log();
  CHECK(b.mpeg.destroy_context(5, at, b.fifo) == Nv30Status::Ok);
  CHECK(b.bar0.registers.wrote_in_order({{0x00b32c, 0}, {0x00b318, at >> 4}, {0x00b32c, 1}}));
  CHECK(b.vram.instance(ramfc.value() + 0x54) == 0);
  CHECK(!b.instmem.release(at));   // freed already
  // Another channel's context is loaded: 0xb318 is left alone.
  uint32_t other = 0;
  CHECK(b.mpeg.create_context(6, b.fifo, &other) == Nv30Status::Ok);
  b.bar0.registers.poke(0x00b318, 0x80000000u | 0x1234);
  b.bar0.registers.clear_log();
  CHECK(b.mpeg.destroy_context(6, other, b.fifo) == Nv30Status::Ok);
  CHECK(b.bar0.registers.writes_to(0x00b318).empty());
  CHECK(b.mpeg.destroy_context(6, other + 4, b.fifo) == Nv30Status::BadArgument);
  // Instance memory runs out: OutOfMemory, nothing bound, and everything allocated so far can be given back.
  std::vector<uint32_t> made;
  for (uint32_t i = 0; i < 4096; ++i) {
    uint32_t inst = 0;
    const Nv30Status s = b.mpeg.create_context(7, b.fifo, &inst);
    if (s != Nv30Status::Ok) {
      CHECK(s == Nv30Status::OutOfMemory);
      break;
    }
    made.push_back(inst);
  }
  CHECK(!made.empty() && made.size() < 4096);
  for (uint32_t inst : made) CHECK(b.mpeg.destroy_context(7, inst, b.fifo) == Nv30Status::Ok);
  uint32_t again = 0;
  CHECK(b.mpeg.create_context(7, b.fifo, &again) == Nv30Status::Ok);
}

void dma_decode() {
  // Section 13: base = (word2 & 0xfffff000) | word0 >> 20, size = word1 + 1, target = word0 bits 17:16.
  const Optional<Nv30MpegDma> d = nv30_mpeg_decode_dma(0x1233203d, 0x000fffff, 0x0abcd002);
  CHECK(d.has_value());
  CHECK(d.value().base == (0x0abcd000u | 0x123u) && d.value().size == 0x100000 && d.value().target == 3);
  CHECK(!nv30_mpeg_decode_dma(0x0000103d, 0, 0).has_value());   // not linear
  CHECK(!nv30_mpeg_decode_dma(0x0001203d, 0, 0).has_value());   // target 1 does not exist
  CHECK(nv30_mpeg_decode_dma(0x0000203d, 0xffffffff, 0).value().size == 0x100000000ull);
  // Every single-bit flip of word 0 is accepted exactly when the object stays linear with a real target.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const uint32_t w0 = 0x0002203du ^ (1u << bit);
    const bool valid = (w0 & 0x2000u) != 0 && ((w0 >> 16) & 3u) != 1;
    CHECK(nv30_mpeg_decode_dma(w0, 0x1000, 0x2000).has_value() == valid);
  }
}

void traps() {
  // Rankine (NV31): a PCI command buffer sets CONFIG bit 16, a VRAM data buffer clears bit 17.
  {
    Board b(0x31);
    CHECK(b.mpeg.initialize(b.chip, b.bar0, b.instmem, b.time) == Nv30Status::Ok);
    const uint32_t cmd = b.dma_object(0x0002203d, 0x000fffff, 0x01000002);
    b.bar0.registers.poke(0x00b300, 0x02021ec1);
    b.trap(0x10, 0x0190, cmd >> 4);
    Nv30MpegReport r;
    CHECK(b.mpeg.interrupt(&r));
    CHECK(r.intr == 1u << 24 && r.trap_handled && r.fault == Nv30MpegTrapFault::None && r.unhandled == 0);
    CHECK(r.dma.base == 0x01000000 && r.dma.size == 0x100000 && r.dma.target == 2);
    CHECK(b.bar0.registers.wrote_exactly({{0x00b300, 0x02031ec1}, {0x00b334, 0x01000000}, {0x00b324, 0x100000}, {0x00b100, 1u << 24},
                                          {0x00b230, 1}}));
    CHECK(b.bar0.registers.peek(0x00b100) == 0);
    const uint32_t data = b.dma_object(0x0000203d, 0x0001ffff, 0x00400000);
    b.trap(0x10, 0x01a0, data >> 4);
    CHECK(b.mpeg.interrupt(&r) && r.trap_handled);
    CHECK(b.bar0.registers.wrote_in_order({{0x00b300, 0x02011ec1}, {0x00b360, 0x00400000}, {0x00b364, 0x20000}}));
  }
  // Curie: the two-bit targets at 17:16 (command) and 19:18 (data); the image buffer only from VRAM.
  {
    Board b(0x40);
    CHECK(b.mpeg.initialize(b.chip, b.bar0, b.instmem, b.time) == Nv30Status::Ok);
    b.bar0.registers.poke(0x00b300, 0x02001ec1);
    const uint32_t agp = b.dma_object(0x0003203d, 0x0000ffff, 0x10000000);
    b.trap(0x10, 0x0190, agp >> 4);
    Nv30MpegReport r;
    CHECK(b.mpeg.interrupt(&r) && r.trap_handled);
    CHECK(b.bar0.registers.peek(0x00b300) == 0x02031ec1);
    b.trap(0x10, 0x01a0, agp >> 4);
    CHECK(b.mpeg.interrupt(&r) && r.trap_handled);
    CHECK(b.bar0.registers.peek(0x00b300) == 0x020f1ec1);
    CHECK(b.bar0.registers.peek(0x00b360) == 0x10000000 && b.bar0.registers.peek(0x00b364) == 0x10000);
    const uint32_t image = b.dma_object(0x0000203d, 0x003fffff, 0x02000000);
    b.trap(0x10, 0x01b0, image >> 4);
    CHECK(b.mpeg.interrupt(&r) && r.trap_handled);
    CHECK(b.bar0.registers.wrote_exactly({{0x00b370, 0x02000000}, {0x00b374, 0x400000}, {0x00b100, 1u << 24}, {0x00b230, 1}}));
    // A GART image: refused, nothing programmed, the bit reported as unhandled; the engine is still released.
    b.trap(0x10, 0x01b0, agp >> 4);
    CHECK(b.mpeg.interrupt(&r));
    CHECK(!r.trap_handled && r.fault == Nv30MpegTrapFault::ImageNotVram && r.unhandled == 1u << 24);
    CHECK(b.bar0.registers.wrote_exactly({{0x00b100, 1u << 24}, {0x00b230, 1}}));
    // Not linear; an instance outside instance memory; an unknown method; an unknown trap type.
    const uint32_t paged = b.dma_object(0x0000003d, 0xffff, 0);
    b.trap(0x10, 0x0190, paged >> 4);
    CHECK(b.mpeg.interrupt(&r) && r.fault == Nv30MpegTrapFault::BadObject);
    b.trap(0x10, 0x0190, 0x0fffffff);
    CHECK(b.mpeg.interrupt(&r) && r.fault == Nv30MpegTrapFault::BadObject);
    b.trap(0x10, 0xffffffff, agp >> 4);
    CHECK(b.mpeg.interrupt(&r) && r.fault == Nv30MpegTrapFault::UnknownMethod);
    b.trap(0x10, 0x0200, agp >> 4);
    CHECK(b.mpeg.interrupt(&r) && r.fault == Nv30MpegTrapFault::UnknownMethod);
    b.trap(0x30, 0x0190, agp >> 4);
    CHECK(b.mpeg.interrupt(&r) && r.fault == Nv30MpegTrapFault::UnknownType && !r.trap_handled);
    b.trap(0x20, 0x0164, 0);
    CHECK(b.mpeg.interrupt(&r) && r.fault == Nv30MpegTrapFault::UnknownType);
    // The object bind: INSTANCE read and written back unchanged.
    b.bar0.registers.poke(0x00b308, 0x00ab3174);
    b.trap(0x20, 0, 0x1234);
    CHECK(b.mpeg.interrupt(&r) && r.trap_handled);
    CHECK(b.bar0.registers.wrote_exactly({{0x00b308, 0x00ab3174}, {0x00b100, 1u << 24}, {0x00b230, 1}}));
  }
}

void interrupts() {
  Board b(0x44);
  Nv30MpegReport r;
  CHECK(!b.mpeg.interrupt(&r));   // not initialised
  CHECK(b.mpeg.initialize(b.chip, b.bar0, b.instmem, b.time) == Nv30Status::Ok);
  b.bar0.registers.poke(0x00b100, 0);
  CHECK(!b.mpeg.interrupt(&r) && r.intr == 0);
  // SYNC, FETCH_DONE, ERROR with its registers, and the unknown bit 20.
  b.bar0.registers.poke(0x00b100, 0x00110101);
  b.bar0.registers.poke(0x00b210, 0x77);
  b.bar0.registers.poke(0x00b214, 0x70000001);
  b.bar0.registers.poke(0x00b218, 0xb334);
  b.bar0.registers.poke(0x00b21c, 0x4000);
  CHECK(b.mpeg.interrupt(&r));
  CHECK(r.sync && r.fetch_done && r.error && r.unhandled == 1u << 20);
  CHECK(r.error_status == 0x77 && r.error_cmd == 0x70000001 && r.error_mmio_address == 0xb334 && r.error_memory_address == 0x4000);
  CHECK(b.bar0.registers.peek(0x00b100) == 0);
  // Masked bits are not taken.
  b.bar0.registers.poke(0x00b140, 0x1);
  b.bar0.registers.poke(0x00b100, 0x100);
  CHECK(!b.mpeg.interrupt(&r));
  CHECK(b.bar0.registers.peek(0x00b100) == 0x100);
  // Gone from the bus.
  b.bar0.set_dead(true);
  CHECK(!b.mpeg.interrupt(&r) && r.device_gone);
}

void reset_and_suspend() {
  Board b(0x36);
  CHECK(b.mpeg.reset(b.time) == Nv30Status::Unsupported);
  CHECK(b.mpeg.initialize(b.chip, b.bar0, b.instmem, b.time) == Nv30Status::Ok);
  CHECK(b.mpeg.claim(2) == Nv30Status::Ok);
  b.bar0.registers.clear_log();
  CHECK(b.mpeg.reset(b.time) == Nv30Status::Ok);
  CHECK(b.bar0.registers.wrote_in_order({{0x000200, 0xfffffffd}, {0x000200, 0xffffffff}, {0x00b0e0, 0x20}, {0x00b300, 0x02001ec1},
                                         {0x00b140, 0xffffffff}}));
  CHECK(b.mpeg.owner() == 2);
  // Suspend: fetching off, idle, masked.
  b.bar0.registers.clear_log();
  CHECK(b.mpeg.suspend(b.time) == Nv30Status::Ok);
  CHECK(b.bar0.registers.wrote_exactly({{0x00b32c, 0}, {0x00b140, 0}}));
  b.bar0.registers.poke(0x00b200, 1);
  CHECK(b.mpeg.suspend(b.time) == Nv30Status::Timeout);
  CHECK(b.bar0.registers.writes_to(0x00b140).back() == 0);
  CHECK(b.mpeg.wait_idle(b.time) == Nv30Status::Timeout);
  b.bar0.registers.poke(0x00b200, 0);
  CHECK(b.mpeg.wait_idle(b.time) == Nv30Status::Ok);
  b.mpeg.shutdown();
  CHECK(!b.mpeg.ready() && b.mpeg.owner() == kNv30Channels);
  CHECK(b.mpeg.wait_idle(b.time) == Nv30Status::Unsupported);
}

}  // namespace

int main() {
  init_sequences();
  ownership();
  contexts();
  dma_decode();
  traps();
  interrupts();
  reset_and_suspend();
  return nv30test::report("Nv30MpegTest");
}
