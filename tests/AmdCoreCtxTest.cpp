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

// Host test of the render-node CTX, SCHED and PROC_OPTIONS ioctls (AmdgpuCore.md 17.1, 15.4): ALLOC (flags, garbage priorities
// taken as NORMAL, EACCES above NORMAL, lowest free ID from 1, ENOMEM, ctx_id written on failure), FREE (entities torn down first),
// QUERY_STATE (NO/UNKNOWN reset since the last query), QUERY_STATE2 (RESET, VRAMLOST, GUILTY from a real scheduler's hang, RESET_IN_
// PROGRESS, RAS CE/UE), the stable power state (GET, SET's argument checks, the runtime wake, EBUSY for a second context, the level put
// back when the holder ends, a failed force), SCHED (master only, op then priority then file then context, the overrides and the
// run-queue move), PROC_OPTIONS, closing the file, every op value, and several threads on one file.
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreCtx.hpp"

using namespace hardware::amd_core;
namespace d = hardware::amd_core::uapi::drm;
namespace f = d::drm_amdgpu_ctx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Device final : IAmdCtxDevice {
  std::atomic<uint32_t> reset_counter{0};
  bool resetting = false;
  bool ras = false;
  int32_t ce = 0, ue = 0;
  uint32_t level = 0;
  int force_result = 0, resume_result = 0;
  int forces = 0, resumes = 0, puts = 0;
  uint32_t gpu_reset_counter() override { return reset_counter; }
  bool in_reset() override { return resetting; }
  bool ras_counts(int32_t* c, int32_t* u) override {
    if (!ras) return false;
    *c = ce;
    *u = ue;
    return true;
  }
  uint32_t stable_pstate() override { return level; }
  int force_stable_pstate(uint32_t p) override {
    ++forces;
    if (force_result != 0) return force_result;
    level = p;
    return 0;
  }
  int runtime_resume() override {
    if (resume_result < 0) return resume_result;
    ++resumes;
    return 1;   // pm_runtime_resume_and_get may return a positive value: still a success
  }
  void runtime_put() override { ++puts; }
};

struct File final : IAmdCtxFile {
  std::mutex m;
  uint64_t generation = 5ull << 32;
  std::map<uint32_t, SchedPriority> priorities;
  std::vector<uint32_t> freed;
  std::function<void(uint32_t, SchedContext&)> on_free;
  uint64_t vm_generation() override { return generation; }
  void priority_changed(uint32_t id, SchedPriority p) override {
    std::lock_guard<std::mutex> g(m);
    priorities[id] = p;
  }
  void context_freed(uint32_t id, SchedContext& c) override {
    std::lock_guard<std::mutex> g(m);
    freed.push_back(id);
    if (on_free) on_free(id, c);
  }
};

struct Args {
  uint8_t b[16] = {};
  ByteView view() { return ByteView(b, 16); }
  uint64_t get(const uapi::UapiField& fld) const { return *uapi_get(ConstByteView(b, 16), fld); }
};

int ctx(AmdCoreCtxManager& m, uint32_t op, uint32_t flags, uint32_t id, int32_t priority, bool privileged, Args* out = nullptr) {
  Args local;
  Args& a = out ? *out : local;
  for (uint8_t& x : a.b) x = 0;
  (void)uapi_put(a.view(), f::in_op, op);
  (void)uapi_put(a.view(), f::in_flags, flags);
  (void)uapi_put(a.view(), f::in_ctx_id, id);
  (void)uapi_put(a.view(), f::in_priority, static_cast<uint64_t>(static_cast<int64_t>(priority)));
  return m.ioctl_ctx(a.view(), privileged);
}

uint32_t alloc(AmdCoreCtxManager& m, int32_t priority = 0) {
  Args a;
  if (ctx(m, d::kAmdgpuCtxOpAllocCtx, 0, 0, priority, true, &a) != 0) return 0;
  return static_cast<uint32_t>(a.get(f::out_alloc_ctx_id));
}

