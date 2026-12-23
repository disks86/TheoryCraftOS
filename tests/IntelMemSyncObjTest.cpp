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

// DRM sync objects, sync files and the dma-buf sync-file ioctls (MemoryAndSubmission.MesaSubmission.md 3): the chain-node model
// (contexts, out-of-order points, lookups, unlinking signalled nodes, merging, releasing very long chains without recursion), every
// ioctl's rules and errors in the reference's order, waits (any, all, poll, timeouts, wait-for-submit and wait-for-available, signals),
// eventfds, sync-file merge and the dma-buf export/import against a GEM object's fences, faults at every user-memory access, and
// several threads waiting and submitting at once with real time.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelMemSync.hpp"
#include "FakeIntelMemUser.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemSyncObj.hpp"

using namespace hardware::intel_mem;
namespace us = hardware::intel_mem::uapi_sync;
namespace sf = hardware::intel_mem::syncobj_flags;
using drivertest::DmaArena;
using drivertest::FakeIntelMemSyncFiles;
using drivertest::FakeIntelMemUser;
using hardware::driver::FenceTimeline;
using FenceRef = SharedPointer<IntelMemDmaFence>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kData = 0x100000;     // handles
constexpr uint64_t kPoints = 0x200000;   // points

// A waiter on a test clock: a wait that is not satisfied moves the clock by its whole timeout; `hook` runs at the next wait (once),
// before the fence is looked at, to submit or signal something "while the caller sleeps".
class ScriptedWaiter final : public IIntelMemFenceWaiter {
 public:
  uint64_t now_ns() override { return now; }
  uint64_t tick_ns() override { return tick; }
  Result wait(const IntelMemDmaFence& fence, uint64_t timeout_ns) override {
    ++waits;
    timeouts.push_back(timeout_ns);
    if (hook) {
      std::function<void()> h = std::move(hook);
      hook = nullptr;
      h();
    }
    if (interrupt) {
      interrupt = false;
      return Result::Interrupted;
    }
    if (fence.signaled()) return Result::Signaled;
    if (timeout_ns != kForeverNs) now += timeout_ns;
    return Result::TimedOut;
  }
  uint64_t now = 1000000000;
  uint64_t tick = 4000000;
  bool interrupt = false;
  uint64_t waits = 0;
  std::vector<uint64_t> timeouts;
  std::function<void()> hook;
};

FenceRef standalone(DmaArena& arena) { return FenceRef::make(arena, arena, false); }

struct Rig {
  Rig() : files(arena), device(waiter, files, arena), file(device, arena), other(device, arena) {
    user.map(kData, 0x10000);
    user.map(kPoints, 0x10000);
  }
  ~Rig() {}
  DmaArena arena{256ull << 20};
  ScriptedWaiter waiter;
  FakeIntelMemSyncFiles files;
  FakeIntelMemUser user;
  IntelMemSyncObjects device;
  IntelMemSyncObjFile file;
  IntelMemSyncObjFile other;

  uint32_t create(bool signaled = false) {
    us::SyncobjCreate a{};
    a.flags = signaled ? sf::kCreateSignaled : 0;
    CHECK(file.create(&a) == 0);
    return a.handle;
  }
  SharedPointer<IntelMemSyncObj> obj(uint32_t handle) {
    SharedPointer<IntelMemSyncObj> o;
    CHECK(file.lookup(handle, &o) == 0);
    return o;
  }
  void handles(std::vector<uint32_t> h) { CHECK(user.poke(kData, h.data(), h.size() * 4)); }
  void points(std::vector<uint64_t> p) { CHECK(user.poke(kPoints, p.data(), p.size() * 8)); }
  // Adds point `point` with fence `fence` to the object.
  void add(uint32_t handle, FenceRef fence, uint64_t point) {
    FenceRef node = device.new_chain_node();
    CHECK(node);
    device.add_point(*obj(handle), node, std::move(fence), point);
  }
  uint64_t query(uint32_t handle, uint32_t flags = 0) {
    handles({handle});
    us::SyncobjTimelineArray a{};
    a.handles = kData;
    a.points = kPoints;
    a.count_handles = 1;
    a.flags = flags;
    CHECK(file.query(a, user) == 0);
    return user.get<uint64_t>(kPoints);
  }
  int32_t timeline_wait(std::vector<uint32_t> h, std::vector<uint64_t> p, int64_t timeout, uint32_t flags, uint32_t* first = nullptr) {
    handles(h);
    points(p);
    us::SyncobjTimelineWait a{};
    a.handles = kData;
    a.points = kPoints;
    a.count_handles = static_cast<uint32_t>(h.size());
    a.timeout_nsec = static_cast<uint64_t>(timeout);
    a.flags = flags;
    a.first_signaled = 0x1234;
    const int32_t r = file.timeline_wait(&a, user);
    if (first) *first = a.first_signaled;
    return r;
  }
  int32_t wait(std::vector<uint32_t> h, int64_t timeout, uint32_t flags, uint32_t* first = nullptr) {
    handles(h);
    us::SyncobjWait a{};
    a.handles = kData;
    a.count_handles = static_cast<uint32_t>(h.size());
    a.timeout_nsec = timeout;
    a.flags = flags;
    a.first_signaled = 0x1234;
    const int32_t r = file.wait(&a, user);
    if (first) *first = a.first_signaled;
    return r;
  }
};

// ---------------------------------------------------------------- the chain model

