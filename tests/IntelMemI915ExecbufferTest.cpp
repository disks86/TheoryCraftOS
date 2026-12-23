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

// Host test of the i915 execbuffer front end (MemoryAndSubmission.md 17.1 steps 1 to 5 and 7, IoctlSemantics 1.15): the argument
// checks in order, the secure bit per generation, the fence array and timeline-fence extension, the input and output sync files, the
// context and engine selection (legacy selectors, the BSD sub-selector, engine maps, parallel contexts), every per-object rule,
// relocations (32 and 64 bit, signed deltas, presumed offsets, LUT and handle lookup, the domain rules), offsets written back, the
// signals at the end, faults at every user access, and bit flips of a valid call.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelMemBind.hpp"
#include "FakeIntelMemGem.hpp"
#include "FakeIntelMemSubmit.hpp"
#include "FakeIntelMemSync.hpp"
#include "FakeIntelMemUser.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Execbuffer.hpp"

using namespace hardware::intel_mem;
namespace u = hardware::intel_mem::uapi_i915;
using drivertest::DmaArena;
using drivertest::FakeIntelMemBindBackend;
using drivertest::FakeIntelMemGemBackend;
using drivertest::FakeIntelMemSubmission;
using drivertest::FakeIntelMemSyncFiles;
using drivertest::FakeIntelMemUser;
using drivertest::FakeIntelMemWaiter;
using hardware::driver::FenceTimeline;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBuf = 0x10000;
constexpr uint64_t kRelocs = 0x20000;
constexpr uint64_t kFences = 0x30000;
constexpr uint64_t kExt = 0x40000;
constexpr uint64_t kArgs = 0x50000;
constexpr uint64_t kValues = 0x60000;
constexpr uint16_t R = 0, C = 1, V = 2, VE = 3;

using FenceRef = SharedPointer<IntelMemDmaFence>;

class FakeVmBackend final : public IIntelMemI915VmBackend {
 public:
  int32_t create_vm(uint64_t* token, uint64_t* total) override {
    *token = ++next;
    *total = vm_total;
    return 0;
  }
  void destroy_vm(uint64_t) override {}
  uint64_t next = 0;
  uint64_t vm_total = 1ull << 48;
};

I915DeviceFacts facts_for(Platform p, bool two_video = true, bool vebox = true) {
  I915DeviceFacts f = make_i915_facts(make_device(p), 0x1234);
  CHECK(f.add_engine(I915EngineClass::Render, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Copy, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Video, 0, true, 0));
  if (two_video) CHECK(f.add_engine(I915EngineClass::Video, 0, true, 1));
  if (vebox) CHECK(f.add_engine(I915EngineClass::VideoEnhance, 0, true, 0));
  return f;
}

I915GemConfig gem_config() {
  I915GemConfig c;
  c.has_aperture = true;
  c.cpu_pat = true;
  return c;
}

struct Rig {
  explicit Rig(const I915DeviceFacts& f)
      : facts(f), config(gem_config()), gem(facts, config, backend, waiter, arena), bindings(gem, bind, waiter, arena),
        objects(gem, arena), contexts(facts, device, vms, arena, 4ull << 30), files(arena), sync(waiter, files, arena),
        syncobjs(sync, arena), eb(facts, device, contexts, gem, objects, sync, syncobjs, bindings, arena) {
    gem.set_observer(&bindings);
    user.map(kBuf, 0x4000);
    user.map(kRelocs, 0x4000);
    user.map(kFences, 0x1000);
    user.map(kExt, 0x1000);
    user.map(kArgs, 0x1000);
    user.map(kValues, 0x1000);
    CHECK(contexts.open() == 0);
  }
  I915DeviceFacts facts;
  I915GemConfig config;
  DmaArena arena{64ull << 20};
  FakeIntelMemGemBackend backend;
  FakeIntelMemWaiter waiter;
  FakeIntelMemUser user;
  FakeIntelMemBindBackend bind;
  IntelMemI915Gem gem;
  IntelMemI915Bindings bindings;
  IntelMemI915GemFile objects;
  IntelMemI915DeviceState device;
  FakeVmBackend vms;
  IntelMemI915File contexts;
  FakeIntelMemSyncFiles files;
  IntelMemSyncObjects sync;
  IntelMemSyncObjFile syncobjs;
  IntelMemI915Execbuffer eb;
  IntelMemCaller caller{};

  uint32_t create(uint64_t size = 8192) {
    u::I915GemCreate a{};
    a.size = size;
    CHECK(objects.create(&a) == 0);
    return a.handle;
  }
  SharedPointer<IntelMemI915Object> obj(uint32_t handle) {
    SharedPointer<IntelMemI915Object> o;
    CHECK(objects.lookup(handle, &o) == 0);
    return o;
  }
  void put_objects(const std::vector<u::I915GemExecObject2>& list) {
    for (size_t i = 0; i < list.size(); ++i) CHECK(user.put(kBuf + 56 * i, list[i]));
  }
  // One exec object for `handle`.
  static u::I915GemExecObject2 entry(uint32_t handle, uint64_t flags = 0) {
    u::I915GemExecObject2 e{};
    e.handle = handle;
    e.flags = flags;
    return e;
  }
  u::I915GemExecbuffer2 args(uint32_t count, uint64_t flags = 0) {
    u::I915GemExecbuffer2 a{};
    a.buffers_ptr = kBuf;
    a.buffer_count = count;
    a.flags = flags;
    return a;
  }
  int32_t run(const u::I915GemExecbuffer2& a, I915ExecPlan* plan = nullptr, const IntelMemCaller* who = nullptr) {
    if (plan) return eb.prepare(a, who ? *who : caller, user, plan);
    I915ExecPlan local(arena);
    return eb.prepare(a, who ? *who : caller, user, &local);
  }
  // One batch object and a call that runs it.
  int32_t simple(uint64_t flags, I915ExecPlan* plan = nullptr) {
    put_objects({entry(create())});
    return run(args(1, flags), plan);
  }
  uint32_t syncobj(bool signaled) {
    uapi_sync::SyncobjCreate a{};
    a.flags = signaled ? syncobj_flags::kCreateSignaled : 0;
    CHECK(syncobjs.create(&a) == 0);
    return a.handle;
  }
  SharedPointer<IntelMemSyncObj> sobj(uint32_t handle) {
    SharedPointer<IntelMemSyncObj> o;
    CHECK(syncobjs.lookup(handle, &o) == 0);
    return o;
  }
  FenceRef standalone() { return SharedPointer<IntelMemDmaFence>::make(arena, arena, true); }
  void add_point(uint32_t handle, FenceRef fence, uint64_t point) {
    FenceRef node = sync.new_chain_node();
    CHECK(node);
    sync.add_point(*sobj(handle), node, fence, point);
  }
  int32_t set_engines(uint32_t ctx, uint64_t extensions, std::vector<std::pair<uint16_t, uint16_t>> list) {
    CHECK(user.put(kArgs, extensions));
    for (size_t i = 0; i < list.size(); ++i) CHECK(user.put(kArgs + 8 + 4 * i, u::I915EngineClassInstance{list[i].first, list[i].second}));
    u::I915GemContextParam p{};
    p.ctx_id = ctx;
    p.param = u::kI915ContextParamEngines;
    p.value = kArgs;
    p.size = static_cast<uint32_t>(8 + 4 * list.size());
    return contexts.context_setparam(&p, caller, user);
  }
  uint32_t new_context() {
    u::I915GemContextCreateExt a{};
    CHECK(contexts.context_create(&a, caller, user) == 0);
    return a.ctx_id;
  }
  // The object's bytes at `offset`.
  uint64_t read64(uint32_t handle, uint64_t offset) {
    uint8_t b[8] = {};
    CHECK(gem.read_kernel(*obj(handle), offset, ByteView(b, 8)) == 0);
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | b[i];
    return v;
  }
};

// ---------------------------------------------------------------- step 1

void test_arguments() {
  Rig r(facts_for(Platform::Skylake));
  r.put_objects({Rig::entry(r.create())});
  CHECK(r.run(r.args(1)) == 0);
  CHECK(r.run(r.args(0)) == -err::kInval);
  CHECK(r.run(r.args(0x80000000u)) == -err::kInval);   // above INT_MAX
  CHECK(r.run(r.args(0x7fffffffu)) == -err::kFault);   // INT_MAX: read until the mapping ends
  // Unknown flags, the constants mode, the resource streamer, anything in the upper word.
  for (uint64_t bad : {uint64_t{1} << 22, uint64_t{1} << 31, uint64_t{0x40}, uint64_t{0x80}, uint64_t{0x8000}, uint64_t{1} << 40}) {
    CHECK(r.run(r.args(1, bad)) == -err::kInval);
  }
  u::I915GemExecbuffer2 a = r.args(1);
  a.num_cliprects = 1;
  CHECK(r.run(a) == -err::kInval);   // cliprects without the fence array or extensions
  a.num_cliprects = 0;
  a.cliprects_ptr = kFences;
  CHECK(r.run(a) == -err::kInval);
  a = r.args(1);
  a.DR4 = 0xffffffffu;
  I915ExecPlan plan(r.arena);
  CHECK(r.run(a, &plan) == 0 && plan.args.DR4 == 0);   // UXA's garbage, fixed up
  a.DR4 = 1;
  CHECK(r.run(a) == -err::kInval);
  a.DR4 = 0;
  a.DR1 = 1;
  CHECK(r.run(a) == -err::kInval);
  a.DR1 = 0;
  a.batch_start_offset = 4;
  CHECK(r.run(a) == -err::kInval);
  a.batch_start_offset = 0;
  a.batch_len = 12;
  CHECK(r.run(a) == -err::kInval);
  // The object array cannot be read: EFAULT, after the flag checks but before the secure bit's EPERM.
  a = r.args(2, u::kI915ExecSecure);
  a.buffers_ptr = kBuf + 0x4000 - 56;
  CHECK(r.run(a) == -err::kFault);
  a.buffers_ptr = 0x900000;
  CHECK(r.run(a) == -err::kFault);
  CHECK(r.run(r.args(1, u::kI915ExecSecure | (uint64_t{1} << 22))) == -err::kInval);
  a.buffers_ptr = ~uint64_t{0} - 8;   // wraps
  CHECK(r.run(a) == -err::kFault);
}

void test_secure() {
  const IntelMemCaller root{true, true, true, true};
  IntelMemCaller admin_only = root;
  admin_only.drm_master = false;
  Rig skl(facts_for(Platform::Skylake));
  CHECK(skl.simple(u::kI915ExecSecure) == -err::kPerm);
  Rig icl(facts_for(Platform::IceLake, true, false));
  CHECK(icl.simple(u::kI915ExecSecure) == -err::kNoDev);
  Rig ilk(facts_for(Platform::Ironlake, false, false));
  ilk.put_objects({Rig::entry(ilk.create())});
  I915ExecPlan plan(ilk.arena);
  CHECK(ilk.run(ilk.args(1, u::kI915ExecSecure), &plan, &root) == 0 && plan.secure);
  CHECK(ilk.run(ilk.args(1, u::kI915ExecSecure), nullptr, &admin_only) == -err::kPerm);
  CHECK(ilk.run(ilk.args(1, u::kI915ExecSecure)) == -err::kPerm);
}

