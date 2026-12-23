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

// The GGTT of the Intel memory-and-submission unit (MemoryAndSubmission.md 6.6, 9.2, 9.6): entry formats, the gen 2 to 5 enable sequence,
// MI_UPDATE_GTT, the GGTT manager, the chipset flush and GGTT TLB invalidation.
#include <stdio.h>
#include <set>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelMemRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"

using namespace hardware::intel_mem;
using drivertest::DmaArena;
using drivertest::FakeIntelMemGtt;
using drivertest::IntelMemRig;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t MiB = 1024 * 1024;

uint64_t enc(Platform p, uint64_t address, CacheLevel cache = CacheLevel::Cached, bool local = false, IntelMemDevice* override_device = nullptr) {
  const IntelMemDevice d = override_device ? *override_device : make_device(p);
  GgttPage page;
  page.address = address;
  page.cache = cache;
  page.local = local;
  uint64_t e = 0;
  if (ggtt_encode(d, page, &e) != MemStatus::Ok) return ~uint64_t{0};
  return e;
}

void test_entry_formats() {
  // i830 to 945: OR 0x7 for cached, 0x1 for uncached.
  CHECK(enc(Platform::I945G, 0x12345000) == 0x12345007);
  CHECK(enc(Platform::I830, 0x12345000, CacheLevel::Uncached) == 0x12345001);
  CHECK(enc(Platform::I830, 0x112345000) == ~uint64_t{0});   // above 32 bits
  CHECK(enc(Platform::I830, 0x12345800) == ~uint64_t{0});    // not page aligned
  CHECK(enc(Platform::I830, 0x1000, CacheLevel::Cached, true) == ~uint64_t{0});   // no local memory
  // G33 to Ironlake: bits 7:4 = address 35:32.
  CHECK(enc(Platform::G33, 0xa12345000ull) == 0x123450a7);
  CHECK(enc(Platform::Ironlake, 0x1012345000ull) == ~uint64_t{0});
  // Sandy Bridge: 1 uncached, 2 LLC; bits 11:4 = 39:32.
  CHECK(enc(Platform::SandyBridge, 0xab12345000ull) == 0x12345ab5);
  CHECK(enc(Platform::SandyBridge, 0xab12345000ull, CacheLevel::Uncached) == 0x12345ab3);
  CHECK(enc(Platform::SandyBridge, 0x1000, CacheLevel::DisplayWriteThrough) == 0x1003);
  // Ivy Bridge: 3 for every cached page.
  CHECK(enc(Platform::IvyBridge, 0x1000) == 0x1007);
  // Valleyview: bit 1 writable, bit 2 snooped.
  CHECK(enc(Platform::Valleyview, 0x1000) == 0x1007);
  CHECK(enc(Platform::Valleyview, 0x1000, CacheLevel::Uncached) == 0x1003);
  {
    GgttPage ro;
    ro.address = 0x2000;
    ro.read_only = true;
    uint64_t e = 0;
    CHECK(ggtt_encode(make_device(Platform::Valleyview), ro, &e) == MemStatus::Ok && e == 0x2005);
    CHECK(ggtt_encode(make_device(Platform::IvyBridge), ro, &e) == MemStatus::BadArgument);
    const GgttDecoded dec = ggtt_decode(make_device(Platform::Valleyview), 0x2005);
    CHECK(dec.valid && !dec.writable && dec.cache == 1 && dec.address == 0x2000);
  }
  // Haswell: 0x2 without eDRAM; 0x8 cached and 0x7 display with eDRAM; address 38:32 in 10:4.
  CHECK(enc(Platform::Haswell, 0x7f12345000ull) == (0x12345000u | 0x7f0u | (0x2u << 1) | 1u));
  CHECK(enc(Platform::Haswell, 0x8012345000ull) == ~uint64_t{0});
  {
    IntelMemDevice iris = make_device(Platform::Haswell);
    iris.has_edram = true;
    CHECK(enc(Platform::Haswell, 0x1000, CacheLevel::Cached, false, &iris) == (0x1000u | (1u << 11) | 1u));
    CHECK(enc(Platform::Haswell, 0x1000, CacheLevel::DisplayWriteThrough, false, &iris) == (0x1000u | (7u << 1) | 1u));
    const GgttDecoded dec = ggtt_decode(iris, 0x1000u | (1u << 11) | 0x7f0u | 1u);
    CHECK(dec.cache == 0x8 && dec.address == 0x7f00001000ull);
  }
  // Gen 8: 64 bits, no cache bits.
  CHECK(enc(Platform::Skylake, 0x3fff12345000ull, CacheLevel::Uncached) == 0x3fff12345001ull);
  CHECK(enc(Platform::Skylake, 0x400000000000ull) == ~uint64_t{0});
  // DG1, DG2: bit 1 local.
  CHECK(enc(Platform::Dg1, 0x1000, CacheLevel::Cached, true) == 0x1003);
  // Meteor Lake: PAT index in 53:52 (cached 3, uncached 2, write-through 1), local only on discrete.
  CHECK(enc(Platform::MeteorLake, 0x1000) == (0x1001ull | (3ull << 52)));
  CHECK(enc(Platform::MeteorLake, 0x1000, CacheLevel::Uncached) == (0x1001ull | (1ull << 53)));
  CHECK(enc(Platform::MeteorLake, 0x1000, CacheLevel::DisplayWriteThrough) == (0x1001ull | (1ull << 52)));
  CHECK(enc(Platform::MeteorLake, 0x1000, CacheLevel::Cached, true) == ~uint64_t{0});
  CHECK(enc(Platform::Battlemage, 0x1000, CacheLevel::Cached, true) == (0x1003ull | (2ull << 52)));
  CHECK(enc(Platform::LunarLake, 0x1000, CacheLevel::DisplayWriteThrough) == (0x1001ull | (3ull << 52)));
  {
    GgttPage vf;
    vf.address = 0xfffffffff000ull;
    vf.vf = 1023;
    vf.pat_index = 0;
    uint64_t e = 0;
    CHECK(ggtt_encode(make_device(Platform::MeteorLake), vf, &e) == MemStatus::Ok);
    const GgttDecoded dec = ggtt_decode(make_device(Platform::MeteorLake), e);
    CHECK(dec.vf == 1023 && dec.address == 0xfffffffff000ull && dec.pat_index == 0);
    vf.vf = 1024;
    CHECK(ggtt_encode(make_device(Platform::MeteorLake), vf, &e) == MemStatus::BadArgument);
    vf.vf = 1;
    CHECK(ggtt_encode(make_device(Platform::Skylake), vf, &e) == MemStatus::BadArgument);
    vf.vf = 0;
    vf.pat_index = 4;
    CHECK(ggtt_encode(make_device(Platform::MeteorLake), vf, &e) == MemStatus::BadArgument);
  }
  // Gen 6/7 address readback.
  CHECK(gen6_entry_address(0x12345ab5) == 0xab12345000ull);
  // Every platform: encode then decode gives the address back.
  for (uint32_t p = 0; p < static_cast<uint32_t>(Platform::Count); ++p) {
    const IntelMemDevice d = make_device(static_cast<Platform>(p));
    GgttPage page;
    page.address = 0x7654321000ull & ((uint64_t{1} << ggtt_address_bits(ggtt_format(d))) - 1) & ~uint64_t{0xFFF};
    uint64_t e = 0;
    CHECK(ggtt_encode(d, page, &e) == MemStatus::Ok);
    const GgttDecoded dec = ggtt_decode(d, e);
    CHECK(dec.valid && dec.address == page.address);
  }
  // Where the GTT is.
  CHECK(gtt_location(make_device(Platform::I830)).bar == 1 && gtt_location(make_device(Platform::I830)).offset == 0x10000);
  CHECK(gtt_location(make_device(Platform::G33)).bar == 3);
  CHECK(gtt_location(make_device(Platform::I965GM)).offset == 512 * 1024);
  CHECK(gtt_location(make_device(Platform::G4x)).offset == 2 * MiB);
  CHECK(gtt_location(make_device(Platform::Haswell)).offset == 2 * MiB);
  CHECK(gtt_location(make_device(Platform::TigerLake)).offset == 8 * MiB);
}

