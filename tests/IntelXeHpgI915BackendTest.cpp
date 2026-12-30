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

// The family's i915 backends (IntelXeHpgI915Backend, docs/Hardware/Intel/XeHPG.md 17.2 / 17.3) under the wave 1 i915 ioctls
// (IntelMemI915GemFile, IntelMemI915File, IntelMemI915Execbuffer) on the board and command streamer models: GEM_CREATE_EXT in local and
// system memory, the private VM of the default context with the reserved page of 10.5, EXECBUFFER2 with soft-pinned objects on the
// render, copy, video and compute engines (the batch runs through the PPGTT and writes local memory), GEM_WAIT / GEM_BUSY, the PAT
// index of each cache level in the page-table entries, an engine map with a virtual engine balanced over two video engines, hangs with
// the three ban policies and GET_RESET_STATS, a closed non-persistent context's work cancelled, hardware contexts collected once nobody
// uses their i915 context, userptr objects through a model of the process's pages, GEM_MADVISE and the shrinker purging, eviction when
// local memory is full, Meteor Lake (system memory only, the media GT's video engine), every refusal of the backends, allocation
// failure at every index, and four threads with the workers.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include "FakeIntelMemSync.hpp"
#include "FakeIntelMemUser.hpp"
#include "FakeIntelMemXe.hpp"
#include "FakeIntelXeHpgBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgI915Backend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgXeBackend.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::I915CacheLevel;
using hardware::intel_mem::IntelMemDmaFence;
using hardware::intel_mem::IntelMemI915Context;
using hardware::intel_mem::IntelMemI915Object;
using xehpgtest::FakeXeHpgBoard;
namespace u = hardware::intel_mem::uapi_i915;
namespace err = hardware::intel_mem::err;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); fflush(stdout); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint16_t kDg2 = 0x56A0, kMtl = 0x7D55;
constexpr uint64_t kSmallBar = 256ull << 20;
constexpr uint64_t kMedia = 0x380000;
using FenceRef = SharedPointer<IntelMemDmaFence>;
constexpr uint32_t kPrimaryTlb[] = {0xced8, 0xcedc, 0xcee0, 0xcee4, 0xcf04};
constexpr uint32_t kMediaTlb[] = {kMedia + 0xcedc, kMedia + 0xcee0, kMedia + 0xcf04};

constexpr uint64_t kArgs = 0x100000, kObjects = 0x200000, kRegions = 0x300000, kUserptr = 0x40000000;
constexpr uint64_t kBatchVa = 0x20000000, kDataVa = 0x1000000000ull;
constexpr uint64_t kPinned = u::kExecObjectPinned | u::kExecObjectSupports48bAddress;

XeHpgDeviceOptions test_options() {
  XeHpgDeviceOptions o;
  o.msi_destination = 0;
  return o;
}

// The process's pages for userptr objects: 4 KiB pages, each in its own DMA buffer.
class FakeUserPages final : public IXeHpgUserPages {
 public:
  explicit FakeUserPages(drivertest::DmaArena& arena) : arena_(arena) {}
  void map(uint64_t address, uint64_t pages) {
    std::lock_guard<std::mutex> g(m_);
    for (uint64_t i = 0; i < pages; ++i) {
      auto buffer = std::make_unique<hardware::driver::DmaBuffer>();
      if (!buffer->allocate(arena_, 4096, 4096)) continue;
      memset(buffer->view().data(), 0, 4096);
      memory_[address + i * 4096] = std::move(buffer);
    }
  }
  uint8_t* host(uint64_t address) {
    std::lock_guard<std::mutex> g(m_);
    auto found = memory_.find(address & ~uint64_t{4095});
    return found == memory_.end() ? nullptr : found->second->view().data() + (address & 4095);
  }
  XeHpgStatus pin(uint64_t address, ArrayView<uint64_t> pages, uint64_t* handle) override {
    std::lock_guard<std::mutex> g(m_);
    for (uint64_t i = 0; i < pages.size(); ++i) {
      auto found = memory_.find(address + i * 4096);
      if (found == memory_.end()) return XeHpgStatus::Fault;
      pages[i] = found->second->bus();
    }
    *handle = ++next_;
    live_.insert(*handle);
    return XeHpgStatus::Ok;
  }
  void unpin(uint64_t handle) override {
    std::lock_guard<std::mutex> g(m_);
    if (live_.erase(handle) != 1) ++bad_unpins;
  }
  bool changed(uint64_t) override { return false; }
  size_t live() {
    std::lock_guard<std::mutex> g(m_);
    return live_.size();
  }
  int bad_unpins = 0;

 private:
  drivertest::DmaArena& arena_;
  std::mutex m_;
  std::map<uint64_t, std::unique_ptr<hardware::driver::DmaBuffer>> memory_;
  std::set<uint64_t> live_;
  uint64_t next_ = 0;
};