void test_chain_model() {
  DmaArena arena(64ull << 20);
  IntelMemFenceReaper reaper;
  auto node = [&](FenceRef prev, FenceRef fence, uint64_t point) {
    FenceRef n = FenceRef::make(arena, arena, IntelMemDmaFence::ChainTag{}, &reaper);
    n->chain_init(std::move(prev), std::move(fence), point);
    return n;
  };
  FenceRef f1 = standalone(arena), f2 = standalone(arena), f3 = standalone(arena);
  FenceRef n1 = node(FenceRef(), f1, 1);
  FenceRef n2 = node(n1, f2, 2);
  FenceRef n3 = node(n2, f3, 5);
  CHECK(n1->kind() == IntelMemDmaFence::Kind::Chain && n1->seqno() == 1 && n1->prev_seqno() == 0);
  CHECK(n2->context() == n1->context() && n2->prev_seqno() == 1 && n3->context() == n1->context() && n3->prev_seqno() == 2);
  CHECK(!n3->signaled() && !n3->failed() && !n3->is_i915());
  // Lookups: 0 is the whole fence; above the newest is unsubmitted; otherwise the node whose range covers the point.
  FenceRef found;
  CHECK(IntelMemDmaFence::chain_find(n3, 0, &found) && found.get() == n3.get());
  CHECK(!IntelMemDmaFence::chain_find(n3, 6, &found));
  CHECK(IntelMemDmaFence::chain_find(n3, 5, &found) && found.get() == n3.get());
  CHECK(IntelMemDmaFence::chain_find(n3, 3, &found) && found.get() == n3.get());
  CHECK(IntelMemDmaFence::chain_find(n3, 2, &found) && found.get() == n2.get());
  CHECK(IntelMemDmaFence::chain_find(n3, 1, &found) && found.get() == n1.get());
  CHECK(!IntelMemDmaFence::chain_find(f1, 1, &found));   // a binary fence has no points
  CHECK(!IntelMemDmaFence::chain_find(FenceRef(), 1, &found));
  // A node signals when it and everything before it have.
  CHECK(f3->signal());
  CHECK(!n3->signaled());
  CHECK(f1->signal() && n1->signaled() && !n2->signaled());
  // Walking unlinks signalled nodes: n1 goes, so point 1 is now "collected" (null), and n2 stays (pending).
  CHECK(n2->chain_walk().get() == nullptr && n2->chain_prev().get() == nullptr);
  CHECK(IntelMemDmaFence::chain_find(n3, 1, &found) && !found);
  CHECK(f2->signal() && n3->signaled());
  // Out of order: a point at or below the last starts a new context and keeps the higher value.
  FenceRef n4 = node(n3, standalone(arena), 4);
  CHECK(n4->context() != n3->context() && n4->seqno() == 5 && n4->prev_seqno() == 0);
  CHECK(IntelMemDmaFence::chain_find(n4, 2, &found) && found.get() == n4.get());   // the walk stops at the context change
  // After an ordinary fence: a new context, prev_seqno 0, the point as given.
  FenceRef n5 = node(f1, standalone(arena), 3);
  CHECK(n5->context() != n4->context() && n5->seqno() == 3 && n5->prev_seqno() == 0);
  FenceRef pending = standalone(arena);
  FenceRef n6 = node(pending, standalone(arena), 1);
  CHECK(n6->chain_walk().get() == pending.get());   // the ordinary fence is pending: it stays
  CHECK(pending->signal() && n6->chain_walk().get() == nullptr);
}

void test_merge() {
  DmaArena arena(64ull << 20);
  IntelMemFenceReaper reaper;
  FenceTimeline engine, copy;
  auto request = [&](FenceTimeline& t) { return FenceRef::make(arena, arena, t, t.create(), 0); };
  FenceRef r1 = request(engine), r2 = request(engine), c1 = request(copy);
  FenceRef s = standalone(arena), done = IntelMemDmaFence::make_signaled(arena);
  CHECK(done->signaled() && !done->is_i915());
  // Requests of one timeline collapse to the latest; signalled fences and duplicates go.
  {
    const FenceRef in[] = {r1, r2, c1, s, s, done, FenceRef()};
    FenceRef m = IntelMemDmaFence::merge(arena, ArrayView<const FenceRef>(in));
    CHECK(m->kind() == IntelMemDmaFence::Kind::Array && m->members().count() == 3);
    bool has_r2 = false, has_r1 = false;
    for (const FenceRef& f : m->members()) {
      has_r2 |= f.get() == r2.get();
      has_r1 |= f.get() == r1.get();
    }
    CHECK(has_r2 && !has_r1);
  }
  // Nothing pending: a signalled fence. One: that fence.
  {
    const FenceRef in[] = {done};
    FenceRef m = IntelMemDmaFence::merge(arena, ArrayView<const FenceRef>(in));
    CHECK(m && m->signaled());
    const FenceRef one[] = {s};
    CHECK(IntelMemDmaFence::merge(arena, ArrayView<const FenceRef>(one)).get() == s.get());
  }
  // Arrays and chains are opened up, however deep.
  {
    FenceRef inner = FenceRef::make(arena, arena, IntelMemDmaFence::ArrayTag{});
    CHECK(inner->add_member(c1) && inner->add_member(s));
    FenceRef chain = FenceRef::make(arena, arena, IntelMemDmaFence::ChainTag{}, &reaper);
    chain->chain_init(FenceRef(), inner, 7);
    FenceRef chain2 = FenceRef::make(arena, arena, IntelMemDmaFence::ChainTag{}, &reaper);
    chain2->chain_init(chain, r1, 8);
    const FenceRef in[] = {chain2};
    FenceRef m = IntelMemDmaFence::merge(arena, ArrayView<const FenceRef>(in));
    CHECK(m->kind() == IntelMemDmaFence::Kind::Array && m->members().count() == 3);
    for (const FenceRef& f : m->members()) CHECK(f->kind() != IntelMemDmaFence::Kind::Array && f->kind() != IntelMemDmaFence::Kind::Chain);
  }
  engine.signal(r2->seqno());
  copy.signal(c1->seqno());
  CHECK(s->signal());
}