void test_legacy_enable() {
  // Gen 2: the GMCH enable bit, then PGTBL_CTL bit 0 set and checked; no GFX_FLSH_CNTL.
  {
    IntelMemRig rig(Platform::I85x);
    RegisterModel bridge("bridge", 256);
    bridge.define(0x52).width(2).reset_value(0x30);
    rig.gt.regs.poke(0x2020, 0x1ff00000);
    CHECK(gtt_enable_legacy(rig.device, rig.uncore, &bridge) == MemStatus::Ok);
    CHECK(bridge.writes_to(0x52) == std::vector<uint64_t>{0x34});
    CHECK(rig.gt.regs.wrote_exactly({{0x2020, 0x1ff00001}}));
    CHECK(gtt_enable_legacy(rig.device, rig.uncore, nullptr) == MemStatus::BadArgument);
    // The enable bit does not stick.
    RegisterModel stuck("bridge", 256);
    stuck.define(0x52).width(2).read_only(0x4);
    CHECK(gtt_enable_legacy(rig.device, rig.uncore, &stuck) == MemStatus::Invalid);
  }
  // 915: flush, enable, flush.
  {
    IntelMemRig rig(Platform::I915GM);
    rig.gt.regs.poke(0x2020, 0x3f000000);
    CHECK(gtt_enable_legacy(rig.device, rig.uncore, nullptr) == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_exactly({{0x2170, 0}, {0x2020, 0x3f000001}, {0x2170, 0}}));
    // PGTBL_CTL bit 0 does not stick.
    IntelMemRig bad(Platform::I965G);
    bad.gt.regs.define(0x2020).read_only(1);
    CHECK(gtt_enable_legacy(bad.device, bad.uncore, nullptr) == MemStatus::Invalid);
  }
  // G33 / G4x / Ironlake: the firmware owns the enable bit.
  for (const Platform p : {Platform::G33, Platform::Pineview, Platform::G4x, Platform::Ironlake}) {
    IntelMemRig rig(p);
    rig.gt.regs.poke(0x2020, 0x3f000001);
    CHECK(gtt_enable_legacy(rig.device, rig.uncore, nullptr) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0x2020).empty());
    CHECK(rig.gt.regs.writes_to(0x2170).size() == 2);
  }
  {
    IntelMemRig rig(Platform::SandyBridge);
    CHECK(gtt_enable_legacy(rig.device, rig.uncore, nullptr) == MemStatus::Unsupported);
    IntelMemRig dead(Platform::I945G);
    dead.gt.regs.set_dead(true);
    CHECK(gtt_enable_legacy(dead.device, dead.uncore, nullptr) == MemStatus::Dead);
  }
}

