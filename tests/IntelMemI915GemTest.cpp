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

// The i915 GEM object ioctls (IoctlSemantics 1.3 to 1.11, main document 17.1): every argument rule and error in the reference's order,
// handles, the mmap offset space and its per-file allowance, the domain state machine and the cache flushes it implies, tiling with the
// stride rules and swizzle reporting, cache levels, madvise and purging, userptr, GEM_BUSY's encoding, GEM_WAIT's timeout arithmetic,
// the aperture, faults in user memory, bit flips of the create extensions, the kernel fence waiter, and several threads on one device.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <random>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelMemGem.hpp"
#include "FakeIntelMemUser.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Gem.hpp"

using namespace hardware::intel_mem;
namespace u = hardware::intel_mem::uapi_i915;
using drivertest::DmaArena;
using drivertest::FakeIntelMemGemBackend;
using drivertest::FakeIntelMemUser;
using drivertest::FakeIntelMemWaiter;
using hardware::driver::FenceTimeline;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kExt = 0x20000;
constexpr uint64_t kData = 0x100000;

I915DeviceFacts facts_for(Platform p) {
  I915DeviceFacts f = make_i915_facts(make_device(p), 0x1234);
  return f;
}

// DG2: system memory and one local region with 64 KiB pages; a kernel-private stolen region.
I915DeviceFacts dg2() {
  I915DeviceFacts f = facts_for(Platform::Dg2);
  I915RegionFacts sys{};
  sys.memory_class = 0;
  sys.probed_size = 16ull << 30;
  CHECK(f.add_region(sys));
  I915RegionFacts lmem{};
  lmem.memory_class = 1;
  lmem.probed_size = 8ull << 30;
  CHECK(f.add_region(lmem));
  I915RegionFacts stolen{};
  stolen.memory_class = 1;
  stolen.memory_instance = 1;
  stolen.kernel_private = true;
  CHECK(f.add_region(stolen));
  return f;
}

I915GemConfig dg2_config() {
  I915GemConfig c;
  c.cpu_pat = true;
  c.lmem_min_page = 65536;
  return c;
}

struct Rig {
  explicit Rig(const I915DeviceFacts& f, I915GemConfig c = default_config())
      : facts(f), config(c), gem(facts, config, backend, waiter, arena), file(gem, arena), other(gem, arena) {
    user.map(kExt, 0x2000);
    user.map(kData, 0x10000);
  }
  static I915GemConfig default_config() {
    I915GemConfig c;
    c.has_aperture = true;
    c.cpu_pat = true;
    return c;
  }
  I915DeviceFacts facts;
  I915GemConfig config;
  FakeIntelMemGemBackend backend;
  FakeIntelMemWaiter waiter;
  DmaArena arena;
  FakeIntelMemUser user;
  IntelMemI915Gem gem;
  IntelMemI915GemFile file;
  IntelMemI915GemFile other;

  uint32_t create(uint64_t size, int32_t* result = nullptr) {
    u::I915GemCreate a{};
    a.size = size;
    const int32_t r = file.create(&a);
    if (result) *result = r;
    return a.handle;
  }
  SharedPointer<IntelMemI915Object> obj(uint32_t handle) {
    SharedPointer<IntelMemI915Object> o;
    CHECK(file.lookup(handle, &o) == 0);
    return o;
  }
  // A request on `timeline` that touches the object.
  SharedPointer<IntelMemDmaFence> touch(uint32_t handle, FenceTimeline& timeline, uint16_t engine_class, bool write) {
    SharedPointer<IntelMemDmaFence> f = SharedPointer<IntelMemDmaFence>::make(arena, arena, timeline, timeline.create(), engine_class);
    CHECK(gem.add_fence(*obj(handle), f, write));
    return f;
  }
};

// ---------------------------------------------------------------- create

void test_create() {
  Rig r(facts_for(Platform::Skylake));
  int32_t res = 0;
  u::I915GemCreate a{};
  a.size = 1;
  CHECK(r.file.create(&a) == 0);
  CHECK(a.handle == 1 && a.size == 4096);
  CHECK(r.create(8192) == 2);
  a = {};
  CHECK(r.file.create(&a) == -err::kInval);   // size 0
  a.size = ~uint64_t{0};
  CHECK(r.file.create(&a) == -err::kInval);   // rounds to 0
  a.size = 1ull << 63;
  CHECK(r.file.create(&a) == -err::kTooBig);  // beyond a shmem file
  r.backend.init_error = -err::kNoMem;
  a.size = 4096;
  CHECK(r.file.create(&a) == -err::kNoMem);
  r.backend.init_error = 0;
  CHECK(r.backend.live == 2 && r.gem.object_count() == 2);
  // The lowest free handle is reused.
  CHECK(r.file.close(1) == 0);
  CHECK(r.file.close(1) == -err::kNoEnt);
  CHECK(r.create(4096, &res) == 1 && res == 0);
  CHECK(r.create(4096) == 3);
  CHECK(r.file.handle_count() == 3);
  // Defaults: CPU domain, LLC on an LLC part.
  SharedPointer<IntelMemI915Object> o = r.obj(3);
  CHECK(o->read_domains == u::kI915GemDomainCpu && o->write_domain == u::kI915GemDomainCpu);
  CHECK(o->cache_level == I915CacheLevel::Llc && o->cache_coherent == (kI915CoherentForRead | kI915CoherentForWrite) && !o->cache_dirty);
  // A second file shares the object through a handle of its own (flink open / PRIME).
  uint32_t h = 0;
  CHECK(r.other.add_handle(o, &h) == 0 && h == 1);
  o.reset();
  CHECK(r.file.close(3) == 0);
  CHECK(r.backend.live == 3);   // still held by the other file
  CHECK(r.other.close(1) == 0);
  CHECK(r.backend.live == 2);
  // Without LLC the object starts uncached and dirty (CPU lines to flush before the GPU reads).
  Rig v(facts_for(Platform::Valleyview));
  SharedPointer<IntelMemI915Object> vo = v.obj(v.create(4096));
  CHECK(vo->cache_level == I915CacheLevel::None && vo->cache_coherent == 0 && vo->cache_dirty);
}

void put_regions(Rig& r, uint64_t at, std::initializer_list<std::pair<uint16_t, uint16_t>> regions, uint32_t pad = 0, uint64_t next = 0) {
  u::I915GemCreateExtMemoryRegions ext{};
  ext.base.name = u::kI915GemCreateExtMemoryRegions;
  ext.base.next_extension = next;
  ext.pad = pad;
  ext.num_regions = static_cast<uint32_t>(regions.size());
  ext.regions = at + 0x100;
  CHECK(r.user.put(at, ext));
  uint64_t p = at + 0x100;
  for (auto [c, i] : regions) {
    u::I915GemMemoryClassInstance ci{c, i};
    CHECK(r.user.put(p, ci));
    p += sizeof(ci);
  }
}

int32_t create_ext(Rig& r, uint64_t size, uint32_t flags, uint64_t ext, uint32_t* handle = nullptr, uint64_t* size_out = nullptr) {
  u::I915GemCreateExt a{};
  a.size = size;
  a.flags = flags;
  a.extensions = ext;
  const int32_t res = r.file.create_ext(&a, r.user);
  if (handle) *handle = a.handle;
  if (size_out) *size_out = a.size;
  return res;
}