// A very long chain (and a fork) released from its newest node: the reaper frees it a node at a time, so no stack overflows.
void test_long_chain() {
  DmaArena arena(512ull << 20);
  IntelMemFenceReaper reaper;
  FenceRef pending = standalone(arena);
  FenceRef head;
  constexpr uint64_t kNodes = 200000;
  for (uint64_t i = 1; i <= kNodes; ++i) {
    FenceRef n = FenceRef::make(arena, arena, IntelMemDmaFence::ChainTag{}, &reaper);
    CHECK(n);
    if (!n) return;
    // Every node waits on the same pending fence, so nothing is ever unlinked.
    n->chain_init(head, pending, i);
    head = std::move(n);
  }
  CHECK(!head->signaled());
  // A fork in the middle: another node on top of an older one.
  FenceRef middle;
  CHECK(IntelMemDmaFence::chain_find(head, kNodes / 2, &middle) && middle && middle->seqno() == kNodes / 2);
  FenceRef fork = FenceRef::make(arena, arena, IntelMemDmaFence::ChainTag{}, &reaper);
  fork->chain_init(middle, standalone(arena), kNodes + 5);
  middle = FenceRef();
  head = FenceRef();   // frees the newer half through the reaper; the older half lives on behind the fork
  CHECK(!fork->signaled());
  CHECK(pending->signal());
  CHECK(!fork->signaled());   // its own fence is still pending
  fork = FenceRef();
}

// ---------------------------------------------------------------- create, destroy, handles

void test_create_destroy() {
  Rig r;
  us::SyncobjCreate c{};
  c.flags = 2;
  CHECK(r.file.create(&c) == -err::kInval);
  c.flags = 0;
  CHECK(r.file.create(&c) == 0 && c.handle == 1);
  CHECK(!r.obj(1)->fence());
  c.flags = sf::kCreateSignaled;
  CHECK(r.file.create(&c) == 0 && c.handle == 2);
  CHECK(r.obj(2)->fence() && r.obj(2)->fence()->signaled());
  CHECK(r.create() == 3);
  us::SyncobjDestroy d{};
  d.handle = 2;
  d.pad = 1;
  CHECK(r.file.destroy(d) == -err::kInval);
  d.pad = 0;
  CHECK(r.file.destroy(d) == 0);
  CHECK(r.file.destroy(d) == -err::kInval);   // unknown handle: EINVAL, not ENOENT
  CHECK(r.create() == 2);                     // the lowest free handle again
  CHECK(r.create() == 4);
  SharedPointer<IntelMemSyncObj> o;
  CHECK(r.file.lookup(99, &o) == -err::kNoEnt);
  CHECK(r.file.handle_count() == 4);
  FenceRef f;
  CHECK(r.file.find_fence(99, 0, false, &f) == -err::kNoEnt);
  CHECK(r.file.find_fence(1, 0, false, &f) == -err::kInval);   // unsubmitted
  CHECK(r.file.find_fence(r.create(true), 0, false, &f) == 0 && f->signaled());
}

// ---------------------------------------------------------------- handle_to_fd, fd_to_handle

void test_fds() {
  Rig r;
  const uint32_t h = r.create();
  us::SyncobjHandle a{};
  a.handle = h;
  a.pad = 1;
  CHECK(r.file.handle_to_fd(&a) == -err::kInval);
  a.pad = 0;
  a.flags = 4;
  CHECK(r.file.handle_to_fd(&a) == -err::kInval);
  // Opaque: point must be 0, an unknown handle is EINVAL; the fd names the object itself.
  a.flags = 0;
  a.point = 1;
  CHECK(r.file.handle_to_fd(&a) == -err::kInval);
  a.point = 0;
  a.handle = 77;
  CHECK(r.file.handle_to_fd(&a) == -err::kInval);
  a.handle = h;
  CHECK(r.file.handle_to_fd(&a) == 0 && a.fd >= 3);
  CHECK(r.files.object_at(a.fd).get() == r.obj(h).get());
  // The timeline flag alone also makes an opaque fd (point 0).
  a.flags = sf::kHandleToFdTimeline;
  CHECK(r.file.handle_to_fd(&a) == 0 && r.files.object_at(a.fd).get() == r.obj(h).get());
  a.point = 3;
  CHECK(r.file.handle_to_fd(&a) == -err::kInval);
  // Into another file: a new handle on the same object.
  us::SyncobjHandle b{};
  b.fd = a.fd;
  CHECK(r.other.fd_to_handle(&b) == 0 && b.handle == 1);
  SharedPointer<IntelMemSyncObj> o;
  CHECK(r.other.lookup(1, &o) == 0 && o.get() == r.obj(h).get());
  b.point = 1;
  CHECK(r.other.fd_to_handle(&b) == -err::kInval);
  b.point = 0;
  b.pad = 1;
  CHECK(r.other.fd_to_handle(&b) == -err::kInval);
  b.pad = 0;
  b.flags = 8;
  CHECK(r.other.fd_to_handle(&b) == -err::kInval);
  b.flags = 0;
  b.fd = 1000;
  CHECK(r.other.fd_to_handle(&b) == -err::kInval);   // not a sync-object fd
  // Destroying the first handle leaves the object to the other file.
  us::SyncobjDestroy d{};
  d.handle = h;
  CHECK(r.file.destroy(d) == 0 && o->fence().get() == nullptr);

  // Export a sync file: unsubmitted EINVAL, unknown ENOENT, and the descriptor is given back each time.
  const uint32_t t = r.create();
  us::SyncobjHandle e{};
  e.handle = t;
  e.flags = sf::kHandleToFdExportSyncFile;
  const int before = r.files.unreserved;
  CHECK(r.file.handle_to_fd(&e) == -err::kInval);
  e.handle = 55;
  CHECK(r.file.handle_to_fd(&e) == -err::kNoEnt);
  CHECK(r.files.unreserved == before + 2);
  // EMFILE comes before the lookup.
  r.files.reserve_error = -24;
  CHECK(r.file.handle_to_fd(&e) == -24);
  r.files.reserve_error = 0;
  e.handle = t;
  FenceRef f1 = standalone(r.arena), f2 = standalone(r.arena);
  r.add(t, f1, 1);
  r.add(t, f2, 2);
  e.flags = sf::kHandleToFdExportSyncFile | sf::kHandleToFdTimeline;
  e.point = 3;
  CHECK(r.file.handle_to_fd(&e) == -err::kInval);
  e.point = 1;
  CHECK(r.file.handle_to_fd(&e) == 0);
  SharedPointer<IntelMemSyncFile> sf1 = r.files.file_at(e.fd);
  CHECK(sf1 && sf1->fence()->seqno() == 1 && !sf1->fence()->signaled());
  // Without the timeline flag the point field is ignored: the whole fence.
  e.flags = sf::kHandleToFdExportSyncFile;
  e.point = 99;
  CHECK(r.file.handle_to_fd(&e) == 0 && r.files.file_at(e.fd)->fence()->seqno() == 2);
  // A collected point exports a signalled fence.
  CHECK(f1->signal());
  CHECK(r.query(t) == 1);   // (the query walks the chain: point 1 is unlinked)
  e.flags = sf::kHandleToFdExportSyncFile | sf::kHandleToFdTimeline;
  e.point = 1;
  CHECK(r.file.handle_to_fd(&e) == 0 && r.files.file_at(e.fd)->fence()->signaled());

  // Import a sync file: into the whole fence, or as a timeline point.
  FenceRef g = standalone(r.arena);
  const int32_t sync_fd = r.files.add_sync_file(g);
  us::SyncobjHandle i{};
  i.flags = sf::kFdToHandleImportSyncFile;
  i.fd = 999;
  i.handle = t;
  CHECK(r.file.fd_to_handle(&i) == -err::kInval);   // not a sync file
  i.fd = sync_fd;
  i.handle = 88;
  CHECK(r.file.fd_to_handle(&i) == -err::kNoEnt);
  i.handle = t;
  i.flags = sf::kFdToHandleImportSyncFile | sf::kFdToHandleTimeline;
  i.point = 10;
  CHECK(r.file.fd_to_handle(&i) == 0);
  CHECK(r.query(t, sf::kQueryLastSubmitted) == 10);
  FenceRef at10;
  CHECK(r.file.find_fence(t, 10, false, &at10) == 0 && at10->chain_fence().get() == g.get());
  i.flags = sf::kFdToHandleImportSyncFile;   // no timeline flag: replaces
  CHECK(r.file.fd_to_handle(&i) == 0 && r.obj(t)->fence().get() == g.get());
  CHECK(r.query(t) == 0);   // a binary fence has no points
}