struct Rig {
  explicit Rig(uint16_t id, bool small_local = false, bool with_pages = true) : board(id, kSmallBar), pages(board.arena) {
    board.execute_commands();
    // 16 MiB of usable local memory (the CCS store from 16 MiB): small enough to fill.
    if (small_local) board.bar0.set_local_memory(1, 0, 16, 1024 - 100, 1024 - 60, 2);
    for (uint32_t offset : kPrimaryTlb) board.bar0.regs.define(offset).self_clearing(0xFFFF, 1);
    if (id >= 0x7D00)
      for (uint32_t offset : kMediaTlb) board.bar0.regs.define(offset).self_clearing(0xFFFF, 1);
    device = std::make_unique<IntelXeHpgDevice>(board.services(), board.info(), test_options());
    CHECK(device->start() == XeHpgStatus::Ok);
    scheduler = std::make_unique<XeHpgScheduler>(*device, board.arena, board.time);
    CHECK(scheduler->start() == XeHpgStatus::Ok);
    objects = std::make_unique<XeHpgObjects>(*device, *scheduler, board.arena, board.time);
    CHECK(objects->start() == XeHpgStatus::Ok);
    vms = std::make_unique<XeHpgVms>(*device, *objects, board.arena, with_pages ? &pages : nullptr);
    CHECK(vms->start() == XeHpgStatus::Ok);
    XeHpgI915Config c;
    c.system_memory_bytes = 8ull << 30;
    c.system_free_bytes = 4ull << 30;
    c.user_pages = with_pages ? &pages : nullptr;
    c.sync_files = &files;
    c.waiter = &waiter;
    XeHpgStatus st = XeHpgStatus::Invalid;
    i915 = XeHpgI915Device::create(*device, *scheduler, *objects, *vms, board.arena, c, &st);
    CHECK(st == XeHpgStatus::Ok && i915);
    file = std::make_unique<XeHpgI915File>(*i915);
    CHECK(file->open() == 0);
    user.map(kArgs, 0x10000);
    user.map(kObjects, 0x10000);
    user.map(kRegions, 0x1000);
  }
  ~Rig() {
    file.reset();
    if (i915) {
      i915->stop_worker();
      for (int i = 0; i < 4; ++i) {
        scheduler->process();
        i915->process();
      }
    }
    i915.reset();
    if (vms) vms->stop();
    if (objects) objects->stop();
    if (scheduler) scheduler->stop();
    if (device) device->stop();
  }
  void settle() {
    for (int i = 0; i < 8; ++i) {
      vms->process();
      scheduler->process();
      i915->process();
    }
  }
  // GEM_CREATE_EXT with one memory-region placement per entry of `classes` (0 system, 1 local).
  uint32_t bo(uint64_t size, std::vector<uint16_t> classes, uint32_t flags = 0, int32_t* result = nullptr, XeHpgI915File* f = nullptr) {
    std::vector<u::I915GemMemoryClassInstance> regions;
    for (uint16_t c : classes) regions.push_back({c, 0});
    CHECK(user.poke(kRegions + 0x100, regions.data(), regions.size() * sizeof(regions[0])));
    u::I915GemCreateExtMemoryRegions ext{};
    ext.base.name = u::kI915GemCreateExtMemoryRegions;
    ext.num_regions = static_cast<uint32_t>(regions.size());
    ext.regions = kRegions + 0x100;
    CHECK(user.put(kRegions, ext));
    u::I915GemCreateExt a{};
    a.size = size;
    a.flags = flags;
    a.extensions = kRegions;
    const int32_t r = (f ? f : file.get())->objects().create_ext(&a, user);
    if (result) *result = r;
    else CHECK(r == 0);
    return a.handle;
  }
  uint32_t sys_bo(uint64_t size) {
    u::I915GemCreate a{};
    a.size = size;
    CHECK(file->objects().create(&a) == 0);
    return a.handle;
  }
  SharedPointer<IntelMemI915Object> object(uint32_t handle, XeHpgI915File* f = nullptr) {
    SharedPointer<IntelMemI915Object> o;
    CHECK((f ? f : file.get())->objects().lookup(handle, &o) == 0);
    return o;
  }
  XeHpgBacking backing(uint32_t handle, XeHpgI915File* f = nullptr) {
    XeHpgBacking b;
    CHECK(i915->object_backing(*object(handle, f), &b) == XeHpgStatus::Ok);
    return b;
  }
  void write_batch(uint32_t handle, const std::vector<uint32_t>& words, XeHpgI915File* f = nullptr) {
    const XeHpgBacking b = backing(handle, f);
    CHECK(b.region == XeHpgRegion::System);
    memcpy(hardware::driver::dma_pointer(b.address), words.data(), words.size() * 4);
  }
  struct Obj {
    uint32_t handle;
    uint64_t address;
    uint64_t flags;
  };
  // EXECBUFFER2 with soft-pinned objects (the last is the batch) on the engine `flags` selects in context `ctx`.
  int32_t exec(std::vector<Obj> objs, uint64_t flags, uint32_t ctx = 0, XeHpgI915File* f = nullptr, uint64_t base = kObjects) {
    std::vector<u::I915GemExecObject2> list(objs.size());
    for (size_t i = 0; i < objs.size(); ++i) {
      list[i] = u::I915GemExecObject2{};
      list[i].handle = objs[i].handle;
      list[i].offset = objs[i].address;
      list[i].flags = objs[i].flags | kPinned;
    }
    CHECK(user.poke(base, list.data(), list.size() * sizeof(list[0])));
    u::I915GemExecbuffer2 e{};
    e.buffers_ptr = base;
    e.buffer_count = static_cast<uint32_t>(objs.size());
    e.flags = flags | u::kI915ExecNoReloc;
    e.rsvd1 = ctx;
    return (f ? f : file.get())->execbuffer(&e, caller, user, false);
  }
  // GEM_CONTEXT_CREATE_EXT with SETPARAM extensions (param, value or a blob in user memory).
  struct Param {
    uint64_t param;
    uint64_t value;
    std::vector<uint8_t> blob;
  };
  int32_t context(std::vector<Param> params, uint32_t* id, XeHpgI915File* f = nullptr) {
    uint64_t at = kArgs + 0x4000, next = 0;
    // Built back to front so that each extension points at the one after it.
    for (size_t k = params.size(); k-- > 0;) {
      uint64_t value = params[k].value;
      uint32_t size = 0;
      if (!params[k].blob.empty()) {
        value = at + 0x800;
        size = static_cast<uint32_t>(params[k].blob.size());
        CHECK(user.poke(value, params[k].blob.data(), size));
      }
      uint8_t ext[56] = {};
      memcpy(ext, &next, 8);   // next_extension; name 0 = SETPARAM
      u::I915GemContextParam p{};
      p.param = params[k].param;
      p.size = size;
      p.value = value;
      memcpy(ext + 32, &p, sizeof(p));
      CHECK(user.poke(at, ext, sizeof(ext)));
      next = at;
      at += 0x1000;
    }
    u::I915GemContextCreateExt a{};
    a.flags = params.empty() ? 0 : u::kI915ContextCreateFlagsUseExtensions;
    a.extensions = next;
    const int32_t r = (f ? f : file.get())->contexts().context_create(&a, caller, user);
    *id = a.ctx_id;
    return r;
  }
  SharedPointer<IntelMemI915Context> ctx(uint32_t id, XeHpgI915File* f = nullptr) {
    SharedPointer<IntelMemI915Context> c;
    CHECK((f ? f : file.get())->contexts().lookup(id, &c) == 0);
    return c;
  }
  uint64_t local_qword(uint64_t offset) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | board.gpu.local_byte(offset + i);
    return v;
  }
  uint64_t system_qword(uint32_t handle, uint64_t offset, XeHpgI915File* f = nullptr) {
    uint64_t v = 0;
    memcpy(&v, hardware::driver::dma_pointer(backing(handle, f).address) + offset, 8);
    return v;
  }
  int32_t wait(uint32_t handle, int64_t timeout = 0) {
    u::I915GemWait w{};
    w.bo_handle = handle;
    w.timeout_ns = timeout;
    return file->objects().wait(&w);
  }

  FakeXeHpgBoard board;
  FakeUserPages pages;
  drivertest::FakeIntelMemUser user;
  hardware::intel_mem::IntelMemCaller caller;
  drivertest::FakeIntelMemXeWaiter waiter;
  drivertest::FakeIntelMemSyncFiles files{board.arena};
  std::unique_ptr<IntelXeHpgDevice> device;
  std::unique_ptr<XeHpgScheduler> scheduler;
  std::unique_ptr<XeHpgObjects> objects;
  std::unique_ptr<XeHpgVms> vms;
  UniquePointer<XeHpgI915Device> i915;
  std::unique_ptr<XeHpgI915File> file;
};