// ---------------------------------------------------------------- step 2 and 3: fences

void test_fence_array() {
  Rig r(facts_for(Platform::Skylake));
  r.put_objects({Rig::entry(r.create())});
  const uint32_t empty = r.syncobj(false), done = r.syncobj(true);
  auto fences = [&](std::vector<u::I915GemExecFence> list) {
    for (size_t i = 0; i < list.size(); ++i) CHECK(r.user.put(kFences + 8 * i, list[i]));
    u::I915GemExecbuffer2 a = r.args(1, u::kI915ExecFenceArray);
    a.cliprects_ptr = kFences;
    a.num_cliprects = static_cast<uint32_t>(list.size());
    return a;
  };
  I915ExecPlan plan(r.arena);
  CHECK(r.run(fences({{done, u::kI915ExecFenceWait}, {empty, u::kI915ExecFenceSignal}}), &plan) == 0);
  CHECK(plan.fences.count() == 2 && plan.fences[0].fence && plan.fences[0].fence->signaled() && !plan.fences[1].fence);
  CHECK(r.run(fences({{empty, u::kI915ExecFenceWait}})) == -err::kInval);   // nothing to wait for
  CHECK(r.run(fences({{done, 4}})) == -err::kInval);
  CHECK(r.run(fences({{77, u::kI915ExecFenceWait}})) == -err::kNoEnt);
  CHECK(r.run(fences({{done, 0}})) == 0);   // neither wait nor signal: allowed
  u::I915GemExecbuffer2 a = fences({{done, u::kI915ExecFenceWait}});
  a.cliprects_ptr = 0x900000;
  CHECK(r.run(a) == -err::kFault);
  a.num_cliprects = 0;
  CHECK(r.run(a) == 0);   // an empty array reads nothing
  // Both cliprects users at once.
  a = fences({{done, 0}});
  a.flags |= u::kI915ExecUseExtensions;
  CHECK(r.run(a) == -err::kInval);
  // Signalled at the end: the binary object gets the call's fence.
  I915ExecPlan sig(r.arena);
  CHECK(r.run(fences({{empty, u::kI915ExecFenceSignal}, {done, u::kI915ExecFenceWait | u::kI915ExecFenceSignal}}), &sig) == 0);
  FenceRef call = r.standalone();
  uint64_t rsvd2 = 0x1234;
  CHECK(r.eb.finish(sig, call, &rsvd2) == 0 && rsvd2 == 0x1234);
  CHECK(r.sobj(empty)->fence().get() == call.get() && r.sobj(done)->fence().get() == call.get());
}

void test_timeline_fences() {
  Rig r(facts_for(Platform::Skylake));
  r.put_objects({Rig::entry(r.create())});
  const uint32_t tl = r.syncobj(false), bin = r.syncobj(true), empty = r.syncobj(false);
  FenceRef p1 = r.standalone(), p2 = r.standalone();
  r.add_point(tl, p1, 1);
  r.add_point(tl, p2, 2);
  auto ext = [&](std::vector<std::pair<u::I915GemExecFence, uint64_t>> list, uint64_t next = 0) {
    u::I915GemExecbufferExtTimelineFences e{};
    e.base.name = u::kDrmI915GemExecbufferExtTimelineFences;
    e.base.next_extension = next;
    e.fence_count = list.size();
    e.handles_ptr = kFences;
    e.values_ptr = kValues;
    CHECK(r.user.put(kExt, e));
    for (size_t i = 0; i < list.size(); ++i) {
      CHECK(r.user.put(kFences + 8 * i, list[i].first));
      CHECK(r.user.put(kValues + 8 * i, list[i].second));
    }
    u::I915GemExecbuffer2 a = r.args(1, u::kI915ExecUseExtensions);
    a.cliprects_ptr = kExt;
    return a;
  };
  constexpr uint32_t W = u::kI915ExecFenceWait, S = u::kI915ExecFenceSignal;
  I915ExecPlan plan(r.arena);
  CHECK(r.run(ext({{{tl, W}, 1}, {{tl, S}, 5}, {{bin, W}, 0}}), &plan) == 0);
  CHECK(plan.fences.count() == 3);
  CHECK(plan.fences[0].fence && plan.fences[0].fence->chain_fence().get() == p1.get());
  CHECK(plan.fences[1].chain && plan.fences[1].point == 5);   // a node made in advance for the new point
  CHECK(plan.fences[2].fence && plan.fences[2].fence->signaled());
  CHECK(r.run(ext({{{tl, W}, 3}})) == -err::kInval);          // point 3 not submitted, only waited for
  CHECK(r.run(ext({{{tl, W | S}, 3}})) == -err::kInval);      // wait and signal the same point
  CHECK(r.run(ext({{{tl, W | S}, 0}})) == 0);                 // point 0: the binary meaning
  CHECK(r.run(ext({{{empty, W}, 0}})) == -err::kInval);       // no fence
  CHECK(r.run(ext({{{empty, S}, 4}})) == 0);
  CHECK(r.run(ext({{{tl, 8}, 1}})) == -err::kInval);
  CHECK(r.run(ext({{{99, W}, 1}})) == -err::kNoEnt);
  // Point 1 signals and is collected once point 2 is added behind it: waiting for it is skipped.
  p1->signal();
  FenceRef p3 = r.standalone();
  r.add_point(tl, p3, 3);
  I915ExecPlan skip(r.arena);
  CHECK(r.run(ext({{{tl, W}, 1}}), &skip) == 0 && skip.fences.count() == 0);
  // Two extension links add up; an unknown extension name is EINVAL; num_cliprects must be 0.
  u::I915GemExecbufferExtTimelineFences second{};
  second.base.name = u::kDrmI915GemExecbufferExtTimelineFences;
  second.fence_count = 1;
  second.handles_ptr = kFences;
  second.values_ptr = kValues;
  CHECK(r.user.put(kExt + 0x100, second));
  I915ExecPlan two(r.arena);
  CHECK(r.run(ext({{{bin, W}, 0}}, kExt + 0x100), &two) == 0 && two.fences.count() == 2);
  u::I915GemExecbuffer2 a = ext({{{bin, W}, 0}});
  u::I915UserExtension unknown{};
  unknown.name = 1;
  CHECK(r.user.put(kExt + 0x200, unknown));
  a.cliprects_ptr = kExt + 0x200;
  CHECK(r.run(a) == -err::kInval);
  a = ext({{{bin, W}, 0}});
  a.num_cliprects = 1;
  CHECK(r.run(a) == -err::kInval);
  // Faults: the extension, the handles, the values.
  a = ext({{{bin, W}, 0}});
  a.cliprects_ptr = 0x900000;
  CHECK(r.run(a) == -err::kFault);
  u::I915GemExecbufferExtTimelineFences bad{};
  bad.fence_count = 1;
  bad.handles_ptr = 0x900000;
  bad.values_ptr = kValues;
  CHECK(r.user.put(kExt, bad));
  a.cliprects_ptr = kExt;
  CHECK(r.run(a) == -err::kFault);
  bad.handles_ptr = kFences;
  bad.values_ptr = 0x900000;
  CHECK(r.user.put(kExt, bad));
  CHECK(r.run(a) == -err::kFault);
  bad.fence_count = uint64_t{1} << 58;   // the handle array would run past the end of the address space
  bad.handles_ptr = 0xfff0000000000000ull;
  CHECK(r.user.put(kExt, bad));
  CHECK(r.run(a) == -err::kFault);
  bad.handles_ptr = kFences;
  bad.values_ptr = 0xfff0000000000000ull;
  CHECK(r.user.put(kExt, bad));
  CHECK(r.run(a) == -err::kFault);
  for (uint64_t too_many : {uint64_t{1} << 59, ~uint64_t{0}}) {   // past the limit on fence records
    bad.fence_count = too_many;
    CHECK(r.user.put(kExt, bad));
    CHECK(r.run(a) == -err::kInval);
  }

  // finish(): the timeline point is added with the call's fence.
  I915ExecPlan sig(r.arena);
  CHECK(r.run(ext({{{tl, S}, 10}}), &sig) == 0);
  FenceRef call = r.standalone();
  uint64_t rsvd2 = 0;
  CHECK(r.eb.finish(sig, call, &rsvd2) == 0);
  FenceRef head = r.sobj(tl)->fence();
  CHECK(head && head->seqno() == 10 && head->chain_fence().get() == call.get());
}

void test_sync_files() {
  Rig r(facts_for(Platform::Skylake));
  r.put_objects({Rig::entry(r.create())});
  FenceRef in = r.standalone();
  const int32_t fd = r.files.add_sync_file(in);
  u::I915GemExecbuffer2 a = r.args(1, u::kI915ExecFenceIn);
  a.rsvd2 = 0xabcd00000000ull | static_cast<uint32_t>(fd);
  I915ExecPlan plan(r.arena);
  CHECK(r.run(a, &plan) == 0 && plan.in_fence.get() == in.get() && !plan.in_fence_submit);
  a.flags = u::kI915ExecFenceSubmit;
  I915ExecPlan submit(r.arena);
  CHECK(r.run(a, &submit) == 0 && submit.in_fence_submit);
  a.flags = u::kI915ExecFenceIn | u::kI915ExecFenceSubmit;
  CHECK(r.run(a) == -err::kInval);
  a.flags = u::kI915ExecFenceIn;
  a.rsvd2 = 40;   // not open
  CHECK(r.run(a) == -err::kInval);

  // The output descriptor: reserved by prepare, installed by finish with the descriptor in the high half of rsvd2.
  const size_t open = r.files.open_count();
  I915ExecPlan out(r.arena);
  a = r.args(1, u::kI915ExecFenceOut);
  a.rsvd2 = 0x55;
  CHECK(r.run(a, &out) == 0 && out.out_fd >= 3 && r.files.open_count() == open + 1);
  const int32_t out_fd = out.out_fd;
  FenceRef call = r.standalone();
  uint64_t rsvd2 = a.rsvd2;
  CHECK(r.eb.finish(out, call, &rsvd2) == 0);
  CHECK(rsvd2 == ((static_cast<uint64_t>(out_fd) << 32) | 0x55));
  SharedPointer<IntelMemSyncFile> file = r.files.file_at(out_fd);
  CHECK(file && file->fence().get() == call.get() && out.out_fd == -1);
  // A call that fails after reserving gives the number back.
  const int before = r.files.unreserved;
  {
    I915ExecPlan failed(r.arena);
    u::I915GemExecbuffer2 b = r.args(1, u::kI915ExecFenceOut);
    b.rsvd1 = 42;   // unknown context, after the reservation
    CHECK(r.run(b, &failed) == -err::kNoEnt && failed.out_fd >= 0);
  }
  CHECK(r.files.unreserved == before + 1);
  r.files.max_fds = static_cast<int32_t>(r.files.open_count());
  CHECK(r.run(r.args(1, u::kI915ExecFenceOut)) == -24);   // EMFILE
}

// ---------------------------------------------------------------- step 4: context and engine