// ---------------------------------------------------------------- reset, signal, timeline signal, query

void test_arrays() {
  Rig r;
  const uint32_t a = r.create(), b = r.create(true);
  us::SyncobjArray arr{};
  arr.handles = kData;
  arr.count_handles = 2;
  r.handles({a, b});
  arr.pad = 1;
  CHECK(r.file.reset(arr, r.user) == -err::kInval && r.file.signal(arr, r.user) == -err::kInval);
  arr.pad = 0;
  arr.count_handles = 0;
  CHECK(r.file.reset(arr, r.user) == -err::kInval && r.file.signal(arr, r.user) == -err::kInval);
  arr.count_handles = kSyncobjMaxHandles + 1;
  CHECK(r.file.reset(arr, r.user) == -err::kInval);
  arr.count_handles = 2;
  arr.handles = 0x900000;   // unmapped
  CHECK(r.file.reset(arr, r.user) == -err::kFault);
  arr.handles = kData;
  r.handles({a, 77});
  CHECK(r.file.signal(arr, r.user) == -err::kNoEnt && !r.obj(a)->fence());   // nothing done
  r.handles({a, b});
  CHECK(r.file.signal(arr, r.user) == 0 && r.obj(a)->fence()->signaled() && r.obj(b)->fence()->signaled());
  CHECK(r.file.reset(arr, r.user) == 0 && !r.obj(a)->fence() && !r.obj(b)->fence());

  // Timeline signal: flags EINVAL, count 0 EINVAL, points null = 0, unreadable points EFAULT.
  us::SyncobjTimelineArray t{};
  t.handles = kData;
  t.points = kPoints;
  t.count_handles = 2;
  t.flags = 1;
  CHECK(r.file.timeline_signal(t, r.user) == -err::kInval);
  t.flags = 0;
  t.count_handles = 0;
  CHECK(r.file.timeline_signal(t, r.user) == -err::kInval);
  t.count_handles = 2;
  t.points = 0x900000;
  CHECK(r.file.timeline_signal(t, r.user) == -err::kFault && !r.obj(a)->fence());
  t.points = kPoints;
  r.points({3, 7});
  CHECK(r.file.timeline_signal(t, r.user) == 0);
  CHECK(r.query(a) == 3 && r.query(b) == 7 && r.query(b, sf::kQueryLastSubmitted) == 7);
  t.points = 0;
  r.handles({a});
  t.count_handles = 1;
  CHECK(r.file.timeline_signal(t, r.user) == 0);   // point 0 (out of order: a new context of value 3)
  CHECK(r.obj(a)->fence()->seqno() == 3);

  // Query: the highest point that has signalled, with a pending one in the middle.
  const uint32_t q = r.create();
  FenceRef p1 = standalone(r.arena), p2 = standalone(r.arena), p3 = standalone(r.arena);
  r.add(q, p1, 1);
  r.add(q, p2, 5);
  r.add(q, p3, 9);
  CHECK(r.query(q) == 0 && r.query(q, sf::kQueryLastSubmitted) == 9);
  CHECK(p1->signal() && r.query(q) == 1);
  CHECK(p3->signal() && r.query(q) == 1);   // 5 is still pending
  CHECK(p2->signal() && r.query(q) == 9);
  // An out-of-order point hides the timeline from the query (it is in a context of its own).
  FenceRef p4 = standalone(r.arena);
  r.add(q, p4, 4);
  CHECK(r.query(q) == 0 && r.query(q, sf::kQueryLastSubmitted) == 9);
  CHECK(p4->signal() && r.query(q) == 9);
  // Query errors: flags, count 0, unknown handle, unwritable points.
  us::SyncobjTimelineArray qa{};
  qa.handles = kData;
  qa.points = kPoints;
  qa.count_handles = 1;
  r.handles({q});
  qa.flags = 2;
  CHECK(r.file.query(qa, r.user) == -err::kInval);
  qa.flags = 0;
  qa.count_handles = 0;
  CHECK(r.file.query(qa, r.user) == -err::kInval);
  qa.count_handles = 1;
  r.user.set_writable(kPoints, false);
  CHECK(r.file.query(qa, r.user) == -err::kFault);
  r.user.set_writable(kPoints, true);
  qa.points = 0;
  CHECK(r.file.query(qa, r.user) == -err::kFault);
  r.handles({1234});
  qa.points = kPoints;
  CHECK(r.file.query(qa, r.user) == -err::kNoEnt);
}