void test_alloc_free() {
  drivertest::DmaArena arena;
  Device dev;
  AmdCoreStablePstate pstate(dev);
  File file;
  AmdCoreCtxManager m(arena, pstate, file);

  CHECK(ctx_priority_is_valid(-1023) && ctx_priority_is_valid(-512) && ctx_priority_is_valid(0) && ctx_priority_is_valid(512) &&
        ctx_priority_is_valid(1023));
  CHECK(!ctx_priority_is_valid(-2048) && !ctx_priority_is_valid(1) && !ctx_priority_is_valid(1024));

  CHECK(m.ioctl_ctx(ByteView(Args().b, 15), true) == uapi_err::kEinval);
  Args a;
  CHECK(ctx(m, d::kAmdgpuCtxOpAllocCtx, 1, 0, 0, true, &a) == uapi_err::kEinval);
  // Above NORMAL without privilege: EACCES, and out.alloc.ctx_id gets the caller's ctx_id back.
  CHECK(ctx(m, d::kAmdgpuCtxOpAllocCtx, 0, 77, 512, false, &a) == uapi_err::kEacces);
  CHECK(a.get(f::out_alloc_ctx_id) == 77);
  CHECK(m.count() == 0);
  // Garbage priorities (UNSET too) are NORMAL, which needs nothing.
  CHECK(ctx(m, d::kAmdgpuCtxOpAllocCtx, 0, 0, 12345, false, &a) == 0);
  CHECK(a.get(f::out_alloc_ctx_id) == 1);
  CHECK(m.info(1)->init_priority == 0 && m.info(1)->override_priority == -2048 && m.info(1)->generation == (5ull << 32));
  CHECK(ctx(m, d::kAmdgpuCtxOpAllocCtx, 0, 0, -2048, false, &a) == 0 && a.get(f::out_alloc_ctx_id) == 2);
  CHECK(ctx(m, d::kAmdgpuCtxOpAllocCtx, 0, 0, 1023, true, &a) == 0 && a.get(f::out_alloc_ctx_id) == 3);
  CHECK(m.info(3)->init_priority == 1023);
  CHECK(ctx(m, d::kAmdgpuCtxOpAllocCtx, 0, 0, -512, false, &a) == 0 && a.get(f::out_alloc_ctx_id) == 4);
  CHECK(m.sched_context(4) != nullptr && m.sched_context(9) == nullptr);
  CHECK(m.sched_context(4)->vram_lost_counter() == 5);

  // FREE: flags, unknown IDs, and the lowest free ID reused.
  CHECK(ctx(m, d::kAmdgpuCtxOpFreeCtx, 1, 2, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpFreeCtx, 0, 9, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpFreeCtx, 0, 0, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpFreeCtx, 0, 2, 0, false) == 0);
  CHECK(ctx(m, d::kAmdgpuCtxOpFreeCtx, 0, 2, 0, false) == uapi_err::kEinval);
  CHECK(file.freed.size() == 1 && file.freed[0] == 2);
  CHECK(ctx(m, d::kAmdgpuCtxOpFreeCtx, 0, 3, 0, false) == 0);
  CHECK(alloc(m) == 2);
  CHECK(alloc(m) == 3);
  CHECK(alloc(m) == 5);
  CHECK(m.count() == 5);

  // Every op number: only 1 to 6 are operations.
  for (uint32_t op : {0u, 7u, 8u, 0x80000000u, 0xFFFFFFFFu}) CHECK(ctx(m, op, 0, 1, 0, false) == uapi_err::kEinval);

  // Out of memory on the first context of a file.
  drivertest::DmaArena failing;
  AmdCoreCtxManager m2(failing, pstate, file);
  failing.fail_after(0);
  CHECK(ctx(m2, d::kAmdgpuCtxOpAllocCtx, 0, 31, 0, false, &a) == uapi_err::kEnomem);
  CHECK(a.get(f::out_alloc_ctx_id) == 31 && m2.count() == 0);
  failing.clear_failures();
  CHECK(alloc(m2) == 1);
}

