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

// Host test of the execbuffer's address-space manager (MemoryAndSubmission.md 17.1 step 6, 9.2 layout rules, 9.4 fenced placement):
// first-fit placement, every misplacement rule, soft-pinning with idle and busy neighbours, eviction oldest first and ENOSPC, waiting for
// a misplaced busy binding (and being interrupted), the GGTT's aliasing tables, Sandy Bridge's guard pages, the aperture, gen 3 fence
// layouts and registers, every backend and allocation failure, objects freed while bound, the shrinker dropping idle bindings, VMs
// destroyed with their bindings, and several threads on one space.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelMemBind.hpp"
#include "FakeIntelMemGem.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Bind.hpp"

using namespace hardware::intel_mem;
namespace u = hardware::intel_mem::uapi_i915;
using drivertest::DmaArena;
using drivertest::FakeIntelMemBindBackend;
using drivertest::FakeIntelMemGemBackend;
using drivertest::FakeIntelMemWaiter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t K = 1024;
constexpr uint64_t M = 1024 * 1024;
constexpr uint64_t G = 1024 * M;
constexpr uint8_t L = kI915BindLocal, GL = kI915BindGlobal;

using FenceRef = SharedPointer<IntelMemDmaFence>;
using ObjectRef = SharedPointer<IntelMemI915Object>;

class FakeVmBackend final : public IIntelMemI915VmBackend {
 public:
  int32_t create_vm(uint64_t* token, uint64_t* total) override {
    *token = ++next;
    *total = 1ull << 48;
    return 0;
  }
  void destroy_vm(uint64_t token) override { destroyed.push_back(token); }
  uint64_t next = 100;
  std::vector<uint64_t> destroyed;
};

struct Rig {
  explicit Rig(Platform p = Platform::Skylake)
      : facts(make_i915_facts(make_device(p), 0x1234)), gem(facts, config(), backend, waiter, arena),
        bindings(gem, bind, waiter, arena), objects(gem, arena) {
    gem.set_observer(&bindings);
  }
  static I915GemConfig config() {
    I915GemConfig c;
    c.has_aperture = true;
    return c;
  }
  I915DeviceFacts facts;
  DmaArena arena{64ull << 20};
  FakeIntelMemGemBackend backend;
  FakeIntelMemWaiter waiter;
  FakeIntelMemBindBackend bind;
  FakeVmBackend vms;
  IntelMemI915Gem gem;
  IntelMemI915Bindings bindings;
  IntelMemI915GemFile objects;

  uint32_t create(uint64_t size, ObjectRef* out = nullptr) {
    u::I915GemCreate a{};
    a.size = size;
    CHECK(objects.create(&a) == 0);
    if (out) CHECK(objects.lookup(a.handle, out) == 0);
    return a.handle;
  }
  ObjectRef make(uint64_t size) {
    ObjectRef o;
    create(size, &o);
    return o;
  }
  // A VM of `total` bytes with its space.
  SharedPointer<IntelMemI915Vm> vm(uint64_t total, IntelMemI915AddressSpace** space) {
    SharedPointer<IntelMemI915Vm> v = SharedPointer<IntelMemI915Vm>::make(arena, vms, ++vms.next, total);
    CHECK(bindings.space_for(*v, space) == 0);
    return v;
  }
  FenceRef busy() { return SharedPointer<IntelMemDmaFence>::make(arena, arena, true); }
};

struct Pin {
  I915Binding* binding = nullptr;
  uint64_t address = ~uint64_t{0};
  bool fenced = false;
  int32_t result = 0;
};

Pin pin(IntelMemI915AddressSpace& s, IntelMemI915Object& o, const I915BindRequest& r = {}) {
  Pin p;
  p.result = s.pin(o, r, &p.binding, &p.address, &p.fenced);
  return p;
}

I915BindRequest fixed_at(uint64_t address) {
  I915BindRequest r;
  r.fixed = address;
  return r;
}