// ---------------------------------------------------------------- transfer

void test_transfer() {
  Rig r;
  const uint32_t src = r.create(), dst = r.create();
  FenceRef f1 = standalone(r.arena), f2 = standalone(r.arena);
  r.add(src, f1, 1);
  r.add(src, f2, 2);
  us::SyncobjTransfer t{};
  t.src_handle = src;
  t.dst_handle = dst;
  t.src_point = 2;
  t.pad = 1;
  CHECK(r.file.transfer(t) == -err::kInval);
  t.pad = 0;
  t.dst_handle = 50;
  t.flags = 4;
  CHECK(r.file.transfer(t) == -err::kNoEnt);   // the destination is looked up before the flags
  t.dst_handle = dst;
  CHECK(r.file.transfer(t) == -err::kInval);
  t.flags = 0;
  t.src_handle = 51;
  CHECK(r.file.transfer(t) == -err::kNoEnt);
  t.src_handle = src;
  t.src_point = 3;
  CHECK(r.file.transfer(t) == -err::kInval);   // unsubmitted
  // To binary: the chain node itself.
  t.src_point = 2;
  CHECK(r.file.transfer(t) == 0 && r.obj(dst)->fence()->seqno() == 2 &&
        r.obj(dst)->fence()->kind() == IntelMemDmaFence::Kind::Chain);
  // To a timeline point: flattened into one fence (both points pending here).
  const uint32_t tl = r.create();
  t.dst_handle = tl;
  t.dst_point = 4;
  CHECK(r.file.transfer(t) == 0);
  FenceRef at4;
  CHECK(r.file.find_fence(tl, 4, false, &at4) == 0);
  CHECK(at4->chain_fence()->kind() == IntelMemDmaFence::Kind::Array && at4->chain_fence()->members().count() == 2);
  // Wait for submit: the source point appears while the call waits.
  t.src_point = 6;
  t.dst_point = 0;
  t.dst_handle = dst;
  t.flags = sf::kWaitForSubmit;
  FenceRef f6 = standalone(r.arena);
  r.waiter.hook = [&] { r.add(src, f6, 6); };
  CHECK(r.file.transfer(t) == 0 && r.obj(dst)->fence()->seqno() == 6);
  // ... or does not, for 5 seconds: ETIME.
  t.src_point = 7;
  r.waiter.timeouts.clear();
  CHECK(r.file.transfer(t) == -err::kTime);
  CHECK(r.waiter.timeouts.size() == 1 && r.waiter.timeouts[0] == kSyncobjSubmitWaitNs);
  r.waiter.interrupt = true;
  CHECK(r.file.transfer(t) == -err::kRestartSys);
  CHECK(r.obj(src)->pending_waiters() == 0);
}

// ---------------------------------------------------------------- waits

