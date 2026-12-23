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

// Models behind command submission (AmdCoreCs.hpp) for host tests: a device with GFX, compute, DMA and VCN rings, each a real
// AmdCoreScheduler over a ring model that asks AmdCoreCsJobs for the frame (VMID grab and all), records what it would emit and
// completes jobs when told; a process with user memory, GART addresses, sync objects and fence export; and one render-node file
// (GEM, BO lists, contexts and CS wired together as the device bring-up will).
#pragma once
#include <stdint.h>
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeAmdCoreGem.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreCs.hpp"

namespace fakeamdcs {

using namespace hardware::amd_core;
namespace d = hardware::amd_core::uapi::drm;

struct RealTime final : hardware::driver::ITimeSource {
  uint64_t now_us() const override {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

// What the ring would have written for one job.
struct Emitted {
  uint64_t cookie = 0;
  uint32_t vmid = 0;
  bool vm_flush = false, pasid_mapping = false, pipeline_sync = false, gds_switch = false, spm = false;
  bool memory_sync = false, reset_gds = false, writeback_only = false, cancelled = false;
  uint32_t preamble = 0;
  bool shadow = false, init_shadow = false;
  uint64_t shadow_va = 0, csa_va = 0, gds_va = 0;
  std::vector<JobIb> ibs;
  std::vector<bool> secure;
  bool user_fence = false;
  uint64_t user_fence_address = 0, user_fence_value = 0;
  uint32_t gds_size = 0;
};

struct Ring final : ISchedulerRing {
  Ring(drivertest::DmaArena& arena, AmdCoreCsJobs& jobs, AmdCoreVmidManager& vmids, uint32_t id, bool compute)
      : arena(arena), jobs(jobs), vmids(vmids), id(id), compute(compute) {}
  drivertest::DmaArena& arena;
  AmdCoreCsJobs& jobs;
  AmdCoreVmidManager& vmids;
  uint32_t id;
  bool compute;
  VmidRingWait wait;
  std::mutex m;
  uint64_t seq = 0, done = 0;
  uint32_t vram_lost = 0;
  std::vector<Emitted> emitted;
  int vmid_waits = 0;

  Optional<uint64_t> emit(uint64_t job, bool cancelled) override {
    AmdCsEmission e(arena);
    AmdFenceRef vmid_wait;
    if (jobs.prepare(job, vmids, wait, compute, 0, AmdCoreVmidManager::RingAbilities{}, &e, &vmid_wait) != 0) return {};
    std::lock_guard<std::mutex> g(m);
    if (vmid_wait) {
      ++vmid_waits;
      return {};
    }
    Emitted r;
    r.cookie = job;
    r.vmid = e.vmid;
    r.vm_flush = e.vm.vm_flush;
    r.pasid_mapping = e.vm.pasid_mapping;
    r.gds_switch = e.vm.gds_switch;
    r.spm = e.vm.spm_update;
    r.pipeline_sync = e.pipeline_sync;
    r.memory_sync = e.memory_sync;
    r.reset_gds = e.reset_gds_max_wave;
    r.writeback_only = e.fence_writeback_only;
    r.cancelled = cancelled;
    r.preamble = e.preamble_status;
    r.shadow = e.shadow;
    r.init_shadow = e.init_shadow;
    r.shadow_va = e.shadow_va;
    r.csa_va = e.csa_va;
    r.gds_va = e.gds_va;
    for (const JobIb& ib : e.ibs.view()) r.ibs.push_back(ib);
    for (bool s : e.secure.view()) r.secure.push_back(s);
    r.user_fence = e.user_fence;
    r.user_fence_address = e.user_fence_address;
    r.user_fence_value = e.user_fence_value;
    r.gds_size = e.resources.gds_size;
    emitted.push_back(r);
    jobs.emitted(job, vmids, e.vm.emits_fence() ? amd_signaled_fence(arena) : AmdFenceRef(), 0);
    return ++seq;
  }
  uint64_t signalled() override {
    std::lock_guard<std::mutex> g(m);
    return done;
  }
  void force_completion() override {
    std::lock_guard<std::mutex> g(m);
    done = seq;
  }
  uint32_t vram_lost_counter() override { return vram_lost; }
  void finished(uint64_t job, int error) override { jobs.finished(job, error); }
  void complete() {
    std::lock_guard<std::mutex> g(m);
    done = seq;
  }
  std::vector<Emitted> take() {
    std::lock_guard<std::mutex> g(m);
    std::vector<Emitted> out;
    out.swap(emitted);
    return out;
  }
};

struct Device final : IAmdCsDevice {
  explicit Device(drivertest::DmaArena& arena) : arena(arena), jobs(arena), gfxhub(arena, 0x00FE, true), mmhub(arena, 0x00FE, true) {}
  ~Device() {
    // Schedulers first: they finish their jobs through the rings into the job store.
    schedulers.clear();
  }
  drivertest::DmaArena& arena;
  RealTime clock;
  AmdCoreCsJobs jobs;
  AmdCoreVmidManager gfxhub, mmhub;
  std::vector<std::unique_ptr<Ring>> rings_;
  std::vector<std::unique_ptr<AmdCoreScheduler>> schedulers;
  std::map<std::pair<uint32_t, uint32_t>, std::vector<AmdCsRing>> table;
  bool working = true, fatal = false, vf = false, ce = false, concurrent = true;
  std::atomic<int> resume_error{0}, resumes{0}, puts{0};

  // A ring of `hw_ip` at priority level `level`; returns its index in rings_.
  uint32_t add_ring(uint32_t hw_ip, uint32_t level, bool no_user_fence = false, bool no_user_submission = false) {
    const uint32_t id = static_cast<uint32_t>(rings_.size());
    const bool compute = hw_ip == d::kAmdgpuHwIpCompute;
    const uint32_t hub = hw_ip <= d::kAmdgpuHwIpCompute ? 0 : 1;
    rings_.push_back(std::make_unique<Ring>(arena, jobs, hub == 0 ? gfxhub : mmhub, id, compute));
    AmdCoreScheduler::Config cfg;
    schedulers.push_back(std::make_unique<AmdCoreScheduler>(arena, *rings_.back(), nullptr, clock, cfg));
    AmdCsRing r;
    r.scheduler = schedulers.back().get();
    r.id = id;
    r.hub = hub;
    r.no_user_fence = no_user_fence;
    r.no_user_submission = no_user_submission;
    table[{hw_ip, level}].push_back(r);
    return id;
  }
  // Completes every job on every ring (repeatedly, as jobs that waited become runnable).
  void complete_all() {
    for (int round = 0; round < 64; ++round) {
      bool busy = false;
      for (size_t i = 0; i < rings_.size(); ++i) {
        schedulers[i]->run();
        rings_[i]->complete();
        schedulers[i]->run();
        busy |= schedulers[i]->in_flight() != 0 || schedulers[i]->queued() != 0;
      }
      if (!busy) return;
    }
  }
  ArrayView<const AmdCsRing> rings(uint32_t hw_ip, uint32_t level) override {
    auto it = table.find({hw_ip, level});
    if (it == table.end()) return ArrayView<const AmdCsRing>();
    return ArrayView<const AmdCsRing>(it->second.data(), it->second.size());
  }
  AmdCoreVmidManager* vmids(uint32_t hub) override { return hub == 0 ? &gfxhub : hub == 1 ? &mmhub : nullptr; }
  bool accel_working() override { return working; }
  bool ras_fatal() override { return fatal; }
  bool sriov_vf() override { return vf; }
  bool ce_submissions_allowed() override { return ce; }
  bool concurrent_flush() override { return concurrent; }
  int runtime_resume() override {
    if (resume_error != 0) return resume_error;
    ++resumes;
    return 0;
  }
  void runtime_put() override { ++puts; }
  hardware::driver::ITimeSource& time() override { return clock; }
};

// Sync objects that hold any fence and remember what was signalled.
struct Syncs final : IAmdSyncObjects {
  std::mutex m;
  std::map<uint32_t, AmdFenceRef> fences;
  std::vector<std::pair<uint32_t, uint64_t>> signalled;
  std::vector<AmdFenceRef> signalled_fences;
  int find_fence(uint32_t handle, uint64_t, AmdFenceRef* out) override {
    std::lock_guard<std::mutex> g(m);
    auto it = fences.find(handle);
    if (it == fences.end()) return -2;
    if (!it->second) return -22;
    *out = it->second;
    return 0;
  }
  int find_fence_for_submit(uint32_t handle, uint64_t point, AmdFenceRef* out) override {
    const int r = find_fence(handle, point, out);
    return r == -22 ? -62 : r;
  }
  bool exists(uint32_t handle) override {
    std::lock_guard<std::mutex> g(m);
    return fences.count(handle) != 0;
  }
  int signal(uint32_t handle, uint64_t point, const AmdFenceRef& fence) override {
    std::lock_guard<std::mutex> g(m);
    signalled.emplace_back(handle, point);
    signalled_fences.push_back(fence);
    if (point == 0) fences[handle] = fence;
    return 0;
  }
};

struct Platform final : IAmdCsFilePlatform {
  explicit Platform(fakeamdgem::FilePlatform& user) : user(user) {}
  fakeamdgem::FilePlatform& user;
  Syncs syncs;
  bool have_syncs = true;
  uint64_t owner = 0x77, generation = 5ull << 32;
  uint32_t pasid_value = 9;
  bool cpu = false;
  int gart_error = 0;
  std::mutex m;
  std::vector<std::pair<uint32_t, AmdFenceRef>> exported;
  int export_error = 0;
  bool copy_from_user(uint64_t address, ByteView out) override { return user.copy_from_user(address, out); }
  uint64_t vm_owner() override { return owner; }
  uint32_t pasid() override { return pasid_value; }
  uint64_t vm_generation() override { return generation; }
  bool vm_cpu_updates() override { return cpu; }
  int gart_address(AmdCoreGemObject&, uint64_t* address) override {
    if (gart_error != 0) return gart_error;
    *address = 0x7F00000000ull;
    return 0;
  }
  IAmdSyncObjects* sync_objects() override { return have_syncs ? &syncs : nullptr; }
  int export_fence(uint32_t what, const AmdFenceRef& fence, uint32_t* handle) override {
    std::lock_guard<std::mutex> g(m);
    if (export_error != 0) return export_error;
    exported.emplace_back(what, fence);
    *handle = 100 + static_cast<uint32_t>(exported.size());
    return 0;
  }
};

struct CtxDevice final : IAmdCtxDevice {
  uint32_t gpu_reset_counter() override { return 0; }
  bool in_reset() override { return false; }
  bool ras_counts(int32_t*, int32_t*) override { return false; }
  uint32_t stable_pstate() override { return 0; }
  int force_stable_pstate(uint32_t) override { return 0; }
  int runtime_resume() override { return 0; }
  void runtime_put() override {}
};

// One render-node file: the CS file serves the context manager as its IAmdCtxFile (the manager is built second and freed first).
struct File {
  File(drivertest::DmaArena& arena, Device& device, Platform& platform, AmdCoreStablePstate& pstate, AmdCoreGemFile& gem)
      : lists(arena, gem), cs(arena, device, platform, device.jobs, ctx, lists, gem), ctx(arena, pstate, cs) {}
  AmdCoreBoListManager lists;
  AmdCoreCsFile cs;
  AmdCoreCtxManager ctx;
};

}  // namespace fakeamdcs