// ---------------------------------------------------------------- placement and reuse

void test_first_fit() {
  Rig r;
  IntelMemI915AddressSpace* s = nullptr;
  auto vm = r.vm(1 * G, &s);
  ObjectRef a = r.make(8 * K), b = r.make(4 * K), c = r.make(12 * K);
  Pin pa = pin(*s, *a), pb = pin(*s, *b), pc = pin(*s, *c);
  CHECK(pa.result == 0 && pa.address == 0);
  CHECK(pb.result == 0 && pb.address == 8 * K);
  CHECK(pc.result == 0 && pc.address == 12 * K);
  CHECK(s->binding_count() == 3 && s->consistent());
  CHECK(r.bind.at(vm->token(), L, 0) == a->id && r.bind.at(vm->token(), L, 4 * K) == a->id && r.bind.at(vm->token(), L, 8 * K) == b->id);
  CHECK(r.bind.at(vm->token(), GL, 0) == 0);   // a VM's bindings are local only
  CHECK(a->pages_pins == 1 && pa.binding->pins == 1 && !pa.fenced);
  // The same request again: the binding stays, no new entries, and the page pin is not taken twice.
  const uint64_t binds = r.bind.binds;
  Pin again = pin(*s, *a);
  CHECK(again.result == 0 && again.address == 0 && again.binding == pa.binding && pa.binding->pins == 2);
  CHECK(r.bind.binds == binds && a->pages_pins == 1);
  s->unpin(*pa.binding, false);
  s->unpin(*pa.binding, false);
  s->unpin(*pb.binding, false);
  s->unpin(*pc.binding, false);
  I915Binding copy;
  CHECK(s->lookup(*a, &copy) && copy.pins == 0 && copy.start == 0 && copy.node_bytes == 8 * K);
  // A freed range is reused.
  CHECK(s->evict_idle(b.get()) == 1 && b->pages_pins == 0);
  ObjectRef d = r.make(4 * K);
  Pin pd = pin(*s, *d);
  CHECK(pd.result == 0 && pd.address == 8 * K);
  s->unpin(*pd.binding, false);
  CHECK(r.bind.overlaps == 0);
}