void test_create_ext() {
  Rig r(dg2(), dg2_config());
  uint32_t h = 0;
  uint64_t size = 0;
  CHECK(create_ext(r, 4096, 2, 0) == -err::kInval);   // unknown flag
  CHECK(create_ext(r, 4096, 0, 0, &h, &size) == 0 && size == 4096);   // system memory by default
  CHECK(r.obj(h)->kind == I915ObjectKind::Ttm && !r.obj(h)->gpu_only);
  // Local memory: 64 KiB pages, GPU-only without NEEDS_CPU_ACCESS.
  put_regions(r, kExt, {{1, 0}});
  CHECK(create_ext(r, 4096, 0, kExt, &h, &size) == 0 && size == 65536);
  CHECK(r.obj(h)->gpu_only && r.obj(h)->placement_count == 1 && r.obj(h)->placements[0] == 1);
  put_regions(r, kExt, {{1, 0}, {0, 0}});
  CHECK(create_ext(r, 70000, u::kI915GemCreateExtFlagNeedsCpuAccess, kExt, &h, &size) == 0 && size == 131072);
  CHECK(!r.obj(h)->gpu_only && r.obj(h)->placement_count == 2);
  put_regions(r, kExt, {{1, 0}});
  CHECK(create_ext(r, 4096, u::kI915GemCreateExtFlagNeedsCpuAccess, kExt) == -err::kInval);   // a single placement
  put_regions(r, kExt, {{0, 0}, {1, 0}});
  CHECK(create_ext(r, 4096, 0, kExt, &h) == 0 && r.obj(h)->gpu_only);   // several placements
  // Region rules.
  put_regions(r, kExt, {{1, 0}}, 1);
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kInval);   // pad
  put_regions(r, kExt, {});
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kInval);   // no regions
  put_regions(r, kExt, {{0, 0}, {1, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}});
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kInval);   // more than seven
  put_regions(r, kExt, {{1, 5}});
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kInval);   // unknown
  put_regions(r, kExt, {{1, 1}});
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kInval);   // kernel-private
  put_regions(r, kExt, {{1, 0}, {1, 0}});
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kInval);   // twice
  put_regions(r, kExt + 0x800, {{0, 0}});
  put_regions(r, kExt, {{1, 0}}, 0, kExt + 0x800);
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kInval);   // the extension given twice
  // Faults: the header, the extension, every region.
  put_regions(r, kExt, {{0, 0}, {1, 0}});
  for (int64_t n = 0; n < 4; ++n) {
    r.user.fail_after(n);
    CHECK(create_ext(r, 4096, 0, kExt) == -err::kFault);
  }
  r.user.fail_after(-1);
  CHECK(create_ext(r, 4096, 0, 0x7fff0000) == -err::kFault);   // unmapped chain
  // Protected content.
  u::I915GemCreateExtProtectedContent pc{};
  pc.base.name = u::kI915GemCreateExtProtectedContent;
  pc.flags = 1;
  CHECK(r.user.put(kExt, pc));
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kInval);
  pc.flags = 0;
  CHECK(r.user.put(kExt, pc));
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kNoDev);   // no PXP
  // Set PAT: 12.70 and later only.
  u::I915GemCreateExtSetPat pat{};
  pat.base.name = u::kI915GemCreateExtSetPat;
  pat.pat_index = 1;
  CHECK(r.user.put(kExt, pat));
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kNoDev);
  // Unknown name; non-zero extension flags (the walker).
  u::I915UserExtension bad{};
  bad.name = 9;
  CHECK(r.user.put(kExt, bad));
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kInval);
  bad.name = 0;
  bad.flags = 1;
  CHECK(r.user.put(kExt, bad));
  CHECK(create_ext(r, 4096, 0, kExt) == -err::kInval);

  I915GemConfig c = Rig::default_config();
  c.pxp_available = true;
  Rig m(facts_for(Platform::MeteorLake), c);
  CHECK(m.user.put(kExt, pat));
  CHECK(create_ext(m, 4096, 0, kExt, &h) == 0 && m.obj(h)->pat_set_by_user && m.obj(h)->pat_index == 1);
  pat.pat_index = 5;
  CHECK(m.user.put(kExt, pat));
  CHECK(create_ext(m, 4096, 0, kExt) == -err::kInval);   // above Meteor Lake's 4
  CHECK(m.user.put(kExt, pc));
  CHECK(create_ext(m, 4096, 0, kExt, &h) == 0 && m.obj(h)->protected_content);
  u::I915GemCaching cg{};
  pat.pat_index = 4;
  CHECK(m.user.put(kExt, pat));
  CHECK(create_ext(m, 4096, 0, kExt, &cg.handle) == 0);
  CHECK(m.file.get_caching(&cg) == -err::kOpNotSupp);   // PAT set by user space
  // A part whose facts list no regions accepts system memory (0, 0) as the implicit region.
  Rig s(facts_for(Platform::Skylake));
  put_regions(s, kExt, {{0, 0}});
  CHECK(create_ext(s, 4096, 0, kExt, &h) == 0 && s.obj(h)->placements[0] == kI915ImplicitSystem && !s.obj(h)->gpu_only);
  put_regions(s, kExt, {{1, 0}});
  CHECK(create_ext(s, 4096, 0, kExt) == -err::kInval);
}

