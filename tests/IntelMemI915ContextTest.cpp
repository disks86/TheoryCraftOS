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

// The i915 VM and context ioctls (IoctlSemantics 1.12): ids, reference counting of address spaces, every context parameter on proto
// and real contexts with its error order, the engine map and its extensions, SSEU on gen 11, GET_RESET_STATS, faults in user memory,
// and several threads on one file.
#include <stdio.h>
#include <string.h>
#include <thread>
#include <initializer_list>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelMemUser.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Context.hpp"

using namespace hardware::intel_mem;
namespace u = hardware::intel_mem::uapi_i915;
using drivertest::DmaArena;
using drivertest::FakeIntelMemUser;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kArgs = 0x10000;
constexpr uint64_t kExt = 0x20000;
constexpr uint64_t kExt2 = 0x21000;

class FakeVmBackend final : public IIntelMemI915VmBackend {
 public:
  int32_t create_vm(uint64_t* token, uint64_t* total) override {
    if (fail) return -err::kNoMem;
    *token = __atomic_add_fetch(&next, 1, __ATOMIC_RELAXED);
    *total = 1ull << 48;
    __atomic_add_fetch(&live, 1, __ATOMIC_RELAXED);
    return 0;
  }
  void destroy_vm(uint64_t) override { __atomic_sub_fetch(&live, 1, __ATOMIC_RELAXED); }
  bool fail = false;
  uint64_t next = 0;
  int64_t live = 0;
};

I915DeviceFacts skylake() {
  I915DeviceFacts f = make_i915_facts(make_device(Platform::Skylake, 7), 0x1912);
  f.topology.max_slices = 1;
  f.topology.max_subslices = 4;
  f.topology.max_eus_per_subslice = 8;
  CHECK(f.topology.set_subslice(0, 0, 0xff));
  CHECK(f.topology.set_subslice(0, 1, 0xff));
  CHECK(f.topology.set_subslice(0, 2, 0xff));
  CHECK(f.add_engine(I915EngineClass::Render, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Copy, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Video, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Video, 0, true, 1));
  CHECK(f.add_engine(I915EngineClass::VideoEnhance, 0, true, 0));
  return f;
}

// Ice Lake GT2: one slice of eight subslices of eight EUs.
I915DeviceFacts icelake() {
  I915DeviceFacts f = make_i915_facts(make_device(Platform::IceLake, 0), 0x8a52);
  f.topology.max_slices = 1;
  f.topology.max_subslices = 8;
  f.topology.max_eus_per_subslice = 8;
  for (uint32_t s = 0; s < 8; ++s) CHECK(f.topology.set_subslice(0, s, 0xff));
  CHECK(f.add_engine(I915EngineClass::Render, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Copy, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Video, 0, true, 0));
  CHECK(f.add_engine(I915EngineClass::Video, 0, true, 1));
  return f;
}

struct Rig {
  explicit Rig(const I915DeviceFacts& f) : facts(f), file(facts, device, backend, arena, 4ull << 30) {
    user.map(kArgs, 0x1000);
    user.map(kExt, 0x2000);
    CHECK(file.open() == 0);
  }
  I915DeviceFacts facts;
  IntelMemI915DeviceState device;
  FakeVmBackend backend;
  DmaArena arena;
  FakeIntelMemUser user;
  IntelMemI915File file;
  IntelMemCaller caller{};
  IntelMemCaller admin{true, true, true, true};

  int32_t create(uint32_t* id, uint32_t flags = 0, uint64_t extensions = 0, const IntelMemCaller* who = nullptr) {
    u::I915GemContextCreateExt a{};
    a.flags = flags;
    a.extensions = extensions;
    const int32_t r = file.context_create(&a, who ? *who : caller, user);
    if (id) *id = a.ctx_id;
    return r;
  }
  int32_t set(uint32_t ctx, uint64_t param, uint64_t value, uint32_t size = 0, const IntelMemCaller* who = nullptr) {
    u::I915GemContextParam p{};
    p.ctx_id = ctx;
    p.param = param;
    p.value = value;
    p.size = size;
    return file.context_setparam(&p, who ? *who : caller, user);
  }
  int32_t get(uint32_t ctx, uint64_t param, uint64_t* value, uint32_t* size = nullptr) {
    u::I915GemContextParam p{};
    p.ctx_id = ctx;
    p.param = param;
    p.size = size ? *size : 0;
    p.value = value ? *value : 0;
    const int32_t r = file.context_getparam(&p, user);
    if (value) *value = p.value;
    if (size) *size = p.size;
    return r;
  }
  // Writes an engine map at kArgs: the extension pointer and the class:instance pairs.
  uint32_t engines(uint64_t extensions, std::vector<std::pair<uint16_t, uint16_t>> list) {
    CHECK(user.put(kArgs, extensions));
    for (size_t i = 0; i < list.size(); ++i) {
      u::I915EngineClassInstance ci{list[i].first, list[i].second};
      CHECK(user.put(kArgs + 8 + 4 * i, ci));
    }
    return static_cast<uint32_t>(8 + 4 * list.size());
  }
};