void test_queries() {
  drivertest::DmaArena arena;
  Device dev;
  dev.reset_counter = 3;
  AmdCoreStablePstate pstate(dev);
  File file;
  AmdCoreCtxManager m(arena, pstate, file);
  const uint32_t id = alloc(m);
  Args a;
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState, 1, id, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState, 0, id + 1, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState, 0, id, 0x7FFF, false, &a) == 0);
  CHECK(a.get(f::out_state_flags) == 0 && a.get(f::out_state_hangs) == 0 && a.get(f::out_state_reset_status) == d::kAmdgpuCtxNoReset);
  dev.reset_counter = 4;
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState, 0, id, 0, false, &a) == 0);
  CHECK(a.get(f::out_state_reset_status) == d::kAmdgpuCtxUnknownReset);
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState, 0, id, 0, false, &a) == 0);
  CHECK(a.get(f::out_state_reset_status) == d::kAmdgpuCtxNoReset);   // seen once

  // QUERY_STATE2: RESET stays set from the context's creation on, independent of QUERY_STATE.
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 1, id, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 0, 99, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 0, id, 0, false, &a) == 0);
  CHECK(a.get(f::out_state_flags) == d::kAmdgpuCtxQuery2FlagsReset && a.get(f::out_state_hangs) == 0);
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 0, id, 0, false, &a) == 0);
  CHECK(a.get(f::out_state_flags) == d::kAmdgpuCtxQuery2FlagsReset);
  const uint32_t fresh = alloc(m);
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 0, fresh, 0, false, &a) == 0 && a.get(f::out_state_flags) == 0);
  // VRAM lost (the VM generation moved), a reset in progress.
  file.generation = (6ull << 32);
  dev.resetting = true;
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 0, fresh, 0, false, &a) == 0);
  CHECK(a.get(f::out_state_flags) == (d::kAmdgpuCtxQuery2FlagsVramlost | d::kAmdgpuCtxQuery2FlagsResetInProgress));
  file.generation = (5ull << 32) + 1;   // only the page tables regenerated: still not the context's generation
  dev.resetting = false;
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 0, fresh, 0, false, &a) == 0 && a.get(f::out_state_flags) == d::kAmdgpuCtxQuery2FlagsVramlost);
  file.generation = 5ull << 32;
  // RAS: a flag when the count changed since the context last looked, once.
  dev.ras = true;
  dev.ce = 2;
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 0, fresh, 0, false, &a) == 0 && a.get(f::out_state_flags) == d::kAmdgpuCtxQuery2FlagsRasCe);
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 0, fresh, 0, false, &a) == 0 && a.get(f::out_state_flags) == 0);
  dev.ue = 1;
  dev.ce = 3;
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 0, fresh, 0, false, &a) == 0);
  CHECK(a.get(f::out_state_flags) == (d::kAmdgpuCtxQuery2FlagsRasCe | d::kAmdgpuCtxQuery2FlagsRasUe));
  dev.ras = false;
  dev.ce = 9;
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 0, fresh, 0, false, &a) == 0 && a.get(f::out_state_flags) == 0);
}

// A ring for a real scheduler: every job is emitted and never completes.
struct Ring final : ISchedulerRing {
  uint64_t seq = 0;
  Optional<uint64_t> emit(uint64_t, bool) override { return ++seq; }
  uint64_t signalled() override { return 0; }
  void force_completion() override {}
  uint32_t vram_lost_counter() override { return 5; }
  void finished(uint64_t, int) override {}
};
struct Clock final : hardware::driver::ITimeSource {
  uint64_t now_us() const override { return 0; }
  void delay_us(uint64_t) override {}
};

void test_guilty() {
  drivertest::DmaArena arena;
  Device dev;
  AmdCoreStablePstate pstate(dev);
  File file;
  Ring ring;
  Clock clock;
  AmdCoreScheduler::Config cfg;
  cfg.hang_limit = 0;
  AmdCoreScheduler sched(arena, ring, nullptr, clock, cfg);
  std::map<uint32_t, AmdCoreScheduler::Entity*> entities;
  file.on_free = [&](uint32_t id, SchedContext&) {
    sched.kill(-125);
    sched.destroy_entity(entities[id], 0);
  };
  AmdCoreCtxManager m(arena, pstate, file);
  const uint32_t id = alloc(m);
  entities[id] = sched.create_entity(SchedPriority::kNormal, m.sched_context(id));
  CHECK(entities[id] != nullptr);
  uint64_t fence = 0;
  CHECK(sched.push(entities[id], 1, {}, &fence) == 0);
  sched.run();
  CHECK(sched.in_flight() == 1);
  sched.stop();
  CHECK(sched.mark_guilty());
  Args a;
  CHECK(ctx(m, d::kAmdgpuCtxOpQueryState2, 0, id, 0, false, &a) == 0 && a.get(f::out_state_flags) == d::kAmdgpuCtxQuery2FlagsGuilty);
  CHECK(ctx(m, d::kAmdgpuCtxOpFreeCtx, 0, id, 0, false) == 0);
  CHECK(sched.entities() == 0);
}