// MI_STORE_DATA_IMM of a qword to a PPGTT address, then MI_BATCH_BUFFER_END.
std::vector<uint32_t> store(uint64_t va, uint64_t value) {
  return {(0x20u << 23) | (1u << 21) | 3u, static_cast<uint32_t>(va), static_cast<uint32_t>(va >> 32), static_cast<uint32_t>(value),
          static_cast<uint32_t>(value >> 32), 0x0Au << 23};
}
// A batch that jumps to itself.
std::vector<uint32_t> spin(uint64_t va) { return {(0x31u << 23) | (1u << 8) | 1u, static_cast<uint32_t>(va), 0}; }

std::vector<uint8_t> engine_map(std::vector<std::pair<uint16_t, uint16_t>> engines) {
  std::vector<uint8_t> b(8 + 4 * engines.size(), 0);
  for (size_t i = 0; i < engines.size(); ++i) {
    memcpy(&b[8 + 4 * i], &engines[i].first, 2);
    memcpy(&b[8 + 4 * i + 2], &engines[i].second, 2);
  }
  return b;
}

// The facts, the PAT indices of 9.5 and the GEM configuration.
void test_facts() {
  Rig r(kDg2);
  const auto& f = r.i915->facts();
  CHECK(f.pci_device_id == kDg2 && !f.has_secure_batches && f.region_count == 2);
  CHECK(f.regions[0].memory_class == 0 && f.regions[1].memory_class == 1);
  const XeHpgIdentity& id = r.device->identity();
  CHECK(i915_pat_index(id, I915CacheLevel::Llc) == 0 && i915_pat_index(id, I915CacheLevel::L3Llc) == 0);
  CHECK(i915_pat_index(id, I915CacheLevel::Wt) == 2 && i915_pat_index(id, I915CacheLevel::None) == 3);
  const auto c = i915_gem_config(id);
  CHECK(c.has_snoop && c.cpu_pat && !c.has_aperture && !c.pxp_available && c.lmem_min_page == 64 * 1024);
  // The uabi engine numbering of 17.1: render 0, copy 0, video 0 and 1, enhance 0, compute 0.
  uint32_t a = 0, b = 0;
  CHECK(r.i915->engine_of(0, 0, &a) && r.i915->engine_of(2, 0, &b) && r.i915->engine_of(2, 1, &b) && !r.i915->engine_of(2, 2, &b));
  CHECK(!r.i915->engine_of(5, 0, &b));
  // The aperture: the whole GGTT is the kernel's.
  u::I915GemGetAperture ap{};
  CHECK(r.file->objects().get_aperture(&ap) == 0 && ap.aper_size == r.device->ggtt()->address_space() && ap.aper_available_size == 0);

  Rig m(kMtl);
  const XeHpgIdentity& mid = m.device->identity();
  CHECK(i915_pat_index(mid, I915CacheLevel::Llc) == 3 && i915_pat_index(mid, I915CacheLevel::Wt) == 1);
  CHECK(i915_pat_index(mid, I915CacheLevel::None) == 2 && i915_gem_config(mid).lmem_min_page == 4096);
  CHECK(m.i915->facts().region_count == 1);

  // Missing parts of the configuration.
  XeHpgI915Config bad;
  XeHpgStatus st = XeHpgStatus::Ok;
  CHECK(!XeHpgI915Device::create(*r.device, *r.scheduler, *r.objects, *r.vms, r.board.arena, bad, &st) && st == XeHpgStatus::BadArgument);
}