void test_misplacement() {
  Rig r;
  IntelMemI915AddressSpace* s = nullptr;
  auto vm = r.vm(16 * G, &s);
  ObjectRef a = r.make(8 * K);
  Pin p = pin(*s, *a);
  CHECK(p.result == 0 && p.address == 0);
  s->unpin(*p.binding, false);

  // Smaller than pad-to-size: rebound, covering the padding.
  I915BindRequest pad;
  pad.pad_to_size = 64 * K;
  p = pin(*s, *a, pad);
  CHECK(p.result == 0 && p.binding->node_bytes == 64 * K);
  s->unpin(*p.binding, false);
  // A larger binding than asked is fine.
  pad.pad_to_size = 16 * K;
  const uint64_t binds = r.bind.binds;
  p = pin(*s, *a, pad);
  CHECK(p.result == 0 && r.bind.binds == binds);
  s->unpin(*p.binding, false);

  // Misaligned.
  ObjectRef b = r.make(4 * K);   // at 64 KiB after a's padded binding
  p = pin(*s, *b);
  CHECK(p.result == 0 && p.address == 64 * K);
  s->unpin(*p.binding, false);
  I915BindRequest align;
  align.alignment = 128 * K;
  p = pin(*s, *b, align);
  CHECK(p.result == 0 && p.address == 128 * K);
  s->unpin(*p.binding, false);
  align.alignment = 3 * K;
  CHECK(pin(*s, *b, align).result == -err::kInval);

  // Pinned elsewhere.
  p = pin(*s, *b, fixed_at(1 * M));
  CHECK(p.result == 0 && p.address == 1 * M && r.bind.at(vm->token(), L, 1 * M) == b->id && r.bind.at(vm->token(), L, 128 * K) == 0);
  s->unpin(*p.binding, false);

  // The batch bias: a relocated batch below 256 KiB moves up.
  ObjectRef batch = r.make(4 * K);
  p = pin(*s, *batch);
  CHECK(p.result == 0 && p.address < kI915BatchBias);
  s->unpin(*p.binding, false);
  I915BindRequest bias;
  bias.bias = kI915BatchBias;
  p = pin(*s, *batch, bias);
  CHECK(p.result == 0 && p.address >= kI915BatchBias);
  s->unpin(*p.binding, false);

  // Above 4 GiB without the 48-bit flag.
  ObjectRef high = r.make(8 * K);
  p = pin(*s, *high, fixed_at(5 * G));
  CHECK(p.result == 0);
  s->unpin(*p.binding, false);
  I915BindRequest low;
  low.zone_4g = true;
  p = pin(*s, *high, low);
  CHECK(p.result == 0 && p.address + 8 * K <= 4 * G);
  s->unpin(*p.binding, false);
  // Ending exactly at 4 GiB is allowed; one page more is not.
  ObjectRef edge = r.make(8 * K);
  p = pin(*s, *edge, fixed_at(4 * G - 8 * K));
  CHECK(p.result == 0);
  s->unpin(*p.binding, false);
  const uint64_t binds2 = r.bind.binds;
  p = pin(*s, *edge, low);
  CHECK(p.result == 0 && p.address == 4 * G - 8 * K && r.bind.binds == binds2);
  s->unpin(*p.binding, false);
  // A soft-pinned address the zone cannot hold.
  I915BindRequest both = fixed_at(4 * G - 4 * K);
  both.zone_4g = true;
  CHECK(pin(*s, *r.make(8 * K), both).result == -err::kInval);
  // Past the end, or misaligned for the requested alignment.
  CHECK(pin(*s, *r.make(8 * K), fixed_at(16 * G - 4 * K)).result == -err::kInval);
  I915BindRequest odd = fixed_at(68 * K);
  odd.alignment = 64 * K;
  CHECK(pin(*s, *r.make(4 * K), odd).result == -err::kInval);
  CHECK(s->consistent() && r.bind.overlaps == 0);
}

// ---------------------------------------------------------------- soft-pinning, eviction, ENOSPC

void test_soft_pin_neighbours() {
  Rig r;
  IntelMemI915AddressSpace* s = nullptr;
  auto vm = r.vm(1 * G, &s);
  ObjectRef a = r.make(16 * K), b = r.make(16 * K);
  Pin pa = pin(*s, *a), pb = pin(*s, *b);   // 0 and 16 KiB
  CHECK(pa.address == 0 && pb.address == 16 * K);
  ObjectRef c = r.make(8 * K);
  // Over a pinned binding: no room.
  CHECK(pin(*s, *c, fixed_at(12 * K)).result == -err::kNoSpc);
  s->unpin(*pa.binding, false);
  s->unpin(*pb.binding, false);
  // Over a busy one (its request still runs): no room either.
  FenceRef running = r.busy();
  s->mark_active(*pa.binding, running);
  CHECK(pin(*s, *c, fixed_at(12 * K)).result == -err::kNoSpc);
  CHECK(s->binding_count() == 2 && a->pages_pins == 1 && b->pages_pins == 1);
  // Once it finished, both overlapped bindings are evicted.
  running->signal();
  Pin pc = pin(*s, *c, fixed_at(12 * K));
  CHECK(pc.result == 0 && pc.address == 12 * K && s->binding_count() == 1);
  CHECK(a->pages_pins == 0 && b->pages_pins == 0 && c->pages_pins == 1);
  CHECK(r.bind.at(vm->token(), L, 0) == 0 && r.bind.at(vm->token(), L, 16 * K) == c->id && r.bind.at(vm->token(), L, 20 * K) == 0);
  s->unpin(*pc.binding, false);
  CHECK(s->consistent() && r.bind.overlaps == 0);
}