void test_wait() {
  Rig r;
  const uint32_t a = r.create(), b = r.create(), c = r.create(true);
  uint32_t first = 0;
  // Flags; count 0 succeeds at once; wait-for-available is not a WAIT flag.
  CHECK(r.wait({a}, 0, 16) == -err::kInval);
  CHECK(r.wait({a}, 0, sf::kWaitAvailable) == -err::kInval);
  {
    us::SyncobjWait w{};
    w.handles = 0x900000;
    CHECK(r.file.wait(&w, r.user) == 0);
  }
  // Unsubmitted without wait-for-submit: EINVAL at once, even when another entry is ready.
  CHECK(r.wait({c, a}, 0, 0) == -err::kInval);
  CHECK(r.wait({a, 77}, 0, 0) == -err::kNoEnt);
  // Poll: done entries answer at once.
  CHECK(r.wait({c}, 0, 0, &first) == 0 && first == 0);
  FenceRef fa = standalone(r.arena), fb = standalone(r.arena);
  r.device.replace_fence(*r.obj(a), fa);
  r.device.replace_fence(*r.obj(b), fb);
  CHECK(r.wait({a, c}, 0, 0, &first) == 0 && first == 1);
  CHECK(r.wait({a, c}, 0, sf::kWaitAll) == -err::kTime);   // a poll that finds a pending entry
  CHECK(r.wait({a, b}, -5, 0) == -err::kTime);             // a negative time polls
  // An absolute time: the wait sleeps for what is left of it, on the one fence.
  r.waiter.timeouts.clear();
  CHECK(r.wait({a}, static_cast<int64_t>(r.waiter.now + 2000000), 0) == -err::kTime);
  CHECK(r.waiter.timeouts.size() == 1 && r.waiter.timeouts[0] == 2000000);
  r.waiter.timeouts.clear();
  CHECK(r.wait({a}, static_cast<int64_t>(r.waiter.now - 1), 0) == -err::kTime && r.waiter.timeouts.empty());
  // Any of several: slices of a tick, looking at all between them.
  r.waiter.timeouts.clear();
  r.waiter.hook = [&] { CHECK(fb->signal()); };
  CHECK(r.wait({a, b}, static_cast<int64_t>(r.waiter.now + 100000000), 0, &first) == 0 && first == 1);
  CHECK(r.waiter.timeouts.size() == 1 && r.waiter.timeouts[0] == r.waiter.tick);
  // All: each fence for the whole time left; first_signaled is the first that was done at the start (or ~0).
  r.waiter.timeouts.clear();
  r.waiter.hook = [&] { CHECK(fa->signal()); };
  CHECK(r.wait({a, b}, static_cast<int64_t>(r.waiter.now + 100000000), sf::kWaitAll, &first) == 0 && first == 1);
  CHECK(r.waiter.timeouts.size() == 1 && r.waiter.timeouts[0] == 100000000);
  FenceRef fd1 = standalone(r.arena), fd2 = standalone(r.arena);
  r.device.replace_fence(*r.obj(a), fd1);
  r.device.replace_fence(*r.obj(b), fd2);
  r.waiter.hook = [&] { CHECK(fd1->signal() && fd2->signal()); };
  CHECK(r.wait({a, b}, static_cast<int64_t>(r.waiter.now + 100000000), sf::kWaitAll, &first) == 0 && first == ~0u);
  // Signals end the wait with ERESTARTSYS.
  FenceRef fi = standalone(r.arena);
  r.device.replace_fence(*r.obj(a), fi);
  r.waiter.interrupt = true;
  CHECK(r.wait({a}, static_cast<int64_t>(r.waiter.now + 100000000), 0) == -err::kRestartSys);

  // Wait for submit: an unsubmitted entry waits for its fence, then for it to signal.
  const uint32_t s = r.create();
  FenceRef fs = standalone(r.arena);
  r.waiter.hook = [&] {
    r.device.replace_fence(*r.obj(s), fs);
    r.waiter.hook = [&] { CHECK(fs->signal()); };
  };
  CHECK(r.wait({s}, static_cast<int64_t>(r.waiter.now + 100000000), sf::kWaitForSubmit, &first) == 0 && first == 0);
  CHECK(r.obj(s)->pending_waiters() == 0);
  // ... and times out when nothing comes, unregistering its waiter.
  const uint32_t n = r.create();
  CHECK(r.wait({n}, static_cast<int64_t>(r.waiter.now + 1000), sf::kWaitForSubmit) == -err::kTime);
  CHECK(r.obj(n)->pending_waiters() == 0);
  // A fence installed and reset again within one sleep still counts (the waiter captured it).
  FenceRef gone = IntelMemDmaFence::make_signaled(r.arena);
  r.waiter.hook = [&] {
    r.device.replace_fence(*r.obj(n), gone);
    r.device.replace_fence(*r.obj(n), FenceRef());
  };
  CHECK(r.wait({n}, static_cast<int64_t>(r.waiter.now + 1000000), sf::kWaitForSubmit) == 0);

  // Timeline waits: points, wait-for-available, unsubmitted points.
  const uint32_t t = r.create();
  FenceRef t1 = standalone(r.arena), t2 = standalone(r.arena);
  r.add(t, t1, 1);
  r.add(t, t2, 2);
  CHECK(r.timeline_wait({t}, {3}, 0, 0) == -err::kInval);
  CHECK(r.timeline_wait({t}, {2}, 0, 0) == -err::kTime);
  CHECK(r.timeline_wait({t}, {2}, 0, sf::kWaitAvailable, &first) == 0 && first == 0);
  CHECK(r.timeline_wait({t}, {3}, 0, sf::kWaitAvailable) == -err::kTime);   // unsubmitted: waits (a poll here)
  CHECK(r.timeline_wait({t}, {1}, 0, 32) == -err::kInval);
  CHECK(t1->signal() && r.timeline_wait({t, t}, {2, 1}, 0, 0, &first) == 0 && first == 1);
  // Wait-for-available with a point submitted during the wait (by a timeline signal of another file's handle).
  r.waiter.hook = [&] { r.add(t, standalone(r.arena), 5); };
  CHECK(r.timeline_wait({t}, {4}, static_cast<int64_t>(r.waiter.now + 100000000), sf::kWaitAvailable, &first) == 0 && first == 0);
  // Unreadable points: EFAULT; a null points array waits on point 0 (the whole fence).
  {
    r.handles({t});
    us::SyncobjTimelineWait w{};
    w.handles = kData;
    w.points = 0x900000;
    w.count_handles = 1;
    CHECK(r.file.timeline_wait(&w, r.user) == -err::kFault);
    w.points = 0;
    w.flags = sf::kWaitAvailable;
    CHECK(r.file.timeline_wait(&w, r.user) == 0);
  }
  CHECK(t2->signal());
}

// ---------------------------------------------------------------- eventfd

void test_eventfd() {
  Rig r;
  const uint32_t t = r.create();
  const int32_t ev = r.files.make_eventfd();
  us::SyncobjEventfd e{};
  e.handle = t;
  e.fd = static_cast<uint32_t>(ev);
  e.point = 2;
  e.flags = 1;
  CHECK(r.file.eventfd(e) == -err::kInval);
  e.flags = 0;
  e.pad = 1;
  CHECK(r.file.eventfd(e) == -err::kInval);
  e.pad = 0;
  e.handle = 99;
  CHECK(r.file.eventfd(e) == -err::kNoEnt);
  e.handle = t;
  e.fd = 200;
  CHECK(r.file.eventfd(e) == -9);   // EBADF from the eventfd lookup
  e.fd = static_cast<uint32_t>(ev);
  r.files.watch_oom = true;
  CHECK(r.file.eventfd(e) == -err::kNoMem);
  r.files.watch_oom = false;
  // Signal mode: armed when the point is submitted, counted when it signals.
  CHECK(r.file.eventfd(e) == 0 && r.files.eventfd_count(ev) == 0);
  // Available mode on the same point.
  us::SyncobjEventfd avail = e;
  avail.flags = sf::kWaitAvailable;
  CHECK(r.file.eventfd(avail) == 0 && r.files.eventfd_count(ev) == 0);
  FenceRef f1 = standalone(r.arena);
  r.add(t, f1, 1);
  CHECK(r.files.eventfd_count(ev) == 0 && r.files.armed() == 0);   // point 2 is not there yet
  FenceRef f2 = standalone(r.arena);
  r.add(t, f2, 2);
  CHECK(r.files.eventfd_count(ev) == 1 && r.files.armed() == 1);   // available fired; the other is armed
  r.files.poll_watches();
  CHECK(r.files.eventfd_count(ev) == 1);
  CHECK(f1->signal() && f2->signal());
  r.files.poll_watches();
  CHECK(r.files.eventfd_count(ev) == 2 && r.files.armed() == 0);
  // Already signalled: fires at once.
  CHECK(r.file.eventfd(e) == 0 && r.files.eventfd_count(ev) == 3);
  // A collected point (unlinked by a walk) fires at once too.
  r.add(t, standalone(r.arena), 3);
  e.point = 1;
  CHECK(r.file.eventfd(e) == 0 && r.files.eventfd_count(ev) == 4);
}