void test_mi_update_gtt() {
  std::vector<uint64_t> entries(1023);
  for (uint64_t i = 0; i < entries.size(); ++i) entries[i] = 0x1000 * (i + 1) | 1 | (i << 40);
  CHECK(mi_update_gtt_dwords(1) == 4);
  CHECK(mi_update_gtt_dwords(511) == 2 + 1022);
  CHECK(mi_update_gtt_dwords(512) == 4 + 1024);
  std::vector<uint32_t> out(mi_update_gtt_dwords(entries.size()));
  uint64_t written = 0;
  CHECK(emit_mi_update_gtt(ArrayView<uint32_t>(out.data(), out.size()), 100, ArrayView<const uint64_t>(entries.data(), entries.size()), &written));
  CHECK(written == out.size());
  // 511 + 511 + 1: never 512 in one command.
  CHECK(out[0] == ((0x23u << 23) | 1022));
  CHECK(out[1] == 100u << 12);
  CHECK(out[2] == static_cast<uint32_t>(entries[0]) && out[3] == static_cast<uint32_t>(entries[0] >> 32));
  CHECK(out[2 + 1022] == ((0x23u << 23) | 1022));
  CHECK(out[2 + 1022 + 1] == (100u + 511) << 12);
  const uint64_t third = 2 * (2 + 1022);
  CHECK(out[third] == ((0x23u << 23) | 2) && out[third + 1] == (100u + 1022) << 12);
  CHECK(out[third + 2] == static_cast<uint32_t>(entries[1022]) && out[third + 3] == static_cast<uint32_t>(entries[1022] >> 32));
  // Every truncated buffer is refused and nothing is reported written.
  for (uint64_t n = 0; n < out.size(); n += 97) {
    CHECK(!emit_mi_update_gtt(ArrayView<uint32_t>(out.data(), n), 0, ArrayView<const uint64_t>(entries.data(), entries.size()), &written));
    CHECK(written == 0);
  }
  CHECK(!emit_mi_update_gtt(ArrayView<uint32_t>(out.data(), out.size()), 0, ArrayView<const uint64_t>(), &written));
  CHECK(!emit_mi_update_gtt(ArrayView<uint32_t>(out.data(), out.size()), (1u << 20) - 1, ArrayView<const uint64_t>(entries.data(), 2), &written));
  CHECK(emit_mi_update_gtt(ArrayView<uint32_t>(out.data(), out.size()), (1u << 20) - 1, ArrayView<const uint64_t>(entries.data(), 1), &written));
}