// GEM_CREATE_EXT, the default context's private VM and EXECBUFFER2 on DG2: the render engine writes local memory through the PPGTT.
void test_exec_dg2() {
  Rig r(kDg2);
  const uint32_t batch = r.sys_bo(0x10000), data = r.bo(0x40000, {1});
  r.write_batch(batch, store(kDataVa + 0x20008, 0x0123456789abcdefull));
  // Pages are taken at first use: the local object has no storage until the execbuffer binds it.
  XeHpgObjectInfo info;
  SharedPointer<IntelMemI915Object> d = r.object(data);
  CHECK(r.exec({{data, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender) == 0);
  CHECK(r.backing(data).region == XeHpgRegion::Local);
  CHECK(r.wait(data) == -err::kTime);   // still running until the scheduler looks
  r.settle();
  CHECK(r.local_qword(r.backing(data).address + 0x20008) == 0x0123456789abcdefull);
  CHECK(r.wait(data) == 0 && r.board.gpu.faults().empty());
  u::I915GemBusy busy{};
  busy.handle = data;
  CHECK(r.file->objects().busy(&busy) == 0 && busy.busy == 0);
  CHECK(r.i915->counters().requests == 1 && r.i915->counters().hardware_contexts == 1 && r.i915->pending_requests() == 0);

  // The context's VM: the object mapped with 64 KiB pages and the PAT of its cache level (None: 3), the reserved page at the top.
  SharedPointer<IntelMemI915Context> c = r.ctx(0);
  uint32_t vm = 0;
  CHECK(c->vm && r.i915->vm_id(c->vm->token(), &vm));
  XeHpgVmaInfo vma;
  CHECK(r.vms->vma(vm, kDataVa, &vma) && vma.pat_index == 3 && vma.end - vma.start == 0x40000);
  {
    SharedPointer<IntelMemI915Object> bo = r.object(batch);
    const bool got = r.vms->vma(vm, kBatchVa, &vma);
    CHECK(got && vma.pat_index == i915_pat_index(r.device->identity(), bo->cache_level));
  }
  CHECK(r.vms->vma(vm, kReservedVa, &vma) && vma.end == kVmAddressLimit);
  CHECK(c->vm->total() == kReservedVa);

  // The same objects again: no new binding, the batch writes another value.
  r.write_batch(batch, store(kDataVa + 0x30000, 0x42));
  CHECK(r.exec({{data, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender) == 0);
  r.settle();
  CHECK(r.local_qword(r.backing(data).address + 0x30000) == 0x42);
  CHECK(r.i915->counters().hardware_contexts == 1);

  // A soft-pinned address in the reserved page, or over it: EINVAL from the bindings (outside the space).
  CHECK(r.exec({{batch, kReservedVa, 0}}, u::kI915ExecRender) == -err::kInval);
  // A local object at an address not 64 KiB aligned is placed by the bindings' alignment rules, or refused.
  CHECK(r.exec({{data, kDataVa + 0x1000, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender) == -err::kInval);
  u::I915GemExecbuffer2 e{};
  e.buffers_ptr = kObjects;
  e.buffer_count = 1;
  e.flags = u::kI915ExecRender | u::kI915ExecNoReloc | u::kI915ExecSecure;
  hardware::intel_mem::IntelMemCaller root;
  root.sys_admin = true;
  root.drm_master = true;
  // Secure batches do not exist from Gen11 on: ENODEV whoever asks.
  CHECK(r.file->execbuffer(&e, root, r.user, false) == -err::kNoDev);
}

// The copy, video, enhance and compute engines, an engine map with a virtual engine balanced over both video engines.
void test_engines() {
  Rig r(kDg2);
  const uint32_t batch = r.sys_bo(0x10000), data = r.sys_bo(0x10000);
  uint64_t value = 0x100;
  for (uint64_t flags : {uint64_t{u::kI915ExecBlt}, uint64_t{u::kI915ExecBsd | u::kI915ExecBsdRing1},
                         uint64_t{u::kI915ExecBsd | u::kI915ExecBsdRing2}, uint64_t{u::kI915ExecVebox}}) {
    r.write_batch(batch, store(kDataVa + 8 * value, value));
    CHECK(r.exec({{data, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, flags) == 0);
    r.settle();
    CHECK(r.system_qword(data, 8 * value) == value);
    ++value;
  }
  CHECK(r.i915->counters().hardware_contexts == 4);

  // An engine map: slot 0 compute, slot 1 a virtual engine over VCS0 / VCS1 (load balance extension), slot 2 VCS0.
  std::vector<uint8_t> map = engine_map({{4, 0}, {0xFFFF, 0xFFFF}, {2, 0}});
  const uint64_t lb = kArgs + 0x8000;
  u::I915ContextEnginesLoadBalance bal{};
  bal.base.name = u::kI915ContextEnginesExtLoadBalance;
  bal.engine_index = 1;
  bal.num_siblings = 2;
  CHECK(r.user.put(lb, bal));
  const uint16_t siblings[4] = {2, 0, 2, 1};
  CHECK(r.user.poke(lb + u::kI915ContextEnginesLoadBalanceEnginesOffset, siblings, 8));
  memcpy(map.data(), &lb, 8);
  uint32_t id = 0;
  CHECK(r.context({{u::kI915ContextParamEngines, 0, map}}, &id) == 0 && id != 0);
  for (uint64_t slot = 0; slot < 3; ++slot) {
    r.write_batch(batch, store(kDataVa + 8 * value, value));
    CHECK(r.exec({{data, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, slot, id) == 0);
    r.settle();
    CHECK(r.system_qword(data, 8 * value) == value);
    ++value;
  }
  // The context has hardware contexts on CCS0 and VCS0 (slots 0 and 2) and the virtual engine's on one of the two video engines.
  SharedPointer<IntelMemI915Context> c = r.ctx(id);
  uint32_t vcs0 = 0, vcs1 = 0, ccs = 0, hw = 0;
  CHECK(r.i915->engine_of(2, 0, &vcs0) && r.i915->engine_of(2, 1, &vcs1) && r.i915->engine_of(5, 0, &ccs) == false);
  CHECK(r.i915->hardware_context(*c, vcs0, &hw));
  uint32_t on_video = 0;
  on_video += r.i915->hardware_context(*c, vcs0, &hw);
  on_video += r.i915->hardware_context(*c, vcs1, &hw);
  CHECK(on_video >= 1);
  // A slot outside the map: EINVAL.
  CHECK(r.exec({{batch, kBatchVa, 0}}, 3, id) == -err::kInval);
}

// Hangs: a recoverable, bannable context survives its first hang and is banned at the second within kI915FastHangUs; a context that is not
// recoverable is banned at once; GET_RESET_STATS counts guilty hangs and resets.
void test_hangs() {
  Rig r(kDg2);
  const uint32_t batch = r.sys_bo(0x10000), data = r.sys_bo(0x10000);
  r.write_batch(batch, spin(kBatchVa));
  CHECK(r.exec({{batch, kBatchVa, 0}}, u::kI915ExecRender) == 0);
  r.settle();
  r.board.time.advance(kJobTimeoutUs + 1);
  r.settle();
  CHECK(r.scheduler->hangs() == 1);
  // reset_count only for CAP_SYS_ADMIN (0 for others), the hang counts for everyone.
  hardware::intel_mem::IntelMemCaller admin;
  admin.sys_admin = true;
  u::I915ResetStats s{};
  CHECK(r.file->reset_stats(&s, r.caller) == 0 && s.batch_active == 1 && s.batch_pending == 0 && s.reset_count == 0);
  s = u::I915ResetStats{};
  CHECK(r.file->reset_stats(&s, admin) == 0 && s.batch_active == 1 && s.reset_count == 1);
  // Not banned: the next batch runs (the ring resumed after the guilty job).
  r.write_batch(batch, store(kDataVa, 0x11));
  CHECK(r.exec({{data, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender) == 0);
  r.settle();
  CHECK(r.system_qword(data, 0) == 0x11);
  // A second hang within the fast-hang period bans it: EIO.
  r.write_batch(batch, spin(kBatchVa));
  CHECK(r.exec({{batch, kBatchVa, 0}}, u::kI915ExecRender) == 0);
  r.settle();
  r.board.time.advance(kJobTimeoutUs + 1);
  r.settle();
  CHECK(r.scheduler->hangs() == 2);
  CHECK(r.exec({{batch, kBatchVa, 0}}, u::kI915ExecRender) == -err::kIo);
  s = u::I915ResetStats{};
  CHECK(r.file->reset_stats(&s, admin) == 0 && s.batch_active == 2 && s.reset_count == 2);

  // Not recoverable: banned at the first hang.
  uint32_t nr = 0;
  CHECK(r.context({{u::kI915ContextParamRecoverable, 0, {}}}, &nr) == 0);
  r.write_batch(batch, spin(kBatchVa));
  CHECK(r.exec({{batch, kBatchVa, 0}}, u::kI915ExecRender, nr) == 0);
  r.settle();
  r.board.time.advance(kJobTimeoutUs + 1);
  r.settle();
  CHECK(r.exec({{batch, kBatchVa, 0}}, u::kI915ExecRender, nr) == -err::kIo);

  // Not bannable (CAP_SYS_ADMIN): never banned, even twice in a row.
  hardware::intel_mem::IntelMemCaller root;
  root.sys_admin = true;
  uint32_t nb = 0;
  {
    std::swap(r.caller, root);
    CHECK(r.context({{u::kI915ContextParamBannable, 0, {}}}, &nb) == 0);
    std::swap(r.caller, root);
  }
  for (int k = 0; k < 2; ++k) {
    r.write_batch(batch, spin(kBatchVa));
    CHECK(r.exec({{batch, kBatchVa, 0}}, u::kI915ExecRender, nb) == 0);
    r.settle();
    r.board.time.advance(kJobTimeoutUs + 1);
    r.settle();
  }
  r.write_batch(batch, store(kDataVa + 8, 0x22));
  CHECK(r.exec({{data, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender, nb) == 0);
  r.settle();
  CHECK(r.system_qword(data, 8) == 0x22);
  s = u::I915ResetStats{};
  s.ctx_id = nb;
  CHECK(r.file->reset_stats(&s, r.caller) == 0 && s.batch_active == 2);
}

// Closing a non-persistent context cancels its work; a persistent one runs on; hardware contexts are collected once nobody uses their
// i915 context.
void test_persistence_and_collection() {
  Rig r(kDg2);
  const uint32_t batch = r.sys_bo(0x10000), data = r.sys_bo(0x10000);
  uint32_t np = 0;
  CHECK(r.context({{u::kI915ContextParamPersistence, 0, {}}}, &np) == 0);
  r.write_batch(batch, spin(kBatchVa));
  CHECK(r.exec({{batch, kBatchVa, 0}}, u::kI915ExecRender, np) == 0);
  r.settle();
  CHECK(r.wait(batch) == -err::kTime);
  u::I915GemContextDestroy d{};
  d.ctx_id = np;
  CHECK(r.file->context_destroy(d) == 0);
  r.settle();
  CHECK(r.i915->counters().cancelled_contexts == 1);
  CHECK(r.wait(batch) == 0);   // the request's fence failed: idle
  CHECK(r.scheduler->hangs() == 0);

  // A persistent context whose work is done: its hardware context goes once it is destroyed.
  uint32_t p = 0;
  CHECK(r.context({}, &p) == 0);
  r.write_batch(batch, store(kDataVa, 0x33));
  CHECK(r.exec({{data, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender, p) == 0);
  const uint32_t before = r.i915->hardware_context_count();
  d.ctx_id = p;
  CHECK(r.file->context_destroy(d) == 0);
  r.settle();
  CHECK(r.system_qword(data, 0) == 0x33);
  CHECK(r.i915->hardware_context_count() == before - 1 && r.i915->counters().collected_contexts >= 1);

  // A second file: its persistent context's work outlives the file.
  auto second = std::make_unique<XeHpgI915File>(*r.i915);
  CHECK(second->open() == 0);
  const uint32_t b2 = r.bo(0x10000, {0}, 0, nullptr, second.get()), d2 = r.bo(0x10000, {0}, 0, nullptr, second.get());
  r.write_batch(b2, store(kDataVa, 0x44), second.get());
  SharedPointer<IntelMemI915Object> kept = r.object(d2, second.get());
  CHECK(r.exec({{d2, kDataVa, u::kExecObjectWrite}, {b2, kBatchVa, 0}}, u::kI915ExecRender, 0, second.get()) == 0);
  second.reset();
  r.settle();
  XeHpgBacking kb;
  CHECK(r.i915->object_backing(*kept, &kb) == XeHpgStatus::Ok);
  uint64_t v = 0;
  memcpy(&v, hardware::driver::dma_pointer(kb.address), 8);
  CHECK(v == 0x44);
  kept = SharedPointer<IntelMemI915Object>();
  r.settle();
  CHECK(r.i915->hardware_context_count() == 0);   // the first file never used its default context
}

// Userptr objects: GEM_USERPTR with PROBE, the GPU writes the process's pages; refusals.
void test_userptr() {
  Rig r(kDg2);
  r.pages.map(kUserptr, 4);
  u::I915GemUserptr a{};
  a.user_ptr = kUserptr;
  a.user_size = 0x4000;
  a.flags = u::kI915UserptrProbe;
  CHECK(r.file->objects().userptr(&a) == 0);
  CHECK(r.pages.live() == 0);   // the probe gave its pins back
  const uint32_t batch = r.sys_bo(0x10000);
  r.write_batch(batch, store(kDataVa + 0x2010, 0x5566));
  CHECK(r.exec({{a.handle, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender) == 0);
  r.settle();
  uint64_t v = 0;
  memcpy(&v, r.pages.host(kUserptr + 0x2010), 8);
  CHECK(v == 0x5566);
  CHECK(r.pages.live() >= 1);
  // A range that is not mapped: the probe fails with EFAULT.
  u::I915GemUserptr b{};
  b.user_ptr = kUserptr + 0x10000;
  b.user_size = 0x1000;
  b.flags = u::kI915UserptrProbe;
  CHECK(r.file->objects().userptr(&b) == -err::kFault);
  // Read-only userptr: the address spaces cannot map read-only (ENODEV).
  b.user_ptr = kUserptr;
  b.flags = u::kI915UserptrReadOnly;
  CHECK(r.file->objects().userptr(&b) == -err::kNoDev);
  // Past the user half: EFAULT.
  b.user_ptr = 1ull << 48;
  b.flags = 0;
  CHECK(r.file->objects().userptr(&b) == -err::kFault);
  // Closing the handle gives the pages back once the bindings go.
  CHECK(r.file->objects().close(a.handle) == 0);
  r.settle();

  // Without the user pages, GEM_USERPTR is not available.
  Rig n(kDg2, false, false);
  u::I915GemUserptr c{};
  c.user_ptr = kUserptr;
  c.user_size = 0x1000;
  CHECK(n.file->objects().userptr(&c) == -err::kNoDev);
}

// GEM_MADVISE and the shrinker: a DONTNEED object nothing binds is purged; a bound one only once its binding is idle and dropped.
void test_madvise() {
  Rig r(kDg2);
  const uint32_t o = r.bo(0x10000, {1});
  const uint32_t batch = r.sys_bo(0x10000);
  r.write_batch(batch, store(kDataVa, 1));
  CHECK(r.exec({{o, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender) == 0);
  r.settle();
  const uint64_t free_before = r.objects->local_free_bytes();
  u::I915GemMadvise m{};
  m.handle = o;
  m.madv = u::kI915MadvDontneed;
  CHECK(r.file->objects().madvise(&m) == 0 && m.retained == 1);
  CHECK(r.i915->gem().shrink() >= 0x10000);
  r.settle();
  CHECK(r.objects->local_free_bytes() == free_before + 0x10000);
  m.madv = u::kI915MadvWillneed;
  CHECK(r.file->objects().madvise(&m) == 0 && m.retained == 0);
  // A purged object cannot be used again.
  CHECK(r.exec({{o, kDataVa, 0}, {batch, kBatchVa, 0}}, u::kI915ExecRender) == -err::kFault);
}

// Local memory full: an idle object nothing maps any more moves to system memory with its CCS so that a local-only object fits.
void test_eviction() {
  Rig r(kDg2, true);
  const uint64_t free = r.objects->local_free_bytes();
  CHECK(free > 0 && free <= (16ull << 20));
  // One object that may move takes almost all of it.
  const uint64_t big = free & ~uint64_t{0xFFFF};
  const uint32_t movable = r.bo(big, {1, 0});
  const uint32_t batch = r.sys_bo(0x10000);
  r.write_batch(batch, store(kDataVa + 0x100, 0x77));
  CHECK(r.exec({{movable, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender) == 0);
  r.settle();
  CHECK(r.backing(movable).region == XeHpgRegion::Local);
  // While it is bound it stays: a local-only object does not fit (ENOSPC from the placement of the execbuffer).
  const uint32_t fixed = r.bo(0x100000, {1});
  CHECK(r.exec({{fixed, kDataVa + big, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender) == -err::kNoSpc);
  // Its binding dropped (the address space evicts idle bindings), it moves.
  SharedPointer<IntelMemI915Context> c = r.ctx(0);
  hardware::intel_mem::IntelMemI915AddressSpace* space = nullptr;
  CHECK(r.i915->bindings().space_for(*c->vm, &space) == 0 && space->evict_idle(r.object(movable).get()) == 1);
  r.settle();
  CHECK(r.exec({{fixed, kDataVa + big, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender) == 0);
  r.settle();
  CHECK(r.i915->counters().evictions == 1);
  const XeHpgBacking moved = r.backing(movable);
  CHECK(moved.region == XeHpgRegion::System);
  uint64_t v = 0;
  memcpy(&v, hardware::driver::dma_pointer(moved.address) + 0x100, 8);
  CHECK(v == 0x77);
}

// Meteor Lake: system memory only, the media GT's video engine, a local placement refused.
void test_mtl() {
  Rig r(kMtl);
  const uint32_t batch = r.sys_bo(0x10000), data = r.sys_bo(0x10000);
  r.write_batch(batch, store(kDataVa + 0x40, 0x99));
  CHECK(r.exec({{data, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecBsd) == 0);
  r.settle();
  CHECK(r.system_qword(data, 0x40) == 0x99);
  uint32_t vcs = 0;
  CHECK(r.i915->engine_of(2, 0, &vcs));
  SharedPointer<IntelMemI915Context> c = r.ctx(0);
  uint32_t hw = 0;
  CHECK(r.i915->hardware_context(*c, vcs, &hw));
  // No reserved page from 12.74... Meteor Lake is 12.70: the reserved page is there.
  CHECK(c->vm->total() == kReservedVa);
  int32_t result = 0;
  (void)r.bo(0x10000, {1}, 0, &result);
  CHECK(result == -err::kInval);
  CHECK(r.board.gpu.faults().empty());
}

// The backends' refusals when called directly.
void test_refusals() {
  Rig r(kDg2);
  SharedPointer<IntelMemI915Object> o = r.object(r.sys_bo(0x10000));
  hardware::intel_mem::FenceRegion region{};
  CHECK(r.i915->pin_fence(o->id, region) == -err::kNoDev);
  CHECK(r.i915->tiling_changed(*o) == -err::kOpNotSupp && r.i915->cache_level_changed(*o) == -err::kNoDev);
  uint64_t address = 0;
  CHECK(r.i915->map_shmem(*o, 0, 0x1000, false, &address) == -err::kOpNotSupp);
  CHECK(r.i915->bind(0, *o, 0x10000, hardware::intel_mem::kI915BindGlobal) == -err::kInval);   // no GGTT user range
  CHECK(r.i915->bind(12345, *o, 0x10000, hardware::intel_mem::kI915BindLocal) == -err::kInval);  // unknown space
  CHECK(!r.i915->user_range_ok(0, 0) && !r.i915->user_range_ok(~uint64_t{0} - 10, 100) && r.i915->user_range_ok(0x1000, 0x1000));
  CHECK(r.i915->userptr_probe(0x1001, 0x1000) == -err::kInval);
  // Kernel copies of a system object (relocation and parser paths): through the CPU, bounds checked.
  CHECK(r.i915->gem().pin_pages(*o) == 0);
  const uint8_t in[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  uint8_t out[8] = {};
  CHECK(r.i915->write_object(*o, 0xFFC, ConstByteView(in, 8)) == 0 && r.i915->read_object(*o, 0xFFC, ByteView(out, 8)) == 0);
  CHECK(memcmp(in, out, 8) == 0);
  CHECK(r.i915->read_object(*o, 0x10000 - 4, ByteView(out, 8)) == -err::kInval);
  r.i915->gem().unpin_pages(*o);
  // A local object has no CPU path here.
  SharedPointer<IntelMemI915Object> l = r.object(r.bo(0x10000, {1}));
  CHECK(r.i915->gem().pin_pages(*l) == 0);
  CHECK(r.i915->read_object(*l, 0, ByteView(out, 8)) == -err::kNoDev);
  r.i915->gem().unpin_pages(*l);
  // An imported (PRIME) object whose attachment token equals one of this backend's own tokens: never taken for that object.
  SharedPointer<IntelMemI915Object> imported;
  CHECK(r.i915->gem().make_imported(0x10000, o->backend_token, &imported) == 0);
  CHECK(r.i915->get_pages(*imported) == -err::kInval);
  CHECK(r.i915->bind(r.ctx(0)->vm->token(), *imported, 0x40000, hardware::intel_mem::kI915BindLocal) == -err::kInval);
  CHECK(r.i915->read_object(*imported, 0, ByteView(out, 8)) == -err::kInval);
  XeHpgBacking ib;
  CHECK(r.i915->object_backing(*imported, &ib) == XeHpgStatus::BadArgument);
  r.i915->release_object(*imported);
  CHECK(r.i915->object_backing(*o, &ib) == XeHpgStatus::Ok);   // the native object's storage is untouched
  // A wedged device: EIO from the next execbuffer.
  const uint32_t batch = r.sys_bo(0x10000);
  r.write_batch(batch, store(kDataVa, 1));
  r.i915->state().set_terminally_wedged(true);
  CHECK(r.exec({{batch, kBatchVa, 0}}, u::kI915ExecRender) == -err::kIo);
  r.i915->state().set_terminally_wedged(false);
  // PXP is not available: a protected object is refused before the backend.
  u::I915GemCreateExtProtectedContent pc{};
  pc.base.name = u::kI915GemCreateExtProtectedContent;
  CHECK(r.user.put(kRegions, pc));
  u::I915GemCreateExt a{};
  a.size = 0x10000;
  a.extensions = kRegions;
  CHECK(r.file->objects().create_ext(&a, r.user) == -err::kNoDev);
}

// The scheduler's job reservation the backend's queue() relies on, and its refusals.
void test_job_reservation() {
  Rig r(kDg2);
  const uint32_t batch = r.sys_bo(0x10000), data = r.sys_bo(0x10000);
  r.write_batch(batch, store(kDataVa, 0x61));
  CHECK(r.exec({{data, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender) == 0);
  r.settle();
  uint32_t rcs = 0, id = 0;
  CHECK(r.i915->engine_of(0, 0, &rcs) && r.i915->hardware_context(*r.ctx(0), rcs, &id));
  CHECK(r.scheduler->reserve_job(0xFFFFFFF0u) == XeHpgStatus::BadArgument);
  const uint32_t payload[] = {0, 0};   // two MI_NOOPs
  XeHpgJobDesc job;
  job.payload = ArrayView<const uint32_t>(payload, 2);
  job.reserved = true;
  FenceRef fence;
  CHECK(r.scheduler->submit(id, job, &fence) == XeHpgStatus::BadArgument);   // nothing reserved
  CHECK(r.scheduler->reserve_job(id) == XeHpgStatus::Ok);
  // With the reservation taken, the submission succeeds even when every allocation fails (the caller made the fence).
  job.fence = FenceRef::make(r.board.arena, r.board.arena, true, uint16_t{0});
  CHECK(job.fence);
  r.board.arena.fail_after(0);
  CHECK(r.scheduler->submit(id, job, &fence) == XeHpgStatus::Ok && fence.get() == job.fence.get());
  r.board.arena.clear_failures();
  r.settle();
  CHECK(fence->signaled() && !fence->failed());
  // A merged wait and a list of waits together: refused.
  CHECK(r.scheduler->reserve_job(id) == XeHpgStatus::Ok);
  FenceRef other = FenceRef::make(r.board.arena, r.board.arena, true, uint16_t{0});
  job.fence = FenceRef::make(r.board.arena, r.board.arena, true, uint16_t{0});
  job.wait = other;
  job.waits = ArrayView<const FenceRef>(&other, 1);
  CHECK(r.scheduler->submit(id, job, &fence) == XeHpgStatus::BadArgument);
  // The merged wait alone holds the job back until it signals.
  job.waits = ArrayView<const FenceRef>();
  CHECK(r.scheduler->submit(id, job, &fence) == XeHpgStatus::Ok);
  r.settle();
  CHECK(!fence->signaled());
  CHECK(other->signal(false));
  r.settle();
  CHECK(fence->signaled() && !fence->failed());
  // A reservation given back.
  CHECK(r.scheduler->reserve_job(id) == XeHpgStatus::Ok);
  r.scheduler->release_job(id);
  job.wait = FenceRef();
  job.fence = FenceRef::make(r.board.arena, r.board.arena, true, uint16_t{0});
  CHECK(r.scheduler->submit(id, job, &fence) == XeHpgStatus::BadArgument);
}

// Allocation failure at every index of object creation, VM creation and an execbuffer: nothing leaks, the next attempt works.
void test_allocation_failure() {
  Rig r(kDg2);
  const uint32_t batch = r.sys_bo(0x10000);
  r.write_batch(batch, store(kDataVa, 5));
  // One whole round first: the tables reach the size they keep.
  {
    uint32_t id = 0;
    const uint32_t data = r.bo(0x10000, {1});
    CHECK(r.context({}, &id) == 0);
    CHECK(r.exec({{data, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender, id) == 0);
    r.settle();
    u::I915GemContextDestroy d{};
    d.ctx_id = id;
    CHECK(r.file->context_destroy(d) == 0 && r.file->objects().close(data) == 0);
    r.settle();
  }
  bool succeeded = false;
  for (uint32_t n = 0; n < 400 && !succeeded; ++n) {
    r.board.arena.fail_after(n);
    int32_t rb = 0;
    const uint32_t data = r.bo(0x10000, {1}, 0, &rb);
    uint32_t id = 0;
    const int32_t rc = rb == 0 ? r.context({}, &id) : -1;
    const int32_t re = rc == 0 ? r.exec({{data, kDataVa, u::kExecObjectWrite}, {batch, kBatchVa, 0}}, u::kI915ExecRender, id) : -1;
    r.board.arena.clear_failures();
    CHECK(rb == 0 || rb == -err::kNoMem || rb == -err::kNoSpc);
    CHECK(rc <= 0 && re <= 0 && re != -err::kInval);
    r.settle();
    if (re == 0) {
      CHECK(r.local_qword(r.backing(data).address) == 5);
      succeeded = true;
    }
    if (rc == 0) {
      u::I915GemContextDestroy d{};
      d.ctx_id = id;
      CHECK(r.file->context_destroy(d) == 0);
    }
    if (rb == 0) CHECK(r.file->objects().close(data) == 0);
    r.settle();
    CHECK(r.i915->doomed_objects() == 0 && r.i915->pending_requests() == 0);
  }
  CHECK(succeeded);
  CHECK(r.i915->hardware_context_count() == 0);   // every context used was destroyed
}

// Four threads with their own files create objects and contexts and run batches while the i915, bind and scheduler workers run.
void test_threads() {
  Rig r(kDg2);
  CHECK(r.i915->start_worker() && r.vms->start_worker() && r.scheduler->start_worker());
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      XeHpgI915File f(*r.i915);
      CHECK(f.open() == 0);
      const uint64_t base = kObjects + uint64_t(t) * 0x2000;
      u::I915GemCreate bc{};
      bc.size = 0x10000;
      CHECK(f.objects().create(&bc) == 0);
      for (int i = 0; i < 6; ++i) {
        std::vector<u::I915GemMemoryClassInstance> regions{{static_cast<uint16_t>(i & 1), 0}};
        u::I915GemCreate dc{};
        dc.size = 0x10000;
        CHECK(f.objects().create(&dc) == 0);
        SharedPointer<IntelMemI915Object> batch;
        CHECK(f.objects().lookup(bc.handle, &batch) == 0);
        XeHpgBacking b;
        CHECK(r.i915->object_backing(*batch, &b) == XeHpgStatus::Ok);
        const std::vector<uint32_t> w = store(kDataVa + 8 * i, 0x1000 * (t + 1) + i);
        uint32_t ctx = 0;
        u::I915GemContextCreateExt cc{};
        CHECK(f.contexts().context_create(&cc, r.caller, r.user) == 0);
        ctx = cc.ctx_id;
        // The previous batch is done before the batch object is written again.
        u::I915GemWait wt{};
        wt.bo_handle = bc.handle;
        for (int k = 0; k < 5000 && f.objects().wait(&wt) != 0; ++k) std::this_thread::sleep_for(std::chrono::microseconds(200));
        memcpy(hardware::driver::dma_pointer(b.address), w.data(), w.size() * 4);
        std::vector<u::I915GemExecObject2> list(2);
        list[0] = u::I915GemExecObject2{};
        list[0].handle = dc.handle;
        list[0].offset = kDataVa;
        list[0].flags = kPinned | u::kExecObjectWrite;
        list[1] = u::I915GemExecObject2{};
        list[1].handle = bc.handle;
        list[1].offset = kBatchVa;
        list[1].flags = kPinned;
        CHECK(r.user.poke(base, list.data(), list.size() * sizeof(list[0])));
        u::I915GemExecbuffer2 e{};
        e.buffers_ptr = base;
        e.buffer_count = 2;
        e.flags = u::kI915ExecRender | u::kI915ExecNoReloc;
        e.rsvd1 = ctx;
        CHECK(f.execbuffer(&e, r.caller, r.user, false) == 0);
        u::I915GemWait wd{};
        wd.bo_handle = dc.handle;
        for (int k = 0; k < 5000 && f.objects().wait(&wd) != 0; ++k) std::this_thread::sleep_for(std::chrono::microseconds(200));
        SharedPointer<IntelMemI915Object> data;
        CHECK(f.objects().lookup(dc.handle, &data) == 0);
        XeHpgBacking db;
        CHECK(r.i915->object_backing(*data, &db) == XeHpgStatus::Ok);
        uint64_t v = 0;
        memcpy(&v, hardware::driver::dma_pointer(db.address) + 8 * i, 8);
        CHECK(v == 0x1000u * (t + 1) + i);
        u::I915GemContextDestroy d{};
        d.ctx_id = ctx;
        CHECK(f.context_destroy(d) == 0);
        CHECK(f.objects().close(dc.handle) == 0);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  r.i915->stop_worker();
  r.vms->stop_worker();
  r.scheduler->stop_worker();
  r.settle();
  CHECK(r.i915->hardware_context_count() == 0 && r.i915->pending_requests() == 0 && r.board.gpu.faults().empty());
}

}  // namespace

int main() {
  test_facts();
  test_exec_dg2();
  test_engines();
  test_hangs();
  test_persistence_and_collection();
  test_userptr();
  test_madvise();
  test_eviction();
  test_mtl();
  test_refusals();
  test_job_reservation();
  test_allocation_failure();
  test_threads();
  if (g_failed) {
    printf("IntelXeHpgI915BackendTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgI915BackendTest: all passed\n");
  return 0;
}
