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

// The buffer manager of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md sections 9, 11, 15 and 17): the tile pitch rule, the M2MF page
// copy form, placement in VRAM and the GART with zeroed contents, tile regions that follow a buffer in and out of VRAM, eviction of the
// least recently used idle buffer (never a pinned one, a busy one only as the last resort), moves that keep the bytes, CPU access through
// BAR1 and the system pages, suspend (every VRAM buffer copied out, regions freed) and resume (mapped and moved back), and every refusal
// and failed GPU step with nothing lost or leaked.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNv30Buffer.hpp"
#include "FakeNv30Check.hpp"

using namespace hardware::nv_nv30;
using drivertest::DmaArena;
using nv30buffer::Backend;
using nv30buffer::Bar1;

namespace {

constexpr uint64_t kVram = 4ull << 20;
constexpr uint64_t kVramStart = 64 * 1024;          // the firmware's scanout
constexpr uint64_t kVramEnd = kVram - 512 * 1024;   // instance memory above

struct Setup {
  explicit Setup(uint8_t chipset, uint64_t aperture = 32ull << 20, uint64_t bar1_bytes = kVram)
      : chip(nv30test::chip(chipset)), backend(kVram, aperture, chip.tile_regions), bar1(backend.vram, bar1_bytes), manager(arena) {
    Nv30BufferConfig config;
    config.chip = &chip;
    config.backend = &backend;
    config.vram_start = kVramStart;
    config.vram_end = kVramEnd;
    config.bar1_bytes = bar1_bytes;
    config.bar1 = &bar1;
    CHECK(manager.initialize(config) == Nv30Status::Ok);
  }
  Nv30Chip chip;
  DmaArena arena{64ull << 20};
  Backend backend;
  Bar1 bar1;
  Nv30BufferManager manager;
};

std::vector<uint8_t> pattern(uint64_t bytes, uint8_t seed) {
  std::vector<uint8_t> v(bytes);
  for (uint64_t i = 0; i < bytes; ++i) v[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 9));
  return v;
}

bool holds(Nv30BufferManager& m, Nv30Buffer* b, const std::vector<uint8_t>& expect) {
  std::vector<uint8_t> got(expect.size());
  if (m.read(b, 0, ByteView(got.data(), got.size())) != Nv30Status::Ok) return false;
  return got == expect;
}

void tile_pitch_rule() {
  const Nv30Chip rankine = nv30test::chip(0x35), curie = nv30test::chip(0x40);
  CHECK(nv30_tile_pitch(rankine, 0) == 0);
  CHECK(nv30_tile_pitch(rankine, 1) == 256);
  CHECK(nv30_tile_pitch(rankine, 256) == 256);
  CHECK(nv30_tile_pitch(rankine, 1024) == 1024);
  CHECK(nv30_tile_pitch(rankine, 1280) == 1280);        // quarter 320 -> 256: 1280 is a multiple
  CHECK(nv30_tile_pitch(rankine, 2400) == 2560);        // quarter 600 -> 512
  CHECK(nv30_tile_pitch(curie, 256) == 1024);           // Curie's floor is 1024
  CHECK(nv30_tile_pitch(curie, 5120) == 5120);          // quarter 1280 -> 1024
  CHECK(nv30_tile_pitch(curie, 6000) == 6144);          // quarter 1500 -> 1024
  CHECK(nv30_tile_pitch(curie, 8200) == 10240);         // quarter 2050 -> 2048
  CHECK(nv30_tile_pitch(rankine, 0xff00) == 0);         // rounds to 0x10000, above TSIZE
  CHECK(nv30_tile_pitch(rankine, 0xfe00) == 0);         // quarter 0x3f80 -> 0x2000: 0x10000
  CHECK(nv30_tile_pitch(rankine, 0x7f00) == 0x8000);
}