void test_eviction() {
  Rig r;
  IntelMemI915AddressSpace* s = nullptr;
  auto vm = r.vm(64 * K, &s);
  ObjectRef o[4];
  for (int i = 0; i < 4; ++i) {
    o[i] = r.make(16 * K);
    Pin p = pin(*s, *o[i]);
    CHECK(p.result == 0 && p.address == 16 * K * i);
    s->unpin(*p.binding, false);
  }
  // Use 0 again so that 1 is now the oldest.
  Pin keep = pin(*s, *o[0]);
  s->unpin(*keep.binding, false);
  ObjectRef e = r.make(16 * K);
  Pin pe = pin(*s, *e);
  CHECK(pe.result == 0 && pe.address == 16 * K);   // o[1] went
  I915Binding copy;
  CHECK(!s->lookup(*o[1], &copy) && o[1]->pages_pins == 0);
  // 32 KiB needs two neighbours to go: o[2] and o[3] are the oldest idle ones next to each other... o[2] goes first (oldest), its gap
  // alone does not fit, then o[3] (the oldest left among the idle ones that are not pinned: e is pinned).
  ObjectRef big = r.make(32 * K);
  Pin pbig = pin(*s, *big);
  CHECK(pbig.result == 0 && pbig.address == 32 * K);
  CHECK(!s->lookup(*o[2], &copy) && !s->lookup(*o[3], &copy) && s->lookup(*o[0], &copy));
  // Everything pinned or busy: no room.
  Pin p0 = pin(*s, *o[0]);
  ObjectRef f = r.make(4 * K);
  CHECK(pin(*s, *f).result == -err::kNoSpc);
  s->unpin(*p0.binding, false);
  FenceRef running = r.busy();
  s->mark_active(*p0.binding, running);
  CHECK(pin(*s, *f).result == -err::kNoSpc);
  running->signal();
  Pin pf = pin(*s, *f);
  CHECK(pf.result == 0 && pf.address == 0);
  // Larger than the space.
  CHECK(pin(*s, *r.make(128 * K)).result == -err::kNoSpc);
  s->unpin(*pe.binding, false);
  s->unpin(*pbig.binding, false);
  s->unpin(*pf.binding, false);
  CHECK(s->evict_idle() == 3 && s->binding_count() == 0 && r.bind.entries() == 0);
  CHECK(e->pages_pins == 0 && big->pages_pins == 0 && f->pages_pins == 0);
  CHECK(r.bind.overlaps == 0);
}

void test_wait_for_misplaced() {
  Rig r;
  IntelMemI915AddressSpace* s = nullptr;
  auto vm = r.vm(1 * G, &s);
  ObjectRef a = r.make(4 * K);
  Pin p = pin(*s, *a);
  s->unpin(*p.binding, false);
  FenceRef running = r.busy();
  s->mark_active(*p.binding, running);
  // Interrupted while waiting: nothing changed.
  r.waiter.interrupt_next = true;
  CHECK(pin(*s, *a, fixed_at(1 * M)).result == -err::kRestartSys);
  I915Binding copy;
  CHECK(s->lookup(*a, &copy) && copy.start == 0 && a->pages_pins == 1);
  // Waited for, then moved.
  r.waiter.signal_after(*running, 1000, [&] { running->signal(); });
  Pin moved = pin(*s, *a, fixed_at(1 * M));
  CHECK(moved.result == 0 && moved.address == 1 * M && r.waiter.waits >= 2 && a->pages_pins == 1);
  // Held by another call where it is: it cannot move.
  CHECK(pin(*s, *a, fixed_at(2 * M)).result == -err::kNoSpc);
  s->unpin(*moved.binding, false);
}

// ---------------------------------------------------------------- the GGTT