// A GGTT over a fake GTT window, with the TLB object it flushes through.
struct GgttRig {
  explicit GgttRig(Platform p, uint64_t entries, IntelMemDevice* override_device = nullptr)
      : rig(override_device ? *override_device : make_device(p)), window(entries, static_cast<uint8_t>(ggtt_entry_bytes(rig.device))),
        tlb(rig.uncore), ggtt(window, rig.uncore, tlb, arena) {}
  IntelMemRig rig;
  FakeIntelMemGtt window;
  DmaArena arena;
  IntelMemTlb tlb;
  IntelMemGgtt ggtt;
};

GgttConfig basic(uint64_t entries) {
  GgttConfig c;
  c.entries = entries;
  c.mappable_bytes = entries * 4096 / 4;
  c.scratch_bus = 0x5000;
  return c;
}

void test_manager_basics() {
  GgttRig g(Platform::Skylake, 4096);   // 16 MiB of GGTT
  GgttConfig c = basic(4096);
  uint64_t none = 0;
  CHECK(g.ggtt.allocate(4096, {}, &none) == MemStatus::NotReady);
  CHECK(g.ggtt.initialize(c) == MemStatus::Ok);
  // Every entry on scratch, written as one 64-bit write each.
  const uint64_t scratch = 0x5001;
  CHECK(g.ggtt.scratch_entry() == scratch);
  bool all = true;
  for (uint64_t i = 0; i < 4096; ++i) all &= g.window.entry(i) == scratch;
  CHECK(all);
  CHECK(g.window.violations().empty());
  CHECK(g.window.writes() == 4096);
  // An ordinary object goes above the aperture; a mappable one below it, never in the two reserved pages.
  uint64_t a = 0, b = 0, m = 0;
  CHECK(g.ggtt.allocate(3 * 4096 + 1, {}, &a) == MemStatus::Ok);
  CHECK(a >= c.mappable_bytes);
  GgttPlacement mappable;
  mappable.mappable = true;
  CHECK(g.ggtt.allocate(4096, mappable, &m) == MemStatus::Ok);
  CHECK(m >= 2 * 4096 && m + 4096 <= c.mappable_bytes);
  CHECK(g.ggtt.allocate(8192, {}, &b) == MemStatus::Ok && b >= a + 4 * 4096);
  // Bind, check the entries, unbind.
  const uint64_t pages[] = {0x100000, 0x200000, 0x7f0000000ull, 0x300000};
  CHECK(g.ggtt.bind(a, ArrayView<const uint64_t>(pages, 4), CacheLevel::Cached) == MemStatus::Ok);
  CHECK(g.window.entry(a / 4096) == 0x100001 && g.window.entry(a / 4096 + 2) == 0x7f0000001ull);
  CHECK(g.ggtt.entry(a / 4096 + 3) == 0x300001);
    // Past the end of the allocation, outside any allocation, or a bad page: refused, nothing written.
  const uint64_t writes = g.window.writes();
  const uint64_t five[] = {0x1000, 0x2000, 0x3000, 0x4000, 0x5000};
  CHECK(g.ggtt.bind(a, ArrayView<const uint64_t>(five, 5), CacheLevel::Cached) == MemStatus::BadArgument);
  CHECK(g.ggtt.bind(a + 0x100000, ArrayView<const uint64_t>(five, 1), CacheLevel::Cached) == MemStatus::BadArgument);
  const uint64_t bad[] = {0x1000, 0x1234};
  CHECK(g.ggtt.bind(b, ArrayView<const uint64_t>(bad, 2), CacheLevel::Cached) == MemStatus::BadArgument);
  CHECK(g.window.writes() == writes);
  CHECK(g.window.entry(b / 4096) == scratch);
  CHECK(g.ggtt.unbind(a + 4096, 8192) == MemStatus::Ok);
  CHECK(g.window.entry(a / 4096 + 1) == scratch && g.window.entry(a / 4096 + 2) == scratch && g.window.entry(a / 4096) == 0x100001);
  // Release puts everything back on scratch and frees the range.
  CHECK(g.ggtt.release(a) == MemStatus::Ok);
  CHECK(g.window.entry(a / 4096) == scratch && g.window.entry(a / 4096 + 3) == scratch);
  CHECK(g.ggtt.release(a) == MemStatus::BadArgument);
  CHECK(g.ggtt.release(b + 4096) == MemStatus::BadArgument);
  uint64_t again = 0;
  CHECK(g.ggtt.allocate(4 * 4096, {}, &again) == MemStatus::Ok && again == a);
  // The last page and the first two never come out of the allocator.
  std::set<uint64_t> got;
  uint64_t x = 0;
  while (g.ggtt.allocate(4096, {}, &x) == MemStatus::Ok) got.insert(x);
  CHECK(got.count(0) == 0 && got.count(4096) == 0 && got.count(4096 * 4095) == 0);
  CHECK(g.ggtt.allocate(4096, {}, &x) == MemStatus::NoSpace);
  // Bind a contiguous range.
  CHECK(g.ggtt.bind_contiguous(again, 0x40000000, 4 * 4096, CacheLevel::Uncached) == MemStatus::Ok);
  CHECK(g.window.entry(again / 4096 + 3) == 0x40003001);
  // Gen 8+ with an uncached GTT mapping needs no flush write; with write-combining it does.
  CHECK(g.rig.gt.regs.writes_to(0x101008).empty());
  CHECK(g.arena.live_heap_allocations() == 1);   // the shadow
}