void test_vms() {
  Rig r(skylake());
  CHECK(r.backend.live == 1);   // the default context's private VM
  u::I915GemVmControl v{};
  CHECK(r.file.vm_create(&v, r.user) == 0);
  CHECK(v.vm_id == 1);
  u::I915GemVmControl v2{};
  CHECK(r.file.vm_create(&v2, r.user) == 0);
  CHECK(v2.vm_id == 2);
  CHECK(r.backend.live == 3);
  u::I915GemVmControl bad{};
  bad.flags = 1;
  CHECK(r.file.vm_create(&bad, r.user) == -err::kInval);
  // An extension on VM_CREATE: none is defined, EINVAL, and the VM goes again.
  u::I915UserExtension ext{};
  ext.name = 0;
  CHECK(r.user.put(kExt, ext));
  u::I915GemVmControl with{};
  with.extensions = kExt;
  CHECK(r.file.vm_create(&with, r.user) == -err::kInval);
  with.extensions = 0x900000;   // unmapped
  CHECK(r.file.vm_create(&with, r.user) == -err::kFault);
  CHECK(r.backend.live == 3);
  // Destroy: flags/extensions EINVAL, unknown ENOENT, the lowest id is reused.
  u::I915GemVmControl d{};
  d.vm_id = 1;
  d.extensions = 1;
  CHECK(r.file.vm_destroy(d) == -err::kInval);
  d.extensions = 0;
  CHECK(r.file.vm_destroy(d) == 0);
  CHECK(r.file.vm_destroy(d) == -err::kNoEnt);
  CHECK(r.backend.live == 2);
  CHECK(r.file.vm_create(&v, r.user) == 0);
  CHECK(v.vm_id == 1);
  // A context that uses a VM keeps it alive after VM_DESTROY.
  uint32_t ctx = 0;
  CHECK(r.create(&ctx) == 0);
  CHECK(r.set(ctx, u::kI915ContextParamVm, 2, 4) == -err::kInval);
  CHECK(r.set(ctx, u::kI915ContextParamVm, 9) == -err::kNoEnt);
  CHECK(r.set(ctx, u::kI915ContextParamVm, (1ull << 32) | 2) == -err::kNoEnt);
  CHECK(r.set(ctx, u::kI915ContextParamVm, 2) == 0);
  d.vm_id = 2;
  CHECK(r.file.vm_destroy(d) == 0);
  CHECK(r.backend.live == 3);
  uint64_t gtt = 0;
  CHECK(r.get(ctx, u::kI915ContextParamGttSize, &gtt) == 0);   // finalizes: no new VM, it has one
  CHECK(gtt == 1ull << 48);
  CHECK(r.backend.live == 3);
  // GETPARAM(VM) hands out a new id for the same VM.
  uint64_t id = 0;
  CHECK(r.get(ctx, u::kI915ContextParamVm, &id) == 0);
  CHECK(id == 2);
  CHECK(r.set(ctx, u::kI915ContextParamVm, 1) == -err::kInval);   // only on a proto-context
  u::I915GemContextDestroy cd{};
  cd.ctx_id = ctx;
  CHECK(r.file.context_destroy(cd) == 0);
  CHECK(r.backend.live == 3);   // id 2 still holds it
  d.vm_id = 2;
  CHECK(r.file.vm_destroy(d) == 0);
  CHECK(r.backend.live == 2);
  CHECK(r.file.vm_count() == 1);
  // Backend failure.
  r.backend.fail = true;
  CHECK(r.file.vm_create(&v, r.user) == -err::kNoMem);
  r.backend.fail = false;

  // Without full PPGTT: ENODEV, and GTT_SIZE is the GGTT.
  Rig ivb(make_i915_facts(make_device(Platform::IvyBridge, 0), 0x0162));
  CHECK(ivb.file.vm_create(&v, ivb.user) == -err::kNoDev);
  CHECK(ivb.get(0, u::kI915ContextParamGttSize, &gtt) == 0);
  CHECK(gtt == 4ull << 30);
  CHECK(ivb.get(0, u::kI915ContextParamVm, &id) == -err::kNoDev);
}