void test_engines() {
  Rig r(facts_for(Platform::Skylake));
  r.put_objects({Rig::entry(r.create())});
  auto engine = [&](uint64_t flags, int32_t* result = nullptr) {
    I915ExecPlan plan(r.arena);
    const int32_t got = r.run(r.args(1, flags), &plan);
    if (result) *result = got;
    return got == 0 ? plan.engines.engines[0] : 0xffffffffu;
  };
  CHECK(engine(u::kI915ExecDefault) == pack_engine(R, 0));
  CHECK(engine(u::kI915ExecRender) == pack_engine(R, 0));
  CHECK(engine(u::kI915ExecBlt) == pack_engine(C, 0));
  CHECK(engine(u::kI915ExecVebox) == pack_engine(VE, 0));
  CHECK(engine(u::kI915ExecBsd | u::kI915ExecBsdRing1) == pack_engine(V, 0));
  CHECK(engine(u::kI915ExecBsd | u::kI915ExecBsdRing2) == pack_engine(V, 1));
  // Without a sub-selector the file keeps the engine it was given first.
  const uint32_t first = engine(u::kI915ExecBsd);
  CHECK((first == pack_engine(V, 0) || first == pack_engine(V, 1)) && engine(u::kI915ExecBsd) == first);
  int32_t result = 0;
  engine(u::kI915ExecBsd | u::kI915ExecBsdMask, &result);
  CHECK(result == -err::kInval);
  engine(u::kI915ExecBlt | u::kI915ExecBsdRing1, &result);
  CHECK(result == -err::kInval);   // a sub-selector with another engine
  engine(5, &result);
  CHECK(result == -err::kInval);
  engine(0x3f, &result);
  CHECK(result == -err::kInval);
  // One video engine: the sub-selector is ignored; no video enhance engine: EINVAL.
  Rig one(facts_for(Platform::Skylake, false, false));
  one.put_objects({Rig::entry(one.create())});
  I915ExecPlan p(one.arena);
  CHECK(one.run(one.args(1, u::kI915ExecBsd | u::kI915ExecBsdRing2), &p) == 0 && p.engines.engines[0] == pack_engine(V, 0));
  CHECK(one.run(one.args(1, u::kI915ExecVebox)) == -err::kInval);

  // Contexts: unknown ENOENT; an engine map indexes slots; an empty slot or one past the map EINVAL.
  u::I915GemExecbuffer2 a = r.args(1);
  a.rsvd1 = 9;
  CHECK(r.run(a) == -err::kNoEnt);
  const uint32_t ctx = r.new_context();
  CHECK(r.set_engines(ctx, 0, {{C, 0}, {0xffff, 0xffff}, {V, 1}}) == 0);
  a.rsvd1 = 0xffffffff00000000ull | ctx;   // only the low half is the context
  for (uint64_t flags : {uint64_t{0}, uint64_t{2}}) {
    a.flags = flags | u::kI915ExecBsdRing1;   // the sub-selector means nothing with a map
    I915ExecPlan m(r.arena);
    CHECK(r.run(a, &m) == 0 && m.engines.type == I915SlotType::Physical);
    CHECK(m.engines.engines[0] == (flags == 0 ? pack_engine(C, 0) : pack_engine(V, 1)));
  }
  a.flags = 1;
  CHECK(r.run(a) == -err::kInval);
  a.flags = 3;
  CHECK(r.run(a) == -err::kInval);

  // A parallel context: width batches, the last `width` objects (or the first with BATCH_FIRST), no batch range.
  const uint32_t par = r.new_context();
  u::I915ContextEnginesParallelSubmit ps{};
  ps.base.name = u::kI915ContextEnginesExtParallelSubmit;
  ps.width = 2;
  ps.num_siblings = 1;
  CHECK(r.user.put(kExt, ps));
  CHECK(r.user.put(kExt + u::kI915ContextEnginesParallelSubmitEnginesOffset, u::I915EngineClassInstance{V, 0}));
  CHECK(r.user.put(kExt + u::kI915ContextEnginesParallelSubmitEnginesOffset + 4, u::I915EngineClassInstance{V, 1}));
  CHECK(r.set_engines(par, kExt, {{0xffff, 0xffff}}) == 0);
  const uint32_t b0 = r.create(4096), b1 = r.create(8192), data = r.create();
  r.put_objects({Rig::entry(data), Rig::entry(b0), Rig::entry(b1)});
  a = r.args(3);
  a.rsvd1 = par;
  I915ExecPlan pp(r.arena);
  CHECK(r.run(a, &pp) == 0 && pp.engines.type == I915SlotType::Parallel && pp.engines.width == 2);
  CHECK(pp.engines.engines.count() == 2 && pp.engines.engines[1] == pack_engine(V, 1));
  CHECK(pp.batches.count() == 2 && pp.batches[0] == 1 && pp.batches[1] == 2);
  CHECK(pp.objects[1].batch_len == 4096 && pp.objects[2].batch_len == 8192 && !pp.objects[0].batch);
  a.flags = u::kI915ExecBatchFirst;
  I915ExecPlan pf(r.arena);
  CHECK(r.run(a, &pf) == 0 && pf.batches[0] == 0 && pf.batches[1] == 1 && !pf.objects[2].batch);
  a.flags = 0;
  a.buffer_count = 1;
  CHECK(r.run(a) == -err::kInval);   // fewer objects than batches
  a.buffer_count = 3;
  a.batch_len = 8;
  CHECK(r.run(a) == -err::kInval);
  a.batch_len = 0;
  a.batch_start_offset = 8;
  CHECK(r.run(a) == -err::kInval);

  // A wedged device: EIO, after the context and engine checks.
  r.put_objects({Rig::entry(b0)});
  r.device.set_terminally_wedged(true);
  CHECK(r.run(r.args(1)) == -err::kIo);
  CHECK(r.run(r.args(1, 5)) == -err::kInval);
  r.device.set_terminally_wedged(false);

  // The gen 7 transform-feedback reset: render engine of gen 7 only.
  CHECK(r.run(r.args(1, u::kI915ExecGen7SolReset)) == -err::kInval);
  Rig hsw(facts_for(Platform::Haswell));
  hsw.put_objects({Rig::entry(hsw.create())});
  CHECK(hsw.run(hsw.args(1, u::kI915ExecGen7SolReset)) == 0);
  CHECK(hsw.run(hsw.args(1, u::kI915ExecGen7SolReset | u::kI915ExecBlt)) == -err::kInval);
}

// ---------------------------------------------------------------- step 5: objects

void test_objects() {
  Rig r(facts_for(Platform::Skylake));
  const uint32_t h = r.create(), batch = r.create(16384);
  auto one = [&](u::I915GemExecObject2 e, uint64_t flags = 0) {
    r.put_objects({e, Rig::entry(batch)});
    return r.run(r.args(2, flags));
  };
  CHECK(one(Rig::entry(h)) == 0);
  CHECK(one(Rig::entry(77)) == -err::kNoEnt);
  CHECK(one(Rig::entry(h, 0x100)) == -err::kInval);              // unknown flag
  CHECK(one(Rig::entry(h, u::kExecObjectNeedsGtt)) == -err::kInval);   // a context with its own address space has no GGTT bindings
  u::I915GemExecObject2 e = Rig::entry(h);
  e.alignment = 3 * 4096;
  CHECK(one(e) == -err::kInval);
  e.alignment = 1u << 20;
  CHECK(one(e) == 0);
  e = Rig::entry(h, u::kExecObjectPinned);
  e.offset = 0x1000;
  CHECK(one(e) == 0);
  e.offset = 0x1004;
  CHECK(one(e) == -err::kInval);   // not page aligned
  e.offset = 0x0000800000000000ull;   // bit 47 set, not sign-extended
  CHECK(one(e) == -err::kInval);
  e.offset = 0xffff800000000000ull;   // canonical
  r.put_objects({e, Rig::entry(batch)});
  I915ExecPlan canonical(r.arena);
  CHECK(r.run(r.args(2), &canonical) == 0 && canonical.objects[0].entry.offset == 0x0000800000000000ull);
  e.flags = 0;
  e.offset = 0x1234;   // ignored without the pinned flag
  CHECK(one(e) == 0);
  e = Rig::entry(h, u::kExecObjectPadToSize);
  e.pad_to_size = 0x1800;
  CHECK(one(e) == -err::kInval);
  e.pad_to_size = 0x10000;
  CHECK(one(e) == 0);
  e.flags = 0;
  e.pad_to_size = 0x1801;   // ignored (and cleared) without the flag
  r.put_objects({e, Rig::entry(batch)});
  I915ExecPlan cleared(r.arena);
  CHECK(r.run(r.args(2), &cleared) == 0 && cleared.objects[0].entry.pad_to_size == 0);
  // The batch: not written, its range inside the object, the length resolved.
  CHECK(one(Rig::entry(h), 0) == 0);
  r.put_objects({Rig::entry(h), Rig::entry(batch, u::kExecObjectWrite)});
  CHECK(r.run(r.args(2)) == -err::kInval);
  r.put_objects({Rig::entry(batch, u::kExecObjectWrite), Rig::entry(h)});
  CHECK(r.run(r.args(2)) == 0);                                   // the last object is the batch (a written data object is fine)...
  CHECK(r.run(r.args(2, u::kI915ExecBatchFirst)) == -err::kInval);   // ...or with BATCH_FIRST the first
  r.put_objects({Rig::entry(h, u::kExecObjectWrite), Rig::entry(batch)});
  u::I915GemExecbuffer2 a = r.args(2);
  a.batch_start_offset = 16384;
  CHECK(r.run(a) == -err::kInval);
  a.batch_start_offset = 8192;
  a.batch_len = 8200;
  CHECK(r.run(a) == -err::kInval);
  a.batch_len = 8192;
  I915ExecPlan fit(r.arena);
  CHECK(r.run(a, &fit) == 0 && fit.objects[1].batch_len == 8192 && fit.batches.count() == 1 && fit.batches[0] == 1);
  a.batch_len = 0;
  I915ExecPlan rest(r.arena);
  CHECK(r.run(a, &rest) == 0 && rest.objects[1].batch_len == 8192);
  // Errors come in array order: the first object's lookup before the second's flags.
  r.put_objects({Rig::entry(99), Rig::entry(h, 0x100), Rig::entry(batch)});
  CHECK(r.run(r.args(3)) == -err::kNoEnt);
  r.put_objects({Rig::entry(h, 0x100), Rig::entry(99), Rig::entry(batch)});
  CHECK(r.run(r.args(3)) == -err::kInval);

  // Relocations: allowed through gen 11 and on Tiger Lake; never into a read-only object.
  e = Rig::entry(h);
  e.relocation_count = 1;
  e.relocs_ptr = kRelocs;
  CHECK(one(e) == 0);
  for (Platform p : {Platform::AlderLake, Platform::Dg2, Platform::MeteorLake}) {
    Rig g(facts_for(p));
    const uint32_t gh = g.create(), gb = g.create();
    u::I915GemExecObject2 ge = Rig::entry(gh);
    ge.relocation_count = 1;
    g.put_objects({ge, Rig::entry(gb)});
    CHECK(g.run(g.args(2)) == -err::kInval);
  }
  {
    Rig t(facts_for(Platform::TigerLake));
    const uint32_t th = t.create(), tb = t.create();
    u::I915GemExecObject2 te = Rig::entry(th);
    te.relocation_count = 1;
    t.put_objects({te, Rig::entry(tb)});
    I915ExecPlan tp(t.arena);
    CHECK(t.run(t.args(2), &tp) == 0 && tp.relocations);
    CHECK(t.run(t.args(2, u::kI915ExecNoReloc), &tp) == 0);
  }
  u::I915GemUserptr up{};
  up.user_ptr = 0x400000;
  up.user_size = 4096;
  up.flags = u::kI915UserptrReadOnly;
  CHECK(r.objects.userptr(&up) == 0);
  e.handle = up.handle;
  CHECK(one(e) == -err::kFault);
  e.relocation_count = 0;
  CHECK(one(e) == 0);
  // Gen 2/3: every batch needs a fence; gen 4 and later drop the flag.
  Rig old(facts_for(Platform::I915G, false, false));
  const uint32_t ob = old.create();
  old.put_objects({Rig::entry(ob)});
  I915ExecPlan op(old.arena);
  CHECK(old.run(old.args(1), &op) == 0 && (op.objects[0].flags & u::kExecObjectNeedsFence));
  r.put_objects({Rig::entry(h, u::kExecObjectNeedsFence), Rig::entry(batch)});
  I915ExecPlan np(r.arena);
  CHECK(r.run(r.args(2), &np) == 0 && !(np.objects[0].flags & u::kExecObjectNeedsFence));
  // Without full PPGTT (Sandy Bridge's aliasing PPGTT), NEEDS_GTT is accepted.
  Rig snb(facts_for(Platform::SandyBridge, false, false));
  const uint32_t sh = snb.create(), sb = snb.create();
  snb.put_objects({Rig::entry(sh, u::kExecObjectNeedsGtt), Rig::entry(sb)});
  CHECK(snb.run(snb.args(2)) == 0);
}