void test_manager_wc_guc_and_resume() {
  GgttRig g(Platform::Skylake, 1u << 20);   // 4 GiB
  GgttConfig c = basic(1u << 20);
  c.mappable_bytes = 256 * MiB;
  c.guc = true;
  c.wopcm_bytes = 2 * MiB;
  c.wc_mapping = true;
  c.guc_running = true;
  c.preserve_start = 16 * MiB;
  c.preserve_bytes = 8 * MiB;
  for (uint64_t i = 0; i < 2048; ++i) g.window.poke(16 * MiB / 4096 + i, 0xabc00001ull + (i << 12));   // the firmware framebuffer
  CHECK(g.ggtt.initialize(c) == MemStatus::Ok);
  CHECK(g.window.entry(16 * MiB / 4096 + 5) == 0xabc05001ull);   // kept
  CHECK(g.ggtt.entry(16 * MiB / 4096 + 5) == 0xabc05001ull);    // and in the shadow
  CHECK(g.window.entry(16 * MiB / 4096 + 2048) == g.ggtt.scratch_entry());
  // The flush: 1 to GFX_FLSH_CNTL (WC mapping) and the GuC told through GEN8_GTCR.
  CHECK(g.rig.gt.regs.wrote_in_order({{0x101008, 1}, {0x4274, 1}}));
  // GuC objects stay at or above the WOPCM size and below 0xfee00000; nothing is ever handed out at or above 0xfee00000.
  GgttPlacement guc;
  guc.guc = true;
  guc.alignment = 1 * MiB;
  uint64_t a = 0;
  CHECK(g.ggtt.allocate(MiB, guc, &a) == MemStatus::Ok && a >= 2 * MiB && a + MiB <= 0xfee00000ull);
  GgttPlacement low;
  low.mappable = true;
  uint64_t m = 0;
  CHECK(g.ggtt.allocate(4096, low, &m) == MemStatus::Ok && m < 2 * MiB);   // below the WOPCM size: fine for an object the GuC does not read
  CHECK(g.ggtt.reserve(0xfee00000ull, 4096) == MemStatus::NoSpace);
  CHECK(g.ggtt.reserve(20 * MiB, 4096) == MemStatus::NoSpace);   // inside the preserved range
  uint64_t r = 300 * MiB;
  CHECK(g.ggtt.reserve(r, 8192) == MemStatus::Ok);
  const uint64_t pages[] = {0x1000, 0x2000};
  CHECK(g.ggtt.bind(r, ArrayView<const uint64_t>(pages, 2), CacheLevel::Cached) == MemStatus::Ok);   // a reservation may be bound
  CHECK(g.ggtt.bind(16 * MiB, ArrayView<const uint64_t>(pages, 2), CacheLevel::Cached) == MemStatus::Ok);   // so may the preserved range
  // Resume: the contents are lost and come back from the shadow.
  g.window.wipe();
  CHECK(g.ggtt.restore() == MemStatus::Ok);
  CHECK(g.window.entry(r / 4096 + 1) == 0x2001 && g.window.entry(16 * MiB / 4096 + 5) == 0xabc05001ull);
  CHECK(g.window.entry(0) == g.ggtt.scratch_entry() && g.window.entry((1u << 20) - 1) == g.ggtt.scratch_entry());
  // A configuration that does not fit.
  GgttRig small(Platform::Skylake, 16);
  GgttConfig too_big = basic(32);
  CHECK(small.ggtt.initialize(too_big) == MemStatus::BadArgument);
  CHECK(small.ggtt.initialize(GgttConfig{}) == MemStatus::BadArgument);
}