void test_create_destroy() {
  Rig r(skylake());
  uint32_t a = 0, b = 0, c = 0;
  CHECK(r.create(&a) == 0);
  CHECK(r.create(&b) == 0);
  CHECK(a == 1 && b == 2);
  CHECK(r.create(&c, 4) == -err::kInval);   // unknown flag
  CHECK(r.create(&c, u::kI915ContextCreateFlagsSingleTimeline) == 0);
  CHECK(c == 3);
  u::I915GemContextDestroy d{};
  d.ctx_id = 0;
  CHECK(r.file.context_destroy(d) == -err::kNoEnt);   // the default context cannot be destroyed
  d.ctx_id = 1;
  d.pad = 1;
  CHECK(r.file.context_destroy(d) == -err::kInval);
  d.pad = 0;
  CHECK(r.file.context_destroy(d) == 0);
  CHECK(r.file.context_destroy(d) == -err::kNoEnt);
  CHECK(r.create(&c) == 0);
  CHECK(c == 1);   // lowest free id
  // A holder keeps a destroyed context, which is marked closed.
  SharedPointer<IntelMemI915Context> held;
  CHECK(r.file.lookup(2, &held) == 0);
  CHECK(!held->proto);
  d.ctx_id = 2;
  CHECK(r.file.context_destroy(d) == 0);
  CHECK(held->closed);
  CHECK(r.file.lookup(2, &held) == -err::kNoEnt);
  // Wedged device and banned client: EIO.
  r.device.set_terminally_wedged(true);
  CHECK(r.create(&c) == -err::kIo);
  r.device.set_terminally_wedged(false);
  r.file.set_banned(true);
  CHECK(r.create(&c) == -err::kIo);
  r.file.set_banned(false);
  // Ring-buffer parts: no single timeline. No engine with a context image: ENODEV.
  I915DeviceFacts snb = make_i915_facts(make_device(Platform::SandyBridge, 0), 0x0102);
  CHECK(snb.add_engine(I915EngineClass::Render, 0, true, 0));
  Rig s(snb);
  CHECK(s.create(&c, u::kI915ContextCreateFlagsSingleTimeline) == -err::kInval);
  CHECK(s.create(&c) == 0);
  I915DeviceFacts none = make_i915_facts(make_device(Platform::SandyBridge, 0), 0x0102);
  CHECK(none.add_engine(I915EngineClass::Render, 0, false, 0));
  Rig n(none);
  CHECK(n.create(&c) == -err::kNoDev);
}

void test_create_extensions() {
  Rig r(skylake());
  // A SETPARAM chain: priority -5, then bannable 0 (needs CAP_SYS_ADMIN).
  u::I915GemContextCreateExtSetparam one{};
  one.base.name = u::kI915ContextCreateExtSetparam;
  one.base.next_extension = kExt + 0x100;
  one.param.param = u::kI915ContextParamPriority;
  one.param.value = static_cast<uint64_t>(-5);
  CHECK(r.user.put(kExt, one));
  u::I915GemContextCreateExtSetparam two{};
  two.base.name = u::kI915ContextCreateExtSetparam;
  two.param.param = u::kI915ContextParamBannable;
  two.param.value = 0;
  CHECK(r.user.put(kExt + 0x100, two));
  uint32_t id = 0;
  CHECK(r.create(&id, u::kI915ContextCreateFlagsUseExtensions, kExt) == -err::kPerm);
  CHECK(r.file.context_count() == 1);
  CHECK(r.create(&id, u::kI915ContextCreateFlagsUseExtensions, kExt, &r.admin) == 0);
  uint64_t v = 0;
  CHECK(r.get(id, u::kI915ContextParamPriority, &v) == 0);
  CHECK(static_cast<int64_t>(v) == -5);
  CHECK(r.get(id, u::kI915ContextParamBannable, &v) == 0);
  CHECK(v == 0);
  // The extensions pointer is ignored without the flag.
  CHECK(r.create(&id, 0, 0x900000) == 0);
  // ctx_id must be 0 inside SETPARAM; CLONE (1) and unknown names are EINVAL; a fault is EFAULT.
  two.param.ctx_id = 3;
  two.param.param = u::kI915ContextParamPriority;
  two.base.next_extension = 0;
  CHECK(r.user.put(kExt + 0x100, two));
  CHECK(r.create(&id, u::kI915ContextCreateFlagsUseExtensions, kExt + 0x100) == -err::kInval);
  u::I915UserExtension clone{};
  clone.name = 1;
  CHECK(r.user.put(kExt2, clone));
  CHECK(r.create(&id, u::kI915ContextCreateFlagsUseExtensions, kExt2) == -err::kInval);
  CHECK(r.create(&id, u::kI915ContextCreateFlagsUseExtensions, 0x900000) == -err::kFault);
  // A setparam header readable but its body not: EFAULT.
  r.user.map(0x50000, 0x1000);
  u::I915UserExtension head{};
  CHECK(r.user.put(0x50000 + 0x1000 - sizeof(head), head));
  CHECK(r.create(&id, u::kI915ContextCreateFlagsUseExtensions, 0x50000 + 0x1000 - sizeof(head)) == -err::kFault);
  // A loop of links stops at the extension limit with E2BIG.
  u::I915GemContextCreateExtSetparam loop{};
  loop.base.name = u::kI915ContextCreateExtSetparam;
  loop.base.next_extension = kExt2 + 0x200;
  loop.param.param = u::kI915ContextParamRecoverable;
  loop.param.value = 1;
  CHECK(r.user.put(kExt2 + 0x200, loop));
  CHECK(r.create(&id, u::kI915ContextCreateFlagsUseExtensions, kExt2 + 0x200) == -err::kTooBig);
}