// Random bit flips in a regions extension and its array: never a crash or a leak, always 0 or one of the documented errors.
void test_flips() {
  Rig r(dg2(), dg2_config());
  std::mt19937 rng(7);
  for (int i = 0; i < 2000; ++i) {
    put_regions(r, kExt, {{0, 0}, {1, 0}});
    uint8_t bytes[0x110];
    CHECK(r.user.peek(kExt, bytes, sizeof(bytes)));
    const uint32_t bit = rng() % (sizeof(bytes) * 8);
    bytes[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(r.user.poke(kExt, bytes, sizeof(bytes)));
    uint32_t h = 0;
    const int32_t res = create_ext(r, 4096 + rng() % 100000, rng() & 1, kExt, &h);
    CHECK(res == 0 || res == -err::kInval || res == -err::kFault || res == -err::kTooBig || res == -err::kNoDev);
    if (res == 0) CHECK(r.file.close(h) == 0);
  }
  CHECK(r.backend.live == 0 && r.file.handle_count() == 0);
}

// ---------------------------------------------------------------- mapping

void test_mmap() {
  Rig r(facts_for(Platform::Skylake));
  const uint32_t h = r.create(8192);
  u::I915GemMmap m{};
  m.handle = h;
  m.size = 8192;
  CHECK(r.file.mmap(&m) == 0 && m.addr_ptr == 0x7f0000000000ull);
  m.flags = u::kI915MmapWc;
  m.offset = 4096;
  m.size = 4096;
  CHECK(r.file.mmap(&m) == 0);
  CHECK(r.backend.log().back() == "map 4096 4096 wc");
  m.flags = 2;
  CHECK(r.file.mmap(&m) == -err::kInval);
  m.flags = 0;
  m.size = 8192;
  CHECK(r.file.mmap(&m) == -err::kInval);   // past the end
  m.offset = ~uint64_t{0} - 10;
  CHECK(r.file.mmap(&m) == -err::kInval);   // overflow
  m.offset = 0;
  m.handle = 99;
  CHECK(r.file.mmap(&m) == -err::kNoEnt);
  r.backend.map_error = -err::kNoMem;
  m.handle = h;
  CHECK(r.file.mmap(&m) == -err::kNoMem);
  I915GemConfig nopat = Rig::default_config();
  nopat.cpu_pat = false;
  Rig n(facts_for(Platform::Skylake), nopat);
  m.handle = n.create(4096);
  m.size = 4096;
  m.flags = u::kI915MmapWc;
  CHECK(n.file.mmap(&m) == -err::kNoDev);
  Rig d(dg2(), dg2_config());
  CHECK(d.file.mmap(&m) == -err::kOpNotSupp);
  Rig a(facts_for(Platform::Dg1));
  CHECK(a.file.mmap(&m) == -err::kOpNotSupp);
}

void test_mmap_offset() {
  Rig r(facts_for(Platform::Skylake));
  const uint32_t h = r.create(3 * 4096);
  u::I915GemMmapOffset mo{};
  mo.handle = h;
  mo.flags = u::kI915MmapOffsetWb;
  mo.offset = 12345;   // ignored
  mo.pad = 7;          // ignored
  CHECK(r.file.mmap_offset(&mo, r.user) == 0);
  const uint64_t wb = mo.offset;
  CHECK(wb == kI915MmapOffsetStartPage * 4096);
  CHECK(r.file.mmap_offset(&mo, r.user) == 0 && mo.offset == wb);   // the same node again
  mo.flags = u::kI915MmapOffsetWc;
  CHECK(r.file.mmap_offset(&mo, r.user) == 0 && mo.offset == wb + 3 * 4096);
  mo.flags = u::kI915MmapOffsetUc;
  CHECK(r.file.mmap_offset(&mo, r.user) == 0);
  u::I915GemMmapGtt gtt{};
  gtt.handle = h;
  CHECK(r.file.mmap_gtt(&gtt) == 0);
  mo.flags = u::kI915MmapOffsetFixed;
  CHECK(r.file.mmap_offset(&mo, r.user) == -err::kNoDev);   // not on an integrated part
  mo.flags = 5;
  CHECK(r.file.mmap_offset(&mo, r.user) == -err::kInval);
  mo.flags = u::kI915MmapOffsetWb;
  mo.handle = 77;
  CHECK(r.file.mmap_offset(&mo, r.user) == -err::kNoEnt);
  mo.handle = h;
  u::I915UserExtension e{};
  CHECK(r.user.put(kExt, e));
  mo.extensions = kExt;
  CHECK(r.file.mmap_offset(&mo, r.user) == -err::kInval);   // no extension is defined
  mo.extensions = 0;

  // The file's mmap(): the node, its allowance, the offset into the object.
  SharedPointer<IntelMemI915Object> o;
  I915MmapType type{};
  uint64_t into = 0;
  CHECK(r.file.mmap_lookup(wb + 4096, 8192, true, &o, &type, &into) == 0 && o.get() == r.obj(h).get() && type == I915MmapType::Wb &&
        into == 4096);
  CHECK(r.file.mmap_lookup(wb + 4096, 3 * 4096, true, &o, &type, &into) == -err::kInval);   // past the node
  CHECK(r.file.mmap_lookup(wb + 1, 4096, true, &o, &type, &into) == -err::kInval);
  CHECK(r.file.mmap_lookup(0x1000, 4096, true, &o, &type, &into) == -err::kInval);
  CHECK(r.other.mmap_lookup(wb, 4096, false, &o, &type, &into) == -err::kAccess);   // never given the offset
  uint32_t oh = 0;
  CHECK(r.other.add_handle(r.obj(h), &oh) == 0);
  CHECK(r.other.mmap_lookup(wb, 4096, false, &o, &type, &into) == -err::kAccess);   // a handle is not enough
  mo.handle = oh;
  CHECK(r.other.mmap_offset(&mo, r.user) == 0 && mo.offset == wb);
  CHECK(r.other.mmap_lookup(wb, 4096, false, &o, &type, &into) == 0);
  // Closing any handle revokes this file's offsets; the object keeps the node for the others.
  const uint32_t h2 = r.create(4096);
  CHECK(r.file.close(h) == 0);
  CHECK(r.file.mmap_lookup(wb, 4096, false, &o, &type, &into) == -err::kAccess);
  CHECK(r.other.mmap_lookup(wb, 4096, false, &o, &type, &into) == 0);
  o.reset();
  // A freed object's nodes go, and the space is reused first-fit.
  CHECK(r.other.close(oh) == 0);
  mo.handle = h2;
  mo.flags = u::kI915MmapOffsetWb;
  CHECK(r.file.mmap_offset(&mo, r.user) == 0 && mo.offset == wb);

  // Two handles of one file: closing one revokes, the other still maps after asking again.
  uint32_t dup = 0;
  CHECK(r.file.add_handle(r.obj(h2), &dup) == 0);
  CHECK(r.file.close(h2) == 0);
  CHECK(r.file.mmap_lookup(wb, 4096, false, &o, &type, &into) == -err::kAccess);
  mo.handle = dup;
  CHECK(r.file.mmap_offset(&mo, r.user) == 0 && mo.offset == wb);
  CHECK(r.file.mmap_lookup(wb, 4096, false, &o, &type, &into) == 0 && o.get() == r.obj(dup).get());
  // The reference `out` held before is dropped after the locks: here it is the object's last one.
  const uint32_t h3 = r.create(4096);
  mo.handle = h3;
  CHECK(r.file.mmap_offset(&mo, r.user) == 0);
  const uint64_t h3_offset = mo.offset;
  CHECK(r.file.close(dup) == 0);
  const int64_t live = r.backend.live;
  CHECK(r.file.mmap_lookup(h3_offset, 4096, false, &o, &type, &into) == 0 && r.backend.live == live - 1);
  o.reset();

  // No aperture: no GTT maps; no CPU PAT: no WC or UC.
  I915GemConfig c = Rig::default_config();
  c.has_aperture = false;
  c.cpu_pat = false;
  Rig n(facts_for(Platform::Skylake), c);
  mo = {};
  mo.handle = n.create(4096);
  mo.flags = u::kI915MmapOffsetGtt;
  CHECK(n.file.mmap_offset(&mo, n.user) == -err::kNoDev);
  gtt.handle = mo.handle;
  CHECK(n.file.mmap_gtt(&gtt) == -err::kNoDev);
  mo.flags = u::kI915MmapOffsetWc;
  CHECK(n.file.mmap_offset(&mo, n.user) == -err::kNoDev);
  mo.flags = u::kI915MmapOffsetUc;
  CHECK(n.file.mmap_offset(&mo, n.user) == -err::kNoDev);

  // Discrete: only FIXED, and any file holding a handle may map it.
  Rig d(dg2(), dg2_config());
  uint32_t dh = 0;
  CHECK(create_ext(d, 4096, 0, 0, &dh) == 0);
  mo = {};
  mo.handle = dh;
  mo.flags = u::kI915MmapOffsetWb;
  CHECK(d.file.mmap_offset(&mo, d.user) == -err::kNoDev);
  mo.flags = u::kI915MmapOffsetFixed;
  CHECK(d.file.mmap_offset(&mo, d.user) == 0);
  CHECK(d.other.mmap_lookup(mo.offset, 4096, true, &o, &type, &into) == -err::kAccess);
  uint32_t odh = 0;
  CHECK(d.other.add_handle(d.obj(dh), &odh) == 0);
  CHECK(d.other.mmap_lookup(mo.offset, 4096, true, &o, &type, &into) == 0 && type == I915MmapType::Fixed);
  o.reset();

  // Userptr objects are never mapped; imported ones only through the GTT.
  Rig s(facts_for(Platform::Skylake));
  u::I915GemUserptr up{};
  up.user_ptr = 0x400000;
  up.user_size = 8192;
  CHECK(s.file.userptr(&up) == 0);
  mo = {};
  mo.handle = up.handle;
  mo.flags = u::kI915MmapOffsetWb;
  CHECK(s.file.mmap_offset(&mo, s.user) == -err::kNoDev);
  SharedPointer<IntelMemI915Object> imported;
  CHECK(s.gem.make_imported(8192, 42, &imported) == 0);
  CHECK(s.file.add_handle(imported, &mo.handle) == 0);
  CHECK(s.file.mmap_offset(&mo, s.user) == -err::kNoDev);
  mo.flags = u::kI915MmapOffsetGtt;
  CHECK(s.file.mmap_offset(&mo, s.user) == 0);
}

// ---------------------------------------------------------------- PREAD / PWRITE

void test_pread_pwrite() {
  Rig r(facts_for(Platform::TigerLake));
  const uint32_t h = r.create(3 * 4096);
  std::vector<uint8_t> pattern(10000);
  for (size_t i = 0; i < pattern.size(); ++i) pattern[i] = static_cast<uint8_t>(i * 7 + 3);
  CHECK(r.user.poke(kData, pattern.data(), pattern.size()));
  u::I915GemPwrite w{};
  w.handle = h;
  w.offset = 100;
  w.size = pattern.size();
  w.data_ptr = kData;
  CHECK(r.file.pwrite(w, r.user) == 0);
  u::I915GemPread rd{};
  rd.handle = h;
  rd.offset = 100;
  rd.size = pattern.size();
  rd.data_ptr = kData + 0x8000;
  CHECK(r.file.pread(rd, r.user) == 0);
  std::vector<uint8_t> back(pattern.size());
  CHECK(r.user.peek(kData + 0x8000, back.data(), back.size()));
  CHECK(back == pattern);
  CHECK(r.obj(h)->pages_pins == 0 && r.obj(h)->pages_dirty);
  // Rules in order.
  rd.size = 0;
  rd.handle = 99;
  CHECK(r.file.pread(rd, r.user) == 0);   // size 0 first
  rd.size = 16;
  rd.data_ptr = (1ull << 47) - 8;
  CHECK(r.file.pread(rd, r.user) == -err::kFault);   // not a user range, before the handle
  rd.data_ptr = kData;
  CHECK(r.file.pread(rd, r.user) == -err::kNoEnt);
  rd.handle = h;
  rd.offset = 3 * 4096 - 8;
  CHECK(r.file.pread(rd, r.user) == -err::kInval);
  rd.offset = ~uint64_t{0} - 4;
  CHECK(r.file.pread(rd, r.user) == -err::kInval);
  rd.offset = 0;
  r.user.fail_after(0);
  CHECK(r.file.pread(rd, r.user) == -err::kFault);   // user memory faults during the copy
  r.user.fail_after(0);
  w.size = 16;
  CHECK(r.file.pwrite(w, r.user) == -err::kFault);
  r.user.fail_after(-1);
  // Waits: pread waits for writers only, pwrite for every user.
  FenceTimeline engine;
  SharedPointer<IntelMemDmaFence> reader = r.touch(h, engine, 0, false);
  const uint64_t waits = r.waiter.waits;
  CHECK(r.file.pread(rd, r.user) == 0 && r.waiter.waits == waits);
  r.waiter.signal_after(*reader, 1000, [&] { engine.signal(reader->seqno()); });
  CHECK(r.file.pwrite(w, r.user) == 0 && r.waiter.waits == waits + 1);
  SharedPointer<IntelMemDmaFence> writer = r.touch(h, engine, 0, true);
  r.waiter.interrupt_next = true;
  CHECK(r.file.pread(rd, r.user) == -err::kRestartSys);
  engine.signal(writer->seqno());
  // Gen 12 and later other than Tiger Lake have neither.
  Rig a(facts_for(Platform::AlderLake));
  rd.handle = w.handle = a.create(4096);
  CHECK(a.file.pread(rd, a.user) == -err::kOpNotSupp);
  CHECK(a.file.pwrite(w, a.user) == -err::kOpNotSupp);
  // A read-only userptr cannot be written.
  Rig s(facts_for(Platform::Skylake));
  u::I915GemUserptr up{};
  up.user_ptr = 0x400000;
  up.user_size = 4096;
  up.flags = u::kI915UserptrReadOnly;
  CHECK(s.file.userptr(&up) == 0);
  w.handle = up.handle;
  w.offset = 0;
  CHECK(s.file.pwrite(w, s.user) == -err::kInval);
  // Without LLC: stale lines are invalidated before reading and flushed after writing.
  Rig v(facts_for(Platform::Valleyview));
  rd.handle = w.handle = v.create(4096);
  rd.offset = w.offset = 0;
  v.backend.clear_log();
  CHECK(v.file.pwrite(w, v.user) == 0);
  CHECK(v.backend.count("clflush") >= 1);
  v.backend.clear_log();
  CHECK(v.file.pread(rd, v.user) == 0);   // still in the CPU read domain: no invalidation
  CHECK(v.backend.count("clflush") == 0);
  u::I915GemSetDomain sd{};
  sd.handle = rd.handle;
  sd.read_domains = sd.write_domain = u::kI915GemDomainGtt;
  CHECK(v.file.set_domain(sd) == 0);
  v.backend.clear_log();
  CHECK(v.file.pread(rd, v.user) == 0);
  const std::vector<std::string> log = v.backend.log();
  CHECK(log.size() == 2 && log[0] == "ggtt flush" && log[1] == "clflush");
  // A purged object cannot be read.
  u::I915GemMadvise mv{};
  mv.handle = v.create(4096);
  mv.madv = u::kI915MadvDontneed;
  CHECK(v.file.madvise(&mv) == 0 && mv.retained == 0);
  rd.handle = mv.handle;
  CHECK(v.file.pread(rd, v.user) == -err::kFault);
  // The backend's page error passes through.
  v.backend.get_pages_error = -err::kNoMem;
  rd.handle = v.create(4096);
  CHECK(v.file.pread(rd, v.user) == -err::kNoMem);
}

// ---------------------------------------------------------------- domains

void test_set_domain() {
  Rig r(facts_for(Platform::Valleyview));
  const uint32_t h = r.create(4096);
  SharedPointer<IntelMemI915Object> o = r.obj(h);
  u::I915GemSetDomain sd{};
  sd.handle = 99;
  CHECK(r.file.set_domain(sd) == 0);   // no read domains: nothing, not even the lookup
  sd.read_domains = u::kI915GemDomainRender;
  CHECK(r.file.set_domain(sd) == -err::kInval);
  sd.read_domains = u::kI915GemDomainCpu;
  sd.write_domain = u::kI915GemDomainSampler;
  CHECK(r.file.set_domain(sd) == -err::kInval);
  sd.write_domain = u::kI915GemDomainGtt;
  CHECK(r.file.set_domain(sd) == -err::kInval);   // write differs from read
  sd.write_domain = 0;
  CHECK(r.file.set_domain(sd) == -err::kNoEnt);
  sd.handle = h;
  // CPU write -> GTT write: the CPU write domain is flushed (uncached object: clflush).
  r.backend.clear_log();
  sd.read_domains = sd.write_domain = u::kI915GemDomainGtt;
  CHECK(r.file.set_domain(sd) == 0);
  CHECK(r.backend.count("clflush") == 1);
  CHECK(o->read_domains == u::kI915GemDomainGtt && o->write_domain == u::kI915GemDomainGtt && o->has_pages && o->pages_pins == 0);
  // Asking again: already there.
  r.backend.clear_log();
  CHECK(r.file.set_domain(sd) == 0 && r.backend.log().empty());
  // GTT write -> CPU read: GGTT writes flushed, CPU caches invalidated, the GTT read domain kept.
  sd.read_domains = u::kI915GemDomainCpu;
  sd.write_domain = 0;
  CHECK(r.file.set_domain(sd) == 0);
  CHECK(r.backend.log().size() == 2 && r.backend.log()[0] == "ggtt flush" && r.backend.log()[1] == "clflush");
  CHECK(o->read_domains == (u::kI915GemDomainCpu | u::kI915GemDomainGtt) && o->write_domain == 0);
  // WC write; then CPU write (cache made dirty for the GPU's next use: the level is not write-coherent).
  sd.read_domains = sd.write_domain = u::kI915GemDomainWc;
  CHECK(r.file.set_domain(sd) == 0 && o->read_domains == u::kI915GemDomainWc && o->write_domain == u::kI915GemDomainWc);
  o->cache_dirty = false;
  sd.read_domains = sd.write_domain = u::kI915GemDomainCpu;
  CHECK(r.file.set_domain(sd) == 0 && o->write_domain == u::kI915GemDomainCpu && o->cache_dirty);
  // Waits: all users for a write domain, writers only for reads.
  FenceTimeline engine;
  SharedPointer<IntelMemDmaFence> reader = r.touch(h, engine, 0, false);
  sd.read_domains = u::kI915GemDomainGtt;
  sd.write_domain = 0;
  const uint64_t waits = r.waiter.waits;
  CHECK(r.file.set_domain(sd) == 0 && r.waiter.waits == waits);
  r.waiter.signal_after(*reader, 500, [&] { engine.signal(reader->seqno()); });
  sd.write_domain = u::kI915GemDomainGtt;
  CHECK(r.file.set_domain(sd) == 0 && r.waiter.waits == waits + 1);
  SharedPointer<IntelMemDmaFence> writer = r.touch(h, engine, 0, true);
  r.waiter.interrupt_next = true;
  CHECK(r.file.set_domain(sd) == -err::kRestartSys);
  engine.signal(writer->seqno());
  // The page error passes through.
  const uint32_t h2 = r.create(4096);
  r.backend.get_pages_error = -err::kNoMem;
  sd.handle = h2;
  CHECK(r.file.set_domain(sd) == -err::kNoMem);
  r.backend.get_pages_error = 0;
  // Userptr: the pages are taken (validated), no domain changes; errors pass.
  u::I915GemUserptr up{};
  up.user_ptr = 0x400000;
  up.user_size = 4096;
  I915GemConfig snoop = Rig::default_config();
  snoop.has_snoop = true;
  Rig s(facts_for(Platform::Valleyview), snoop);
  CHECK(s.file.userptr(&up) == 0);
  sd.handle = up.handle;
  sd.read_domains = sd.write_domain = u::kI915GemDomainGtt;
  CHECK(s.file.set_domain(sd) == 0 && s.backend.get_pages_calls == 1);
  CHECK(s.obj(up.handle)->read_domains == u::kI915GemDomainCpu);
  CHECK(s.gem.invalidate_userptr(*s.obj(up.handle)) == 0 && !s.obj(up.handle)->has_pages);
  s.backend.get_pages_error = -err::kFault;
  CHECK(s.file.set_domain(sd) == -err::kFault);
  // Imported: outside every domain.
  SharedPointer<IntelMemI915Object> imported;
  CHECK(s.gem.make_imported(4096, 5, &imported) == 0);
  CHECK(s.file.add_handle(imported, &sd.handle) == 0);
  CHECK(s.file.set_domain(sd) == -err::kNxio);
  // Discrete: none of it.
  Rig d(dg2(), dg2_config());
  CHECK(d.file.set_domain(sd) == -err::kNoDev);
}

// ---------------------------------------------------------------- tiling

int32_t set_tiling(Rig& r, uint32_t handle, uint32_t mode, uint32_t stride, u::I915GemSetTiling* out = nullptr) {
  u::I915GemSetTiling t{};
  t.handle = handle;
  t.tiling_mode = mode;
  t.stride = stride;
  const int32_t res = r.file.set_tiling(&t);
  if (out) *out = t;
  return res;
}

void test_tiling() {
  // Gen 3 (945G): power-of-two strides up to 8192; X 512, Y 128 bytes wide.
  Rig g3(facts_for(Platform::I945G));
  uint32_t h = g3.create(1 << 20);
  CHECK(set_tiling(g3, 99, 1, 512) == -err::kNoEnt);
  CHECK(set_tiling(g3, h, 1, 512) == 0);
  CHECK(set_tiling(g3, h, 1, 768) == -err::kInval);
  CHECK(set_tiling(g3, h, 1, 16384) == -err::kInval);
  CHECK(set_tiling(g3, h, 1, 256) == -err::kInval);   // below the X tile width
  CHECK(set_tiling(g3, h, 2, 128) == 0);
  CHECK(set_tiling(g3, h, 1, 0) == -err::kInval);
  CHECK(set_tiling(g3, h, 3, 512) == -err::kInval);   // beyond Y
  u::I915GemSetTiling t{};
  CHECK(set_tiling(g3, h, 0, 12345, &t) == 0 && t.stride == 0 && t.tiling_mode == 0 && t.swizzle_mode == 0);   // linear: any stride
  // Gen 2: X tiles are 128 bytes wide.
  Rig g2(facts_for(Platform::I830));
  h = g2.create(1 << 20);
  CHECK(set_tiling(g2, h, 1, 128) == 0);
  // Gen 4: stride / 128 up to 0x400; gen 7 up to 0x800.
  Rig g4(facts_for(Platform::I965G));
  h = g4.create(1 << 20);
  CHECK(set_tiling(g4, h, 1, 0x400 * 128) == 0);
  CHECK(set_tiling(g4, h, 1, 0x401 * 128) == -err::kInval);
  CHECK(set_tiling(g4, h, 1, 1536) == 0);   // any multiple of 512
  CHECK(set_tiling(g4, h, 2, 384) == 0);    // any multiple of 128
  CHECK(set_tiling(g4, h, 1, 640) == -err::kInval);
  I915GemConfig c = Rig::default_config();
  c.swizzle = SwizzleModes{Swizzle::Bit9_10, Swizzle::Bit9};
  Rig g7(facts_for(Platform::IvyBridge), c);
  h = g7.create(1 << 20);
  CHECK(set_tiling(g7, h, 1, 0x800 * 128) == 0);
  CHECK(set_tiling(g7, h, 1, 0x801 * 128, &t) == -err::kInval);
  CHECK(set_tiling(g7, h, 1, 4096, &t) == 0 && t.swizzle_mode == u::kI915Bit6Swizzle910 && t.tiling_mode == 1 && t.stride == 4096);
  CHECK(set_tiling(g7, h, 2, 4096, &t) == 0 && t.swizzle_mode == u::kI915Bit6Swizzle9);
  // The same tiling again does nothing; a framebuffer cannot change; the fence error passes and leaves the old tiling.
  g7.backend.clear_log();
  CHECK(set_tiling(g7, h, 2, 4096) == 0 && g7.backend.count("tiling") == 0);
  g7.gem.set_framebuffer(*g7.obj(h), true);
  CHECK(set_tiling(g7, h, 1, 4096, &t) == -err::kBusy && t.tiling_mode == 2);
  g7.gem.set_framebuffer(*g7.obj(h), false);
  g7.backend.tiling_error = -err::kIntr;
  CHECK(set_tiling(g7, h, 1, 8192, &t) == -err::kIntr && t.tiling_mode == 2 && t.stride == 4096);
  g7.backend.tiling_error = 0;
  u::I915GemGetTiling gt{};
  gt.handle = h;
  CHECK(g7.file.get_tiling(&gt) == 0 && gt.tiling_mode == 2 && gt.swizzle_mode == 1 && gt.phys_swizzle_mode == 1);
  gt.handle = 99;
  CHECK(g7.file.get_tiling(&gt) == -err::kNoEnt);
  // Bit-17 swizzling: reported without bit 17, the physical mode unknown, tiled pages pinned while WILLNEED.
  c.swizzle = SwizzleModes{Swizzle::Bit9_10_17, Swizzle::Bit9_17};
  Rig q(facts_for(Platform::I945GM), c);
  h = q.create(1 << 20);
  SharedPointer<IntelMemI915Object> o = q.obj(h);
  CHECK(q.gem.pin_pages(*o) == 0);
  q.gem.unpin_pages(*o);
  CHECK(set_tiling(q, h, 1, 2048, &t) == 0 && t.swizzle_mode == u::kI915Bit6Swizzle910);
  CHECK(o->quirk_pinned && o->pages_pins == 1);
  gt.handle = h;
  CHECK(q.file.get_tiling(&gt) == 0 && gt.swizzle_mode == u::kI915Bit6Swizzle910 && gt.phys_swizzle_mode == u::kI915Bit6SwizzleUnknown);
  u::I915GemMadvise mv{};
  mv.handle = h;
  mv.madv = u::kI915MadvDontneed;
  CHECK(q.file.madvise(&mv) == 0 && mv.retained == 1 && !o->quirk_pinned && o->pages_pins == 0);
  mv.madv = u::kI915MadvWillneed;
  CHECK(q.file.madvise(&mv) == 0 && o->quirk_pinned);
  CHECK(set_tiling(q, h, 0, 0) == 0 && !o->quirk_pinned && o->pages_pins == 0);
  // Unknown swizzle: the request becomes linear.
  c.swizzle = SwizzleModes{Swizzle::Unknown, Swizzle::Unknown};
  Rig unk(facts_for(Platform::I965GM), c);
  h = unk.create(1 << 20);
  CHECK(set_tiling(unk, h, 1, 4096, &t) == 0 && t.tiling_mode == 0 && t.stride == 0 && t.swizzle_mode == 0);
  // No fences (discrete): neither call exists. Proxies: SET only.
  Rig d(dg2(), dg2_config());
  CHECK(set_tiling(d, 1, 1, 512) == -err::kOpNotSupp);
  CHECK(d.file.get_tiling(&gt) == -err::kOpNotSupp);
  Rig s(facts_for(Platform::Skylake));
  u::I915GemUserptr up{};
  up.user_ptr = 0x400000;
  up.user_size = 4096;
  CHECK(s.file.userptr(&up) == 0);
  CHECK(set_tiling(s, up.handle, 1, 512) == -err::kNxio);
  gt.handle = up.handle;
  CHECK(s.file.get_tiling(&gt) == 0 && gt.tiling_mode == 0);
}

// ---------------------------------------------------------------- caching

void test_caching() {
  I915GemConfig c = Rig::default_config();
  Rig v(facts_for(Platform::Valleyview), c);   // no LLC, no snooping configured
  uint32_t h = v.create(4096);
  u::I915GemCaching cg{};
  cg.handle = h;
  cg.caching = u::kI915CachingCached;
  CHECK(v.file.set_caching(cg) == -err::kNoDev);
  cg.caching = 3;
  CHECK(v.file.set_caching(cg) == -err::kInval);
  cg.caching = u::kI915CachingDisplay;
  CHECK(v.file.set_caching(cg) == 0);   // no write-through: uncached, already
  cg.handle = 99;
  cg.caching = u::kI915CachingNone;
  CHECK(v.file.set_caching(cg) == -err::kNoEnt);
  CHECK(v.file.get_caching(&cg) == -err::kNoEnt);
  c.has_snoop = true;
  Rig s(facts_for(Platform::Valleyview), c);
  h = s.create(4096);
  cg.handle = h;
  cg.caching = u::kI915CachingCached;
  FenceTimeline engine;
  SharedPointer<IntelMemDmaFence> reader = s.touch(h, engine, 0, false);
  s.waiter.signal_after(*reader, 100, [&] { engine.signal(reader->seqno()); });
  CHECK(s.file.set_caching(cg) == 0);   // waits for every user first
  CHECK(engine.finished(reader->seqno()));
  SharedPointer<IntelMemI915Object> o = s.obj(h);
  CHECK(o->cache_level == I915CacheLevel::Llc && o->cache_coherent == 3 && o->cache_dirty && s.backend.count("caching") == 1);
  CHECK(s.file.get_caching(&cg) == 0 && cg.caching == u::kI915CachingCached);
  s.backend.caching_error = -err::kIntr;
  cg.caching = u::kI915CachingNone;
  CHECK(s.file.set_caching(cg) == -err::kIntr);
  // Write-through where the part has it (eDRAM Haswell).
  IntelMemDevice hsw = make_device(Platform::Haswell);
  hsw.has_edram = true;
  Rig w(make_i915_facts(hsw, 0x0d26));
  cg.handle = w.create(4096);
  cg.caching = u::kI915CachingDisplay;
  CHECK(w.file.set_caching(cg) == 0 && w.file.get_caching(&cg) == 0 && cg.caching == u::kI915CachingDisplay);
  // Proxies: CACHED accepted on a userptr only.
  u::I915GemUserptr up{};
  up.user_ptr = 0x400000;
  up.user_size = 4096;
  CHECK(w.file.userptr(&up) == 0);
  cg.handle = up.handle;
  cg.caching = u::kI915CachingCached;
  CHECK(w.file.set_caching(cg) == 0);
  cg.caching = u::kI915CachingNone;
  CHECK(w.file.set_caching(cg) == -err::kNxio);
  CHECK(w.file.get_caching(&cg) == 0 && cg.caching == u::kI915CachingCached);
  // Discrete; 12.70 and later.
  Rig d(dg2(), dg2_config());
  CHECK(d.file.set_caching(cg) == -err::kNoDev && d.file.get_caching(&cg) == -err::kNoDev);
  Rig m(facts_for(Platform::MeteorLake));
  cg.handle = m.create(4096);
  CHECK(m.file.set_caching(cg) == -err::kOpNotSupp);
  CHECK(m.file.get_caching(&cg) == 0 && cg.caching == u::kI915CachingNone);   // Meteor Lake's GPU has no shared LLC
}

// ---------------------------------------------------------------- madvise, purging

void test_madvise() {
  Rig r(facts_for(Platform::Skylake));
  u::I915GemMadvise mv{};
  mv.madv = 2;
  CHECK(r.file.madvise(&mv) == -err::kInval);
  mv.madv = u::kI915MadvDontneed;
  mv.handle = 9;
  CHECK(r.file.madvise(&mv) == -err::kNoEnt);
  // No pages: truncated at once, not retained, and stays purged.
  mv.handle = r.create(4096);
  CHECK(r.file.madvise(&mv) == 0 && mv.retained == 0);
  mv.madv = u::kI915MadvWillneed;
  CHECK(r.file.madvise(&mv) == 0 && mv.retained == 0 && r.obj(mv.handle)->madv == I915Madvise::Purged);
  // With pages: retained until the shrinker purges it.
  const uint32_t h = r.create(8192);
  SharedPointer<IntelMemI915Object> o = r.obj(h);
  CHECK(r.gem.pin_pages(*o) == 0);
  mv.handle = h;
  mv.madv = u::kI915MadvDontneed;
  CHECK(r.file.madvise(&mv) == 0 && mv.retained == 1);
  CHECK(r.gem.shrink() == 0);   // pinned
  r.gem.unpin_pages(*o);
  FenceTimeline engine;
  SharedPointer<IntelMemDmaFence> f = r.touch(h, engine, 0, false);
  CHECK(r.gem.shrink() == 0);   // busy
  engine.signal(f->seqno());
  CHECK(r.gem.shrink() == 8192 && !o->has_pages && !r.backend.has_pages(*o));
  CHECK(r.backend.log().back() == "put discard");
  mv.madv = u::kI915MadvWillneed;
  CHECK(r.file.madvise(&mv) == 0 && mv.retained == 0);
  // WILLNEED keeps the pages across a shrink; marked DONTNEED and back before a shrink, they are kept.
  const uint32_t h2 = r.create(4096);
  CHECK(r.gem.pin_pages(*r.obj(h2)) == 0);
  r.gem.unpin_pages(*r.obj(h2));
  mv.handle = h2;
  mv.madv = u::kI915MadvDontneed;
  CHECK(r.file.madvise(&mv) == 0);
  mv.madv = u::kI915MadvWillneed;
  CHECK(r.file.madvise(&mv) == 0 && mv.retained == 1);
  CHECK(r.gem.shrink() == 0 && r.obj(h2)->has_pages);
  // A userptr object has nothing to truncate.
  u::I915GemUserptr up{};
  up.user_ptr = 0x400000;
  up.user_size = 4096;
  CHECK(r.file.userptr(&up) == 0);
  mv.handle = up.handle;
  mv.madv = u::kI915MadvDontneed;
  CHECK(r.file.madvise(&mv) == 0 && mv.retained == 1);
}

// ---------------------------------------------------------------- userptr

void test_userptr() {
  Rig r(facts_for(Platform::Skylake));
  u::I915GemUserptr up{};
  up.user_ptr = 0x400000;
  up.user_size = 4096;
  up.flags = 4;
  CHECK(r.file.userptr(&up) == -err::kInval);
  up.flags = 0;
  up.user_size = 1ull << 63;
  CHECK(r.file.userptr(&up) == -err::kTooBig);
  up.user_size = 0;
  CHECK(r.file.userptr(&up) == -err::kInval);
  up.user_size = 4000;
  CHECK(r.file.userptr(&up) == -err::kInval);
  up.user_size = 4096;
  up.user_ptr = 0x400010;
  CHECK(r.file.userptr(&up) == -err::kInval);
  up.user_ptr = (1ull << 47) - 4096;
  up.user_size = 8192;
  CHECK(r.file.userptr(&up) == -err::kFault);
  up.user_ptr = 0x400000;
  up.flags = u::kI915UserptrUnsynchronized;
  CHECK(r.file.userptr(&up) == -err::kNoDev);
  up.flags = u::kI915UserptrReadOnly;
  r.backend.read_only_ok = false;
  CHECK(r.file.userptr(&up) == -err::kNoDev);
  r.backend.read_only_ok = true;
  up.flags = u::kI915UserptrProbe;
  r.backend.probe_error = -err::kFault;
  CHECK(r.file.userptr(&up) == -err::kFault);
  r.backend.probe_error = 0;
  r.backend.mmu_notifier = false;
  CHECK(r.file.userptr(&up) == -err::kNoDev);
  r.backend.mmu_notifier = true;
  r.backend.init_error = -err::kNoMem;
  CHECK(r.file.userptr(&up) == -err::kNoMem);
  r.backend.init_error = 0;
  CHECK(r.file.userptr(&up) == 0 && up.handle == 1);
  SharedPointer<IntelMemI915Object> o = r.obj(up.handle);
  CHECK(o->kind == I915ObjectKind::Userptr && o->user_address == 0x400000 && o->size == 8192 && o->cache_level == I915CacheLevel::Llc);
  // Neither LLC nor snooping: none.
  Rig v(facts_for(Platform::Valleyview));
  CHECK(v.file.userptr(&up) == -err::kNoDev);
}

// ---------------------------------------------------------------- busy, wait, aperture

void test_busy() {
  Rig r(facts_for(Platform::Skylake));
  u::I915GemBusy b{};
  b.handle = 5;
  CHECK(r.file.busy(&b) == -err::kNoEnt);
  b.handle = r.create(4096);
  CHECK(r.file.busy(&b) == 0 && b.busy == 0);
  FenceTimeline render, copy, video;
  SharedPointer<IntelMemDmaFence> rd = r.touch(b.handle, render, 0, false);
  CHECK(r.file.busy(&b) == 0 && b.busy == 0x10000);
  SharedPointer<IntelMemDmaFence> wr = r.touch(b.handle, copy, 1, true);
  CHECK(r.file.busy(&b) == 0 && b.busy == (0x10000 | 0x20000 | 2));
  render.signal(rd->seqno());
  CHECK(r.file.busy(&b) == 0 && b.busy == (0x20000 | 2));
  copy.signal(wr->seqno());
  CHECK(r.file.busy(&b) == 0 && b.busy == 0);
  // An engine without a user-visible class.
  SharedPointer<IntelMemDmaFence> odd = r.touch(b.handle, video, IntelMemDmaFence::kNoClass, false);
  CHECK(r.file.busy(&b) == 0 && b.busy == 0xffff0000);
  video.signal(odd->seqno());
  odd = r.touch(b.handle, video, IntelMemDmaFence::kNoClass, true);
  CHECK(r.file.busy(&b) == 0 && b.busy == 0xffffffff);
  video.signal(odd->seqno());
  // Another driver's fence never makes it busy (GEM_WAIT still waits for it).
  SharedPointer<IntelMemDmaFence> foreign = SharedPointer<IntelMemDmaFence>::make(r.arena, r.arena, false);
  CHECK(r.gem.add_fence(*r.obj(b.handle), foreign, true));
  CHECK(r.file.busy(&b) == 0 && b.busy == 0);
  u::I915GemWait w{};
  w.bo_handle = b.handle;
  CHECK(r.file.wait(&w) == -err::kTime);
  CHECK(foreign->signal());
  CHECK(r.file.wait(&w) == 0);
  // A parallel submission's array: looked into when every member is a composite request.
  SharedPointer<IntelMemDmaFence> m1 = SharedPointer<IntelMemDmaFence>::make(r.arena, r.arena, video, video.create(), 2, true);
  SharedPointer<IntelMemDmaFence> m2 = SharedPointer<IntelMemDmaFence>::make(r.arena, r.arena, copy, copy.create(), 1, true);
  SharedPointer<IntelMemDmaFence> array = SharedPointer<IntelMemDmaFence>::make(r.arena, r.arena, IntelMemDmaFence::ArrayTag{});
  CHECK(array->add_member(m1) && array->add_member(m2) && array->is_i915());
  CHECK(r.gem.add_fence(*r.obj(b.handle), array, false));
  CHECK(r.file.busy(&b) == 0 && b.busy == (0x40000 | 0x20000));
  video.signal(m1->seqno());
  CHECK(r.file.busy(&b) == 0 && b.busy == 0x20000);
  SharedPointer<IntelMemDmaFence> plain = SharedPointer<IntelMemDmaFence>::make(r.arena, r.arena, render, render.create(), 0);
  SharedPointer<IntelMemDmaFence> mixed = SharedPointer<IntelMemDmaFence>::make(r.arena, r.arena, IntelMemDmaFence::ArrayTag{});
  CHECK(mixed->add_member(plain) && !mixed->is_i915());
  copy.signal(m2->seqno());
  CHECK(r.gem.add_fence(*r.obj(b.handle), mixed, true));
  CHECK(r.file.busy(&b) == 0 && b.busy == 0);   // not all composite: idle for BUSY
  CHECK(r.file.wait(&w) == -err::kTime);         // but waited for
  render.signal(plain->seqno());
  CHECK(r.file.wait(&w) == 0);
}

void test_wait() {
  Rig r(facts_for(Platform::Skylake));
  u::I915GemWait w{};
  w.flags = 1;
  CHECK(r.file.wait(&w) == -err::kInval);
  w.flags = 0;
  w.bo_handle = 3;
  CHECK(r.file.wait(&w) == -err::kNoEnt);
  w.bo_handle = r.create(4096);
  w.timeout_ns = 0;
  CHECK(r.file.wait(&w) == 0);   // idle
  FenceTimeline engine;
  SharedPointer<IntelMemDmaFence> f = r.touch(w.bo_handle, engine, 0, false);
  CHECK(r.file.wait(&w) == -err::kTime && w.timeout_ns == 0);   // a poll of a busy object
  // Signalled after 3 ms of a 10 ms wait: 7 ms left.
  r.waiter.signal_after(*f, 3000000, [&] { engine.signal(f->seqno()); });
  w.timeout_ns = 10000000;
  CHECK(r.file.wait(&w) == 0 && w.timeout_ns == 7000000);
  // Timing out: ETIME with nothing left.
  f = r.touch(w.bo_handle, engine, 0, true);
  w.timeout_ns = 10000000;
  CHECK(r.file.wait(&w) == -err::kTime && w.timeout_ns == 0);
  // A sleep that ended early by less than one tick still counts as a time-out; by more, EAGAIN with the time left.
  r.waiter.wake_early = 1000000;
  w.timeout_ns = 10000000;
  CHECK(r.file.wait(&w) == -err::kTime && w.timeout_ns == 0);
  r.waiter.wake_early = 6000000;
  w.timeout_ns = 10000000;
  CHECK(r.file.wait(&w) == -err::kAgain && w.timeout_ns == 6000000);
  r.waiter.wake_early = 0;
  // Interrupted: ERESTARTSYS, the time left written back.
  r.waiter.interrupt_next = true;
  w.timeout_ns = 5000;
  CHECK(r.file.wait(&w) == -err::kRestartSys && w.timeout_ns == 5000);
  // Negative: forever, and the field is left alone.
  r.waiter.signal_after(*f, 123456789, [&] { engine.signal(f->seqno()); });
  w.timeout_ns = -1;
  CHECK(r.file.wait(&w) == 0 && w.timeout_ns == -1 && r.waiter.last_timeout == IIntelMemFenceWaiter::kForeverNs);
  // Several fences share one budget.
  FenceTimeline other;
  SharedPointer<IntelMemDmaFence> a = r.touch(w.bo_handle, engine, 0, false);
  SharedPointer<IntelMemDmaFence> b = r.touch(w.bo_handle, other, 1, false);
  r.waiter.signal_after(*a, 4000000, [&] { engine.signal(a->seqno()); });
  r.waiter.signal_after(*b, 4000000, [&] { other.signal(b->seqno()); });
  w.timeout_ns = 10000000;
  CHECK(r.file.wait(&w) == 0 && w.timeout_ns == 2000000);
}

void test_aperture() {
  Rig r(facts_for(Platform::Skylake));
  r.backend.aperture_total = 4ull << 30;
  r.backend.aperture_used = 1ull << 30;
  u::I915GemGetAperture a{};
  CHECK(r.file.get_aperture(&a) == 0 && a.aper_size == (4ull << 30) && a.aper_available_size == (3ull << 30));
  r.backend.aperture_used = 5ull << 30;
  CHECK(r.file.get_aperture(&a) == 0 && a.aper_available_size == 0);
}

// ---------------------------------------------------------------- fences and the kernel waiter

void test_fences() {
  DmaArena arena;
  drivertest::FakeDriverTime time;
  FenceTimeline engine;
  SharedPointer<IntelMemDmaFence> f = SharedPointer<IntelMemDmaFence>::make(arena, arena, engine, engine.create(), 0);
  CHECK(!f->signaled() && !f->signal());   // not standalone
  CHECK(f->wait_us(0, time) == hardware::driver::FenceStatus::TimedOut);
  engine.signal(f->seqno(), true);
  CHECK(f->signaled() && f->failed() && f->wait_us(0, time) == hardware::driver::FenceStatus::Done);
  SharedPointer<IntelMemDmaFence> s = SharedPointer<IntelMemDmaFence>::make(arena, arena, true, 1);
  CHECK(!s->signaled() && s->signal(false) && s->signaled() && !s->failed() && s->signal(true) && !s->failed());
  SharedPointer<IntelMemDmaFence> empty = SharedPointer<IntelMemDmaFence>::make(arena, arena, IntelMemDmaFence::ArrayTag{});
  CHECK(empty->signaled() && !empty->add_member(SharedPointer<IntelMemDmaFence>()) && !f->add_member(s));
  // The kernel waiter, with a request signalled by another thread.
  IntelMemKernelFenceWaiter waiter(time, 4000);
  CHECK(waiter.tick_ns() == 4000000);
  SharedPointer<IntelMemDmaFence> g = SharedPointer<IntelMemDmaFence>::make(arena, arena, engine, engine.create(), 0);
  CHECK(waiter.wait(*g, 0) == IIntelMemFenceWaiter::Result::TimedOut);
  CHECK(waiter.wait(*g, 1500) == IIntelMemFenceWaiter::Result::TimedOut);
  std::thread signaller([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    engine.signal(g->seqno());
  });
  CHECK(waiter.wait(*g, IIntelMemFenceWaiter::kForeverNs) == IIntelMemFenceWaiter::Result::Signaled);
  signaller.join();
  SharedPointer<IntelMemDmaFence> st = SharedPointer<IntelMemDmaFence>::make(arena, arena, false);
  std::thread signaller2([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(st->signal());
  });
  CHECK(waiter.wait(*st, 5000000000ull) == IIntelMemFenceWaiter::Result::Signaled);
  signaller2.join();
  // An array waits for each member within one limit.
  SharedPointer<IntelMemDmaFence> h = SharedPointer<IntelMemDmaFence>::make(arena, arena, engine, engine.create(), 0, true);
  SharedPointer<IntelMemDmaFence> arr = SharedPointer<IntelMemDmaFence>::make(arena, arena, IntelMemDmaFence::ArrayTag{});
  CHECK(arr->add_member(g) && arr->add_member(h));
  CHECK(waiter.wait(*arr, 1000) == IIntelMemFenceWaiter::Result::TimedOut);
  engine.signal(h->seqno());
  CHECK(waiter.wait(*arr, 0) == IIntelMemFenceWaiter::Result::Signaled);
}

// ---------------------------------------------------------------- threads

void test_threads() {
  Rig r(facts_for(Platform::Skylake));
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      IntelMemI915GemFile& f = t % 2 ? r.file : r.other;
      for (int i = 0; i < 300; ++i) {
        u::I915GemCreate c{};
        c.size = 4096 * (1 + i % 3);
        if (f.create(&c) != 0) ++errors;
        u::I915GemMmapOffset mo{};
        mo.handle = c.handle;
        mo.flags = u::kI915MmapOffsetWb;
        if (f.mmap_offset(&mo, r.user) != 0) ++errors;
        SharedPointer<IntelMemI915Object> o;
        I915MmapType type{};
        uint64_t into = 0;
        if (f.mmap_lookup(mo.offset, 4096, true, &o, &type, &into) != 0) ++errors;
        o.reset();
        u::I915GemBusy b{};
        b.handle = c.handle;
        if (f.busy(&b) != 0 || b.busy != 0) ++errors;
        u::I915GemMadvise mv{};
        mv.handle = c.handle;
        mv.madv = u::kI915MadvDontneed;
        if (f.madvise(&mv) != 0) ++errors;
        if (i % 5 == 0) (void)r.gem.shrink();
        if (f.close(c.handle) != 0) ++errors;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(errors.load() == 0);
  CHECK(r.file.handle_count() == 0 && r.other.handle_count() == 0 && r.backend.live == 0 && r.gem.object_count() == 0);
}

}  // namespace

int main() {
  test_create();
  test_create_ext();
  test_flips();
  test_mmap();
  test_mmap_offset();
  test_pread_pwrite();
  test_set_domain();
  test_tiling();
  test_caching();
  test_madvise();
  test_userptr();
  test_busy();
  test_wait();
  test_aperture();
  test_fences();
  test_threads();
  if (g_failed) {
    printf("IntelMemI915GemTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemI915GemTest: all passed\n");
  return 0;
}