void test_sandy_bridge_and_vf() {
  // Sandy Bridge: 32-bit entries, a guard page after every object, the gen 6 flush with its posting read.
  {
    GgttRig g(Platform::SandyBridge, 1024);
    CHECK(g.ggtt.initialize(basic(1024)) == MemStatus::Ok);
    CHECK(g.window.violations().empty());
    CHECK(g.ggtt.scratch_entry() == 0x5003);   // uncached scratch
    CHECK(g.rig.gt.regs.writes_to(0x101008) == std::vector<uint64_t>{1});
    CHECK(g.rig.gt.regs.read_count(0x101008) == 1);
    uint64_t a = 0, b = 0;
    GgttPlacement uncached;
    uncached.cache = CacheLevel::Uncached;
    CHECK(g.ggtt.allocate(4096, {}, &a) == MemStatus::Ok);
    CHECK(g.ggtt.allocate(4096, uncached, &b) == MemStatus::Ok);
    CHECK(b >= a + 2 * 4096 || a >= b + 2 * 4096);   // a guard page between them
    const uint64_t pages[] = {0x10000, 0x20000};
    CHECK(g.ggtt.bind(a, ArrayView<const uint64_t>(pages, 2), CacheLevel::Cached) == MemStatus::BadArgument);   // the guard is not the object's
    CHECK(g.ggtt.bind(a, ArrayView<const uint64_t>(pages, 1), CacheLevel::Cached) == MemStatus::Ok);
    CHECK(g.window.entry(a / 4096) == 0x10005 && g.window.entry(a / 4096 + 1) == 0x5003);
  }
  // An SR-IOV VF owns only its slice.
  {
    GgttRig g(Platform::TigerLake, 4096);
    GgttConfig c = basic(4096);
    c.mappable_bytes = 0;
    c.vf_start = 4 * MiB;
    c.vf_bytes = 4 * MiB;
    CHECK(g.ggtt.initialize(c) == MemStatus::Ok);
    uint64_t a = 0;
    std::set<uint64_t> got;
    while (g.ggtt.allocate(4096, {}, &a) == MemStatus::Ok) got.insert(a);
    CHECK(!got.empty() && *got.begin() >= 4 * MiB + 8192 && *got.rbegin() < 8 * MiB);
    CHECK(got.size() == 1024 - 2);
    GgttPlacement mappable;
    mappable.mappable = true;
    CHECK(g.ggtt.allocate(4096, mappable, &a) == MemStatus::Unsupported);
    c.vf_start = 15 * MiB;
    CHECK(g.ggtt.initialize(c) == MemStatus::BadArgument);
  }
}