void test_params() {
  Rig r(skylake());
  uint32_t id = 0;
  CHECK(r.create(&id) == 0);
  uint64_t v = 0;
  // Defaults.
  CHECK(r.get(id, u::kI915ContextParamBannable, &v) == 0 && v == 1);
  CHECK(r.get(id, u::kI915ContextParamRecoverable, &v) == 0 && v == 1);
  CHECK(r.get(id, u::kI915ContextParamPersistence, &v) == 0 && v == 1);
  CHECK(r.get(id, u::kI915ContextParamNoErrorCapture, &v) == 0 && v == 0);
  CHECK(r.get(id, u::kI915ContextParamPriority, &v) == 0 && v == 0);
  CHECK(r.get(id, u::kI915ContextParamProtectedContent, &v) == 0 && v == 0);
  CHECK(r.get(99, u::kI915ContextParamPriority, &v) == -err::kNoEnt);
  for (uint64_t p : std::initializer_list<uint64_t>{u::kI915ContextParamBanPeriod, u::kI915ContextParamNoZeromap, u::kI915ContextParamEngines,
                     u::kI915ContextParamRingsize, u::kI915ContextParamContextImage, u::kI915ContextParamLowLatency, uint64_t{0x99}}) {
    CHECK(r.get(id, p, &v) == -err::kInval);
  }
  // NO_ERROR_CAPTURE, BANNABLE, RECOVERABLE.
  CHECK(r.set(id, u::kI915ContextParamNoErrorCapture, 1, 4) == -err::kInval);
  CHECK(r.set(id, u::kI915ContextParamNoErrorCapture, 7) == 0);
  CHECK(r.get(id, u::kI915ContextParamNoErrorCapture, &v) == 0 && v == 1);
  CHECK(r.set(id, u::kI915ContextParamBannable, 0) == -err::kPerm);
  CHECK(r.set(id, u::kI915ContextParamBannable, 0, 0, &r.admin) == 0);
  CHECK(r.set(id, u::kI915ContextParamBannable, 1) == 0);
  CHECK(r.set(id, u::kI915ContextParamRecoverable, 0) == 0);
  CHECK(r.get(id, u::kI915ContextParamRecoverable, &v) == 0 && v == 0);
  CHECK(r.set(id, u::kI915ContextParamRecoverable, 1, 8) == -err::kInval);
  // PRIORITY: size, range, CAP_SYS_NICE above 0.
  CHECK(r.set(id, u::kI915ContextParamPriority, 0, 4) == -err::kInval);
  CHECK(r.set(id, u::kI915ContextParamPriority, 1024, 0, &r.admin) == -err::kInval);
  CHECK(r.set(id, u::kI915ContextParamPriority, static_cast<uint64_t>(-1024)) == -err::kInval);
  CHECK(r.set(id, u::kI915ContextParamPriority, 1) == -err::kPerm);
  CHECK(r.set(id, u::kI915ContextParamPriority, 1023, 0, &r.admin) == 0);
  CHECK(r.set(id, u::kI915ContextParamPriority, static_cast<uint64_t>(-1023)) == 0);
  CHECK(r.get(id, u::kI915ContextParamPriority, &v) == 0 && static_cast<int64_t>(v) == -1023);
  // PERSISTENCE.
  CHECK(r.set(id, u::kI915ContextParamPersistence, 0, 4) == -err::kInval);
  CHECK(r.set(id, u::kI915ContextParamPersistence, 0) == 0);
  CHECK(r.get(id, u::kI915ContextParamPersistence, &v) == 0 && v == 0);
  CHECK(r.set(id, u::kI915ContextParamPersistence, 1) == 0);
  // Retired and read-only parameters, and the proto-only ones on a real context.
  for (uint64_t p : std::initializer_list<uint64_t>{u::kI915ContextParamBanPeriod, u::kI915ContextParamNoZeromap, u::kI915ContextParamRingsize,
                     u::kI915ContextParamGttSize, u::kI915ContextParamContextImage, uint64_t{0x99}}) {
    CHECK(r.set(id, p, 0) == -err::kInval);
  }
  CHECK(r.set(id, u::kI915ContextParamEngines, kArgs, 8) == -err::kInval);
  CHECK(r.set(id, u::kI915ContextParamProtectedContent, 0) == -err::kInval);
  CHECK(r.set(99, u::kI915ContextParamPriority, 0) == -err::kNoEnt);
  // LOW_LATENCY needs GuC submission; PROTECTED_CONTENT needs PXP.
  uint32_t p = 0;
  CHECK(r.create(&p) == 0);
  CHECK(r.set(p, u::kI915ContextParamLowLatency, 0) == -err::kInval);
  CHECK(r.set(p, u::kI915ContextParamProtectedContent, 1) == -err::kNoDev);
  CHECK(r.set(p, u::kI915ContextParamProtectedContent, 0) == 0);
  // SSEU is gen 11 only.
  CHECK(r.set(p, u::kI915ContextParamSseu, kArgs, 4) == -err::kInval);
  CHECK(r.set(p, u::kI915ContextParamSseu, kArgs, sizeof(u::I915GemContextParamSseu)) == -err::kNoDev);

  // Persistence without hang checking; non-persistence without engine reset or preemption.
  I915DeviceFacts f = skylake();
  f.hangcheck = false;
  Rig nh(f);
  CHECK(nh.create(&id) == 0);
  CHECK(nh.get(id, u::kI915ContextParamPersistence, &v) == 0 && v == 0);
  CHECK(nh.set(id, u::kI915ContextParamPersistence, 1) == -err::kInval);
  f = skylake();
  f.has_engine_reset = false;
  Rig ne(f);
  CHECK(ne.create(&id) == 0);
  CHECK(ne.set(id, u::kI915ContextParamPersistence, 0) == -err::kNoDev);
  // Priority without the scheduler: ENODEV.
  Rig snb(make_i915_facts(make_device(Platform::SandyBridge, 0), 0x0102));
  CHECK(snb.set(0, u::kI915ContextParamPriority, 0) == -err::kNoDev);
  CHECK(snb.set(0, u::kI915ContextParamPersistence, 0) == -err::kNoDev);
}