void test_ggtt_tables() {
  // Gen 6 with the aliasing PPGTT: local and global entries at one address.
  Rig r(Platform::SandyBridge);
  I915SpaceConfig c;
  c.start = 8 * K;
  c.end = 2 * G;
  c.mappable_end = 256 * M;
  c.aliasing = true;
  c.guard_page = true;
  CHECK(r.bindings.set_ggtt(c) == 0);
  CHECK(r.bindings.set_ggtt(c) == -err::kInval);   // once
  IntelMemI915AddressSpace* s = r.bindings.ggtt();
  CHECK(s != nullptr && s->config().ggtt);
  ObjectRef a = r.make(4 * K), b = r.make(4 * K);
  // Not mappable: above the aperture first.
  Pin pa = pin(*s, *a);
  CHECK(pa.result == 0 && pa.address == 256 * M && pa.binding->tables == L);
  CHECK(r.bind.at(0, L, 256 * M) == a->id && r.bind.at(0, GL, 256 * M) == 0);
  // The guard page: the next object starts a page later.
  Pin pb = pin(*s, *b);
  CHECK(pb.result == 0 && pb.address == 256 * M + 8 * K);
  // NEEDS_GTT: the GGTT entries are added in place.
  I915BindRequest global;
  global.global = true;
  Pin pg = pin(*s, *b, global);
  CHECK(pg.result == 0 && pg.address == pb.address && pb.binding->tables == (L | GL) && r.bind.at(0, GL, pb.address) == b->id);
  s->unpin(*pg.binding, false);
  CHECK(s->make_global(*pa.binding) == 0 && pa.binding->tables == (L | GL));
  CHECK(r.bind.log().back() == "bind 0 268435456 t2 o" + std::to_string(a->id));
  // Mappable: below the aperture's end.
  ObjectRef m = r.make(4 * K);
  I915BindRequest mappable;
  mappable.mappable = true;
  Pin pm = pin(*s, *m, mappable);
  CHECK(pm.result == 0 && pm.address == 8 * K);
  // A soft-pin onto the guard page of a busy neighbour: no room.
  s->unpin(*pa.binding, false);
  s->mark_active(*pa.binding, r.busy());
  CHECK(pin(*s, *r.make(4 * K), fixed_at(256 * M + 4 * K)).result == -err::kNoSpc);
  // Below the managed range: reserved for the kernel.
  CHECK(pin(*s, *r.make(4 * K), fixed_at(0)).result == -err::kNoSpc);
  // A binding moved out of the aperture's reach is misplaced when mapping is needed.
  s->unpin(*pb.binding, false);
  Pin pbm = pin(*s, *b, mappable);
  // (The new binding has the tables this call asks for: the GGTT entries went with the old one.)
  CHECK(pbm.result == 0 && pbm.address < 256 * M && pbm.binding->tables == L && r.bind.at(0, GL, pb.address) == 0);
  s->unpin(*pbm.binding, false);
  s->unpin(*pm.binding, false);
  CHECK(s->consistent() && r.bind.overlaps == 0);

  // Gen 2 to 5: the GGTT is the only table.
  Rig old(Platform::I965G);
  I915SpaceConfig oc;
  oc.start = 0;
  oc.end = 512 * M;
  oc.mappable_end = 256 * M;
  CHECK(old.bindings.set_ggtt(oc) == 0);
  Pin po = pin(*old.bindings.ggtt(), *old.make(4 * K));
  CHECK(po.result == 0 && po.binding->tables == GL);
  old.bindings.ggtt()->unpin(*po.binding, false);
  // No aperture at all: mappable requests cannot be met.
  Rig none(Platform::Skylake);
  I915SpaceConfig nc;
  nc.end = 1 * G;
  CHECK(none.bindings.set_ggtt(nc) == 0);
  CHECK(pin(*none.bindings.ggtt(), *none.make(4 * K), mappable).result == -err::kNoSpc);
  // Bad ranges.
  Rig bad;
  I915SpaceConfig empty;
  CHECK(bad.bindings.set_ggtt(empty) == -err::kInval);
  I915SpaceConfig unaligned;
  unaligned.end = 1 * G + 1;
  CHECK(bad.bindings.set_ggtt(unaligned) == -err::kInval);
  IntelMemI915Context ctx(bad.arena);
  IntelMemI915AddressSpace* out = nullptr;
  CHECK(bad.bindings.space_for_context(ctx, &out) == -err::kNoDev);
}