void test_gmd_id_and_serialized() {
  // Wa_22019338487 on an integrated part: every 63 GGTT writes, 0 to GMD_ID of the media GT (0x380d8c).
  {
    GgttRig g(Platform::LunarLake, 512);
    IntelMemRig media(Platform::LunarLake, true);
    GgttConfig c = basic(512);
    c.gmd_id_write_interval = 63;
    c.gmd_id_gt = &media.uncore;
    CHECK(g.ggtt.initialize(c) == MemStatus::Ok);
    CHECK(g.ggtt.gmd_id_writes() == 512 / 63);
    CHECK(media.gt.regs.writes_to(0x380d8c).size() == 512 / 63);
    CHECK(media.gt.regs.writes_to(0x380d8c).front() == 0);
  }
  // Cherryview: a posting read of 0x101008 after each batch, under the aperture lock.
  {
    GgttRig g(Platform::Cherryview, 512);
    CHECK(g.ggtt.serialize_with_aperture());
    CHECK(g.ggtt.initialize(basic(512)) == MemStatus::Ok);
    const uint64_t reads = g.rig.gt.regs.read_count(0x101008);
    uint64_t a = 0;
    CHECK(g.ggtt.allocate(4096, {}, &a) == MemStatus::Ok);
    const uint64_t page = 0x9000;
    CHECK(g.ggtt.bind(a, ArrayView<const uint64_t>(&page, 1), CacheLevel::Cached) == MemStatus::Ok);
    CHECK(g.rig.gt.regs.read_count(0x101008) == reads + 1);
    IntelMemDevice bxt = make_device(Platform::Broxton);
    GgttRig plain(Platform::Broxton, 16, &bxt);
    CHECK(!plain.ggtt.serialize_with_aperture());
    bxt.vtd_active = true;
    GgttRig vtd(Platform::Broxton, 16, &bxt);
    CHECK(vtd.ggtt.serialize_with_aperture());
  }
}

void test_out_of_memory_and_threads() {
  // The shadow cannot be allocated: OutOfMemory, nothing left allocated.
  {
    GgttRig g(Platform::Skylake, 256);
    g.arena.fail_after(0);
    CHECK(g.ggtt.initialize(basic(256)) == MemStatus::OutOfMemory);
    CHECK(!g.ggtt.ready());
    CHECK(g.arena.live_heap_allocations() == 0);
    g.arena.clear_failures();
    CHECK(g.ggtt.initialize(basic(256)) == MemStatus::Ok);
  }
  // Several threads allocating, binding and releasing at once never overlap.
  GgttRig g(Platform::Skylake, 8192);
  CHECK(g.ggtt.initialize(basic(8192)) == MemStatus::Ok);
  std::vector<std::thread> threads;
  std::vector<std::vector<uint64_t>> kept(4);
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 200; ++i) {
        uint64_t a = 0;
        if (g.ggtt.allocate(2 * 4096, {}, &a) != MemStatus::Ok) continue;
        const uint64_t pages[] = {0x100000ull * (t + 1) + 0x1000 * i, 0x100000ull * (t + 1) + 0x1000 * i};
        CHECK(g.ggtt.bind(a, ArrayView<const uint64_t>(pages, 2), CacheLevel::Cached) == MemStatus::Ok);
        if (i % 3 == 0) CHECK(g.ggtt.release(a) == MemStatus::Ok);
        else kept[t].push_back(a);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  std::set<uint64_t> starts;
  for (const auto& v : kept)
    for (uint64_t a : v) {
      CHECK(starts.insert(a).second);
      CHECK(starts.insert(a + 4096).second);
    }
  CHECK(g.window.violations().empty());
}