// ---------------------------------------------------------------- step 6: placement

void test_placement() {
  {
    Rig r(facts_for(Platform::Skylake));
    const uint32_t a = r.create(8192), b = r.create(4096), batch = r.create(8192);
    u::I915GemExecObject2 pinned = Rig::entry(b, u::kExecObjectPinned | u::kExecObjectSupports48bAddress);
    pinned.offset = i915_canonical(0x800000000000ull);   // the top half: canonical form
    r.put_objects({Rig::entry(a), pinned, Rig::entry(batch)});
    {
      I915ExecPlan plan(r.arena);
      CHECK(r.run(r.args(3), &plan) == 0);
      CHECK(r.eb.place(plan) == 0);
      CHECK(plan.space != nullptr && plan.space->config().token == plan.context->vm->token());
      CHECK(plan.objects[0].address == 0 && !plan.objects[0].moved);   // where the user guessed (0)
      CHECK(plan.objects[1].address == 0x800000000000ull && !plan.objects[1].moved);
      CHECK(plan.objects[2].address == 0x2000 && plan.objects[2].moved);
      CHECK(plan.objects[2].binding->pins == 1 && r.bind.at(plan.space->config().token, kI915BindLocal, 0x2000) == r.obj(batch)->id);
      r.eb.write_back_offsets(plan, r.user);
      CHECK(r.user.get<u::I915GemExecObject2>(kBuf + 112).offset == 0x2000);
      CHECK(r.user.get<u::I915GemExecObject2>(kBuf + 56).offset == pinned.offset);   // not written: unchanged
    }
    // The plan gave its pins back; the next call with the new offsets keeps every binding.
    IntelMemI915AddressSpace* space = nullptr;
    SharedPointer<IntelMemI915Context> ctx;
    CHECK(r.contexts.lookup(0, &ctx) == 0 && r.bindings.space_for_context(*ctx, &space) == 0);
    I915Binding copy;
    CHECK(space->lookup(*r.obj(batch), &copy) && copy.pins == 0);
    const uint64_t binds = r.bind.binds;
    {
      I915ExecPlan plan(r.arena);
      CHECK(r.run(r.args(3), &plan) == 0 && r.eb.place(plan) == 0);
      for (const I915ExecObject& o : plan.objects) CHECK(!o.moved);
      CHECK(r.bind.binds == binds);
    }
    // A batch with relocations goes above 256 KiB; without the 48-bit flag the high object comes down below 4 GiB.
    u::I915GemExecObject2 be = Rig::entry(batch);
    be.offset = 0x2000;
    be.relocation_count = 1;
    be.relocs_ptr = kRelocs;
    CHECK(r.user.put(kRelocs, u::I915GemRelocationEntry{a, 0, 0, 0, u::kI915GemDomainRender, 0}));
    u::I915GemExecObject2 low = Rig::entry(b);
    low.offset = 0x800000000000ull;
    r.put_objects({Rig::entry(a), low, be});
    {
      I915ExecPlan plan(r.arena);
      CHECK(r.run(r.args(3), &plan) == 0 && r.eb.place(plan) == 0);
      CHECK(plan.objects[2].address >= kI915BatchBias && plan.objects[2].moved);
      CHECK(plan.objects[1].address + 4096 <= (1ull << 32) && plan.objects[1].moved);
      CHECK(r.eb.relocate(plan, r.user) == 0);
      CHECK(r.read64(batch, 0) == 0);   // a at 0: written as 0 ...
      CHECK(r.user.get<u::I915GemRelocationEntry>(kRelocs).presumed_offset == 0);
      r.eb.write_back_offsets(plan, r.user);
      CHECK(r.user.get<u::I915GemExecObject2>(kBuf + 112).offset == plan.objects[2].address);
    }
    // A soft-pin over a binding another call holds: ENOSPC, and the objects placed before it are written back.
    I915ExecPlan holder(r.arena);
    r.put_objects({Rig::entry(a), Rig::entry(batch)});
    CHECK(r.run(r.args(2), &holder) == 0 && r.eb.place(holder) == 0);
    const uint32_t c = r.create(4096);
    u::I915GemExecObject2 over = Rig::entry(c, u::kExecObjectPinned);
    over.offset = holder.objects[0].address;
    r.put_objects({Rig::entry(b), over, Rig::entry(batch)});
    {
      I915ExecPlan plan(r.arena);
      CHECK(r.run(r.args(3), &plan) == 0);
      CHECK(r.eb.place(plan) == -err::kNoSpc);
    }
  }

  // The second pass: this call's own bindings fragment a small address space.
  {
    I915DeviceFacts f = facts_for(Platform::Skylake);
    Rig r(f);
    r.vms.vm_total = 48 * 1024;
    const uint32_t ctx = r.new_context();   // a private VM of 48 KiB
    const uint32_t a = r.create(16384), b = r.create(16384), c = r.create(16384), d = r.create(32768);
    r.put_objects({Rig::entry(a), Rig::entry(b), Rig::entry(c)});
    u::I915GemExecbuffer2 args = r.args(3);
    args.rsvd1 = ctx;
    {
      I915ExecPlan plan(r.arena);
      CHECK(r.run(args, &plan) == 0 && r.eb.place(plan) == 0);
      CHECK(plan.objects[1].address == 16384);
      r.eb.write_back_offsets(plan, r.user);
    }
    u::I915GemExecObject2 eb = Rig::entry(b);
    eb.offset = 16384;
    r.put_objects({eb, Rig::entry(d)});
    args.buffer_count = 2;
    {
      I915ExecPlan plan(r.arena);
      CHECK(r.run(args, &plan) == 0);
      CHECK(r.eb.place(plan) == 0);
      CHECK(plan.objects[0].address == 0 && plan.objects[0].moved && plan.objects[1].address == 16384);
      CHECK(plan.space->consistent() && plan.space->binding_count() == 2);
    }
    // With b soft-pinned in the middle, d cannot fit even in the second pass.
    eb.flags = u::kExecObjectPinned;
    eb.offset = 16384;
    r.put_objects({eb, Rig::entry(d)});
    {
      I915ExecPlan plan(r.arena);
      CHECK(r.run(args, &plan) == 0);
      CHECK(r.eb.place(plan) == -err::kNoSpc);
    }
    CHECK(r.bind.overlaps == 0);
  }

  // Ivy Bridge: the GGTT with the aliasing PPGTT; NEEDS_GTT adds the GGTT entries. Without a GGTT range: ENODEV.
  {
    Rig r(facts_for(Platform::IvyBridge, false, false));
    const uint32_t a = r.create(4096), batch = r.create(4096);
    r.put_objects({Rig::entry(a, u::kExecObjectNeedsGtt), Rig::entry(batch)});
    {
      I915ExecPlan plan(r.arena);
      CHECK(r.run(r.args(2), &plan) == 0 && r.eb.place(plan) == -err::kNoDev);
    }
    I915SpaceConfig g;
    g.start = 8192;
    g.end = 2ull << 30;
    g.mappable_end = 256ull << 20;
    g.aliasing = true;
    CHECK(r.bindings.set_ggtt(g) == 0);
    I915ExecPlan plan(r.arena);
    CHECK(r.run(r.args(2), &plan) == 0 && r.eb.place(plan) == 0);
    CHECK(plan.objects[0].binding->tables == (kI915BindLocal | kI915BindGlobal));
    CHECK(plan.objects[1].binding->tables == kI915BindLocal);
    CHECK(plan.objects[0].address >= (256ull << 20));   // not mappable: above the aperture
  }

  // Sandy Bridge: a relocation with the instruction write domain binds its target into the GGTT too.
  {
    Rig r(facts_for(Platform::SandyBridge, false, false));
    I915SpaceConfig g;
    g.start = 8192;
    g.end = 2ull << 30;
    g.aliasing = true;
    g.guard_page = true;
    CHECK(r.bindings.set_ggtt(g) == 0);
    const uint32_t target = r.create(4096), batch = r.create(8192);
    CHECK(r.user.put(kRelocs, u::I915GemRelocationEntry{target, 0, 0x10, 0, u::kI915GemDomainInstruction, u::kI915GemDomainInstruction}));
    u::I915GemExecObject2 be = Rig::entry(batch);
    be.relocation_count = 1;
    be.relocs_ptr = kRelocs;
    r.put_objects({Rig::entry(target), be});
    I915ExecPlan plan(r.arena);
    CHECK(r.run(r.args(2), &plan) == 0 && r.eb.place(plan) == 0);
    CHECK(plan.objects[0].binding->tables == kI915BindLocal);
    CHECK(plan.objects[1].address >= kI915BatchBias);
    CHECK(r.eb.relocate(plan, r.user) == 0);
    CHECK(plan.objects[0].global_bind && plan.objects[0].binding->tables == (kI915BindLocal | kI915BindGlobal));
    CHECK(r.bind.at(0, kI915BindGlobal, plan.objects[0].address) == r.obj(target)->id);
    CHECK((r.read64(batch, 0x10) & 0xffffffffull) == plan.objects[0].address);
  }

  // Gen 3: a tiled object with NEEDS_FENCE gets a fenced, mappable binding; the batch needs none (untiled).
  {
    Rig r(facts_for(Platform::I945G, false, false));
    I915SpaceConfig g;
    g.end = 512ull << 20;
    g.mappable_end = 256ull << 20;
    CHECK(r.bindings.set_ggtt(g) == 0);
    const uint32_t tiled = r.create(1 << 20), batch = r.create(4096);
    u::I915GemSetTiling t{};
    t.handle = tiled;
    t.tiling_mode = 1;
    t.stride = 2048;
    CHECK(r.objects.set_tiling(&t) == 0);
    r.put_objects({Rig::entry(tiled, u::kExecObjectNeedsFence), Rig::entry(batch)});
    I915ExecPlan plan(r.arena);
    CHECK(r.run(r.args(2), &plan) == 0 && r.eb.place(plan) == 0);
    CHECK(plan.objects[0].fenced && plan.objects[0].address + (1 << 20) <= (256ull << 20));
    CHECK((plan.objects[0].address & ((1 << 20) - 1)) == 0 && !plan.objects[1].fenced);
    CHECK(r.bind.fence_pins(r.obj(tiled)->id) == 1);
    plan.release_bindings();
    CHECK(r.bind.fence_pins(r.obj(tiled)->id) == 0);
  }
}