void test_stable_pstate() {
  drivertest::DmaArena arena;
  Device dev;
  AmdCoreStablePstate pstate(dev);
  File file;
  AmdCoreCtxManager m(arena, pstate, file);
  AmdCoreCtxManager other_file(arena, pstate, file);
  const uint32_t a_id = alloc(m), b_id = alloc(m), c_id = alloc(other_file);
  Args a;
  dev.level = d::kAmdgpuCtxStablePstateNone;
  CHECK(ctx(m, d::kAmdgpuCtxOpGetStablePstate, 1, a_id, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpGetStablePstate, 0, 42, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpGetStablePstate, 0, a_id, 0, false, &a) == 0 && a.get(f::out_pstate_flags) == 0);

  // SET's argument checks come before the context and the device.
  CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, 0x10, a_id, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, 5, a_id, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, 0xF, a_id, 0, false) == uapi_err::kEinval);
  CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, 1, 42, 0, false) == uapi_err::kEinval);
  CHECK(dev.resumes == 0 && dev.forces == 0);
  dev.resume_result = -13;
  CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, 1, a_id, 0, false) == -13);
  CHECK(dev.puts == 0 && dev.forces == 0);
  dev.resume_result = 0;

  // A takes the device; B (same file) and C (another file) are refused; A changes the level again; GET reads it from any context.
  CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, d::kAmdgpuCtxStablePstatePeak, a_id, 0, false) == 0);
  CHECK(dev.level == d::kAmdgpuCtxStablePstatePeak && pstate.holder().has_value() && m.info(a_id)->saved_pstate == 0);
  CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, 1, b_id, 0, false) == uapi_err::kEbusy);
  CHECK(ctx(other_file, d::kAmdgpuCtxOpSetStablePstate, 1, c_id, 0, false) == uapi_err::kEbusy);
  const int forces = dev.forces;
  CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, d::kAmdgpuCtxStablePstatePeak, a_id, 0, false) == 0);
  CHECK(dev.forces == forces);   // already there: nothing forced
  CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, d::kAmdgpuCtxStablePstateMinSclk, a_id, 0, false) == 0);
  CHECK(m.info(a_id)->saved_pstate == 0);   // still the level found first
  CHECK(ctx(other_file, d::kAmdgpuCtxOpGetStablePstate, 0, c_id, 0, false, &a) == 0 && a.get(f::out_pstate_flags) == 2);
  CHECK(dev.resumes == dev.puts);

  // Freeing A puts the level it found back and frees the device.
  CHECK(ctx(m, d::kAmdgpuCtxOpFreeCtx, 0, a_id, 0, false) == 0);
  CHECK(!pstate.holder().has_value() && dev.level == 0);

  // A failed force: the error, no holder.
  dev.level = d::kAmdgpuCtxStablePstateStandard;   // set by someone else (sysfs)
  dev.force_result = -22;
  CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, 2, b_id, 0, false) == -22);
  CHECK(!pstate.holder().has_value());
  dev.force_result = 0;
  CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, 2, b_id, 0, false) == 0);
  CHECK(m.info(b_id)->saved_pstate == d::kAmdgpuCtxStablePstateStandard);
  CHECK(dev.resumes == dev.puts);
}

void test_close_file() {
  drivertest::DmaArena arena;
  Device dev;
  AmdCoreStablePstate pstate(dev);
  File file;
  {
    AmdCoreCtxManager m(arena, pstate, file);
    for (int i = 0; i < 5; ++i) (void)alloc(m);
    CHECK(ctx(m, d::kAmdgpuCtxOpSetStablePstate, 4, 3, 0, false) == 0);
    CHECK(dev.level == 4);
  }
  CHECK(file.freed.size() == 5);
  CHECK(!pstate.holder().has_value() && dev.level == 0);
}

struct Files final : IAmdCtxFiles {
  std::map<uint32_t, AmdCoreCtxManager*> fds;
  AmdCoreCtxManager* file(uint32_t fd) override {
    auto it = fds.find(fd);
    return it == fds.end() ? nullptr : it->second;
  }
};

int sched(IAmdCtxFiles& files, bool master, uint32_t op, uint32_t fd, int32_t priority, uint32_t ctx_id, uint32_t size = 16) {
  uint8_t b[16] = {};
  namespace s = d::drm_amdgpu_sched;
  (void)uapi_put(ByteView(b, 16), s::in_op, op);
  (void)uapi_put(ByteView(b, 16), s::in_fd, fd);
  (void)uapi_put(ByteView(b, 16), s::in_priority, static_cast<uint64_t>(static_cast<int64_t>(priority)));
  (void)uapi_put(ByteView(b, 16), s::in_ctx_id, ctx_id);
  return amdgpu_ioctl_sched(ConstByteView(b, size), files, master);
}