void test_chipset_flush_and_ggtt_tlb() {
  // Gen 2: clean, set I830_HIC bit 31, wait for it to clear.
  {
    IntelMemRig rig(Platform::I830);
    rig.gt.regs.define(0x70).self_clearing(1u << 31, 3);
    IntelMemChipsetFlush flush(rig.uncore, rig.time);
    CHECK(flush.needed());
    uint8_t data[64] = {};
    CHECK(flush.flush(ConstByteView(data, sizeof(data))) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0x70) == std::vector<uint64_t>{0x80000000u});
    // It never clears: 1 s.
    IntelMemRig stuck(Platform::I830);
    IntelMemChipsetFlush f2(stuck.uncore, stuck.time);
    CHECK(f2.flush() == MemStatus::Timeout);
    CHECK(stuck.time.total_delay_us() >= 1'000'000);
    IntelMemTlb tlb(rig.uncore);
    CHECK(tlb.invalidate_ggtt(false, false) == MemStatus::Ok);
  }
  // 945: IFPADDR at 0x60 (32 bits) disabled: the given page is written with bit 0; the flush writes the page.
  {
    IntelMemRig rig(Platform::I945G);
    RegisterModel bridge("bridge", 256), page("flushpage", 4096);
    IntelMemChipsetFlush flush(rig.uncore, rig.time);
    uint64_t at = 0;
    CHECK(flush.setup(bridge, 0, &at) == MemStatus::BadArgument);
    CHECK(flush.setup(bridge, 0x1234, &at) == MemStatus::BadArgument);
    CHECK(flush.setup(bridge, 0xfedf0000, &at) == MemStatus::Ok && at == 0xfedf0000);
    CHECK(bridge.writes_to(0x60) == std::vector<uint64_t>{0xfedf0001});
    CHECK(flush.flush() == MemStatus::NotReady);
    flush.attach(page);
    IntelMemTlb tlb(rig.uncore, nullptr, &flush);
    CHECK(tlb.invalidate_ggtt(false, false) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0x2170) == std::vector<uint64_t>{0});
    CHECK(page.writes_to(0) == std::vector<uint64_t>{1});
    IntelMemTlb no_flush(rig.uncore);
    CHECK(no_flush.invalidate_ggtt(false, false) == MemStatus::NotReady);
  }
  // G33 and later gen 4/5: 64 bits at 0x70; an enabled page is kept.
  {
    IntelMemRig rig(Platform::G4x);
    RegisterModel bridge("bridge", 256);
    bridge.define(0x70).reset_value(0xfed00001);
    bridge.define(0x74).reset_value(0x0);
    IntelMemChipsetFlush flush(rig.uncore, rig.time);
    uint64_t at = 0;
    CHECK(flush.setup(bridge, 0, &at) == MemStatus::Ok && at == 0xfed00000);
    CHECK(bridge.write_count() == 0);
    RegisterModel off("bridge", 256);
    CHECK(flush.setup(off, 0x9fff00000ull, &at) == MemStatus::Ok && at == 0x9fff00000ull);
    CHECK(off.wrote_exactly({{0x74, 0x9}, {0x70, 0xfff00001}}));
    RegisterModel dead("bridge", 256);
    dead.set_dead(true);
    CHECK(flush.setup(dead, 0x1000, &at) == MemStatus::Dead);
  }
  // Gen 6+: no chipset flush.
  {
    IntelMemRig rig(Platform::SandyBridge);
    IntelMemChipsetFlush flush(rig.uncore, rig.time);
    CHECK(!flush.needed() && flush.flush() == MemStatus::Ok);
    CHECK(rig.gt.regs.write_count() == 0);
    // Gen 12 with the GuC: GEN12_GUC_TLB_INV_CR.
    IntelMemRig tgl(Platform::TigerLake);
    IntelMemTlb tlb(tgl.uncore);
    CHECK(tlb.invalidate_ggtt(false, true) == MemStatus::Ok);
    CHECK(tgl.gt.regs.writes_to(0xcee8) == std::vector<uint64_t>{1});
    CHECK(tgl.gt.regs.writes_to(0x101008).empty());
  }
  // The gen 6/7 command-streamer TLB: masked INSTPM bits 9 and 5, wait for bit 5 to clear (2 ms).
  {
    IntelMemRig rig(Platform::IvyBridge);
    rig.gt.regs.define(0x220c0).self_clearing(1u << 5, 2);
    IntelMemTlb tlb(rig.uncore);
    CHECK(tlb.invalidate_engine_cs(0x22000) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0x220c0) == std::vector<uint64_t>{0x02200220});
    IntelMemRig stuck(Platform::SandyBridge);
    stuck.gt.regs.define(0x20c0).read_only(0).on_read([](uint64_t) -> uint64_t { return 1u << 5; });
    IntelMemTlb t2(stuck.uncore);
    CHECK(t2.invalidate_engine_cs(0x2000) == MemStatus::Timeout);
    IntelMemRig bdw(Platform::Broadwell);
    IntelMemTlb t3(bdw.uncore);
    CHECK(t3.invalidate_engine_cs(0x2000) == MemStatus::Unsupported);
  }
}

}  // namespace

int main() {
  test_entry_formats();
  test_legacy_enable();
  test_mi_update_gtt();
  test_manager_basics();
  test_manager_wc_guc_and_resume();
  test_sandy_bridge_and_vf();
  test_gmd_id_and_serialized();
  test_out_of_memory_and_threads();
  test_chipset_flush_and_ggtt_tlb();
  if (g_failed) {
    printf("IntelMemGgttTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemGgttTest: all passed\n");
  return 0;
}