void page_copy_form() {
  const Optional<Nv30Copy> c = nv30_page_copy(true, 0x10000, false, 0x2000, 3 * 4096);
  CHECK(c.has_value());
  if (c.has_value()) {
    CHECK(c.value().src_handle == kNv30HandleVram && c.value().dst_handle == kNv30HandleGart);
    CHECK(c.value().src_offset == 0x10000 && c.value().dst_offset == 0x2000);
    CHECK(c.value().line_bytes == 4096 && c.value().lines == 3);
    CHECK(c.value().src_pitch == 4096 && c.value().dst_pitch == 4096);
  }
  CHECK(!nv30_page_copy(true, 0, true, 0, 0).has_value());
  CHECK(!nv30_page_copy(true, 0, true, 0, 100).has_value());
  CHECK(!nv30_page_copy(true, 0xffff'f000, true, 0, 8192).has_value());   // past 4 GiB
  CHECK(!nv30_page_copy(true, 0, false, uint64_t{1} << 32, 4096).has_value());
  const Optional<Nv30Copy> back = nv30_page_copy(false, 0, true, 0xffff'f000, 4096);
  CHECK(back.has_value() && back.value().src_handle == kNv30HandleGart && back.value().dst_handle == kNv30HandleVram);
}

void placement_and_zero() {
  Setup s(0x40);
  Nv30BufferDesc d;
  d.bytes = 10000;   // rounds to 3 pages
  Nv30Buffer* v = nullptr;
  CHECK(s.manager.create(d, &v) == Nv30Status::Ok);
  CHECK(v != nullptr && v->domain() == kNv30DomainVram && v->bytes() == 3 * 4096);
  CHECK(v->offset() >= kVramStart && v->offset() + v->bytes() <= kVramEnd);
  CHECK(holds(s.manager, v, std::vector<uint8_t>(3 * 4096, 0)));   // the 0xa5 VRAM fill is not visible
  CHECK(s.manager.vram_used() == 3 * 4096);
  d.preferred = kNv30DomainGart;
  Nv30Buffer* g = nullptr;
  CHECK(s.manager.create(d, &g) == Nv30Status::Ok);
  CHECK(g->domain() == kNv30DomainGart && s.manager.gart_used() == 3 * 4096 && s.backend.mappings.size() == 1);
  CHECK(holds(s.manager, g, std::vector<uint8_t>(3 * 4096, 0)));
  const std::vector<uint8_t> data = pattern(5000, 3);
  CHECK(s.manager.write(g, 100, ConstByteView(data.data(), data.size())) == Nv30Status::Ok);
  // The GPU sees the CPU's bytes through the aperture.
  CHECK(*s.backend.at(false, g->offset() + 100) == data[0] && *s.backend.at(false, g->offset() + 5099) == data[4999]);
  CHECK(s.manager.write(v, 3 * 4096 - 4, ConstByteView(data.data(), 4)) == Nv30Status::Ok);
  CHECK(s.backend.vram[v->offset() + 3 * 4096 - 1] == data[3]);
  // Out of range.
  CHECK(s.manager.write(v, 3 * 4096 - 3, ConstByteView(data.data(), 4)) == Nv30Status::BadArgument);
  CHECK(s.manager.write(v, ~uint64_t{0}, ConstByteView(data.data(), 1)) == Nv30Status::BadArgument);
  uint8_t one[1];
  CHECK(s.manager.read(g, 3 * 4096, ByteView(one, 1)) == Nv30Status::BadArgument);
  CHECK(s.manager.destroy(v) == Nv30Status::Ok && s.manager.destroy(g) == Nv30Status::Ok);
  CHECK(s.manager.vram_used() == 0 && s.manager.gart_used() == 0 && s.backend.mappings.empty() && s.manager.count() == 0);
  CHECK(s.manager.destroy(v) == Nv30Status::BadArgument);   // already gone
  s.manager.shutdown();
  CHECK(s.arena.live_device_allocations() == 0);
}

void moves_keep_bytes() {
  Setup s(0x35);
  Nv30BufferDesc d;
  d.bytes = 20 * 4096;
  Nv30Buffer* b = nullptr;
  CHECK(s.manager.create(d, &b) == Nv30Status::Ok);
  const std::vector<uint8_t> data = pattern(d.bytes, 9);
  CHECK(s.manager.write(b, 0, ConstByteView(data.data(), data.size())) == Nv30Status::Ok);
  const uint32_t copies = s.backend.copies;
  CHECK(s.manager.place(b, kNv30DomainGart) == Nv30Status::Ok);
  CHECK(b->domain() == kNv30DomainGart && s.backend.copies == copies + 1 && s.manager.vram_used() == 0);
  CHECK(holds(s.manager, b, data));
  CHECK(s.manager.place(b, kNv30DomainVram) == Nv30Status::Ok);
  CHECK(b->domain() == kNv30DomainVram && s.manager.gart_used() == 0 && s.backend.mappings.empty());
  CHECK(holds(s.manager, b, data));
  // Already there: no work.
  const uint32_t before = s.backend.copies;
  CHECK(s.manager.place(b, kNv30DomainVram | kNv30DomainGart) == Nv30Status::Ok && s.backend.copies == before);
  CHECK(s.manager.place(b, 0) == Nv30Status::BadArgument);
  // A pinned buffer does not move.
  s.manager.pin(b);
  CHECK(s.manager.place(b, kNv30DomainGart) == Nv30Status::Busy && b->domain() == kNv30DomainVram);
  s.manager.unpin(b);
  CHECK(s.manager.destroy(b) == Nv30Status::Ok);
}

void tiled_buffers() {
  Setup s(0x40);   // 64 KiB granularity
  Nv30BufferDesc d;
  d.bytes = 100000;
  d.tile_pitch = 5120;
  d.zeta = true;
  d.bpp32 = true;
  d.compress = true;
  Nv30Buffer* z = nullptr;
  CHECK(s.manager.create(d, &z) == Nv30Status::Ok);
  CHECK(z->bytes() == 128 * 1024 && z->offset() % (64 * 1024) == 0 && z->tile_region() == 0);
  const Nv30TileRequest& r = s.backend.regions[0];
  CHECK(r.start == z->offset() && r.bytes == z->bytes() && r.pitch == 5120 && r.zeta && r.bpp32 && r.compress);
  CHECK(!s.backend.region_while_busy);
  // Out of VRAM: the region goes.
  d.tile_pitch = 0;
  d.zeta = d.bpp32 = d.compress = false;
  CHECK(s.manager.place(z, kNv30DomainGart) == Nv30Status::Ok);
  CHECK(z->tile_region() == -1 && s.backend.regions[0].bytes == 0);
  CHECK(!s.backend.region_while_busy);   // the copy was fenced and waited for before the region changed
  CHECK(s.manager.place(z, kNv30DomainVram) == Nv30Status::Ok && z->tile_region() == 0 && s.backend.regions[0].bytes == z->bytes());
  // Every region taken: a further tiled buffer stays linear.
  std::vector<Nv30Buffer*> more;
  Nv30BufferDesc t;
  t.bytes = 64 * 1024;
  t.tile_pitch = 1024;
  for (uint32_t i = 1; i < s.chip.tile_regions; ++i) {
    Nv30Buffer* b = nullptr;
    CHECK(s.manager.create(t, &b) == Nv30Status::Ok);
    CHECK(b->tile_region() == static_cast<int32_t>(i));
    more.push_back(b);
  }
  Nv30Buffer* linear = nullptr;
  CHECK(s.manager.create(t, &linear) == Nv30Status::Ok && linear->tile_region() == -1 && linear->domain() == kNv30DomainVram);
  // Freeing one gives its region to the next.
  CHECK(s.manager.destroy(more[2]) == Nv30Status::Ok && s.backend.regions[3].bytes == 0);
  Nv30Buffer* again = nullptr;
  CHECK(s.manager.create(t, &again) == Nv30Status::Ok && again->tile_region() == 3);
  // A region the hardware refuses leaves the buffer linear.
  CHECK(s.manager.destroy(again) == Nv30Status::Ok);
  s.backend.fail_region_after = 0;
  CHECK(s.manager.create(t, &again) == Nv30Status::Ok && again->tile_region() == -1);
  s.backend.fail_region_after = -1;
  // Refusals: a pitch not of the rule's form, tiling without VRAM, compression without zeta.
  Nv30BufferDesc bad = t;
  bad.tile_pitch = 1280;   // Curie needs 1024 multiples
  Nv30Buffer* none = nullptr;
  CHECK(s.manager.create(bad, &none) == Nv30Status::BadArgument && none == nullptr);
  bad = t;
  bad.domains = bad.preferred = kNv30DomainGart;
  CHECK(s.manager.create(bad, &none) == Nv30Status::BadArgument);
  bad = t;
  bad.compress = true;
  CHECK(s.manager.create(bad, &none) == Nv30Status::BadArgument);
  // Freeing a tiled buffer whose region cannot be turned off keeps it (its range still has the tiled layout).
  s.backend.fail_region_after = 0;
  CHECK(s.manager.destroy(z) == Nv30Status::Timeout && s.manager.owns(z) && z->tile_region() == 0);
  CHECK(s.manager.destroy(z) == Nv30Status::Ok && s.backend.regions[0].bytes == 0);
}

void eviction() {
  Setup s(0x44, 2ull << 20);   // VRAM pool 3.5 MiB minus the scanout; 2 MiB aperture
  Nv30BufferDesc d;
  d.bytes = 1ull << 20;
  Nv30Buffer* a = nullptr;
  Nv30Buffer* b = nullptr;
  Nv30Buffer* c = nullptr;
  CHECK(s.manager.create(d, &a) == Nv30Status::Ok && s.manager.create(d, &b) == Nv30Status::Ok && s.manager.create(d, &c) == Nv30Status::Ok);
  const std::vector<uint8_t> da = pattern(d.bytes, 1), db = pattern(d.bytes, 2);
  CHECK(s.manager.write(a, 0, ConstByteView(da.data(), da.size())) == Nv30Status::Ok);
  CHECK(s.manager.write(b, 0, ConstByteView(db.data(), db.size())) == Nv30Status::Ok);
  // a is pinned, b used most recently by the GPU and still busy, c idle: a fourth buffer evicts c (the idle one).
  s.manager.pin(a);
  s.backend.auto_complete = false;
  s.manager.mark_used(b, 50);
  s.backend.emitted = 50;
  s.backend.auto_complete = true;
  s.backend.completed = 10;
  Nv30Buffer* e = nullptr;
  CHECK(s.manager.create(d, &e) == Nv30Status::Ok);
  CHECK(e->domain() == kNv30DomainVram && c->domain() == kNv30DomainSystem && b->domain() == kNv30DomainVram && a->domain() == kNv30DomainVram);
  // Only busy ones left: the busy one is waited for and evicted.
  Nv30Buffer* f = nullptr;
  s.manager.pin(e);
  CHECK(s.manager.create(d, &f) == Nv30Status::Ok);
  CHECK(b->domain() == kNv30DomainSystem && f->domain() == kNv30DomainVram && s.backend.completed >= 50);
  CHECK(holds(s.manager, b, db) && holds(s.manager, a, da));
  // Nothing evictable and VRAM-only: out of memory, nothing left behind.
  s.manager.pin(f);
  Nv30BufferDesc only = d;
  only.domains = only.preferred = kNv30DomainVram;
  const uint64_t live = s.manager.count();
  Nv30Buffer* g = nullptr;
  CHECK(s.manager.create(only, &g) == Nv30Status::OutOfMemory && g == nullptr && s.manager.count() == live);
  // An evicted buffer comes back with its bytes (after making room again: f unpinned is evicted).
  s.manager.unpin(f);
  CHECK(s.manager.place(b, kNv30DomainVram) == Nv30Status::Ok && b->domain() == kNv30DomainVram && holds(s.manager, b, db));
  CHECK(f->domain() == kNv30DomainSystem);
  // A GART-allowed buffer falls back to the GART when VRAM is full of pinned buffers.
  s.manager.pin(b);
  Nv30Buffer* h = nullptr;
  CHECK(s.manager.create(d, &h) == Nv30Status::Ok && h->domain() == kNv30DomainGart);
  // The aperture fills: the oldest idle GART buffer is unmapped (its pages are its memory, no copy).
  const uint32_t copies = s.backend.copies;
  Nv30Buffer* i = nullptr;
  Nv30BufferDesc gart = d;
  gart.preferred = gart.domains = kNv30DomainGart;
  gart.bytes = 1536 * 1024;
  CHECK(s.manager.create(gart, &i) == Nv30Status::Ok && i->domain() == kNv30DomainGart && h->domain() == kNv30DomainSystem);
  CHECK(s.backend.copies == copies);
  // A GART buffer larger than the aperture cannot be placed.
  gart.bytes = 3ull << 20;
  Nv30Buffer* j = nullptr;
  CHECK(s.manager.create(gart, &j) == Nv30Status::OutOfMemory && j == nullptr);
  s.manager.shutdown();
  CHECK(s.arena.live_device_allocations() == 0);
}

void suspend_resume() {
  Setup s(0x40);
  Nv30BufferDesc d;
  d.bytes = 200 * 1024;
  d.tile_pitch = 2048;
  Nv30Buffer* tiled = nullptr;
  CHECK(s.manager.create(d, &tiled) == Nv30Status::Ok && tiled->tile_region() == 0);
  Nv30BufferDesc v;
  v.bytes = 1536 * 1024;
  v.domains = v.preferred = kNv30DomainVram;
  Nv30Buffer* only = nullptr;
  CHECK(s.manager.create(v, &only) == Nv30Status::Ok);
  s.manager.pin(only);   // scanout: pinned, still saved on suspend
  Nv30BufferDesc g;
  g.bytes = 8192;
  g.preferred = kNv30DomainGart;
  Nv30Buffer* gart = nullptr;
  CHECK(s.manager.create(g, &gart) == Nv30Status::Ok);
  const std::vector<uint8_t> dt = pattern(tiled->bytes(), 4), dv = pattern(only->bytes(), 5), dg = pattern(8192, 6);
  CHECK(s.manager.write(tiled, 0, ConstByteView(dt.data(), dt.size())) == Nv30Status::Ok);
  CHECK(s.manager.write(only, 0, ConstByteView(dv.data(), dv.size())) == Nv30Status::Ok);
  CHECK(s.manager.write(gart, 0, ConstByteView(dg.data(), dg.size())) == Nv30Status::Ok);

  CHECK(s.manager.evict_all() == Nv30Status::Ok);
  CHECK(tiled->domain() == kNv30DomainSystem && only->domain() == kNv30DomainSystem && gart->domain() == kNv30DomainGart);
  CHECK(s.manager.vram_used() == 0 && s.backend.regions[0].bytes == 0);
  // The device goes down: VRAM is lost, the GART table too.
  std::fill(s.backend.vram.begin(), s.backend.vram.end(), 0xee);
  s.backend.mappings.clear();
  s.manager.lose_gart();
  CHECK(gart->domain() == kNv30DomainSystem && s.manager.gart_used() == 0);
  CHECK(holds(s.manager, only, dv));   // readable from its pages meanwhile
  CHECK(s.manager.restore() == Nv30Status::Ok);
  CHECK(tiled->domain() == kNv30DomainVram && tiled->tile_region() == 0 && only->domain() == kNv30DomainVram && gart->domain() == kNv30DomainGart);
  CHECK(holds(s.manager, tiled, dt) && holds(s.manager, only, dv) && holds(s.manager, gart, dg));
  CHECK(only->pinned());
}

void staging_windows() {
  // A buffer larger than one staging window moves in pieces, each window mapped and unmapped again.
  Setup s(0x40, 64ull << 20);
  Nv30BufferDesc d;
  d.bytes = 3ull << 20;
  Nv30Buffer* b = nullptr;
  CHECK(s.manager.create(d, &b) == Nv30Status::Ok);
  const std::vector<uint8_t> data = pattern(d.bytes, 8);
  CHECK(s.manager.write(b, 0, ConstByteView(data.data(), data.size())) == Nv30Status::Ok);
  CHECK(s.manager.evict_all() == Nv30Status::Ok && s.backend.mappings.empty());
  CHECK(holds(s.manager, b, data));
  CHECK(s.manager.restore() == Nv30Status::Ok && b->domain() == kNv30DomainVram && holds(s.manager, b, data));
  CHECK(s.backend.mappings.empty());
}

void failures() {
  // Every GPU step failing: the buffer keeps its place and its bytes, nothing stays mapped or allocated.
  for (int step = 0; step < 5; ++step) {
    Setup s(0x40);
    Nv30BufferDesc d;
    d.bytes = 64 * 1024;
    Nv30Buffer* b = nullptr;
    CHECK(s.manager.create(d, &b) == Nv30Status::Ok);
    const std::vector<uint8_t> data = pattern(d.bytes, static_cast<uint8_t>(step));
    CHECK(s.manager.write(b, 0, ConstByteView(data.data(), data.size())) == Nv30Status::Ok);
    const uint64_t offset = b->offset();
    switch (step) {
      case 0: s.backend.fail_map_after = 0; break;
      case 1: s.backend.fail_copy_after = 0; break;
      case 2: s.backend.fail_fence_after = 0; break;
      case 3: s.backend.fail_wait_after = 0; break;
      case 4: s.backend.fail_map_after = 0; break;
    }
    const Nv30Status st = step == 4 ? s.manager.evict_all() : s.manager.place(b, kNv30DomainGart);
    // A failed GART map is "no room" (nothing to evict): out of memory; the others report the GPU's answer.
    CHECK(st != Nv30Status::Ok);
    CHECK(b->domain() == kNv30DomainVram && b->offset() == offset);
    s.backend.fail_map_after = s.backend.fail_copy_after = s.backend.fail_fence_after = s.backend.fail_wait_after = -1;
    if (step == 2) {
      // The copy is queued but no fence follows it: its window stays mapped and the buffer busy until the device is reset.
      CHECK(s.manager.deferred() == 1 && s.backend.mappings.size() == 1);
      uint8_t one[1];
      CHECK(s.manager.read(b, 0, ByteView(one, 1)) == Nv30Status::Busy && s.manager.destroy(b) == Nv30Status::Busy);
      s.manager.lose_gart();
      s.backend.mappings.clear();   // the reset device forgot its GART
      CHECK(s.manager.deferred() == 0);
    } else if (step == 3) {
      // The copy is fenced but the wait gave up: the window stays mapped until the fence passes; the buffer waits for it.
      CHECK(s.manager.deferred() == 1 && s.backend.mappings.size() == 1);
    }
    CHECK(holds(s.manager, b, data));
    CHECK(s.manager.gart_used() == 0 && s.manager.vram_used() == d.bytes);
    CHECK(s.manager.place(b, kNv30DomainGart) == Nv30Status::Ok && holds(s.manager, b, data));
    // Retired: only the buffer's own mapping is left.
    CHECK(s.manager.deferred() == 0 && s.backend.mappings.size() == 1);
  }
  // Moving back into VRAM failing: the buffer stays in the GART and no VRAM is kept.
  {
    Setup s(0x35);
    Nv30BufferDesc d;
    d.bytes = 8192;
    d.preferred = kNv30DomainGart;
    Nv30Buffer* b = nullptr;
    CHECK(s.manager.create(d, &b) == Nv30Status::Ok);
    s.backend.fail_copy_after = 0;
    CHECK(s.manager.place(b, kNv30DomainVram) == Nv30Status::Timeout);
    CHECK(b->domain() == kNv30DomainGart && s.manager.vram_used() == 0);
    // The copy queued and fenced, the wait giving up: the VRAM range it may still write is held until the fence passes, so a new
    // buffer does not get it.
    s.backend.auto_complete = false;
    CHECK(s.manager.place(b, kNv30DomainVram) == Nv30Status::Timeout);
    CHECK(b->domain() == kNv30DomainGart && s.manager.vram_used() == 0 && s.manager.deferred() == 1);
    const uint64_t held = s.backend.emitted;
    Nv30BufferDesc v;
    v.bytes = 8192;
    Nv30Buffer* other = nullptr;
    CHECK(s.manager.create(v, &other) == Nv30Status::Ok && other->offset() != kVramStart);
    s.backend.completed = static_cast<uint32_t>(held);   // the GPU catches up
    s.backend.auto_complete = true;
    Nv30Buffer* third = nullptr;
    CHECK(s.manager.create(v, &third) == Nv30Status::Ok && third->offset() == kVramStart && s.manager.deferred() == 0);
  }
  // Destroying a busy buffer whose fence never comes: refused, the buffer stays.
  {
    Setup s(0x40);
    Nv30BufferDesc d;
    d.bytes = 4096;
    Nv30Buffer* b = nullptr;
    CHECK(s.manager.create(d, &b) == Nv30Status::Ok);
    s.manager.mark_used(b, 7);
    s.backend.emitted = 7;
    s.backend.auto_complete = false;
    CHECK(s.manager.destroy(b) == Nv30Status::Timeout && s.manager.owns(b));
    uint8_t x[4];
    CHECK(s.manager.read(b, 0, ByteView(x, 4)) == Nv30Status::Timeout);
    s.backend.completed = 7;
    CHECK(s.manager.destroy(b) == Nv30Status::Ok);
  }
  // Pages that cannot be allocated.
  {
    Setup s(0x40);
    Nv30BufferDesc d;
    d.bytes = 4096;
    d.preferred = kNv30DomainGart;
    d.domains = kNv30DomainGart;
    s.arena.fail_after(0, true);
    Nv30Buffer* b = nullptr;
    CHECK(s.manager.create(d, &b) == Nv30Status::OutOfMemory && b == nullptr && s.manager.count() == 0);
    s.arena.clear_failures();
  }
  // A VRAM buffer outside BAR1 has no CPU access; a mappable one is placed inside BAR1.
  {
    Setup s(0x40, 32ull << 20, 1ull << 20);
    Nv30BufferDesc d;
    d.bytes = 1ull << 20;
    Nv30Buffer* big = nullptr;
    CHECK(s.manager.create(d, &big) == Nv30Status::Ok && big->domain() == kNv30DomainVram && big->offset() + big->bytes() > (1ull << 20));
    CHECK(holds(s.manager, big, std::vector<uint8_t>()));   // an empty read needs no access
    uint8_t x[4] = {};
    CHECK(s.manager.write(big, big->bytes() - 4, ConstByteView(x, 4)) == Nv30Status::Unsupported);
    CHECK(s.manager.read(big, big->bytes() - 4, ByteView(x, 4)) == Nv30Status::Unsupported);
    CHECK(s.manager.write(big, 0, ConstByteView(x, 4)) == Nv30Status::Ok);   // the part inside BAR1
    // Zeroed through the M2MF window (BAR1 does not reach it): the VRAM fill is gone.
    CHECK(s.backend.vram[big->offset()] == 0 && s.backend.vram[big->offset() + big->bytes() - 1] == 0);
    Nv30BufferDesc m;
    m.bytes = 512 * 1024;
    m.mappable = true;
    Nv30Buffer* map = nullptr;
    CHECK(s.manager.create(m, &map) == Nv30Status::Ok && map->domain() == kNv30DomainVram && map->offset() + map->bytes() <= (1ull << 20));
    CHECK(s.manager.write(map, 0, ConstByteView(x, 4)) == Nv30Status::Ok);
  }
}

}  // namespace

int main() {
  tile_pitch_rule();
  page_copy_form();
  placement_and_zero();
  moves_keep_bytes();
  tiled_buffers();
  eviction();
  suspend_resume();
  staging_windows();
  failures();
  return nv30test::report("Nv30BufferTest");
}