void test_engines() {
  Rig r(skylake());
  uint32_t id = 0;
  CHECK(r.create(&id) == 0);
  const uint16_t R = static_cast<uint16_t>(I915EngineClass::Render), C = static_cast<uint16_t>(I915EngineClass::Copy),
                 V = static_cast<uint16_t>(I915EngineClass::Video);
  // Size rules.
  CHECK(r.set(id, u::kI915ContextParamEngines, kArgs, 4) == -err::kInval);
  CHECK(r.set(id, u::kI915ContextParamEngines, kArgs, 14) == -err::kInval);
  CHECK(r.set(id, u::kI915ContextParamEngines, kArgs, 8 + 4 * 65) == -err::kInval);
  // Unknown engine: ENOENT; unreadable: EFAULT.
  uint32_t size = r.engines(0, {{R, 0}, {V, 5}});
  CHECK(r.set(id, u::kI915ContextParamEngines, kArgs, size) == -err::kNoEnt);
  CHECK(r.set(id, u::kI915ContextParamEngines, 0x900000, size) == -err::kFault);
  // A map with an empty slot, then load balancing into it.
  u::I915ContextEnginesLoadBalance lb{};
  lb.base.name = u::kI915ContextEnginesExtLoadBalance;
  lb.engine_index = 1;
  lb.num_siblings = 2;
  CHECK(r.user.put(kExt, lb));
  CHECK(r.user.put(kExt + u::kI915ContextEnginesLoadBalanceEnginesOffset, u::I915EngineClassInstance{V, 0}));
  CHECK(r.user.put(kExt + u::kI915ContextEnginesLoadBalanceEnginesOffset + 4, u::I915EngineClassInstance{V, 1}));
  size = r.engines(kExt, {{R, 0}, {0xffff, 0xffff}, {C, 0}});
  CHECK(r.set(id, u::kI915ContextParamEngines, kArgs, size) == 0);
  CHECK(r.set(id, u::kI915ContextParamEngines, kArgs, size) == -err::kInval);   // set once
  SharedPointer<IntelMemI915Context> c;
  CHECK(r.file.lookup(id, &c) == 0);
  CHECK(c->slots_.count() == 3);
  CHECK(c->slots_[0].type == I915SlotType::Physical && c->slots_[0].engine == pack_engine(R, 0));
  CHECK(c->slots_[1].type == I915SlotType::Balanced && c->slots_[1].num_siblings == 2);
  CHECK(c->siblings_[c->slots_[1].first_sibling + 1] == pack_engine(V, 1));
  CHECK(c->slots_[2].engine == pack_engine(C, 0));

  // Load balance errors, each on a fresh proto-context.
  auto try_lb = [&](u::I915ContextEnginesLoadBalance e, std::vector<std::pair<uint16_t, uint16_t>> sib,
                    std::vector<std::pair<uint16_t, uint16_t>> map) {
    uint32_t ctx = 0;
    CHECK(r.create(&ctx) == 0);
    e.base.name = u::kI915ContextEnginesExtLoadBalance;
    CHECK(r.user.put(kExt, e));
    for (size_t i = 0; i < sib.size(); ++i) {
      CHECK(r.user.put(kExt + u::kI915ContextEnginesLoadBalanceEnginesOffset + 4 * i, u::I915EngineClassInstance{sib[i].first, sib[i].second}));
    }
    const int32_t res = r.set(ctx, u::kI915ContextParamEngines, kArgs, r.engines(kExt, map));
    if (res == 0) {
      SharedPointer<IntelMemI915Context> held;
      return r.file.lookup(ctx, &held);   // the whole-map check when the context becomes real
    }
    return res;
  };
  u::I915ContextEnginesLoadBalance e{};
  e.engine_index = 2;
  e.num_siblings = 1;
  CHECK(try_lb(e, {{V, 0}}, {{0xffff, 0xffff}}) == -err::kInval);                         // index out of the map
  e.engine_index = 0;
  CHECK(try_lb(e, {{V, 0}}, {{R, 0}}) == -err::kExist);                                   // slot taken
  e.flags = 1;
  CHECK(try_lb(e, {{V, 0}}, {{0xffff, 0xffff}}) == -err::kInval);
  e.flags = 0;
  e.mbz64 = 1;
  CHECK(try_lb(e, {{V, 0}}, {{0xffff, 0xffff}}) == -err::kInval);
  e.mbz64 = 0;
  CHECK(try_lb(e, {{V, 9}}, {{0xffff, 0xffff}}) == -err::kInval);                         // unknown sibling
  CHECK(try_lb(e, {{V, 1}}, {{0xffff, 0xffff}}) == 0);                                    // one sibling: physical
  e.num_siblings = 0;
  CHECK(try_lb(e, {}, {{0xffff, 0xffff}}) == 0);                                           // no siblings: slot stays empty
  e.num_siblings = 2;
  CHECK(try_lb(e, {{V, 0}, {V, 0}}, {{0xffff, 0xffff}}) == -err::kInval);                 // duplicate, found when made real
  CHECK(try_lb(e, {{V, 0}, {C, 0}}, {{0xffff, 0xffff}}) == -err::kInval);                 // mixed classes
  // Unknown engine extension.
  u::I915UserExtension unknown{};
  unknown.name = 7;
  CHECK(r.user.put(kExt, unknown));
  uint32_t ctx = 0;
  CHECK(r.create(&ctx) == 0);
  CHECK(r.set(ctx, u::kI915ContextParamEngines, kArgs, r.engines(kExt, {{R, 0}})) == -err::kInval);
  // A failed map leaves the context without one, so a second attempt is allowed.
  CHECK(r.set(ctx, u::kI915ContextParamEngines, kArgs, r.engines(0, {{R, 0}})) == 0);

  // Bonds (gen 9: allowed, checked, ignored).
  u::I915ContextEnginesBond b{};
  b.base.name = u::kI915ContextEnginesExtBond;
  b.master = u::I915EngineClassInstance{R, 0};
  b.virtual_index = 0;
  b.num_bonds = 1;
  CHECK(r.user.put(kExt, b));
  CHECK(r.user.put(kExt + u::kI915ContextEnginesBondEnginesOffset, u::I915EngineClassInstance{V, 0}));
  CHECK(r.create(&ctx) == 0);
  CHECK(r.set(ctx, u::kI915ContextParamEngines, kArgs, r.engines(kExt, {{V, 0}})) == 0);
  b.virtual_index = 0;
  b.mbz64[2] = 1;
  CHECK(r.user.put(kExt, b));
  CHECK(r.create(&ctx) == 0);
  CHECK(r.set(ctx, u::kI915ContextParamEngines, kArgs, r.engines(kExt, {{V, 0}})) == -err::kInval);
  b.mbz64[2] = 0;
  b.master = u::I915EngineClassInstance{R, 3};
  CHECK(r.user.put(kExt, b));
  CHECK(r.create(&ctx) == 0);
  CHECK(r.set(ctx, u::kI915ContextParamEngines, kArgs, r.engines(kExt, {{V, 0}})) == -err::kInval);
  b.master = u::I915EngineClassInstance{R, 0};
  CHECK(r.user.put(kExt, b));
  CHECK(r.create(&ctx) == 0);
  CHECK(r.set(ctx, u::kI915ContextParamEngines, kArgs, r.engines(kExt, {{0xffff, 0xffff}})) == -err::kInval);   // not physical

  // Parallel submission without GuC: one sibling per batch only, width >= 2, no render, one class, consecutive logical instances.
  auto try_par = [&](uint16_t width, uint16_t num, std::vector<std::pair<uint16_t, uint16_t>> list) {
    u::I915ContextEnginesParallelSubmit p{};
    p.base.name = u::kI915ContextEnginesExtParallelSubmit;
    p.engine_index = 0;
    p.width = width;
    p.num_siblings = num;
    CHECK(r.user.put(kExt, p));
    for (size_t i = 0; i < list.size(); ++i) {
      CHECK(r.user.put(kExt + u::kI915ContextEnginesParallelSubmitEnginesOffset + 4 * i,
                       u::I915EngineClassInstance{list[i].first, list[i].second}));
    }
    uint32_t pc = 0;
    CHECK(r.create(&pc) == 0);
    return r.set(pc, u::kI915ContextParamEngines, kArgs, r.engines(kExt, {{0xffff, 0xffff}}));
  };
  CHECK(try_par(2, 1, {{V, 0}, {V, 1}}) == 0);
  CHECK(try_par(2, 1, {{V, 1}, {V, 0}}) == -err::kInval);   // logical instances not ascending
  CHECK(try_par(2, 2, {{V, 0}, {V, 1}, {V, 0}, {V, 1}}) == -err::kInval);   // two siblings without GuC
  CHECK(try_par(1, 1, {{V, 0}}) == -err::kInval);
  CHECK(try_par(2, 1, {{R, 0}, {R, 0}}) == -err::kInval);
  CHECK(try_par(2, 1, {{V, 0}, {C, 0}}) == -err::kInval);
  CHECK(try_par(2, 1, {{V, 0}, {V, 7}}) == -err::kInval);
}