void test_fences() {
  Rig r(Platform::I945G);   // gen 3: power-of-two fence regions of at least 1 MiB, aligned to their size
  I915SpaceConfig c;
  c.end = 512 * M;
  c.mappable_end = 256 * M;
  CHECK(r.bindings.set_ggtt(c) == 0);
  IntelMemI915AddressSpace* s = r.bindings.ggtt();
  // Something at 0 so that the fenced object cannot simply go there.
  ObjectRef first = r.make(4 * K);
  Pin pf = pin(*s, *first);
  CHECK(pf.result == 0 && pf.address == 256 * M);   // not mappable: above the aperture
  I915BindRequest mappable;
  mappable.mappable = true;
  ObjectRef low = r.make(4 * K);
  Pin pl = pin(*s, *low, mappable);
  CHECK(pl.address == 0);

  ObjectRef tiled;
  const uint32_t handle = r.create(1536 * K, &tiled);
  u::I915GemSetTiling t{};
  t.handle = handle;
  t.tiling_mode = 1;   // X
  t.stride = 2048;
  CHECK(r.objects.set_tiling(&t) == 0 && tiled->tiling == Tiling::X);
  I915BindRequest fence;
  fence.fence = true;
  Pin pt = pin(*s, *tiled, fence);
  CHECK(pt.result == 0 && pt.fenced && pt.address == 2 * M && pt.binding->node_bytes == 2 * M);
  CHECK(r.bind.fence_pins(tiled->id) == 1);
  FenceRegion region;
  CHECK(r.bind.fence_region(tiled->id, &region) && region.start == 2 * M && region.size == 2 * M && region.stride == 2048);
  s->unpin(*pt.binding, true);
  CHECK(r.bind.fence_pins(tiled->id) == 0);
  // Untiled: NEEDS_FENCE asks for nothing.
  Pin pu = pin(*s, *r.make(4 * K), fence);
  CHECK(pu.result == 0 && !pu.fenced);
  s->unpin(*pu.binding, false);
  // No fence register left: the fresh binding is undone and its page pin given back.
  r.bind.fence_registers = 0;
  ObjectRef other;
  const uint32_t h2 = r.create(512 * K, &other);
  t.handle = h2;
  CHECK(r.objects.set_tiling(&t) == 0);
  CHECK(pin(*s, *other, fence).result == -err::kDeadlock);
  I915Binding copy;
  CHECK(!s->lookup(*other, &copy) && other->pages_pins == 0);
  // The binding of the first tiled object stays usable once registers are back; dropping it gives its fence back.
  r.bind.fence_registers = 8;
  s->unpin(*pf.binding, false);
  s->unpin(*pl.binding, false);
  const uint64_t releases = r.bind.fence_releases;
  CHECK(s->evict_idle(tiled.get()) == 1 && r.bind.fence_releases == releases + 1);
  CHECK(s->consistent() && r.bind.overlaps == 0);
}

// ---------------------------------------------------------------- failures