// ---------------------------------------------------------------- sync files and dma-buf

class FakeReservation final : public IIntelMemReservation {
 public:
  explicit FakeReservation(DmaArena& arena) : arena_(arena) {}
  bool pending_fences(bool all, List<FenceRef>* out) override {
    if (oom) return false;
    for (auto& [fence, write] : fences)
      if ((all || write) && !fence->signaled() && !out->push_back(fence)) return false;
    return true;
  }
  bool reserve_fences(uint32_t count) override {
    reserved += count;
    return !reserve_oom;
  }
  bool add_fence(const FenceRef& fence, bool write) override {
    fences.push_back({fence, write});
    return true;
  }
  std::vector<std::pair<FenceRef, bool>> fences;
  bool oom = false, reserve_oom = false;
  uint32_t reserved = 0;

 private:
  DmaArena& arena_;
};

void test_sync_files() {
  Rig r;
  FenceRef f1 = standalone(r.arena), f2 = standalone(r.arena);
  const int32_t fd1 = r.files.add_sync_file(f1), fd2 = r.files.add_sync_file(f2);
  SharedPointer<IntelMemSyncFile> file1 = r.files.file_at(fd1);
  us::SyncMergeData m{};
  memcpy(m.name, "0123456789012345678901234567890123", 32);   // no terminator: the last byte is forced to 0
  m.fd2 = static_cast<uint32_t>(fd2);
  m.flags = 1;
  CHECK(r.device.sync_merge(*file1, &m) == -err::kInval);
  m.flags = 0;
  m.pad = 1;
  CHECK(r.device.sync_merge(*file1, &m) == -err::kInval);
  m.pad = 0;
  m.fd2 = 500;
  CHECK(r.device.sync_merge(*file1, &m) == -err::kNoEnt);
  m.fd2 = static_cast<uint32_t>(fd2);
  r.files.reserve_error = -24;
  CHECK(r.device.sync_merge(*file1, &m) == -24);
  r.files.reserve_error = 0;
  const size_t open = r.files.open_count();
  CHECK(r.device.sync_merge(*file1, &m) == 0 && r.files.open_count() == open + 1);
  SharedPointer<IntelMemSyncFile> merged = r.files.file_at(static_cast<int32_t>(m.fence));
  CHECK(merged && merged->fence()->kind() == IntelMemDmaFence::Kind::Array && !merged->fence()->signaled());
  CHECK(merged->name()[30] == '0' && merged->name()[31] == 0 && m.name[31] == 0);
  CHECK(f1->signal() && !merged->fence()->signaled() && f2->signal() && merged->fence()->signaled());
  // Merging a file with itself, and signalled fences: a signalled result.
  m.fd2 = static_cast<uint32_t>(fd1);
  CHECK(r.device.sync_merge(*file1, &m) == 0 && r.files.file_at(static_cast<int32_t>(m.fence))->fence()->signaled());

  // dma-buf export: flags; write waits for everything, read only for the writers; none pending: signalled.
  FakeReservation resv(r.arena);
  FenceRef reader = standalone(r.arena), writer = standalone(r.arena);
  resv.fences = {{reader, false}, {writer, true}};
  us::DmaBufExportSyncFile ex{};
  ex.flags = 0;
  CHECK(r.device.dma_buf_export_sync_file(resv, &ex) == -err::kInval);
  ex.flags = 4 | sf::kDmaBufSyncRead;
  CHECK(r.device.dma_buf_export_sync_file(resv, &ex) == -err::kInval);
  ex.flags = sf::kDmaBufSyncWrite;
  CHECK(r.device.dma_buf_export_sync_file(resv, &ex) == 0);
  FenceRef exported = r.files.file_at(static_cast<int32_t>(ex.fd))->fence();
  CHECK(exported->kind() == IntelMemDmaFence::Kind::Array && exported->members().count() == 2);
  ex.flags = sf::kDmaBufSyncRead;
  CHECK(r.device.dma_buf_export_sync_file(resv, &ex) == 0 && r.files.file_at(static_cast<int32_t>(ex.fd))->fence().get() == writer.get());
  resv.oom = true;
  const int before = r.files.unreserved;
  CHECK(r.device.dma_buf_export_sync_file(resv, &ex) == -err::kNoMem && r.files.unreserved == before + 1);
  resv.oom = false;
  CHECK(reader->signal() && writer->signal());
  ex.flags = sf::kDmaBufSyncRead | sf::kDmaBufSyncWrite;
  CHECK(r.device.dma_buf_export_sync_file(resv, &ex) == 0 && r.files.file_at(static_cast<int32_t>(ex.fd))->fence()->signaled());

  // dma-buf import: flags, not a sync file EINVAL; each component added (write or read); nothing replaced; all-or-none.
  resv.fences.clear();
  FenceRef c1 = standalone(r.arena), c2 = standalone(r.arena), old = standalone(r.arena);
  resv.fences.push_back({old, true});
  FenceRef both = FenceRef::make(r.arena, r.arena, IntelMemDmaFence::ArrayTag{});
  CHECK(both->add_member(c1) && both->add_member(c2));
  const int32_t bfd = r.files.add_sync_file(both);
  us::DmaBufImportSyncFile im{};
  im.fd = static_cast<uint32_t>(bfd);
  CHECK(r.device.dma_buf_import_sync_file(resv, im) == -err::kInval);
  im.flags = sf::kDmaBufSyncWrite;
  im.fd = 700;
  CHECK(r.device.dma_buf_import_sync_file(resv, im) == -err::kInval);
  im.fd = static_cast<uint32_t>(bfd);
  resv.reserve_oom = true;
  CHECK(r.device.dma_buf_import_sync_file(resv, im) == -err::kNoMem && resv.fences.size() == 1);
  resv.reserve_oom = false;
  CHECK(r.device.dma_buf_import_sync_file(resv, im) == 0 && resv.fences.size() == 3 && resv.reserved == 4);
  CHECK(resv.fences[1].second && resv.fences[2].second && resv.fences[0].first.get() == old.get());
  im.flags = sf::kDmaBufSyncRead;
  CHECK(r.device.dma_buf_import_sync_file(resv, im) == 0 && resv.fences.size() == 5 && !resv.fences[4].second);
  CHECK(c1->signal() && c2->signal() && old->signal());
  // A signalled sync file adds nothing.
  CHECK(r.device.dma_buf_import_sync_file(resv, im) == 0 && resv.fences.size() == 5);
  // export_sync_file for the submission paths.
  int32_t out_fd = -1;
  CHECK(r.device.export_sync_file(c1, &out_fd) == 0 && r.files.file_at(out_fd)->fence().get() == c1.get());
}

