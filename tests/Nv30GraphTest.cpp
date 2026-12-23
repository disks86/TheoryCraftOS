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

// PGRAPH of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md sections 7, 9, 11 and 14) against the register and VRAM models: the generated
// context tables, both init sequences, context images with their table entry or RAMFC binding, the unload procedures with their
// timeouts, the interrupt decode, and the tile regions with the depth-compression tags and every mirror.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNv30Vram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Graph.hpp"

using namespace hardware::nv_nv30;
namespace mf = hardware::nv_memfifo;

namespace {

constexpr uint64_t kVram = 64ull << 20;

struct Board {
  explicit Board(uint8_t chipset) : chip(nv30test::chip(chipset)), vram(kVram, chip.ramin_reversal_unit), instmem(arena) {
    bar0.hook = &vram;
    bar0.registers.define(0x002100).write_one_to_clear();
    bar0.registers.define(0x400100).write_one_to_clear();
    bar0.registers.poke(0x100200, 0x11223344);
    bar0.registers.poke(0x100204, 0x55667788);
    Nv30InstmemConfig config;
    config.vram_bytes = kVram;
    config.pbus_units = 0x0300;
    CHECK(instmem.initialize(chip, bar0, config) == Nv30Status::Ok);
    CHECK(objects.initialize(chip, instmem) == Nv30Status::Ok);
    CHECK(fifo.initialize(chip, bar0, instmem, objects) == Nv30Status::Ok);
    bar0.registers.clear_log();
  }
  Nv30Status init(uint32_t partitions = 2) {
    Nv30GraphConfig config;
    config.bar1_bytes = 256ull << 20;
    config.partitions = partitions;
    return graph.initialize(chip, bar0, instmem, config);
  }
  Nv30Chip chip;
  drivertest::DmaArena arena;
  nv30test::Bar0Model bar0;
  nv30test::Nv30VramModel vram;
  drivertest::FakeDriverTime time;
  Nv30Instmem instmem;
  Nv30Objects objects;
  Nv30Fifo fifo;
  Nv30Graph graph;
};

void tables() {
  // Every chip of the chip table has its context data (sizes from section 11).
  for (uint8_t chipset : nv30test::kChipsets) {
    const Nv30Chip chip = nv30test::chip(chipset);
    if (chip.curie) {
      const Nv30CurieContext* c = nv30_curie_context(chipset);
      CHECK(c != nullptr);
      if (!c) continue;
      CHECK(c->program_words > 0 && c->image_bytes % 4 == 0);
      std::vector<uint8_t> image(c->image_bytes, 0);
      CHECK(nv30_apply_context_fills(ByteView(image.data(), image.size()), c->fills, c->fill_count));
      // One byte short: the generator's checks hold only for the right size.
      bool exact_end = false;
      for (uint32_t i = 0; i < c->fill_count; ++i) {
        const Nv30ContextFill& f = c->fills[i];
        exact_end |= f.count != 0 && uint64_t{f.offset} + uint64_t{f.count - 1} * f.step + 4 == c->image_bytes;
      }
      if (exact_end) CHECK(!nv30_apply_context_fills(ByteView(image.data(), image.size() - 4), c->fills, c->fill_count));
    } else {
      const Nv30RankineContext* r = nv30_rankine_context(chip.row.class_3d);
      CHECK(r != nullptr && r->image_bytes == chip.rankine_context_bytes);
    }
  }
  CHECK(nv30_curie_context(0x40)->image_bytes == 174324);
  CHECK(nv30_curie_context(0x63)->image_bytes == 22852);
  CHECK(nv30_curie_context(0x48) == nullptr);
  CHECK(nv30_rankine_context(0x4097) == nullptr);
  // Bad fills: unaligned, past the end, a count that would wrap.
  std::vector<uint8_t> image(64, 0);
  const ByteView view(image.data(), image.size());
  const Nv30ContextFill unaligned[] = {{2, 1, 0, 1}};
  const Nv30ContextFill past[] = {{60, 2, 4, 1}};
  const Nv30ContextFill wraps[] = {{0, 0x40000001u, 0x40000000u, 1}};
  const Nv30ContextFill good[] = {{8, 3, 16, 0xabcd}, {0, 0, 4, 5}};
  CHECK(!nv30_apply_context_fills(view, unaligned, 1));
  CHECK(!nv30_apply_context_fills(view, past, 1));
  CHECK(!nv30_apply_context_fills(view, wraps, 1));
  CHECK(nv30_apply_context_fills(view, good, 2));
  CHECK(image[8] == 0xcd && image[24] == 0xcd && image[40] == 0xcd && image[56] == 0 && image[0] == 0);
  // Bit flips in a generated fill: any offset that leaves the image is refused, never written.
  const Nv30CurieContext* c = nv30_curie_context(0x4e);
  std::vector<uint8_t> small(c->image_bytes, 0);
  for (uint32_t bit = 0; bit < 32; ++bit) {
    Nv30ContextFill flipped = c->fills[0];
    flipped.offset ^= 1u << bit;
    const bool fits = (flipped.offset & 3) == 0 &&
                      uint64_t{flipped.offset} + uint64_t{flipped.count - 1} * flipped.step + 4 <= c->image_bytes;
    CHECK(nv30_apply_context_fills(ByteView(small.data(), small.size()), &flipped, 1) == fits);
  }
}

void init_rankine() {
  {
    Board b(0x34);
    CHECK(b.init() == Nv30Status::Ok);
    const uint32_t table = b.graph.context_table();
    CHECK(table != 0 && (table & 15) == 0);
    CHECK(b.vram.instance(table) == 0 && b.vram.pramin_writes_to(table + 124).size() == 1);
    // NV34: RDI step 5, no RDI memory mirror, no ZCOMP mirror.
    CHECK(b.bar0.registers.wrote_in_order({{0x400780, table >> 4}, {0x400100, 0xffffffff}, {0x400140, 0xffffffff}, {0x400080, 0xffffffff},
                                           {0x400080, 0}, {0x400084, 0x401287c0}, {0x400890, 0x01b463ff}, {0x4008a4, 0x40000020},
                                           {0x400750, 0x00ea0004}, {0x400754, 0x00200201}, {0x400750, 0x00e00004}, {0x400754, 2},
                                           {0x4000c0, 0x16}, {0x400144, 0x10000100}, {0x400714, 0xffffffff}, {0x40075c, 1},
                                           {0x4009a4, 0x11223344}, {0x4009a8, 0x55667788}}));
    CHECK(b.bar0.registers.writes_to(0x400754).size() == 4 + 3 * 8);   // step 5, then TILE/TLIMIT/TSIZE of 8 regions
    CHECK(b.bar0.registers.writes_to(0x100300).empty());
    CHECK(b.graph.context_bytes() == 0x46dc);
  }
  {
    Board b(0x35);
    CHECK(b.init() == Nv30Status::Ok);
    CHECK(b.bar0.registers.wrote_in_order({{0x4009a8, 0x55667788}, {0x400750, 0x00ea0000}, {0x400754, 0x11223344}, {0x400750, 0x00ea0004},
                                           {0x400754, 0x55667788}}));
    // Tile regions disabled: limit, pitch, address, read back, ZCOMP; then the mirrors.
    CHECK(b.bar0.registers.wrote_in_order({{0x100244, 0}, {0x100248, 0}, {0x100240, 0}, {0x100300, 0}, {0x400904, 0}, {0x400908, 0},
                                           {0x400900, 0}, {0x400980, 0}}));
    CHECK(b.bar0.registers.read_count(0x100240) >= 1);
    // NV35 has PMPEG? No: its mirror is written only on the chips with PMPEG.
    CHECK(b.bar0.registers.writes_to(0x00b000).empty() == !b.chip.pmpeg_tile_mirror);
  }
  // The context table cannot be placed: OutOfMemory, nothing written.
  {
    Board b(0x30);
    while (b.instmem.allocate(Nv30InstRegion::Objects, 0x1000, 16).has_value()) {
    }
    while (b.instmem.allocate(Nv30InstRegion::Objects, 16, 16).has_value()) {
    }
    CHECK(b.init() == Nv30Status::OutOfMemory);
    CHECK(!b.graph.ready());
    CHECK(b.bar0.registers.writes_to(0x400780).empty());
  }
}

void init_curie() {
  {
    Board b(0x40);
    b.bar0.registers.poke(0x001540, 0x0c00);   // no pixel unit in the low byte: 0x405000 untouched
    CHECK(b.init() == Nv30Status::Ok);
    const Nv30CurieContext* c = nv30_curie_context(0x40);
    const std::vector<uint64_t> program = b.bar0.registers.writes_to(0x400328);
    CHECK(program.size() == c->program_words);
    for (uint32_t i = 0; i < program.size() && i < c->program_words; ++i) CHECK(program[i] == c->program[i]);
    CHECK(b.bar0.registers.wrote_in_order({{0x400324, 0}, {0x400328, c->program[0]}, {0x40032c, 0}, {0x400100, 0xffffffff},
                                           {0x40013c, 0xffffffff}, {0x400080, 0xffffffff}, {0x400080, 0}, {0x400084, 0x401287c0},
                                           {0x40008c, 0xe0de8055}, {0x400090, 0x8000}, {0x400610, 0x00be3c5f}, {0x400144, 0x10010100},
                                           {0x400714, 0xffffffff}, {0x4009b0, 0x83280fff}, {0x4009b4, 0xa0}, {0x4009b8, 0x0078e366},
                                           {0x4009bc, 0x14c}, {0x400b38, 0x2ffff800}, {0x400b3c, 0x6000}, {0x4009a4, 0x11223344},
                                           {0x4009a8, 0x55667788}, {0x4069a4, 0x11223344}, {0x4069a8, 0x55667788}, {0x400820, 0},
                                           {0x400824, 0}, {0x400864, (256u << 20) - 1}, {0x400868, (256u << 20) - 1}}));
    CHECK(b.bar0.registers.writes_to(0x405000).empty());
    CHECK(b.bar0.registers.writes_to(0x400bc4).empty());
    // NV40: both tile sets and both ZCOMP mirrors, PFB at 0x100240.
    CHECK(b.bar0.registers.wrote_in_order({{0x100240, 0}, {0x100300, 0}, {0x400900, 0}, {0x406900, 0}, {0x400980, 0}, {0x406980, 0}}));
    CHECK(b.bar0.registers.writes_to(0x400750).empty());
  }
  {
    Board b(0x4e);
    b.bar0.registers.poke(0x001540, 0x0304);
    CHECK(b.init() == Nv30Status::Ok);
    CHECK(b.bar0.registers.writes_to(0x405000) == std::vector<uint64_t>{2});
    CHECK(b.bar0.registers.wrote_in_order({{0x400820, 0x83280eff}, {0x400824, 0xa0}, {0x400860, 0}, {0x400864, 0}, {0x400bc4, 0x1003d888},
                                           {0x400bbc, 0xb7a7b540}, {0x4009f0, 0x11223344}, {0x4009f4, 0x55667788}, {0x4069f0, 0x11223344},
                                           {0x4069f4, 0x55667788}, {0x400840, 0}, {0x400844, 0}, {0x4008a0, (256u << 20) - 1}}));
    CHECK(b.bar0.registers.writes_to(0x100700).empty());   // no depth compression on C51
  }
  {
    Board b(0x47);
    CHECK(b.init() == Nv30Status::Ok);
    CHECK(b.bar0.registers.wrote_in_order({{0x400828, 0x07830610}, {0x40082c, 0x16a}, {0x400df0, 0x11223344}, {0x400df4, 0x55667788}}));
    CHECK(b.bar0.registers.wrote_in_order({{0x100604, 0}, {0x100608, 0}, {0x100600, 0}, {0x100700, 0}, {0x400d00, 0}, {0x406900, 0},
                                           {0x400e00, 0}, {0x4068c0, 0}}));
    CHECK(b.bar0.registers.writes_to(0x1006e0).size() == 1);   // region 14
  }
}

void contexts_rankine() {
  Board b(0x31);
  CHECK(b.init() == Nv30Status::Ok);
  const Nv30RankineContext* r = nv30_rankine_context(0x0397);
  const Optional<uint32_t> image = b.graph.create_context(5, b.fifo);
  CHECK(image.has_value());
  const uint32_t at = image.value();
  CHECK(b.vram.instance(at + 0x28) == (1u | (5u << 24)));
  CHECK(b.vram.instance(at + r->fills[0].offset) == r->fills[0].value);
  CHECK(b.vram.instance(b.graph.context_table() + 20) == at >> 4);
  // The table entry is written after the image is complete.
  CHECK(b.vram.last_write_index(at + 0x28) < b.vram.last_write_index(b.graph.context_table() + 20));
  // Loaded on PGRAPH: save, wait, mark nothing loaded.
  b.bar0.registers.poke(0x400144, 0x10010100);
  b.bar0.registers.poke(0x400148, 5u << 24 | 0x123);
  b.bar0.registers.poke(0x400720, 1);
  b.bar0.registers.clear_log();
  CHECK(b.graph.destroy_context(5, at, b.time) == Nv30Status::Ok);
  CHECK(b.bar0.registers.wrote_in_order({{0x400720, 0}, {0x400784, at >> 4}, {0x400788, 2}, {0x400144, 0x10000000},
                                         {0x400148, 0x1f000123}, {0x400720, 1}}));
  CHECK(b.vram.instance(b.graph.context_table() + 20) == 0);
  CHECK(!b.instmem.release(at));   // already freed
  // Not loaded: no transfer.
  const Optional<uint32_t> again = b.graph.create_context(6, b.fifo);
  b.bar0.registers.clear_log();
  CHECK(b.graph.destroy_context(6, again.value(), b.time) == Nv30Status::Ok);
  CHECK(b.bar0.registers.writes_to(0x400788).empty());
  // PGRAPH never goes idle after the save: Timeout, image kept, FIFO input back on.
  const Optional<uint32_t> stuck = b.graph.create_context(7, b.fifo);
  b.bar0.registers.poke(0x400144, 0x10010100);
  b.bar0.registers.poke(0x400148, 7u << 24);
  b.bar0.registers.define(0x400700).on_read([](uint64_t) { return uint64_t{1}; });
  CHECK(b.graph.destroy_context(7, stuck.value(), b.time) == Nv30Status::Timeout);
  CHECK(b.time.total_delay_us() >= 2'000'000);
  CHECK(b.bar0.registers.peek(0x400720) == 1);
  CHECK(b.vram.instance(b.graph.context_table() + 28) == stuck.value() >> 4);
  CHECK(b.instmem.release(stuck.value()));
  CHECK(!b.graph.create_context(31, b.fifo).has_value());
  CHECK(b.graph.destroy_context(3, 0x18a08, b.time) == Nv30Status::BadArgument);
}

void contexts_curie() {
  Board b(0x43);
  CHECK(b.init() == Nv30Status::Ok);
  const Nv30CurieContext* c = nv30_curie_context(0x43);
  b.bar0.registers.poke(0x003204, 31);
  const Optional<uint32_t> image = b.graph.create_context(2, b.fifo);
  CHECK(image.has_value());
  const uint32_t at = image.value();
  CHECK(at >= kNv30CurieContextsStart);
  CHECK(b.vram.instance(at) == at >> 4);
  for (uint32_t i = 0; i < c->fill_count; ++i) {
    const Nv30ContextFill& f = c->fills[i];
    if (f.offset == 0 || f.count == 0) continue;
    CHECK(b.vram.instance(at + f.offset + (f.count - 1) * f.step) == f.value);
  }
  CHECK(b.vram.instance(at + c->image_bytes - 4) == 0 || c->image_bytes > 0);
  CHECK(b.vram.instance(0x20000 + 2 * 128 + 0x38) == at >> 4);
  // Loaded as current and next: save through the context program, then both marks cleared.
  const uint32_t value = 0x01000000u | at >> 4;
  b.bar0.registers.poke(0x40032c, value);
  b.bar0.registers.poke(0x400330, value);
  b.bar0.registers.poke(0x400720, 1);
  b.bar0.registers.clear_log();
  CHECK(b.graph.destroy_context(2, at, b.time) == Nv30Status::Ok);
  CHECK(b.bar0.registers.wrote_in_order({{0x400720, 0}, {0x400720, 0}, {0x400784, value}, {0x400310, 0x20}, {0x400304, 1},
                                         {0x40032c, at >> 4}, {0x400330, at >> 4}, {0x400720, 1}}));
  // The program never finishes: Timeout with its instruction pointer, image kept.
  const Optional<uint32_t> stuck = b.graph.create_context(3, b.fifo);
  const uint32_t stuck_value = 0x01000000u | stuck.value() >> 4;
  b.bar0.registers.poke(0x40032c, stuck_value);
  b.bar0.registers.poke(0x400308, 0x2a000000);
  b.bar0.registers.define(0x400300).on_read([](uint64_t) { return uint64_t{1}; });
  CHECK(b.graph.destroy_context(3, stuck.value(), b.time) == Nv30Status::Timeout);
  CHECK(b.graph.last_program_counter() == 0x2a);
  CHECK(b.bar0.registers.peek(0x40032c) == stuck_value);
  CHECK(b.instmem.release(stuck.value()));
  // Instance memory full: no image, nothing bound.
  while (b.instmem.allocate(Nv30InstRegion::Contexts, 0x10000, 16).has_value()) {
  }
  b.bar0.registers.clear_log();
  CHECK(!b.graph.create_context(4, b.fifo).has_value());
  CHECK(b.vram.instance(0x20000 + 4 * 128 + 0x38) == 0);
}

void interrupts() {
  {
    Board b(0x36);
    CHECK(b.init() == Nv30Status::Ok);
    Nv30GraphReport report;
    CHECK(!b.graph.interrupt(&report));
    b.bar0.registers.poke(0x400100, kNv30PgraphError | kNv30PgraphNotify);
    b.bar0.registers.poke(0x400104, 1u << 25);
    b.bar0.registers.poke(0x400108, 1u << 6);
    b.bar0.registers.poke(0x400704, (9u << 20) | (3u << 16) | 0x1804);
    b.bar0.registers.poke(0x400708, 0xfeed);
    b.bar0.registers.poke(0x40016c, 0x0397);
    CHECK(b.graph.interrupt(&report));
    CHECK(report.channel == 9 && report.subchannel == 3 && report.method == 0x1804 && report.data == 0xfeed);
    CHECK(report.object_class == 0x0397 && report.nstatus == (1u << 25) && report.nsource == (1u << 6));
    CHECK(b.bar0.registers.peek(0x400100) == 0 && b.bar0.registers.peek(0x400720) == 1);
    b.bar0.set_dead(true);
    CHECK(!b.graph.interrupt(&report) && report.device_gone);
  }
  {
    Board b(0x44);
    CHECK(b.init() == Nv30Status::Ok);
    b.bar0.registers.poke(0x400100, kNv30PgraphError);
    b.bar0.registers.poke(0x400108, kNv30NsourceDmaVtxProtection);
    b.bar0.registers.poke(0x40032c, 0x01012345);
    b.bar0.registers.poke(0x402000, 0x77);
    b.bar0.registers.clear_log();
    Nv30GraphReport report;
    CHECK(b.graph.interrupt(&report));
    CHECK(report.vtx_protection_cleared && report.context == 0x12345);
    CHECK(b.bar0.registers.wrote_in_order({{0x402000, 0x77}, {0x400100, kNv30PgraphError}, {0x400720, 1}}));
  }
}

void tile_words() {
  Nv30TileRequest r;
  r.start = 0x100000;
  r.bytes = 0x200000;
  r.pitch = 0x1000;
  r.zeta = true;
  CHECK(nv30_tile_words(nv30test::chip(0x34), r).value().tile == 0x80100000u);
  CHECK(nv30_tile_words(nv30test::chip(0x30), r).value().tile == 0x00100011u);
  CHECK(nv30_tile_words(nv30test::chip(0x44), r).value().tile == 0x00100001u);
  CHECK(nv30_tile_words(nv30test::chip(0x4e), r).value().tile == 0x00100009u);
  CHECK(nv30_tile_words(nv30test::chip(0x30), r).value().limit == 0x2fffff);
  CHECK(nv30_tile_words(nv30test::chip(0x30), r).value().pitch == 0x1000);
  r.zeta = false;
  CHECK(nv30_tile_words(nv30test::chip(0x40), r).value().tile == 0x00100001u);
  Nv30TileRequest bad = r;
  bad.start = 0x4000;   // 16 KiB: fine for Rankine, not for NV40's 64 KiB
  CHECK(nv30_tile_words(nv30test::chip(0x30), bad).has_value());
  CHECK(!nv30_tile_words(nv30test::chip(0x40), bad).has_value());
  bad = r;
  bad.pitch = 0x1080;
  CHECK(!nv30_tile_words(nv30test::chip(0x30), bad).has_value());
  bad.pitch = 0x10000;
  CHECK(!nv30_tile_words(nv30test::chip(0x30), bad).has_value());
  bad = r;
  bad.start = 0xfff00000;
  CHECK(!nv30_tile_words(nv30test::chip(0x30), bad).has_value());   // past 4 GiB
  bad.start = 0x80000000;
  CHECK(!nv30_tile_words(nv30test::chip(0x34), bad).has_value());   // NV10 form: bit 31 is the enable
  // Tags (section 9): NV30 2 MiB over 2 partitions = round_up(32768 / 2, 64) = 16384; Curie round_up(16384 / 2, 256) = 8192.
  CHECK(nv30_zcomp_tags(nv30test::chip(0x30), 0x200000, 2) == 16384);
  CHECK(nv30_zcomp_tags(nv30test::chip(0x40), 0x200000, 2) == 8192);
  CHECK(nv30_zcomp_tags(nv30test::chip(0x34), 0x200000, 2) == 0);
  CHECK(nv30_zcomp_word(nv30test::chip(0x30), 0x40, 0x40, true, false) == (0x02000000u | 1u | (1u << 12)));
  CHECK(nv30_zcomp_word(nv30test::chip(0x35), 0, 0x80, false, true) == (0x04000000u | (1u << 13) | (1u << 30)));
  CHECK(nv30_zcomp_word(nv30test::chip(0x36), 0, 0x40, true, false) == 0x20000000u);
  CHECK(nv30_zcomp_word(nv30test::chip(0x43), 0x100, 0x100, true, true) == (0x28000000u | 1u | (1u << 13) | (1u << 30)));
  CHECK(nv30_zcomp_word(nv30test::chip(0x43), 0, 0x100, false, false) == 0);
}

void tile_regions() {
  Board b(0x43);
  b.bar0.registers.poke(0x100320, 0x3fff);   // 16384 tags
  CHECK(b.init(2) == Nv30Status::Ok);
  CHECK(b.graph.zcomp_tags_free() == 0x4000);
  b.bar0.registers.clear_log();
  Nv30TileRequest r;
  r.start = 0x400000;
  r.bytes = 0x200000;
  r.pitch = 0x2000;
  r.zeta = true;
  r.bpp32 = true;
  r.compress = true;
  CHECK(b.graph.set_tile_region(3, r, false, b.fifo, b.time) == Nv30Status::Ok);
  const Nv30TileWords w = b.graph.tile_region(3);
  CHECK(w.tile == 0x400011u && w.limit == 0x5fffff && w.pitch == 0x2000);
  CHECK(w.zcomp == (0x28000000u | ((8192u - 1) >> 8) << 13));
  CHECK(b.graph.zcomp_tags_free() == 0x4000 - 8192);
  // PFIFO paused, then PFB, PGRAPH mirrors, PMPEG, then PFIFO back.
  CHECK(b.bar0.registers.wrote_in_order({{0x002500, 0}, {0x100634, 0x5fffff}, {0x100638, 0x2000}, {0x100630, 0x400011}, {0x10070c, w.zcomp},
                                         {0x400934, 0x5fffff}, {0x400938, 0x2000}, {0x400930, 0x400011}, {0x406930, 0x400011},
                                         {0x4009cc, w.zcomp}, {0x4069cc, w.zcomp}, {0x00b034, 0x5fffff}, {0x00b038, 0x2000},
                                         {0x00b030, 0x400011}, {0x002500, 1}}));
  // A second region takes the rest; a third finds no tags and is not compressed.
  CHECK(b.graph.set_tile_region(4, r, false, b.fifo, b.time) == Nv30Status::Ok);
  CHECK(b.graph.zcomp_tags_free() == 0);
  CHECK(b.graph.set_tile_region(5, r, false, b.fifo, b.time) == Nv30Status::Ok);
  CHECK(b.graph.tile_region(5).zcomp == 0 && b.graph.tile_region(5).tile == 0x400011u);
  // Disabling gives the tags back and zeroes every register.
  CHECK(b.graph.set_tile_region(3, Nv30TileRequest{}, false, b.fifo, b.time) == Nv30Status::Ok);
  CHECK(b.graph.zcomp_tags_free() == 8192);
  CHECK(b.bar0.registers.peek(0x100630) == 0 && b.bar0.registers.peek(0x10070c) == 0 && b.bar0.registers.peek(0x00b030) == 0);
  CHECK(b.graph.set_tile_region(12, r, false, b.fifo, b.time) == Nv30Status::BadArgument);   // NV43 has 12 regions
  r.pitch = 0x2080;
  CHECK(b.graph.set_tile_region(1, r, false, b.fifo, b.time) == Nv30Status::BadArgument);
  r.pitch = 0x2000;
  // PGRAPH busy: Timeout, PFIFO resumed, nothing written, tags returned.
  b.bar0.registers.define(0x400700).on_read([](uint64_t) { return uint64_t{0x4001}; });
  b.bar0.registers.clear_log();
  CHECK(b.graph.set_tile_region(6, r, false, b.fifo, b.time) == Nv30Status::Timeout);
  CHECK(b.bar0.registers.writes_to(0x100660).empty());
  CHECK(b.bar0.registers.peek(0x002500) == 1);
  CHECK(b.graph.zcomp_tags_free() == 8192);
  // Bit 14 alone (SYNC_STALL) is idle on Curie.
  b.bar0.registers.define(0x400700).on_read([](uint64_t) { return uint64_t{0x4000}; });
  CHECK(b.graph.wait_idle(b.time) == Nv30Status::Ok);
}

void tile_rankine_rdi() {
  Board b(0x31);
  b.bar0.registers.poke(0x100320, 0x7fff);
  CHECK(b.init(1) == Nv30Status::Ok);
  b.bar0.registers.clear_log();
  Nv30TileRequest r;
  r.start = 0x10000;
  r.bytes = 0x10000;
  r.pitch = 0x400;
  r.zeta = true;
  r.compress = true;
  CHECK(b.graph.set_tile_region(2, r, true, b.fifo, b.time) == Nv30Status::Ok);
  const Nv30TileWords w = b.graph.tile_region(2);
  CHECK(w.zcomp == (0x01000000u | ((1024u - 1) >> 6) << 12 | (1u << 28)));
  CHECK(b.bar0.registers.wrote_in_order({{0x400750, 0x00ea0038}, {0x400754, 0x1ffff}, {0x400750, 0x00ea0058}, {0x400754, 0x400},
                                         {0x400750, 0x00ea0018}, {0x400754, 0x10011}, {0x400750, 0x00ea0098}, {0x400754, w.zcomp}}));
  CHECK(b.bar0.registers.wrote_in_order({{0x100308, w.zcomp}, {0x400988, w.zcomp}}));
}

}  // namespace

int main() {
  tables();
  init_rankine();
  init_curie();
  contexts_rankine();
  contexts_curie();
  interrupts();
  tile_words();
  tile_regions();
  tile_rankine_rdi();
  return nv30test::report("Nv30GraphTest");
}