void test_sseu() {
  Rig r(icelake());
  const uint32_t size = sizeof(u::I915GemContextParamSseu);
  const uint16_t R = static_cast<uint16_t>(I915EngineClass::Render), C = static_cast<uint16_t>(I915EngineClass::Copy);
  auto put = [&](uint64_t slices, uint64_t subslices, uint16_t min, uint16_t max, uint32_t flags = 0, uint16_t cls = 0, uint16_t inst = 0) {
    u::I915GemContextParamSseu s{};
    s.engine = u::I915EngineClassInstance{cls, inst};
    s.flags = flags;
    s.slice_mask = slices;
    s.subslice_mask = subslices;
    s.min_eus_per_subslice = min;
    s.max_eus_per_subslice = max;
    CHECK(r.user.put(kArgs, s));
  };
  uint32_t id = 0;
  CHECK(r.create(&id) == 0);
  // Proto-context: legacy render engine only.
  put(1, 0xff, 8, 8);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == 0);
  put(1, 0x0f, 8, 8);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == 0);   // half the subslices
  put(1, 0x07, 8, 8);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);   // three of eight
  put(1, 0x0f, 4, 8);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);   // every EU
  put(3, 0xff, 8, 8);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);   // a slice the device lacks
  put(0, 0xff, 8, 8);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);
  put(1, 0xff, 8, 4);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);   // max below min
  put(1, 0x1ff, 8, 8);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);
  put(1, 0xff, 8, 8, 0, C, 0);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);   // proto: render only
  put(1, 0xff, 8, 8, 1);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);   // index flag without an engine map
  put(1, 0xff, 8, 8, 2);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);
  CHECK(r.set(id, u::kI915ContextParamSseu, 0x900000, size) == -err::kFault);
  // Read it back (the context becomes real).
  uint64_t v = kArgs;
  uint32_t s = 0;
  CHECK(r.get(id, u::kI915ContextParamSseu, &v, &s) == 0 && s == size);   // size 0 asks for the size
  put(0, 0, 0, 0, 0, R, 0);
  s = size;
  v = kArgs;
  CHECK(r.get(id, u::kI915ContextParamSseu, &v, &s) == 0);
  u::I915GemContextParamSseu got{};
  got = r.user.get<u::I915GemContextParamSseu>(kArgs);
  CHECK(got.slice_mask == 1 && got.subslice_mask == 0x0f && got.min_eus_per_subslice == 8 && got.max_eus_per_subslice == 8);
  // The copy engine reports the device's configuration; a real context rejects a non-render engine with ENODEV.
  put(0, 0, 0, 0, 0, C, 0);
  v = kArgs;
  CHECK(r.get(id, u::kI915ContextParamSseu, &v, &s) == 0);
  got = r.user.get<u::I915GemContextParamSseu>(kArgs);
  CHECK(got.subslice_mask == 0xff);
  put(1, 0xff, 8, 8, 0, C, 0);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == -err::kNoDev);
  put(1, 0xff, 8, 8, 0, R, 4);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);
  put(1, 0xff, 8, 8, 0, R, 0);
  CHECK(r.set(id, u::kI915ContextParamSseu, kArgs, size) == 0);
  s = 4;
  CHECK(r.get(id, u::kI915ContextParamSseu, &v, &s) == -err::kInval);
  // With an engine map: by index.
  uint32_t m = 0;
  CHECK(r.create(&m) == 0);
  CHECK(r.set(m, u::kI915ContextParamEngines, kArgs + 0x200, 0) == -err::kInval);
  CHECK(r.user.put(kArgs + 0x200, uint64_t{0}));
  CHECK(r.user.put(kArgs + 0x208, u::I915EngineClassInstance{C, 0}));
  CHECK(r.user.put(kArgs + 0x20c, u::I915EngineClassInstance{R, 0}));
  CHECK(r.set(m, u::kI915ContextParamEngines, kArgs + 0x200, 16) == 0);
  put(1, 0x0f, 8, 8, 1, 0, 0);
  CHECK(r.set(m, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);   // slot 0 is the copy engine
  put(1, 0x0f, 8, 8, 1, 0, 2);
  CHECK(r.set(m, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);
  put(1, 0x0f, 8, 8, 0, R, 0);
  CHECK(r.set(m, u::kI915ContextParamSseu, kArgs, size) == -err::kInval);   // a map needs the index flag
  put(1, 0x0f, 8, 8, 1, 0, 1);
  CHECK(r.set(m, u::kI915ContextParamSseu, kArgs, size) == 0);
  put(0, 0, 0, 0, 1, 0, 1);
  s = size;
  v = kArgs;
  CHECK(r.get(m, u::kI915ContextParamSseu, &v, &s) == 0);
  got = r.user.get<u::I915GemContextParamSseu>(kArgs);
  CHECK(got.subslice_mask == 0x0f);
}

void test_reset_stats() {
  Rig r(skylake());
  uint32_t id = 0;
  CHECK(r.create(&id) == 0);
  r.device.count_reset();
  r.device.count_reset();
  SharedPointer<IntelMemI915Context> c;
  CHECK(r.file.lookup(id, &c) == 0);
  r.file.note_guilty(*c);
  r.file.note_victim(*c);
  r.file.note_victim(*c);
  u::I915ResetStats s{};
  s.ctx_id = id;
  CHECK(r.file.reset_stats(&s, r.caller) == 0);
  CHECK(s.reset_count == 0 && s.batch_active == 1 && s.batch_pending == 2);
  CHECK(r.file.reset_stats(&s, r.admin) == 0);
  CHECK(s.reset_count == 2);
  s.flags = 1;
  CHECK(r.file.reset_stats(&s, r.admin) == -err::kInval);
  s.flags = 0;
  s.pad = 1;
  CHECK(r.file.reset_stats(&s, r.admin) == -err::kInval);
  s.pad = 0;
  s.ctx_id = 77;
  CHECK(r.file.reset_stats(&s, r.admin) == -err::kNoEnt);
}

// Faults at every user access of a large create call: each ends in an error or success, nothing leaks.
void test_faults() {
  for (int64_t n = 0; n < 40; ++n) {
    Rig r(skylake());
    u::I915GemContextCreateExtSetparam one{};
    one.base.name = u::kI915ContextCreateExtSetparam;
    one.param.param = u::kI915ContextParamEngines;
    one.param.value = kArgs;
    const uint16_t V = static_cast<uint16_t>(I915EngineClass::Video);
    u::I915ContextEnginesLoadBalance lb{};
    lb.base.name = u::kI915ContextEnginesExtLoadBalance;
    lb.num_siblings = 2;
    CHECK(r.user.put(kExt2, lb));
    CHECK(r.user.put(kExt2 + u::kI915ContextEnginesLoadBalanceEnginesOffset, u::I915EngineClassInstance{V, 0}));
    CHECK(r.user.put(kExt2 + u::kI915ContextEnginesLoadBalanceEnginesOffset + 4, u::I915EngineClassInstance{V, 1}));
    one.param.size = r.engines(kExt2, {{0xffff, 0xffff}});
    CHECK(r.user.put(kExt, one));
    r.user.fail_after(n);
    uint32_t id = 0;
    const int32_t res = r.create(&id, u::kI915ContextCreateFlagsUseExtensions, kExt);
    r.user.fail_after(-1);
    CHECK(res == 0 || res == -err::kFault);
    CHECK(r.file.context_count() == (res == 0 ? 2u : 1u));
  }
}

// Bit flips of a create-with-engines call: never a crash or a sanitizer report.
void test_flips() {
  Rig r(skylake());
  const uint16_t V = static_cast<uint16_t>(I915EngineClass::Video);
  u::I915ContextEnginesParallelSubmit p{};
  p.base.name = u::kI915ContextEnginesExtParallelSubmit;
  p.width = 2;
  p.num_siblings = 1;
  uint8_t bytes[sizeof(p) + 8];
  memcpy(bytes, &p, sizeof(p));
  u::I915EngineClassInstance e0{V, 0}, e1{V, 1};
  memcpy(bytes + sizeof(p), &e0, 4);
  memcpy(bytes + sizeof(p) + 4, &e1, 4);
  for (uint32_t bit = 0; bit < sizeof(bytes) * 8; ++bit) {
    uint8_t flipped[sizeof(bytes)];
    memcpy(flipped, bytes, sizeof(bytes));
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (bit / 8 < 8) continue;   // the next pointer: a flip there points into unmapped memory or loops (tested elsewhere)
    CHECK(r.user.poke(kExt, flipped, sizeof(flipped)));
    uint32_t id = 0;
    CHECK(r.create(&id) == 0);
    const int32_t res = r.set(id, u::kI915ContextParamEngines, kArgs, r.engines(kExt, {{0xffff, 0xffff}}));
    CHECK(res <= 0);
    SharedPointer<IntelMemI915Context> c;
    (void)r.file.lookup(id, &c);
    u::I915GemContextDestroy d{};
    d.ctx_id = id;
    CHECK(r.file.context_destroy(d) == 0);
  }
}

void test_threads() {
  Rig r(skylake());
  std::vector<std::thread> threads;
  int failures = 0;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 200; ++i) {
        uint32_t id = 0;
        if (r.create(&id) != 0) { __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED); continue; }
        if (r.set(id, u::kI915ContextParamPriority, static_cast<uint64_t>(-3)) != 0) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
        uint64_t v = 0;
        if (r.get(id, u::kI915ContextParamGttSize, &v) != 0 || v != (1ull << 48)) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
        u::I915GemVmControl vm{};
        if (r.file.vm_create(&vm, r.user) != 0) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
        u::I915GemVmControl d{};
        d.vm_id = vm.vm_id;
        if (r.file.vm_destroy(d) != 0) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
        u::I915GemContextDestroy cd{};
        cd.ctx_id = id;
        if (r.file.context_destroy(cd) != 0) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(failures == 0);
  CHECK(r.file.context_count() == 1);
  CHECK(r.file.vm_count() == 0);
  CHECK(r.backend.live == 1);
}

}  // namespace

int main() {
  test_vms();
  test_create_destroy();
  test_create_extensions();
  test_params();
  test_engines();
  test_sseu();
  test_reset_stats();
  test_faults();
  test_flips();
  test_threads();
  if (g_failed) {
    printf("IntelMemI915ContextTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemI915ContextTest: all passed\n");
  return 0;
}