void test_failures() {
  {
    Rig r;
    IntelMemI915AddressSpace* s = nullptr;
    auto vm = r.vm(1 * G, &s);
    ObjectRef a = r.make(4 * K);
    // The page tables cannot be written.
    r.bind.fail_bind_at = r.bind.binds + 1;
    CHECK(pin(*s, *a).result == -err::kNoMem);
    CHECK(s->binding_count() == 0 && a->pages_pins == 0);
    r.bind.fail_bind_at = 0;
    // The object's pages cannot be had.
    r.backend.get_pages_error = -err::kNoSpc;
    ObjectRef fresh = r.make(4 * K);
    CHECK(pin(*s, *fresh).result == -err::kNoSpc && fresh->pages_pins == 0 && s->binding_count() == 0);
    r.backend.get_pages_error = 0;
    // A purged object.
    u::I915GemMadvise m{};
    ObjectRef p;
    m.handle = r.create(4 * K, &p);
    m.madv = 1;
    CHECK(r.objects.madvise(&m) == 0);
    (void)r.gem.shrink();
    CHECK(pin(*s, *p).result == -err::kFault);
  }
  {
    Rig r(Platform::SandyBridge);
    I915SpaceConfig c;
    c.end = 1 * G;
    c.aliasing = true;
    CHECK(r.bindings.set_ggtt(c) == 0);
    IntelMemI915AddressSpace* s = r.bindings.ggtt();
    ObjectRef a = r.make(4 * K);
    Pin p = pin(*s, *a);
    r.bind.fail_bind_at = r.bind.binds + 1;
    CHECK(s->make_global(*p.binding) == -err::kNoMem && p.binding->tables == L);
    I915BindRequest global;
    global.global = true;
    r.bind.fail_bind_at = r.bind.binds + 1;
    CHECK(pin(*s, *a, global).result == -err::kNoMem && p.binding->pins == 1);
    s->unpin(*p.binding, false);
  }
  // Every allocation, in turn, failing: either the pin succeeds or it fails with ENOMEM leaving nothing behind.
  for (uint32_t n = 0; n < 40; ++n) {
    Rig r;
    IntelMemI915AddressSpace* s = nullptr;
    auto vm = r.vm(1 * G, &s);
    std::vector<ObjectRef> objs;
    for (int i = 0; i < 20; ++i) objs.push_back(r.make(4 * K));
    r.arena.fail_after(n);
    for (ObjectRef& o : objs) {
      Pin p = pin(*s, *o);
      CHECK(p.result == 0 || p.result == -err::kNoMem);
      if (p.result == 0) {
        s->unpin(*p.binding, false);
      } else {
        CHECK(o->pages_pins == 0);
      }
    }
    r.arena.clear_failures();
    CHECK(s->consistent());
    CHECK(r.bind.entries() == s->binding_count());
  }
}

// ---------------------------------------------------------------- life cycle

void test_lifecycle() {
  Rig r;
  IntelMemI915AddressSpace* s1 = nullptr;
  IntelMemI915AddressSpace* s2 = nullptr;
  auto vm1 = r.vm(1 * G, &s1);
  auto vm2 = r.vm(1 * G, &s2);
  IntelMemI915AddressSpace* again = nullptr;
  CHECK(r.bindings.space_for(*vm1, &again) == 0 && again == s1);
  CHECK(r.bindings.space_count() == 2);
  IntelMemI915Context ctx(r.arena);
  ctx.vm = vm2;
  CHECK(r.bindings.space_for_context(ctx, &again) == 0 && again == s2);
  ctx.vm = SharedPointer<IntelMemI915Vm>();

  // An object freed while bound in two VMs loses both bindings.
  ObjectRef a;
  const uint32_t ha = r.create(8 * K, &a);
  Pin p1 = pin(*s1, *a), p2 = pin(*s2, *a);
  s1->unpin(*p1.binding, false);
  s2->unpin(*p2.binding, false);
  CHECK(a->pages_pins == 2);
  const uint64_t id = a->id;
  a = ObjectRef();
  CHECK(r.objects.close(ha) == 0);
  CHECK(s1->binding_count() == 0 && s2->binding_count() == 0 && r.bind.at(vm1->token(), L, 0) == 0);
  (void)id;

  // The shrinker: an idle bound DONTNEED object is unbound and purged; a busy or pinned one is not.
  ObjectRef idle, busy, held;
  const uint32_t hi = r.create(4 * K, &idle), hb = r.create(4 * K, &busy), hh = r.create(4 * K, &held);
  Pin pi = pin(*s1, *idle), pb = pin(*s1, *busy), ph = pin(*s1, *held);
  s1->unpin(*pi.binding, false);
  s1->unpin(*pb.binding, false);
  FenceRef running = r.busy();
  s1->mark_active(*pb.binding, running);
  for (uint32_t h : {hi, hb, hh}) {
    u::I915GemMadvise m{};
    m.handle = h;
    m.madv = 1;
    CHECK(r.objects.madvise(&m) == 0);
  }
  CHECK(r.gem.shrink() == 4 * K);
  CHECK(idle->madv == I915Madvise::Purged && idle->pages_pins == 0);
  CHECK(busy->madv == I915Madvise::DontNeed && held->madv == I915Madvise::DontNeed);
  I915Binding copy;
  CHECK(!s1->lookup(*idle, &copy) && s1->lookup(*busy, &copy) && s1->lookup(*held, &copy));
  running->signal();
  s1->unpin(*ph.binding, false);
  CHECK(r.gem.shrink() == 8 * K && s1->binding_count() == 0);

  // A VM destroyed with bindings: its space goes, its entries are cleared and its page pins given back.
  ObjectRef b = r.make(4 * K);
  Pin pv = pin(*s2, *b);
  s2->unpin(*pv.binding, false);
  CHECK(b->pages_pins == 1);
  const uint64_t token = vm2->token();
  vm2 = SharedPointer<IntelMemI915Vm>();
  CHECK(r.bindings.space_count() == 1 && b->pages_pins == 0 && r.bind.at(token, L, 0) == 0);
  CHECK(!r.vms.destroyed.empty() && r.vms.destroyed.back() == token);
  CHECK(r.bind.overlaps == 0);
}