// ---------------------------------------------------------------- step 8: the command parser's shadow

void write_dwords(Rig& r, uint32_t handle, const std::vector<uint32_t>& dwords) {
  CHECK(r.gem.pin_pages(*r.obj(handle)) == 0);
  std::vector<uint8_t> bytes(dwords.size() * 4);
  for (size_t i = 0; i < dwords.size(); ++i) {
    for (int b = 0; b < 4; ++b) bytes[4 * i + b] = static_cast<uint8_t>(dwords[i] >> (8 * b));
  }
  CHECK(r.gem.write_kernel(*r.obj(handle), 0, ConstByteView(bytes.data(), bytes.size())) == 0);
  r.gem.unpin_pages(*r.obj(handle));
}

std::vector<uint32_t> shadow_dwords(Rig& r, I915ExecPlan& plan, size_t count) {
  std::vector<uint8_t> bytes(count * 4);
  CHECK(r.gem.read_kernel(*plan.shadow, 0, ByteView(bytes.data(), bytes.size())) == 0);
  std::vector<uint32_t> out(count);
  for (size_t i = 0; i < count; ++i) {
    out[i] = bytes[4 * i] | bytes[4 * i + 1] << 8 | bytes[4 * i + 2] << 16 | static_cast<uint32_t>(bytes[4 * i + 3]) << 24;
  }
  return out;
}

void test_parser() {
  constexpr uint32_t kNoop = 0, kBbe = 0x05000000, kHswTrampoline = 0x18800000u | 0x100u | 0x2000u;
  // Haswell render: the shadow runs privileged from the GGTT.
  {
    Rig r(facts_for(Platform::Haswell, false, false));
    I915SpaceConfig g;
    g.start = 8192;
    g.end = 2ull << 30;
    g.aliasing = true;
    CHECK(r.bindings.set_ggtt(g) == 0);
    auto run_batch = [&](const std::vector<uint32_t>& dwords, uint32_t batch_len, I915ExecPlan& plan) {
      const uint32_t batch = r.create(4096);
      write_dwords(r, batch, dwords);
      r.put_objects({Rig::entry(batch)});
      u::I915GemExecbuffer2 a = r.args(1);
      a.batch_len = batch_len;
      CHECK(r.run(a, &plan) == 0 && r.eb.place(plan) == 0 && r.eb.relocate(plan, r.user) == 0);
      return r.eb.parse(plan);
    };
    {
      I915ExecPlan plan(r.arena);
      CHECK(run_batch({kNoop, kBbe}, 8, plan) == 0);
      CHECK(plan.parsed && plan.privileged && plan.trampoline == 8 && plan.shadow && plan.shadow->size == 4096);
      CHECK(plan.shadow_binding->tables == (kI915BindLocal | kI915BindGlobal) && plan.shadow_space == r.bindings.ggtt());
      CHECK(r.bind.at(0, kI915BindGlobal, plan.shadow_address) == plan.shadow->id);
      const std::vector<uint32_t> sh = shadow_dwords(r, plan, 3);
      CHECK(sh[0] == kNoop && sh[1] == kBbe && sh[2] == kBbe);
      CHECK(!plan.shadow->read_only);
    }
    {
      // A jump inside a gen 7 batch is not allowed: the privileged pass does nothing and the trampoline starts the user's batch.
      I915ExecPlan plan(r.arena);
      CHECK(run_batch({0x18800000, 0x1000, kBbe, kNoop}, 16, plan) == 0);
      CHECK(plan.parsed && !plan.privileged && plan.trampoline == 16);
      const std::vector<uint32_t> sh = shadow_dwords(r, plan, 6);
      CHECK(sh[0] == kBbe && sh[4] == kHswTrampoline && sh[5] == static_cast<uint32_t>(plan.objects[0].address));
    }
    {
      I915ExecPlan plan(r.arena);
      CHECK(run_batch({kNoop, kNoop}, 8, plan) == -err::kInval);   // no MI_BATCH_BUFFER_END
    }
    {
      // batch_len 0: unparsed (and unprivileged).
      I915ExecPlan plan(r.arena);
      CHECK(run_batch({kNoop, kBbe}, 0, plan) == 0 && !plan.parsed && !plan.shadow);
    }
    CHECK(r.bindings.ggtt()->consistent());
  }
  // The gen 9 blitter parses every batch; the shadow is read-only in the context's VM; a disallowed command is EACCES.
  {
    Rig r(facts_for(Platform::Skylake));
    auto run_batch = [&](const std::vector<uint32_t>& dwords, uint64_t flags, I915ExecPlan& plan, bool parallel = false) {
      const uint32_t batch = r.create(4096);
      write_dwords(r, batch, dwords);
      r.put_objects({Rig::entry(batch)});
      CHECK(r.run(r.args(1, flags), &plan) == 0 && r.eb.place(plan) == 0);
      if (parallel) plan.engines.type = I915SlotType::Parallel;
      return r.eb.parse(plan);
    };
    {
      I915ExecPlan plan(r.arena);
      CHECK(run_batch({kNoop, kBbe}, u::kI915ExecBlt, plan) == 0);
      CHECK(plan.parsed && !plan.privileged && plan.trampoline == 0 && plan.shadow->read_only);
      CHECK(plan.shadow_space == plan.space && plan.shadow_binding->tables == kI915BindLocal);
      CHECK(r.bind.log().back().find(" ro") != std::string::npos);
      CHECK(plan.shadow->size == 4096);   // the rest of the object: 4096 bytes, no trampoline
      const std::vector<uint32_t> sh = shadow_dwords(r, plan, 2);
      CHECK(sh[0] == kNoop && sh[1] == kBbe);
    }
    {
      // An allowed jump back to the batch's start is rewritten into the shadow.
      I915ExecPlan plan(r.arena);
      const uint32_t batch = r.create(4096);
      r.put_objects({Rig::entry(batch)});
      u::I915GemExecbuffer2 a = r.args(1, u::kI915ExecBlt);
      a.batch_len = 16;
      CHECK(r.run(a, &plan) == 0 && r.eb.place(plan) == 0);
      const uint64_t at = plan.objects[0].address;
      write_dwords(r, batch, {kNoop, 0x18800101, static_cast<uint32_t>(at), static_cast<uint32_t>(at >> 32)});
      CHECK(r.eb.parse(plan) == 0);
      const std::vector<uint32_t> sh = shadow_dwords(r, plan, 4);
      CHECK(sh[1] == 0x18800101 && sh[2] == static_cast<uint32_t>(plan.shadow_address) &&
            sh[3] == static_cast<uint32_t>(plan.shadow_address >> 32));
    }
    {
      I915ExecPlan plan(r.arena);
      CHECK(run_batch({0x11000001, 0x2600, 0, kBbe}, u::kI915ExecBlt, plan) == -err::kAccess);
    }
    {
      I915ExecPlan plan(r.arena);
      CHECK(run_batch({kNoop, kBbe}, u::kI915ExecBlt, plan, true) == -err::kInval);   // a parallel context
    }
    {
      I915ExecPlan plan(r.arena);
      CHECK(run_batch({kNoop, kNoop}, u::kI915ExecRender, plan) == 0 && !plan.parsed);   // the render engine has no parser on gen 9
    }
    r.backend.read_only_ok = false;
    {
      I915ExecPlan plan(r.arena);
      CHECK(run_batch({kNoop, kBbe}, u::kI915ExecBlt, plan) == -err::kInval);
    }
    r.backend.read_only_ok = true;
    // The shadow cannot be made or bound.
    {
      I915ExecPlan plan(r.arena);
      const uint32_t batch = r.create(4096);
      write_dwords(r, batch, {kNoop, kBbe});
      r.put_objects({Rig::entry(batch)});
      CHECK(r.run(r.args(1, u::kI915ExecBlt), &plan) == 0 && r.eb.place(plan) == 0);
      r.backend.init_error = -err::kNoSpc;
      CHECK(r.eb.parse(plan) == -err::kNoSpc && !plan.shadow);
      r.backend.init_error = 0;
    }
    {
      I915ExecPlan plan(r.arena);
      const uint32_t batch = r.create(4096);
      write_dwords(r, batch, {kNoop, kBbe});
      r.put_objects({Rig::entry(batch)});
      CHECK(r.run(r.args(1, u::kI915ExecBlt), &plan) == 0 && r.eb.place(plan) == 0);
      r.bind.fail_bind_at = r.bind.binds + 1;
      CHECK(r.eb.parse(plan) == -err::kNoMem && !plan.parsed && plan.shadow_binding == nullptr);
      r.bind.fail_bind_at = 0;
    }
    // Every shadow binding was dropped with its plan (and the shadow objects freed).
    SharedPointer<IntelMemI915Context> ctx;
    IntelMemI915AddressSpace* space = nullptr;
    CHECK(r.contexts.lookup(0, &ctx) == 0 && r.bindings.space_for_context(*ctx, &space) == 0 && space->consistent());
  }
}

// ---------------------------------------------------------------- step 9: submission