void test_sched() {
  drivertest::DmaArena arena;
  Device dev;
  AmdCoreStablePstate pstate(dev);
  File file;
  AmdCoreCtxManager m(arena, pstate, file);
  const uint32_t one = alloc(m, -512), two = alloc(m, 512);
  Files files;
  files.fds[7] = &m;
  const uint32_t process = d::kAmdgpuSchedOpProcessPriorityOverride, context = d::kAmdgpuSchedOpContextPriorityOverride;

  CHECK(sched(files, false, process, 7, 512, 0) == uapi_err::kEacces);
  CHECK(sched(files, true, process, 7, 512, 0, 15) == uapi_err::kEinval);
  CHECK(sched(files, true, 0, 7, 512, 0) == uapi_err::kEinval);
  CHECK(sched(files, true, 3, 7, 512, 0) == uapi_err::kEinval);
  CHECK(sched(files, true, process, 7, -2048, 0) == uapi_err::kEinval);   // UNSET is not a priority here
  CHECK(sched(files, true, process, 7, 5, 0) == uapi_err::kEinval);
  CHECK(sched(files, true, process, 8, 512, 0) == uapi_err::kEinval);
  CHECK(file.priorities.empty());

  CHECK(sched(files, true, process, 7, 1023, 0) == 0);
  CHECK(file.priorities.size() == 2 && file.priorities[one] == SchedPriority::kHigh && file.priorities[two] == SchedPriority::kHigh);
  CHECK(m.info(one)->override_priority == 1023 && m.info(one)->init_priority == -512 && m.info(one)->effective_priority == 1023);
  CHECK(sched(files, true, context, 7, -1023, 99) == uapi_err::kEinval);
  CHECK(sched(files, true, context, 7, -1023, two) == 0);
  CHECK(file.priorities[two] == SchedPriority::kLow && m.info(two)->effective_priority == -1023);
  CHECK(sched(files, true, context, 7, 0, one) == 0);
  CHECK(file.priorities[one] == SchedPriority::kNormal);
  CHECK(m.override_one(two, -2048) == 0);   // back to the creation priority
  CHECK(file.priorities[two] == SchedPriority::kHigh && m.info(two)->effective_priority == 512);
}

struct Options final : IAmdProcOptions {
  uint32_t value = 0;
  int result = 0;
  int calls = 0;
  int set_kfd_sigbus_delay(uint32_t v) override {
    ++calls;
    value = v;
    return result;
  }
};

void test_proc_options() {
  Options o;
  uint8_t b[8] = {};
  namespace p = d::drm_amdgpu_proc_options;
  CHECK(amdgpu_ioctl_proc_options(ConstByteView(b, 7), o) == uapi_err::kEinval);
  (void)uapi_put(ByteView(b, 8), p::op, 1);
  CHECK(amdgpu_ioctl_proc_options(ConstByteView(b, 8), o) == uapi_err::kEinval);
  CHECK(o.calls == 0);
  (void)uapi_put(ByteView(b, 8), p::op, d::kAmdgpuProcOptionsOpKfdSigbusDelay);
  (void)uapi_put(ByteView(b, 8), p::kfd_sigbus_delay_value, d::kAmdgpuProcOptionsKfdSigbusDelayDisabled);
  CHECK(amdgpu_ioctl_proc_options(ConstByteView(b, 8), o) == 0);
  CHECK(o.value == 0xFFFFFFFFu);
  o.result = uapi_err::kEinval;
  (void)uapi_put(ByteView(b, 8), p::kfd_sigbus_delay_value, 250);
  CHECK(amdgpu_ioctl_proc_options(ConstByteView(b, 8), o) == uapi_err::kEinval);
  CHECK(o.value == 250 && o.calls == 2);
}

void test_threads() {
  drivertest::DmaArena arena;
  Device dev;
  AmdCoreStablePstate pstate(dev);
  File file;
  AmdCoreCtxManager m(arena, pstate, file);
  std::atomic<int> errors{0};
  std::mutex seen_lock;
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&]() {
      for (int i = 0; i < 500; ++i) {
        const uint32_t id = alloc(m);
        if (id == 0) { ++errors; continue; }
        Args a;
        if (ctx(m, d::kAmdgpuCtxOpQueryState2, 0, id, 0, false, &a) != 0) ++errors;
        if (ctx(m, d::kAmdgpuCtxOpSetStablePstate, 1, id, 0, false) == 0) {
          if (ctx(m, d::kAmdgpuCtxOpSetStablePstate, 0, id, 0, false) != 0) ++errors;
        }
        if (ctx(m, d::kAmdgpuCtxOpFreeCtx, 0, id, 0, false) != 0) ++errors;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(errors == 0);
  CHECK(m.count() == 0);
  CHECK(!pstate.holder().has_value() && dev.level == 0);
  CHECK(file.freed.size() == 2000);
  CHECK(alloc(m) == 1);   // every ID came back
}

}  // namespace

int main() {
  test_alloc_free();
  test_queries();
  test_guilty();
  test_stable_pstate();
  test_close_file();
  test_sched();
  test_proc_options();
  test_threads();
  if (g_failed != 0) {
    printf("AmdCoreCtxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreCtxTest: all passed\n");
  return 0;
}