// ---------------------------------------------------------------- threads

void test_threads() {
  Rig r;
  I915SpaceConfig c;
  c.end = 256 * K;   // small: placement keeps evicting
  CHECK(r.bindings.set_ggtt(c) == 0);
  IntelMemI915AddressSpace* s = r.bindings.ggtt();
  constexpr int kThreads = 6, kObjects = 24, kRounds = 400;
  std::vector<ObjectRef> objs;
  for (int i = 0; i < kObjects; ++i) objs.push_back(r.make(4 * K * (1 + i % 4)));
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      uint32_t seed = 12345u + static_cast<uint32_t>(t);
      for (int round = 0; round < kRounds; ++round) {
        seed = seed * 1103515245u + 12345u;
        IntelMemI915Object& o = *objs[(seed >> 8) % kObjects];
        I915BindRequest req;
        if ((seed >> 4) & 1) req.alignment = 16 * K;
        if ((seed >> 5) & 1) req.pad_to_size = 32 * K;
        Pin p = pin(*s, o, req);
        if (p.result == -err::kNoSpc) continue;   // every range held by the other threads
        if (p.result != 0 || (req.alignment && (p.address & (req.alignment - 1)) != 0)) {
          ++errors;
          continue;
        }
        if (r.bind.at(0, GL, p.address) != o.id) ++errors;
        if ((seed >> 7) & 1) (void)s->evict_idle(&o);   // a no-op while pinned
        s->unpin(*p.binding, false);
        if ((seed >> 6) & 3) continue;
        (void)s->evict_idle();
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(errors == 0);
  CHECK(s->consistent() && r.bind.overlaps == 0);
  CHECK(r.bind.entries() <= 256 * K / 4096);
  (void)s->evict_idle();
  CHECK(s->binding_count() == 0 && r.bind.entries() == 0);
  for (ObjectRef& o : objs) CHECK(o->pages_pins == 0);
}

}  // namespace

int main() {
  test_first_fit();
  test_misplacement();
  test_soft_pin_neighbours();
  test_eviction();
  test_wait_for_misplaced();
  test_ggtt_tables();
  test_fences();
  test_failures();
  test_lifecycle();
  test_threads();
  if (g_failed) {
    printf("IntelMemI915BindTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemI915BindTest: all passed\n");
  return 0;
}