void test_submit() {
  constexpr uint32_t kBbe = 0x05000000;
  {
    Rig r(facts_for(Platform::Skylake));
    FakeIntelMemSubmission sched(r.arena);
    const uint32_t data = r.create(), batch = r.create();
    // The context's parameters travel with the request.
    u::I915GemContextParam p{};
    p.param = u::kI915ContextParamPriority;
    p.value = static_cast<uint64_t>(-5);
    CHECK(r.contexts.context_setparam(&p, r.caller, r.user) == 0);
    r.put_objects({Rig::entry(data, u::kExecObjectWrite), Rig::entry(batch)});
    u::I915GemExecbuffer2 a = r.args(2, u::kI915ExecFenceOut);
    a.rsvd2 = 0x77;
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    CHECK(sched.requests.size() == 1);
    const FakeIntelMemSubmission::Request& rq = sched.requests[0];
    CHECK(rq.queued && !rq.skipped && rq.params.priority == -5 && rq.engines.size() == 1 && rq.engines[0] == pack_engine(R, 0));
    CHECK(rq.awaits.empty());
    // The batch started in the PPGTT (3 dwords on gen 8+) at its address, which was written back.
    const uint64_t batch_at = r.user.get<u::I915GemExecObject2>(kBuf + 56).offset;
    CHECK(rq.dwords.size() == 3 && rq.dwords[0] == 0x18800101 && rq.dwords[1] == static_cast<uint32_t>(batch_at) && rq.dwords[2] == 0);
    CHECK(batch_at == 0x2000);
    // The output sync file, in the high half of rsvd2 (the low half kept), signalled by the request.
    const int32_t fd = static_cast<int32_t>(a.rsvd2 >> 32);
    CHECK((a.rsvd2 & 0xffffffffu) == 0x77 && fd >= 3 && r.files.file_at(fd) && r.files.file_at(fd)->fence().get() == rq.fence.get());
    // The request holds the context and the objects; the objects and their bindings are active.
    CHECK(rq.resources && rq.resources->objects.count() == 2 && rq.resources->context);
    List<FenceRef> pending(r.arena);
    CHECK(r.gem.pending_fences(*r.obj(data), false, &pending) && pending.count() == 1 && pending[0].get() == rq.fence.get());
    SharedPointer<IntelMemI915Context> ctx;
    IntelMemI915AddressSpace* space = nullptr;
    CHECK(r.contexts.lookup(0, &ctx) == 0 && r.bindings.space_for_context(*ctx, &space) == 0);
    I915Binding copy;
    CHECK(space->lookup(*r.obj(data), &copy) && copy.active.get() == rq.fence.get() && copy.pins == 0);
    CHECK(sched.chipset_flushes == 1);

    // Implicit synchronisation: a reader waits for the writer; a reader after a reader does not wait; a writer waits for both; an
    // async object waits for nothing.
    r.put_objects({Rig::entry(data), Rig::entry(batch)});
    a = r.args(2);
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    CHECK(sched.requests[1].awaits.size() == 1 && sched.requests[1].awaits[0].fence.get() == sched.requests[0].fence.get());
    sched.complete(0);
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    CHECK(sched.requests[2].awaits.empty());
    r.put_objects({Rig::entry(data, u::kExecObjectWrite), Rig::entry(batch)});
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    CHECK(sched.requests[3].awaits.size() == 2);   // the two readers still running
    r.put_objects({Rig::entry(data, u::kExecObjectAsync), Rig::entry(batch, u::kExecObjectAsync)});
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    CHECK(sched.requests[4].awaits.empty());
    // Dirty CPU cache lines cancel the async flag: a CPU write into the (not coherent) object leaves them.
    r.obj(data)->cache_dirty = true;
    r.obj(data)->cache_coherent = 0;
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    CHECK(sched.requests[5].awaits.size() == 1 && sched.requests[5].awaits[0].fence.get() == sched.requests[3].fence.get());
  }

  // Explicit fences: the fence array's waits and signals, the input and submit fences.
  {
    Rig r(facts_for(Platform::Skylake));
    FakeIntelMemSubmission sched(r.arena);
    const uint32_t batch = r.create();
    const uint32_t waited = r.syncobj(false), signalled = r.syncobj(false);
    FenceRef before = r.standalone();
    r.sync.replace_fence(*r.sobj(waited), before);
    CHECK(r.user.put(kFences, u::I915GemExecFence{waited, u::kI915ExecFenceWait}));
    CHECK(r.user.put(kFences + 8, u::I915GemExecFence{signalled, u::kI915ExecFenceSignal}));
    FenceRef in = r.standalone();
    const int32_t in_fd = r.files.add_sync_file(in);
    r.put_objects({Rig::entry(batch)});
    u::I915GemExecbuffer2 a = r.args(1, u::kI915ExecFenceArray | u::kI915ExecFenceSubmit);
    a.cliprects_ptr = kFences;
    a.num_cliprects = 2;
    a.rsvd2 = static_cast<uint32_t>(in_fd);
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    const FakeIntelMemSubmission::Request& rq = sched.requests[0];
    CHECK(rq.awaits.size() == 2);
    CHECK(rq.awaits[0].fence.get() == in.get() && rq.awaits[0].submit_only);
    CHECK(rq.awaits[1].fence.get() == before.get() && !rq.awaits[1].submit_only);
    CHECK(r.sobj(signalled)->fence().get() == rq.fence.get());
  }

  // A single-timeline context: each request waits for the one before.
  {
    Rig r(facts_for(Platform::Skylake));
    FakeIntelMemSubmission sched(r.arena);
    u::I915GemContextCreateExt c{};
    c.flags = u::kI915ContextCreateFlagsSingleTimeline;
    CHECK(r.contexts.context_create(&c, r.caller, r.user) == 0);
    const uint32_t batch = r.create();
    r.put_objects({Rig::entry(batch, u::kExecObjectAsync)});
    u::I915GemExecbuffer2 a = r.args(1);
    a.rsvd1 = c.ctx_id;
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    CHECK(sched.requests[0].awaits.empty());
    CHECK(sched.requests[1].awaits.size() == 1 && sched.requests[1].awaits[0].fence.get() == sched.requests[0].fence.get());
  }

  // The ring throttle.
  {
    Rig r(facts_for(Platform::Skylake));
    FakeIntelMemSubmission sched(r.arena);
    const uint32_t batch = r.create();
    r.put_objects({Rig::entry(batch)});
    u::I915GemExecbuffer2 a = r.args(1);
    sched.ring_full = r.standalone();
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, true) == -err::kAgain && sched.requests.empty());   // O_NONBLOCK
    r.waiter.interrupt_next = true;
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == -err::kIntr && sched.requests.empty());
    FenceRef full = sched.ring_full;
    r.waiter.signal_after(*full, 1000, [full] { (void)full->signal(); });
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0 && sched.requests.size() == 1);
    // Enough room: no wait.
    sched.space_when_full = 8192;
    sched.ring_full = r.standalone();
    const uint64_t waits = r.waiter.waits;
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, true) == 0 && r.waiter.waits == waits);
  }

  // A context closed between the checks and the queueing: the request is skipped, ENOENT, signals made, no output descriptor.
  {
    Rig r(facts_for(Platform::Skylake));
    FakeIntelMemSubmission sched(r.arena);
    const uint32_t ctx = r.new_context();
    const uint32_t batch = r.create(), out = r.syncobj(false);
    CHECK(r.user.put(kFences, u::I915GemExecFence{out, u::kI915ExecFenceSignal}));
    r.put_objects({Rig::entry(batch)});
    u::I915GemExecbuffer2 a = r.args(1, u::kI915ExecFenceArray | u::kI915ExecFenceOut);
    a.rsvd1 = ctx;
    a.cliprects_ptr = kFences;
    a.num_cliprects = 1;
    const size_t open = r.files.open_count();
    I915ExecPlan plan(r.arena);
    CHECK(r.run(a, &plan) == 0 && r.eb.place(plan) == 0 && r.eb.relocate(plan, r.user) == 0 && r.eb.parse(plan) == 0);
    u::I915GemContextDestroy d{};
    d.ctx_id = ctx;
    CHECK(r.contexts.context_destroy(d) == 0);
    uint64_t rsvd2 = 0;
    CHECK(r.eb.submit(plan, sched, false, &rsvd2) == -err::kNoEnt);
    CHECK(sched.requests.size() == 1 && sched.requests[0].skipped && sched.requests[0].fence->failed());
    CHECK(r.sobj(out)->fence().get() == sched.requests[0].fence.get());
    CHECK(rsvd2 == 0 && plan.out_fd == -1 && r.files.open_count() == open);
  }

  // Gen 7: SOL reset, and the parser's shadow started privileged with its trampoline after it.
  {
    Rig r(facts_for(Platform::Haswell, false, false));
    FakeIntelMemSubmission sched(r.arena);
    I915SpaceConfig g;
    g.start = 8192;
    g.end = 2ull << 30;
    g.aliasing = true;
    CHECK(r.bindings.set_ggtt(g) == 0);
    const uint32_t batch = r.create(4096);
    write_dwords(r, batch, {0, kBbe});
    r.put_objects({Rig::entry(batch)});
    u::I915GemExecbuffer2 a = r.args(1, u::kI915ExecGen7SolReset);
    a.batch_len = 8;
    I915ExecPlan plan(r.arena);
    CHECK(r.run(a, &plan) == 0 && r.eb.place(plan) == 0 && r.eb.relocate(plan, r.user) == 0 && r.eb.parse(plan) == 0);
    uint64_t rsvd2 = 0;
    CHECK(r.eb.submit(plan, sched, false, &rsvd2) == 0);
    const std::vector<uint32_t>& d = sched.requests[0].dwords;
    CHECK(d.size() == 9 + 1 + 2 + 2);
    CHECK(d[0] == 0x11000007 && d[1] == 0x5280 && d[2] == 0 && d[3] == 0x5284 && d[5] == 0x5288 && d[7] == 0x528c && d[8] == 0);
    CHECK(d[9] == 0);   // MI_NOOP
    CHECK(d[10] == 0x18800000 && d[11] == static_cast<uint32_t>(plan.shadow_address));   // privileged: no non-secure bit
    CHECK(d[12] == (0x18800000u | 0x100u | 0x2000u) && d[13] == static_cast<uint32_t>(plan.shadow_address + 8));
    CHECK(sched.requests[0].resources->shadow.get() == plan.shadow.get());
    I915Binding copy;
    CHECK(r.bindings.ggtt()->lookup(*plan.shadow, &copy) && copy.active.get() == sched.requests[0].fence.get());
    // The batch_len 0 batch runs unparsed and unprivileged.
    a = r.args(1);
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    const std::vector<uint32_t>& u2 = sched.requests[1].dwords;
    CHECK(u2.size() == 2 && u2[0] == (0x18800000u | 0x100u | 0x2000u));
  }

  // Gen 4 secure batch: started privileged.
  {
    I915DeviceFacts f = facts_for(Platform::I965G, false, false);
    Rig r(f);
    FakeIntelMemSubmission sched(r.arena);
    I915SpaceConfig g;
    g.end = 512ull << 20;
    g.mappable_end = 256ull << 20;
    CHECK(r.bindings.set_ggtt(g) == 0);
    const uint32_t batch = r.create();
    r.put_objects({Rig::entry(batch)});
    IntelMemCaller root{};
    root.drm_master = true;
    root.sys_admin = true;
    u::I915GemExecbuffer2 a = r.args(1, u::kI915ExecSecure);
    CHECK(r.eb.execute(&a, root, r.user, sched, false) == 0);
    a = r.args(1);
    CHECK(r.eb.execute(&a, root, r.user, sched, false) == 0);
    CHECK(sched.requests.size() == 2 && sched.requests[0].dwords[0] != sched.requests[1].dwords[0]);
    CHECK((sched.requests[1].dwords[0] & 0x100u) != 0 && (sched.requests[0].dwords[0] & 0x100u) == 0);   // I965 non-secure bit
  }

  // A virtual engine (load balance over the two video engines): one request that may run on either.
  {
    Rig r(facts_for(Platform::Skylake));
    FakeIntelMemSubmission sched(r.arena);
    const uint32_t ctx = r.new_context();
    u::I915ContextEnginesLoadBalance lb{};
    lb.base.name = u::kI915ContextEnginesExtLoadBalance;
    lb.engine_index = 1;
    lb.num_siblings = 2;
    CHECK(r.user.put(kExt, lb));
    CHECK(r.user.put(kExt + u::kI915ContextEnginesLoadBalanceEnginesOffset, u::I915EngineClassInstance{V, 0}));
    CHECK(r.user.put(kExt + u::kI915ContextEnginesLoadBalanceEnginesOffset + 4, u::I915EngineClassInstance{V, 1}));
    CHECK(r.set_engines(ctx, kExt, {{R, 0}, {0xffff, 0xffff}}) == 0);
    const uint32_t batch = r.create();
    r.put_objects({Rig::entry(batch)});
    u::I915GemExecbuffer2 a = r.args(1, 1);   // map slot 1
    a.rsvd1 = ctx;
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    CHECK(sched.requests.size() == 1 && sched.requests[0].engines.size() == 2);
    CHECK(sched.requests[0].engines[0] == pack_engine(V, 0) && sched.requests[0].engines[1] == pack_engine(V, 1));
    a.flags = 0;   // slot 0: render
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0 && sched.requests[1].engines.size() == 1);
  }

  // A parallel context: one request per batch, each on its engine; the call's fence is their array.
  {
    Rig r(facts_for(Platform::Skylake));
    FakeIntelMemSubmission sched(r.arena);
    const uint32_t par = r.new_context();
    u::I915ContextEnginesParallelSubmit ps{};
    ps.base.name = u::kI915ContextEnginesExtParallelSubmit;
    ps.width = 2;
    ps.num_siblings = 1;
    CHECK(r.user.put(kExt, ps));
    CHECK(r.user.put(kExt + u::kI915ContextEnginesParallelSubmitEnginesOffset, u::I915EngineClassInstance{V, 0}));
    CHECK(r.user.put(kExt + u::kI915ContextEnginesParallelSubmitEnginesOffset + 4, u::I915EngineClassInstance{V, 1}));
    CHECK(r.set_engines(par, kExt, {{0xffff, 0xffff}}) == 0);
    const uint32_t b0 = r.create(4096), b1 = r.create(4096), sig = r.syncobj(false);
    CHECK(r.user.put(kFences, u::I915GemExecFence{sig, u::kI915ExecFenceSignal}));
    r.put_objects({Rig::entry(b0), Rig::entry(b1)});
    u::I915GemExecbuffer2 a = r.args(2, u::kI915ExecFenceArray);
    a.rsvd1 = par;
    a.cliprects_ptr = kFences;
    a.num_cliprects = 1;
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == 0);
    CHECK(sched.requests.size() == 2 && sched.requests[0].batch == 0 && sched.requests[1].batch == 1);
    CHECK(sched.requests[0].engines[0] == pack_engine(V, 0) && sched.requests[1].engines[0] == pack_engine(V, 1));
    FenceRef done = r.sobj(sig)->fence();
    CHECK(done && done->kind() == IntelMemDmaFence::Kind::Array && done->members().count() == 2);
    CHECK(!done->signaled());
    sched.complete(0);
    sched.complete(1);
    CHECK(done->signaled());
  }

  // Failures: the scheduler cannot make the request, or an await or the emission fails after it was made (then the request is
  // queued skipped and the signals still come).
  {
    Rig r(facts_for(Platform::Skylake));
    FakeIntelMemSubmission sched(r.arena);
    const uint32_t batch = r.create(), sig = r.syncobj(false);
    CHECK(r.user.put(kFences, u::I915GemExecFence{sig, u::kI915ExecFenceSignal}));
    r.put_objects({Rig::entry(batch)});
    u::I915GemExecbuffer2 a = r.args(1, u::kI915ExecFenceArray);
    a.cliprects_ptr = kFences;
    a.num_cliprects = 1;
    sched.create_error = -err::kIo;
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == -err::kIo && sched.requests.empty() && !r.sobj(sig)->fence());
    sched.create_error = 0;
    FenceRef earlier = r.standalone();
    CHECK(r.gem.add_fence(*r.obj(batch), earlier, true));
    sched.await_error = -err::kNoMem;
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == -err::kNoMem);
    CHECK(sched.requests.size() == 1 && sched.requests[0].skipped && r.sobj(sig)->fence().get() == sched.requests[0].fence.get());
    sched.await_error = 0;
    sched.emit_error = -err::kNoMem;
    CHECK(r.eb.execute(&a, r.caller, r.user, sched, false) == -err::kNoMem && sched.requests[1].skipped);
    sched.emit_error = 0;
    // Before place(): refused.
    I915ExecPlan unplaced(r.arena);
    CHECK(r.run(r.args(1), &unplaced) == 0);
    uint64_t rsvd2 = 0;
    CHECK(r.eb.submit(unplaced, sched, false, &rsvd2) == -err::kInval);
    // Every allocation failing in turn: the call fails cleanly or succeeds, and no binding stays pinned.
    for (uint32_t n = 0; n < 60; ++n) {
      a = r.args(1);
      r.arena.fail_after(n);
      const int32_t got = r.eb.execute(&a, r.caller, r.user, sched, false);
      r.arena.clear_failures();
      CHECK(got == 0 || got == -err::kNoMem);
    }
    SharedPointer<IntelMemI915Context> ctx;
    IntelMemI915AddressSpace* space = nullptr;
    CHECK(r.contexts.lookup(0, &ctx) == 0 && r.bindings.space_for_context(*ctx, &space) == 0);
    I915Binding copy;
    CHECK(space->lookup(*r.obj(batch), &copy) && copy.pins == 0 && space->consistent());
  }
}