// ---------------------------------------------------------------- faults at every access

void test_faults() {
  Rig r;
  const uint32_t a = r.create(true), b = r.create(true);
  for (int64_t n = 0; n < 4; ++n) {
    r.handles({a, b});
    r.points({1, 1});
    us::SyncobjTimelineArray t{};
    t.handles = kData;
    t.points = kPoints;
    t.count_handles = 2;
    r.user.fail_after(n);
    const int32_t res = r.file.timeline_signal(t, r.user);
    r.user.fail_after(-1);
    CHECK(res == (n < 2 ? -err::kFault : 0));
    r.user.fail_after(n);
    const int32_t q = r.file.query(t, r.user);
    r.user.fail_after(-1);
    CHECK(q == (n < 3 ? -err::kFault : 0));
  }
}

// ---------------------------------------------------------------- threads, real time

class RealTime final : public hardware::driver::ITimeSource {
 public:
  uint64_t now_us() const override {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

void test_threads() {
  DmaArena arena(256ull << 20);
  RealTime time;
  IntelMemKernelFenceWaiter waiter(time, 1000);
  FakeIntelMemSyncFiles files(arena);
  FakeIntelMemUser user;
  user.map(kData, 0x10000);
  user.map(kPoints, 0x10000);
  IntelMemSyncObjects device(waiter, files, arena);
  IntelMemSyncObjFile file(device, arena);
  constexpr uint32_t kObjects = 4;
  constexpr uint64_t kPointsEach = 200;
  uint32_t handles[kObjects];
  for (uint32_t& h : handles) {
    us::SyncobjCreate c{};
    CHECK(file.create(&c) == 0);
    h = c.handle;
  }
  FenceTimeline engine;
  std::atomic<bool> stop{false};
  // A "GPU" that completes requests; submitters that add timeline points; waiters that wait for each point to be submitted and done.
  std::thread gpu([&] {
    while (!stop.load()) {
      engine.signal(engine.last_created());
      std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
  });
  std::vector<std::thread> threads;
  for (uint32_t i = 0; i < kObjects; ++i) {
    threads.emplace_back([&, i] {
      SharedPointer<IntelMemSyncObj> o;
      CHECK(file.lookup(handles[i], &o) == 0);
      for (uint64_t p = 1; p <= kPointsEach; ++p) {
        FenceRef req = FenceRef::make(arena, arena, engine, engine.create(), 0);
        FenceRef node = device.new_chain_node();
        CHECK(req && node);
        device.add_point(*o, node, req, p);
        if (p % 16 == 0) std::this_thread::sleep_for(std::chrono::microseconds(100));
      }
    });
    threads.emplace_back([&, i] {
      for (uint64_t p = 1; p <= kPointsEach; p += 7) {
        FenceRef f;
        SharedPointer<IntelMemSyncObj> o;
        CHECK(file.lookup(handles[i], &o) == 0);
        CHECK(device.find_fence(*o, p, true, 5000000000ull, &f) == 0);
        CHECK(f && waiter.wait(*f, 5000000000ull) == IIntelMemFenceWaiter::Result::Signaled);
      }
    });
  }
  // A wait for all of them at their last point, with wait-for-submit, while they are being submitted.
  threads.emplace_back([&] {
    std::vector<uint32_t> h(handles, handles + kObjects);
    std::vector<uint64_t> p(kObjects, kPointsEach);
    FakeIntelMemUser u2;
    u2.map(kData, 0x1000);
    u2.map(kPoints, 0x1000);
    CHECK(u2.poke(kData, h.data(), h.size() * 4) && u2.poke(kPoints, p.data(), p.size() * 8));
    us::SyncobjTimelineWait w{};
    w.handles = kData;
    w.points = kPoints;
    w.count_handles = kObjects;
    w.flags = sf::kWaitAll | sf::kWaitForSubmit;
    w.timeout_nsec = waiter.now_ns() + 20000000000ull;
    CHECK(file.timeline_wait(&w, u2) == 0);
  });
  for (std::thread& t : threads) t.join();
  stop = true;
  gpu.join();
  engine.signal(engine.last_created());
  for (uint32_t h : handles) {
    us::SyncobjTimelineArray q{};
    CHECK(user.poke(kData, &h, 4));
    q.handles = kData;
    q.points = kPoints;
    q.count_handles = 1;
    CHECK(file.query(q, user) == 0 && user.get<uint64_t>(kPoints) == kPointsEach);
  }
}

}  // namespace

int main() {
  test_chain_model();
  test_merge();
  test_long_chain();
  test_create_destroy();
  test_fds();
  test_arrays();
  test_transfer();
  test_wait();
  test_eventfd();
  test_sync_files();
  test_faults();
  test_threads();
  if (g_failed) {
    printf("IntelMemSyncObjTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemSyncObjTest: all passed\n");
  return 0;
}