// ---------------------------------------------------------------- step 7: relocations

void place(I915ExecPlan& plan, std::vector<uint64_t> addresses) {
  for (size_t i = 0; i < addresses.size(); ++i) {
    I915ExecObject& o = plan.objects[i];
    o.address = addresses[i];
    o.placed = true;
    o.moved = o.entry.offset != addresses[i];
  }
}

void test_relocations() {
  for (Platform p : {Platform::Skylake, Platform::Haswell}) {
    const bool wide = p == Platform::Skylake;
    Rig r(facts_for(p));
    const uint32_t target = r.create(4096), batch = r.create(8192);
    CHECK(r.gem.pin_pages(*r.obj(batch)) == 0);
    std::vector<u::I915GemRelocationEntry> relocs(4);
    relocs[0] = {target, 0x10, 0x100, 0, u::kI915GemDomainRender, u::kI915GemDomainRender};   // writes the target
    relocs[1] = {target, static_cast<uint32_t>(-0x40), 0x108, 0, u::kI915GemDomainSampler, 0};   // negative delta
    relocs[2] = {target, 0, 0x110, 0x200000, u::kI915GemDomainSampler, 0};                     // presumed right: skipped
    relocs[3] = {batch, 4, 0x118, 0, u::kI915GemDomainCommand, 0};                             // into itself
    for (size_t i = 0; i < relocs.size(); ++i) CHECK(r.user.put(kRelocs + 32 * i, relocs[i]));
    u::I915GemExecObject2 be = Rig::entry(batch);
    be.relocation_count = 4;
    be.relocs_ptr = kRelocs;
    be.flags = u::kExecObjectAsync;
    r.put_objects({Rig::entry(target), be});
    I915ExecPlan plan(r.arena);
    CHECK(r.run(r.args(2), &plan) == 0 && plan.relocations);
    place(plan, {0x200000, 0x40000});
    CHECK(r.eb.relocate(plan, r.user) == 0);
    const uint64_t mask = wide ? ~uint64_t{0} : 0xffffffffull;
    CHECK((r.read64(batch, 0x100) & mask) == 0x200010);
    CHECK((r.read64(batch, 0x108) & mask) == ((0x200000 - 0x40) & mask));
    CHECK(r.read64(batch, 0x110) == 0);   // skipped
    CHECK((r.read64(batch, 0x118) & mask) == 0x40004);
    // The user's presumed offsets follow; the write domain marks the target written; the batch is no longer asynchronous.
    CHECK(r.user.get<u::I915GemRelocationEntry>(kRelocs).presumed_offset == 0x200000);
    CHECK(r.user.get<u::I915GemRelocationEntry>(kRelocs + 96).presumed_offset == 0x40000);
    CHECK((plan.objects[0].flags & u::kExecObjectWrite) && !(plan.objects[1].flags & u::kExecObjectAsync));
    // Offsets written back (canonical) for objects that moved.
    r.eb.write_back_offsets(plan, r.user);
    CHECK(r.user.get<u::I915GemExecObject2>(kBuf).offset == 0x200000 && r.user.get<u::I915GemExecObject2>(kBuf + 56).offset == 0x40000);
  }

  Rig r(facts_for(Platform::Skylake));
  const uint32_t target = r.create(4096), batch = r.create(8192);
  CHECK(r.gem.pin_pages(*r.obj(batch)) == 0);
  auto try_reloc = [&](u::I915GemRelocationEntry reloc, uint64_t flags = 0, std::vector<uint64_t> at = {0x1000, 0x80000}) {
    CHECK(r.user.put(kRelocs, reloc));
    u::I915GemExecObject2 be = Rig::entry(batch);
    be.relocation_count = 1;
    be.relocs_ptr = kRelocs;
    r.put_objects({Rig::entry(target), be});
    I915ExecPlan plan(r.arena);
    const int32_t prepared = r.run(r.args(2, flags), &plan);
    if (prepared != 0) return prepared;
    place(plan, at);
    return r.eb.relocate(plan, r.user);
  };
  CHECK(try_reloc({target, 0, 0, 0, 0, 0}) == 0);
  CHECK(try_reloc({55, 0, 0, 0, 0, 0}) == -err::kNoEnt);
  CHECK(try_reloc({0, 0, 0x20, 0, 0, 0}, u::kI915ExecHandleLut) == 0);   // index 0 = the target
  CHECK(r.read64(batch, 0x20) == 0x1000);
  CHECK(try_reloc({2, 0, 0, 0, 0, 0}, u::kI915ExecHandleLut) == -err::kNoEnt);
  CHECK(try_reloc({target, 0, 0, 0, u::kI915GemDomainRender | u::kI915GemDomainSampler, u::kI915GemDomainRender | u::kI915GemDomainSampler}) ==
        -err::kInval);   // two write domains
  CHECK(try_reloc({target, 0, 0, 0, u::kI915GemDomainGtt, 0}) == -err::kInval);   // not a GPU domain
  CHECK(try_reloc({target, 0, 0, 0, 1, 0}) == -err::kInval);                      // the CPU domain
  CHECK(try_reloc({target, 0, 8192 - 8, 0, 0, 0}) == 0);
  CHECK(try_reloc({target, 0, 8192 - 4, 0, 0, 0}) == -err::kInval);   // a 64-bit value runs past the end
  CHECK(try_reloc({target, 0, 6, 0, 0, 0}) == -err::kInval);
  // A wrong offset whose presumed value is right is never checked (the reference returns before the bounds check).
  CHECK(try_reloc({target, 0, 9000, 0x1000, 0, 0}) == 0);
  // NO_RELOC: skipped unless an object moved.
  CHECK(r.user.put(kRelocs, u::I915GemRelocationEntry{target, 0, 0x40, 0, 0, 0}));
  u::I915GemExecObject2 te = Rig::entry(target);
  te.offset = 0x1000;
  u::I915GemExecObject2 be = Rig::entry(batch);
  be.offset = 0x80000;
  be.relocation_count = 1;
  be.relocs_ptr = kRelocs;
  r.put_objects({te, be});
  I915ExecPlan still(r.arena);
  CHECK(r.run(r.args(2, u::kI915ExecNoReloc), &still) == 0 && !still.relocations);
  place(still, {0x1000, 0x80000});
  CHECK(r.eb.relocate(still, r.user) == 0 && r.read64(batch, 0x40) == 0);
  I915ExecPlan moved(r.arena);
  CHECK(r.run(r.args(2, u::kI915ExecNoReloc), &moved) == 0);
  place(moved, {0x3000, 0x80000});
  CHECK(r.eb.relocate(moved, r.user) == 0 && r.read64(batch, 0x40) == 0x3000);
  // An address above 47 bits is written in canonical form.
  CHECK(try_reloc({target, 0, 0x48, 0, 0, 0}, 0, {0x0000800000000000ull, 0x80000}) == 0);
  CHECK(r.read64(batch, 0x48) == 0xffff800000000000ull);
  // A handle listed twice: relocations by handle find the later entry.
  {
    CHECK(r.user.put(kRelocs, u::I915GemRelocationEntry{target, 0, 0x50, 0, 0, 0}));
    u::I915GemExecObject2 b2 = Rig::entry(batch);
    b2.relocation_count = 1;
    b2.relocs_ptr = kRelocs;
    r.put_objects({Rig::entry(target), Rig::entry(target), b2});
    I915ExecPlan dup(r.arena);
    CHECK(r.run(r.args(3), &dup) == 0);
    place(dup, {0x1000, 0x5000, 0x80000});
    CHECK(r.eb.relocate(dup, r.user) == 0 && r.read64(batch, 0x50) == 0x5000);
  }
  // An unreadable relocation array, an object without pages, a relocation before placement.
  u::I915GemExecObject2 bad = Rig::entry(batch);
  bad.relocation_count = 2;
  bad.relocs_ptr = kRelocs + 0x4000 - 32;
  CHECK(r.user.put(bad.relocs_ptr, u::I915GemRelocationEntry{target, 0, 0, 0x1000, 0, 0}));   // the first is fine (and skipped)
  r.put_objects({Rig::entry(target), bad});
  I915ExecPlan faulty(r.arena);
  CHECK(r.run(r.args(2), &faulty) == 0);
  place(faulty, {0x1000, 0x80000});
  CHECK(r.eb.relocate(faulty, r.user) == -err::kFault);
  const uint32_t unpinned = r.create();
  u::I915GemExecObject2 ue = Rig::entry(unpinned);
  ue.relocation_count = 1;
  ue.relocs_ptr = kRelocs;
  r.put_objects({Rig::entry(target), ue});
  I915ExecPlan nopages(r.arena);
  CHECK(r.run(r.args(2), &nopages) == 0);
  place(nopages, {0x1000, 0x80000});
  CHECK(r.eb.relocate(nopages, r.user) == -err::kFault);
  I915ExecPlan unplaced(r.arena);
  CHECK(r.run(r.args(2), &unplaced) == 0);
  CHECK(r.eb.relocate(unplaced, r.user) == -err::kInval);
  // Sandy Bridge: an instruction-domain write needs the target in the GGTT as well.
  Rig snb(facts_for(Platform::SandyBridge, false, false));
  const uint32_t st = snb.create(), sb = snb.create();
  CHECK(snb.gem.pin_pages(*snb.obj(sb)) == 0);
  CHECK(snb.user.put(kRelocs, u::I915GemRelocationEntry{st, 0, 0, 0, u::kI915GemDomainInstruction, u::kI915GemDomainInstruction}));
  u::I915GemExecObject2 se = Rig::entry(sb);
  se.relocation_count = 1;
  se.relocs_ptr = kRelocs;
  snb.put_objects({Rig::entry(st), se});
  I915ExecPlan sp(snb.arena);
  CHECK(snb.run(snb.args(2), &sp) == 0);
  place(sp, {0x10000, 0x20000});
  CHECK(snb.eb.relocate(sp, snb.user) == 0 && sp.objects[0].global_bind && !sp.objects[1].global_bind);
  CHECK((snb.read64(sb, 0) & 0xffffffffull) == 0x10000);
}

// ---------------------------------------------------------------- faults and flips

// Every user access of a full call (objects, extension, fences, values) failing in turn: EFAULT each time, never a crash.
void test_faults() {
  Rig r(facts_for(Platform::Skylake));
  const uint32_t tl = r.syncobj(true);
  const uint32_t batch = r.create();
  r.put_objects({Rig::entry(r.create()), Rig::entry(batch)});
  u::I915GemExecbufferExtTimelineFences e{};
  e.base.name = u::kDrmI915GemExecbufferExtTimelineFences;
  e.fence_count = 2;
  e.handles_ptr = kFences;
  e.values_ptr = kValues;
  CHECK(r.user.put(kExt, e));
  CHECK(r.user.put(kFences, u::I915GemExecFence{tl, u::kI915ExecFenceWait}));
  CHECK(r.user.put(kFences + 8, u::I915GemExecFence{tl, u::kI915ExecFenceSignal}));
  u::I915GemExecbuffer2 a = r.args(2, u::kI915ExecUseExtensions);
  a.cliprects_ptr = kExt;
  CHECK(r.run(a) == 0);
  const uint64_t before = r.user.accesses();
  CHECK(r.run(a) == 0);
  const uint64_t accesses = r.user.accesses() - before;
  CHECK(accesses >= 8);
  for (uint64_t n = 0; n < accesses; ++n) {
    r.user.fail_after(static_cast<int64_t>(n));
    CHECK(r.run(a) == -err::kFault);
  }
  r.user.fail_after(-1);
  CHECK(r.run(a) == 0);
}

// The whole ioctl (execute) under a fault at every user access and every bit flip of its objects: an error from the documented set or
// success, and afterwards no binding pinned, no overlap, the address space consistent.
void test_execute_robustness() {
  for (Platform p : {Platform::Skylake, Platform::Haswell}) {
    Rig r(facts_for(p, false, false));
    FakeIntelMemSubmission sched(r.arena);
    if (p == Platform::Haswell) {
      I915SpaceConfig g;
      g.start = 8192;
      g.end = 2ull << 30;
      g.aliasing = true;
      CHECK(r.bindings.set_ggtt(g) == 0);
    }
    const uint32_t data = r.create(), batch = r.create(16384);
    write_dwords(r, batch, {0, 0, 0x05000000, 0});
    CHECK(r.user.put(kRelocs, u::I915GemRelocationEntry{0, 0, 0x100, 0, u::kI915GemDomainRender, u::kI915GemDomainRender}));
    std::vector<u::I915GemExecObject2> list = {Rig::entry(data), Rig::entry(batch)};
    list[1].relocation_count = 1;
    list[1].relocs_ptr = kRelocs;
    auto call = [&] {
      u::I915GemExecbuffer2 a = r.args(2, u::kI915ExecHandleLut);
      a.batch_len = 16;
      return r.eb.execute(&a, r.caller, r.user, sched, false);
    };
    r.put_objects(list);
    CHECK(call() == 0);
    r.put_objects(list);
    const uint64_t before = r.user.accesses();
    CHECK(call() == 0);
    const uint64_t accesses = r.user.accesses() - before;
    CHECK(accesses >= 4);
    for (uint64_t n = 0; n < accesses; ++n) {
      r.put_objects(list);
      r.user.fail_after(static_cast<int64_t>(n));
      const int32_t got = call();
      r.user.fail_after(-1);
      CHECK(got == 0 || got == -err::kFault);   // (the offset and presumed-offset write-backs ignore faults)
    }
    auto allowed = [](int32_t e) {
      return e == 0 || e == -err::kInval || e == -err::kFault || e == -err::kNoEnt || e == -err::kNoSpc || e == -err::kNoMem;
    };
    for (size_t bit = 0; bit < 2 * 56 * 8; ++bit) {
      std::vector<uint8_t> raw(2 * 56);
      memcpy(raw.data(), list.data(), raw.size());
      raw[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      CHECK(r.user.poke(kBuf, raw.data(), raw.size()));
      const int32_t got = call();
      CHECK(allowed(got));
      // The GPU finishes each call before the next (else a misplaced, still-busy binding is waited for, which the fake waiter
      // reports as a timeout).
      for (size_t i = 0; i < sched.requests.size(); ++i) {
        if (!sched.requests[i].fence->signaled()) sched.complete(i);
      }
    }
    for (size_t i = 0; i < sched.requests.size(); ++i) sched.complete(i);
    SharedPointer<IntelMemI915Context> ctx;
    IntelMemI915AddressSpace* space = nullptr;
    CHECK(r.contexts.lookup(0, &ctx) == 0 && r.bindings.space_for_context(*ctx, &space) == 0);
    CHECK(space->consistent() && r.bind.overlaps == 0);
    for (uint32_t h : {data, batch}) {
      I915Binding copy;
      if (space->lookup(*r.obj(h), &copy)) CHECK(copy.pins == 0);
    }
  }
}

// Every single-bit flip of a valid call's arguments and objects: an error code from the documented set or success, no crash, no leak.
void test_flips() {
  Rig r(facts_for(Platform::Skylake));
  const uint32_t data = r.create(), batch = r.create(16384);
  const uint32_t so = r.syncobj(true);
  CHECK(r.user.put(kFences, u::I915GemExecFence{so, u::kI915ExecFenceWait}));
  std::vector<u::I915GemExecObject2> list = {Rig::entry(data, u::kExecObjectWrite), Rig::entry(batch)};
  list[0].alignment = 4096;
  u::I915GemExecbuffer2 a = r.args(2, u::kI915ExecFenceArray | u::kI915ExecHandleLut);
  a.cliprects_ptr = kFences;
  a.num_cliprects = 1;
  a.batch_len = 64;
  r.put_objects(list);
  CHECK(r.run(a) == 0);
  auto allowed = [](int32_t e) {
    return e == 0 || e == -err::kInval || e == -err::kFault || e == -err::kNoEnt || e == -err::kPerm || e == -err::kNoMem || e == -24;
  };
  uint8_t bytes[sizeof(a)];
  memcpy(bytes, &a, sizeof(a));
  for (size_t bit = 0; bit < sizeof(a) * 8; ++bit) {
    uint8_t flipped[sizeof(a)];
    memcpy(flipped, bytes, sizeof(a));
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    u::I915GemExecbuffer2 f{};
    memcpy(&f, flipped, sizeof(f));
    const int32_t got = r.run(f);
    CHECK(allowed(got));
  }
  for (size_t bit = 0; bit < 2 * 56 * 8; ++bit) {
    std::vector<uint8_t> raw(2 * 56);
    memcpy(raw.data(), list.data(), raw.size());
    raw[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(r.user.poke(kBuf, raw.data(), raw.size()));
    const int32_t got = r.run(a);
    CHECK(allowed(got));
  }
  r.put_objects(list);
  CHECK(r.run(a) == 0);
  CHECK(r.files.open_count() == 0);
}

}  // namespace

int main() {
  test_arguments();
  test_secure();
  test_fence_array();
  test_timeline_fences();
  test_sync_files();
  test_engines();
  test_objects();
  test_placement();
  test_relocations();
  test_parser();
  test_submit();
  test_faults();
  test_flips();
  test_execute_robustness();
  if (g_failed != 0) {
    printf("IntelMemI915ExecbufferTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelMemI915ExecbufferTest: all passed\n");
  return 0;
}
