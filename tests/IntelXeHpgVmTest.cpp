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

// The user address spaces of docs/Hardware/Intel/XeHPG.md 9.4 / 17.2 (IntelXeHpgVm) on the board model with the command streamer of
// tests/FakeIntelXeHpgGpu.hpp: object mappings in local memory (64 KiB pages, PS64, device-memory bit) and system memory (4 KiB) that a
// batch on the render engine writes through; unmapping part of a mapping (the rest stays, the TLB registers of 9.8 are written on every
// engine of every GT, plain or masked, then polled); null mappings; binds held back by their waits, in order per bind queue; userptr
// ranges pinned through a model of the process's memory, re-pinned after the process remapped them, released only once the TLBs are
// clean; a TLB invalidation that never completes (pins and objects held); prefetch with eviction to system memory and back, with the
// other VM's mapping put on the scratch page until revalidate(); every refused bind; allocation failure at every index of a bind (the VM
// is as before); Meteor Lake (PAT bits of 9.5, both GTs invalidated); four threads with the worker.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include "FakeIntelXeHpgBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVm.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::IntelMemDmaFence;
using hardware::intel_mem::XeBindStep;
using hardware::intel_mem::XeStepOp;
using hardware::intel_mem::XeVmaKind;
using xehpgtest::FakeXeHpgBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); fflush(stdout); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kDg2 = 0x56A0, kMtl = 0x7D55;
constexpr uint64_t kSmallBar = 256ull << 20;
constexpr uint64_t kMedia = 0x380000;
using FenceRef = SharedPointer<IntelMemDmaFence>;

// 9.4 entry bits.
constexpr uint64_t kPresent = 1, kWritable = 2, kPs64 = 1u << 8, kNullBit = 1u << 9, kLocalBit = 1u << 11;
constexpr uint64_t kAddressMask = ((uint64_t{1} << 52) - 1) & ~uint64_t{0xFFF};

// The TLB invalidation registers of 9.8: primary GT (MCR, multicast), media GT of Meteor Lake (plain, at +0x380000).
constexpr uint32_t kPrimaryTlb[] = {0xced8, 0xcedc, 0xcee0, 0xcee4, 0xcf04};
constexpr uint32_t kMediaTlb[] = {kMedia + 0xcedc, kMedia + 0xcee0, kMedia + 0xcf04};

XeHpgDeviceOptions test_options() {
  XeHpgDeviceOptions o;
  o.msi_destination = 0;
  return o;
}

// The process's memory as the DRM layer would see it: 4 KiB pages at user addresses, each in its own DMA buffer (so that neighbours are
// not contiguous), remappable (the old pages stay valid until unpinned, as pinned pages do), with a count of pins and unpins.
class FakeUserPages final : public IXeHpgUserPages {
 public:
  explicit FakeUserPages(drivertest::DmaArena& arena) : arena_(arena) {}
  void map(uint64_t address, uint64_t pages) {
    std::lock_guard<std::mutex> g(m_);
    for (uint64_t i = 0; i < pages; ++i) place(address + i * 4096);
  }
  // A new page at `address` (munmap + mmap): every pin over it is told.
  void remap(uint64_t address) {
    std::lock_guard<std::mutex> g(m_);
    place(address);
    touch(address);
  }
  void unmap(uint64_t address) {
    std::lock_guard<std::mutex> g(m_);
    auto found = memory_.find(address);
    if (found != memory_.end()) {
      retired_.push_back(std::move(found->second));
      memory_.erase(found);
    }
    touch(address);
  }
  uint8_t* host(uint64_t address) {
    std::lock_guard<std::mutex> g(m_);
    auto found = memory_.find(address & ~uint64_t{4095});
    return found == memory_.end() ? nullptr : found->second->view().data() + (address & 4095);
  }
  uint64_t bus(uint64_t address) {
    std::lock_guard<std::mutex> g(m_);
    auto found = memory_.find(address & ~uint64_t{4095});
    return found == memory_.end() ? 0 : found->second->bus();
  }
  XeHpgStatus pin(uint64_t address, ArrayView<uint64_t> pages, uint64_t* handle) override {
    std::lock_guard<std::mutex> g(m_);
    if (fail_next) {
      fail_next = false;
      return XeHpgStatus::OutOfMemory;
    }
    for (uint64_t i = 0; i < pages.size(); ++i) {
      auto found = memory_.find(address + i * 4096);
      if (found == memory_.end()) return XeHpgStatus::Fault;
      pages[i] = found->second->bus();
    }
    *handle = ++next_;
    pins_[*handle] = Pin{address, pages.size(), false};
    ++pinned;
    return XeHpgStatus::Ok;
  }
  void unpin(uint64_t handle) override {
    std::lock_guard<std::mutex> g(m_);
    if (pins_.erase(handle) != 1) ++bad_unpins;
    ++unpinned;
  }
  bool changed(uint64_t handle) override {
    std::lock_guard<std::mutex> g(m_);
    auto found = pins_.find(handle);
    return found == pins_.end() || found->second.changed;
  }
  size_t live() {
    std::lock_guard<std::mutex> g(m_);
    return pins_.size();
  }
  int pinned = 0, unpinned = 0, bad_unpins = 0;
  bool fail_next = false;

 private:
  struct Pin {
    uint64_t address;
    uint64_t pages;
    bool changed;
  };
  void place(uint64_t address) {
    auto buffer = std::make_unique<hardware::driver::DmaBuffer>();
    CHECK(buffer->allocate(arena_, 4096, 4096));
    memset(buffer->view().data(), 0, 4096);
    auto spacer = std::make_unique<hardware::driver::DmaBuffer>();   // keeps the next page from being contiguous
    CHECK(spacer->allocate(arena_, 4096, 4096));
    retired_.push_back(std::move(spacer));
    auto found = memory_.find(address);
    if (found != memory_.end()) retired_.push_back(std::move(found->second));
    memory_[address] = std::move(buffer);
  }
  void touch(uint64_t address) {
    for (auto& [h, p] : pins_)
      if (address >= p.address && address < p.address + p.pages * 4096) p.changed = true;
  }
  drivertest::DmaArena& arena_;
  std::mutex m_;
  std::map<uint64_t, std::unique_ptr<hardware::driver::DmaBuffer>> memory_;
  std::vector<std::unique_ptr<hardware::driver::DmaBuffer>> retired_;
  std::map<uint64_t, Pin> pins_;
  uint64_t next_ = 0;
};

struct Rig {
  explicit Rig(uint16_t id, bool with_user_pages = true) : board(id, kSmallBar), user(board.arena) {
    board.execute_commands();
    for (uint32_t offset : kPrimaryTlb) board.bar0.regs.define(offset).self_clearing(0xFFFF, 1);
    if (id >= 0x7D00)
      for (uint32_t offset : kMediaTlb) board.bar0.regs.define(offset).self_clearing(0xFFFF, 1);
    device.emplace(board.services(), board.info(), test_options());
    CHECK(device->start() == XeHpgStatus::Ok);
    scheduler.emplace(*device, board.arena, board.time);
    CHECK(scheduler->start() == XeHpgStatus::Ok);
    objects.emplace(*device, *scheduler, board.arena, board.time);
    CHECK(objects->start() == XeHpgStatus::Ok);
    vms.emplace(*device, *objects, board.arena, with_user_pages ? &user : nullptr);
    CHECK(vms->start() == XeHpgStatus::Ok);
  }
  ~Rig() {
    if (vms) vms->stop();
    if (objects) objects->stop();
    if (scheduler) scheduler->stop();
    if (device) device->stop();
  }
  uint64_t object(uint64_t size, bool local, bool defer = false) {
    XeHpgObjectDesc d;
    d.size = size;
    d.allow_local = local;
    d.prefer_local = local;
    d.allow_system = true;
    d.defer_backing = defer;
    uint64_t token = 0;
    CHECK(objects->create(d, &token) == XeHpgStatus::Ok);
    return token;
  }
  XeHpgBacking backing(uint64_t token) {
    XeHpgBacking b;
    CHECK(objects->backing(token, &b) == XeHpgStatus::Ok);
    return b;
  }
  // One bind of `steps`, applied at once (no waits); the bind's status, and its fence's state when it was queued.
  XeHpgStatus bind(uint32_t vm, std::vector<XeBindStep> steps, bool* fence_ok = nullptr) {
    FenceRef fence;
    const XeHpgStatus st = vms->bind(vm, 0, ArrayView<const XeBindStep>(steps.data(), steps.size()), {}, &fence);
    if (st == XeHpgStatus::Ok) {
      CHECK(fence && fence->signaled());
      if (fence_ok) *fence_ok = fence && fence->signaled() && !fence->failed();
    } else {
      CHECK(!fence);
    }
    return st;
  }
  uint64_t tlb_writes() {
    uint64_t n = 0;
    for (uint32_t offset : kPrimaryTlb) n += board.bar0.regs.writes_to(offset).size();
    return n;
  }
  // Runs `words` as a PPGTT batch of a render context of `vm` (the batch is in `batch_object`, mapped at `batch_va`).
  bool run(uint32_t vm, uint64_t batch_object, uint64_t batch_va, const std::vector<uint32_t>& words) {
    const XeHpgBacking b = backing(batch_object);
    memcpy(hardware::driver::dma_pointer(b.address), words.data(), words.size() * 4);
    XeHpgContextDesc d;
    d.engine_class = EngineClass::Render;
    CHECK(vms->vm_root(vm, &d.pml4));
    uint32_t ctx = 0;
    if (scheduler->create_context(d, &ctx) != XeHpgStatus::Ok) return false;
    XeHpgJobDesc job;
    job.batch = batch_va;
    FenceRef fence;
    CHECK(scheduler->submit(ctx, job, &fence) == XeHpgStatus::Ok);
    for (int i = 0; i < 8; ++i) scheduler->process();
    const bool done = fence && fence->signaled() && !fence->failed();
    scheduler->destroy_context(ctx);
    for (int i = 0; i < 4; ++i) scheduler->process();
    return done;
  }
  FakeXeHpgBoard board;
  FakeUserPages user;
  Optional<IntelXeHpgDevice> device;
  Optional<XeHpgScheduler> scheduler;
  Optional<XeHpgObjects> objects;
  Optional<XeHpgVms> vms;
};

XeBindStep map_object(uint64_t start, uint64_t bytes, uint64_t object, uint64_t offset = 0, uint16_t pat = 0) {
  XeBindStep s;
  s.op = XeStepOp::Map;
  s.kind = XeVmaKind::Object;
  s.start = start;
  s.end = start + bytes;
  s.object_token = object;
  s.offset = offset;
  s.pat_index = pat;
  return s;
}
XeBindStep map_user(uint64_t start, uint64_t bytes, uint64_t address, uint16_t pat = 0) {
  XeBindStep s = map_object(start, bytes, 0, address, pat);
  s.kind = XeVmaKind::Userptr;
  return s;
}
XeBindStep map_null(uint64_t start, uint64_t bytes) {
  XeBindStep s = map_object(start, bytes, 0);
  s.kind = XeVmaKind::Null;
  return s;
}
XeBindStep unmap(uint64_t start, uint64_t bytes) {
  XeBindStep s;
  s.op = XeStepOp::Unmap;
  s.start = start;
  s.end = start + bytes;
  return s;
}
XeBindStep prefetch(uint64_t start, uint64_t bytes, uint64_t object, uint32_t region) {
  XeBindStep s = map_object(start, bytes, object);
  s.op = XeStepOp::Prefetch;
  s.region = region;
  return s;
}

// MI_STORE_DATA_IMM of a qword to a PPGTT address, then MI_BATCH_BUFFER_END.
std::vector<uint32_t> store(uint64_t va, uint64_t value) {
  return {(0x20u << 23) | (1u << 21) | 3u, static_cast<uint32_t>(va), static_cast<uint32_t>(va >> 32), static_cast<uint32_t>(value),
          static_cast<uint32_t>(value >> 32), 0x0Au << 23};
}

uint64_t local_qword(Rig& r, uint64_t offset) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | r.board.gpu.local_byte(offset + i);
  return v;
}

constexpr uint64_t kBatchVa = 0x20000000;
constexpr uint64_t kDataVa = 0x1000000000ull;   // 64 GiB: 64 KiB (and 2 MiB) aligned

// Local and system objects mapped and written by the GPU; part of a mapping taken out; the TLB registers of 9.8.
void test_map_and_unmap_dg2() {
  Rig r(kDg2);
  uint32_t vm = 0;
  CHECK(r.vms->create_vm(false, &vm) == XeHpgStatus::Ok && vm != 0);
  const uint64_t batch = r.object(4096, false);
  const uint64_t data = r.object(256 * 1024, true);
  const XeHpgBacking db = r.backing(data), bb = r.backing(batch);
  CHECK(db.region == XeHpgRegion::Local && bb.region == XeHpgRegion::System);
  const uint64_t writes = r.tlb_writes();
  bool ok = false;
  CHECK(r.bind(vm, {map_object(kBatchVa, 4096, batch), map_object(kDataVa, 256 * 1024, data)}, &ok) == XeHpgStatus::Ok && ok);
  // Nothing was present before: no invalidation (9.4).
  CHECK(r.vms->tlb_invalidations() == 0 && r.tlb_writes() == writes);
  CHECK(r.vms->vma_count(vm) == 2);
  uint64_t pte = 0;
  CHECK(r.vms->entry(vm, kDataVa + 0x10000, &pte));
  CHECK((pte & (kPresent | kWritable | kLocalBit | kPs64)) == (kPresent | kWritable | kLocalBit | kPs64));
  CHECK((pte & kAddressMask) == db.address + 0x10000);
  CHECK((pte & ((1u << 3) | (1u << 4) | (1u << 7))) == 0);   // PAT index 0 (9.5: write-back)
  CHECK(r.vms->entry(vm, kBatchVa, &pte) && (pte & kAddressMask) == bb.address && (pte & (kLocalBit | kPs64)) == 0);
  // The GPU writes through the mapping into local memory.
  CHECK(r.run(vm, batch, kBatchVa, store(kDataVa + 0x18008, 0x0123456789abcdefull)));
  CHECK(local_qword(r, db.address + 0x18008) == 0x0123456789abcdefull);
  CHECK(r.board.gpu.faults().empty());
  // The second 64 KiB taken out: the rest stays mapped as it was, and every engine's TLB is invalidated.
  CHECK(r.bind(vm, {unmap(kDataVa + 0x10000, 0x10000)}, &ok) == XeHpgStatus::Ok && ok);
  CHECK(r.vms->tlb_invalidations() == 1);
  CHECK(r.board.bar0.regs.writes_to(0xced8).back() == 1);                          // RCS0: plain
  CHECK(r.board.bar0.regs.writes_to(0xcee4).back() == 1);                          // BCS0: plain
  CHECK(r.board.bar0.regs.writes_to(0xcf04).back() == ((1u << 16) | 1u));          // CCS0: masked
  CHECK(!r.board.bar0.regs.writes_to(0xcedc).empty() && !r.board.bar0.regs.writes_to(0xcee0).empty());
  CHECK(r.vms->vma_count(vm) == 3);
  XeHpgVmaInfo info;
  CHECK(r.vms->vma(vm, kDataVa, &info) && info.start == kDataVa && info.end == kDataVa + 0x10000 && info.offset == 0 && info.mapped);
  CHECK(r.vms->vma(vm, kDataVa + 0x20000, &info) && info.start == kDataVa + 0x20000 && info.offset == 0x20000 && info.object == data);
  CHECK(!r.vms->vma(vm, kDataVa + 0x10000, &info));
  CHECK(r.vms->entry(vm, kDataVa + 0x10000, &pte) && (pte & kLocalBit) == 0);   // the scratch page
  CHECK(r.vms->entry(vm, kDataVa + 0x20000, &pte) && (pte & kAddressMask) == db.address + 0x20000);
  CHECK(r.vms->entry(vm, kDataVa, &pte) && (pte & kAddressMask) == db.address);
  // A write to the hole lands on the scratch page, not in the object.
  CHECK(r.run(vm, batch, kBatchVa, store(kDataVa + 0x10010, 0x5555)));
  CHECK(local_qword(r, db.address + 0x10010) != 0x5555);
  CHECK(r.vms->object_busy(data));
  // Map again over a mapped range: replaced (an invalidation, since entries were present).
  CHECK(r.bind(vm, {map_object(kDataVa, 0x10000, data, 0x30000, 3)}, &ok) == XeHpgStatus::Ok && ok);
  CHECK(r.vms->tlb_invalidations() == 2);
  CHECK(r.vms->entry(vm, kDataVa, &pte) && (pte & kAddressMask) == db.address + 0x30000 && (pte & ((1u << 3) | (1u << 4))) == 0x18);
  // Everything out.
  CHECK(r.bind(vm, {unmap(0, 1ull << 47)}, &ok) == XeHpgStatus::Ok && ok);
  CHECK(r.vms->vma_count(vm) == 0 && !r.vms->object_busy(data) && !r.vms->object_busy(batch));
  r.vms->destroy_vm(vm);
  CHECK(!r.vms->vm_root(vm, &pte));
}

// Every bind the checks refuse, and nothing is queued.
void test_refusals() {
  Rig r(kDg2);
  uint32_t vm = 0;
  CHECK(r.vms->create_vm(false, &vm) == XeHpgStatus::Ok);
  uint32_t faulting = 0;
  CHECK(r.vms->create_vm(true, &faulting) == XeHpgStatus::Unsupported && faulting == 0);
  const uint64_t local = r.object(128 * 1024, true), system = r.object(8192, false);
  CHECK(r.bind(vm, {map_object(kDataVa + 0x1000, 0x10000, local)}) == XeHpgStatus::BadArgument);   // local: 64 KiB rule (9.1)
  CHECK(r.bind(vm, {map_object(kDataVa, 0x10000, local, 0x1000)}) == XeHpgStatus::BadArgument);
  CHECK(r.bind(vm, {map_object(kDataVa, 0x30000, local)}) == XeHpgStatus::BadArgument);           // past the object
  CHECK(r.bind(vm, {map_object(kDataVa, 0x10000, local, 0x20000)}) == XeHpgStatus::BadArgument);
  CHECK(r.bind(vm, {map_object(kDataVa, 0x10000, 999)}) == XeHpgStatus::BadArgument);              // unknown object
  CHECK(r.bind(vm, {map_object(kDataVa, 4096, system, 0, 4)}) == XeHpgStatus::BadArgument);        // PAT: four entries on DG2
  CHECK(r.bind(vm, {map_object(kDataVa, 4096, system, 0, 3)}) == XeHpgStatus::Ok);
  CHECK(r.bind(vm, {map_object(kDataVa + 4096, 2048, system)}) == XeHpgStatus::BadArgument);       // not page aligned
  CHECK(r.bind(vm, {map_object((1ull << 48) - 4096, 8192, system)}) == XeHpgStatus::BadArgument);  // past 48 bits
  CHECK(r.bind(vm, {unmap(kDataVa, 0)}) == XeHpgStatus::BadArgument);
  XeBindStep ro = map_object(kDataVa + 0x100000, 4096, system);
  ro.flags = hardware::intel_mem::uapi_xe::kDrmXeVmBindFlagReadonly;
  CHECK(r.bind(vm, {ro}) == XeHpgStatus::Unsupported);
  XeBindStep mirror = map_null(kDataVa, 4096);
  mirror.kind = XeVmaKind::Mirror;
  CHECK(r.bind(vm, {mirror}) == XeHpgStatus::Unsupported);
  CHECK(r.bind(vm, {prefetch(kDataVa, 4096, system, 7)}) == XeHpgStatus::BadArgument);
  CHECK(r.bind(vm + 100, {unmap(kDataVa, 4096)}) == XeHpgStatus::BadArgument);   // unknown VM
  // One bad step refuses the whole bind: the good step before it did not happen.
  CHECK(r.bind(vm, {map_object(kDataVa + 0x200000, 4096, system), map_object(kDataVa, 0x10000, 999)}) == XeHpgStatus::BadArgument);
  XeHpgVmaInfo info;
  CHECK(!r.vms->vma(vm, kDataVa + 0x200000, &info) && r.vms->vma_count(vm) == 1);
  // A purged object cannot be bound.
  r.objects->set_purgeable(system, true);
  CHECK(r.bind(vm, {unmap(kDataVa, 4096)}) == XeHpgStatus::Ok);
  CHECK(r.objects->purge(system));
  CHECK(r.bind(vm, {map_object(kDataVa, 4096, system)}) == XeHpgStatus::Invalid);
  CHECK(r.vms->idle());
  // Without IXeHpgUserPages, userptr is not available.
  Rig plain(kDg2, false);
  uint32_t pvm = 0;
  CHECK(plain.vms->create_vm(false, &pvm) == XeHpgStatus::Ok);
  CHECK(plain.bind(pvm, {map_user(kDataVa, 4096, 0x7000000)}) == XeHpgStatus::Unsupported);
  // Before start().
  XeHpgVms idle(*r.device, *r.objects, r.board.arena, nullptr);
  uint32_t none = 0;
  CHECK(idle.create_vm(false, &none) == XeHpgStatus::NotReady);
}

// Null mappings (9.4 bit 9): present, no backing; a write is dropped.
void test_null() {
  Rig r(kDg2);
  uint32_t vm = 0;
  CHECK(r.vms->create_vm(false, &vm) == XeHpgStatus::Ok);
  const uint64_t batch = r.object(4096, false);
  CHECK(r.bind(vm, {map_object(kBatchVa, 4096, batch), map_null(kDataVa, 0x200000)}) == XeHpgStatus::Ok);
  uint64_t pte = 0;
  CHECK(r.vms->entry(vm, kDataVa + 0x123000, &pte) && (pte & (kPresent | kNullBit)) == (kPresent | kNullBit));
  CHECK(r.run(vm, batch, kBatchVa, store(kDataVa + 0x1000, 42)));
  CHECK(r.board.gpu.faults().empty());
  // Half of it out: an invalidation (null entries are present entries).
  CHECK(r.bind(vm, {unmap(kDataVa + 0x100000, 0x100000)}) == XeHpgStatus::Ok);
  CHECK(r.vms->tlb_invalidations() == 1);
  CHECK(r.vms->entry(vm, kDataVa + 0x100000, &pte) && (pte & kNullBit) == 0);
  CHECK(r.vms->entry(vm, kDataVa + 0xff000, &pte) && (pte & kNullBit) != 0);
}

// Binds wait for their fences, in order within a bind queue; other queues go ahead.
void test_waits_and_queues() {
  Rig r(kDg2);
  uint32_t vm = 0;
  CHECK(r.vms->create_vm(false, &vm) == XeHpgStatus::Ok);
  const uint64_t a = r.object(4096, false), b = r.object(4096, false), c = r.object(4096, false);
  FenceRef gate = FenceRef::make(r.board.arena, r.board.arena, false);
  const FenceRef waits[1] = {gate};
  const XeBindStep sa[1] = {map_object(kDataVa, 4096, a)};
  const XeBindStep sb[1] = {map_object(kDataVa + 4096, 4096, b)};
  const XeBindStep sc[1] = {map_object(kDataVa + 8192, 4096, c)};
  FenceRef fa, fb, fc;
  CHECK(r.vms->bind(vm, 1, ArrayView<const XeBindStep>(sa), ArrayView<const FenceRef>(waits), &fa) == XeHpgStatus::Ok);
  CHECK(r.vms->bind(vm, 1, ArrayView<const XeBindStep>(sb), {}, &fb) == XeHpgStatus::Ok);
  CHECK(r.vms->bind(vm, 2, ArrayView<const XeBindStep>(sc), {}, &fc) == XeHpgStatus::Ok);
  r.vms->process();
  XeHpgVmaInfo info;
  CHECK(!fa->signaled() && !fb->signaled() && fc->signaled() && !fc->failed());
  CHECK(!r.vms->vma(vm, kDataVa, &info) && !r.vms->vma(vm, kDataVa + 4096, &info) && r.vms->vma(vm, kDataVa + 8192, &info));
  CHECK(!r.vms->idle());
  (void)gate->signal();
  r.vms->process();
  CHECK(fa->signaled() && !fa->failed() && fb->signaled() && !fb->failed());
  CHECK(r.vms->vma(vm, kDataVa, &info) && r.vms->vma(vm, kDataVa + 4096, &info) && r.vms->idle());
  // A bind that still waits when its VM goes fails.
  FenceRef never = FenceRef::make(r.board.arena, r.board.arena, false);
  const FenceRef waits2[1] = {never};
  const XeBindStep sd[1] = {unmap(kDataVa, 4096)};
  FenceRef fd;
  CHECK(r.vms->bind(vm, 0, ArrayView<const XeBindStep>(sd), ArrayView<const FenceRef>(waits2), &fd) == XeHpgStatus::Ok);
  r.vms->destroy_vm(vm);
  CHECK(fd->signaled() && fd->failed() && r.vms->idle());
  CHECK(!r.vms->object_busy(a));
  // The worker applies a bind whose wait signals later.
  uint32_t vm2 = 0;
  CHECK(r.vms->create_vm(false, &vm2) == XeHpgStatus::Ok);
  CHECK(r.vms->start_worker());
  FenceRef later = FenceRef::make(r.board.arena, r.board.arena, false);
  const FenceRef waits3[1] = {later};
  FenceRef fe;
  CHECK(r.vms->bind(vm2, 0, ArrayView<const XeBindStep>(sa), ArrayView<const FenceRef>(waits3), &fe) == XeHpgStatus::Ok);
  (void)later->signal();
  for (int i = 0; i < 2000 && !fe->signaled(); ++i) std::this_thread::sleep_for(std::chrono::microseconds(200));
  CHECK(fe->signaled() && !fe->failed());
  r.vms->stop_worker();
}

// Userptr: pinned at bind time, written by the GPU, re-pinned after a remap, unpinned only after the invalidation.
void test_userptr() {
  Rig r(kDg2);
  uint32_t vm = 0;
  CHECK(r.vms->create_vm(false, &vm) == XeHpgStatus::Ok);
  const uint64_t user = 0x7f0000000000ull;
  r.user.map(user, 3);
  const uint64_t batch = r.object(4096, false);
  bool ok = false;
  // Not mapped in the process: Fault at once, nothing pinned or queued.
  CHECK(r.bind(vm, {map_user(kDataVa, 4 * 4096, user)}) == XeHpgStatus::Fault);
  CHECK(r.user.live() == 0 && r.vms->vma_count(vm) == 0);
  r.user.fail_next = true;
  CHECK(r.bind(vm, {map_user(kDataVa, 3 * 4096, user)}) == XeHpgStatus::OutOfMemory);
  CHECK(r.bind(vm, {map_object(kBatchVa, 4096, batch), map_user(kDataVa, 3 * 4096, user, 3)}, &ok) == XeHpgStatus::Ok && ok);
  CHECK(r.user.live() == 1);
  uint64_t pte = 0;
  CHECK(r.vms->entry(vm, kDataVa + 4096, &pte) && (pte & kAddressMask) == r.user.bus(user + 4096));
  CHECK(r.run(vm, batch, kBatchVa, store(kDataVa + 4096 + 16, 0xfeedface)));
  uint64_t seen = 0;
  memcpy(&seen, r.user.host(user + 4096 + 16), 8);
  CHECK(seen == 0xfeedface);
  // Nothing changed: no new pin.
  CHECK(r.vms->repin_userptrs(vm) == XeHpgStatus::Ok && r.user.pinned == 1);
  // The process remaps the second page: the range is pinned again and mapped at the new pages; the old pin goes after the invalidation.
  const uint32_t inv = r.vms->tlb_invalidations();
  r.user.remap(user + 4096);
  CHECK(r.vms->repin_userptrs(vm) == XeHpgStatus::Ok);
  CHECK(r.user.pinned == 2 && r.user.unpinned == 1 && r.user.live() == 1 && r.vms->tlb_invalidations() == inv + 1);
  CHECK(r.vms->entry(vm, kDataVa + 4096, &pte) && (pte & kAddressMask) == r.user.bus(user + 4096));
  CHECK(r.run(vm, batch, kBatchVa, store(kDataVa + 4096 + 24, 0x1234)));
  memcpy(&seen, r.user.host(user + 4096 + 24), 8);
  CHECK(seen == 0x1234);
  // A piece unmapped: the pin stays for the rest.
  CHECK(r.bind(vm, {unmap(kDataVa + 2 * 4096, 4096)}) == XeHpgStatus::Ok);
  CHECK(r.user.live() == 1 && r.vms->vma_count(vm) == 2);
  // The process unmaps the first page: repin fails with Fault, that piece goes to the scratch page and its pin is released.
  r.user.unmap(user);
  CHECK(r.vms->repin_userptrs(vm) == XeHpgStatus::Fault);
  XeHpgVmaInfo info;
  CHECK(r.vms->vma(vm, kDataVa, &info) && !info.mapped && info.offset == user);
  CHECK(r.vms->entry(vm, kDataVa, &pte) && (pte & kAddressMask) != r.user.bus(user));
  CHECK(r.user.live() == 0);
  // Mapped again in the process: the next repin maps it.
  r.user.map(user, 1);
  CHECK(r.vms->repin_userptrs(vm) == XeHpgStatus::Ok);
  CHECK(r.vms->vma(vm, kDataVa, &info) && info.mapped && r.vms->entry(vm, kDataVa, &pte) && (pte & kAddressMask) == r.user.bus(user));
  // Prefetch of a userptr range re-pins it when it changed.
  r.user.remap(user);
  CHECK(r.bind(vm, {[&] { XeBindStep s = prefetch(kDataVa, 2 * 4096, 0, kPrefetchSystem); s.kind = XeVmaKind::Userptr; return s; }()}) ==
        XeHpgStatus::Ok);
  CHECK(r.vms->entry(vm, kDataVa, &pte) && (pte & kAddressMask) == r.user.bus(user));
  r.vms->destroy_vm(vm);
  CHECK(r.user.live() == 0 && r.user.bad_unpins == 0 && r.user.pinned == r.user.unpinned);
}

// An invalidation that never completes: the bind fails, and what it unmapped is held until one succeeds.
void test_tlb_timeout() {
  Rig r(kDg2);
  uint32_t vm = 0;
  CHECK(r.vms->create_vm(false, &vm) == XeHpgStatus::Ok);
  const uint64_t user = 0x7e0000000000ull;
  r.user.map(user, 2);
  const uint64_t object = r.object(4096, false);
  CHECK(r.bind(vm, {map_user(kDataVa, 2 * 4096, user), map_object(kBatchVa, 4096, object)}) == XeHpgStatus::Ok);
  r.board.bar0.regs.define(0xced8).self_clearing(0);
  bool ok = true;
  const uint64_t before = r.board.time.now_us();
  CHECK(r.bind(vm, {unmap(kDataVa, 2 * 4096), unmap(kBatchVa, 4096)}, &ok) == XeHpgStatus::Ok && !ok);
  CHECK(r.board.time.now_us() - before >= 4000);   // 9.8: 4 ms
  CHECK(r.user.live() == 1 && r.user.unpinned == 0 && r.vms->held_pins() == 1);
  CHECK(r.vms->vma_count(vm) == 0 && r.vms->object_busy(object));
  r.board.bar0.regs.poke(0xced8, 0);
  r.board.bar0.regs.define(0xced8).self_clearing(0xFFFF, 1);
  // The next bind that needs an invalidation releases them.
  CHECK(r.bind(vm, {map_null(kDataVa, 4096)}) == XeHpgStatus::Ok);
  CHECK(r.bind(vm, {unmap(kDataVa, 4096)}, &ok) == XeHpgStatus::Ok && ok);
  CHECK(r.user.live() == 0 && r.vms->held_pins() == 0 && !r.vms->object_busy(object));
}

// Prefetch (17.2) with eviction and restore (9.7): the other VM's mapping is put on the scratch page and remapped by revalidate().
void test_prefetch_and_revalidate() {
  Rig r(kDg2);
  uint32_t vm1 = 0, vm2 = 0;
  CHECK(r.vms->create_vm(false, &vm1) == XeHpgStatus::Ok && r.vms->create_vm(false, &vm2) == XeHpgStatus::Ok);
  const uint64_t batch = r.object(4096, false), data = r.object(128 * 1024, true);
  const XeHpgBacking local = r.backing(data);
  CHECK(r.bind(vm1, {map_object(kBatchVa, 4096, batch), map_object(kDataVa, 128 * 1024, data)}) == XeHpgStatus::Ok);
  CHECK(r.bind(vm2, {map_object(kDataVa, 128 * 1024, data)}) == XeHpgStatus::Ok);
  CHECK(r.run(vm1, batch, kBatchVa, store(kDataVa + 0x100, 0xabcdef)));
  // To system memory.
  bool ok = false;
  CHECK(r.bind(vm1, {prefetch(kDataVa, 128 * 1024, data, kPrefetchSystem)}, &ok) == XeHpgStatus::Ok && ok);
  XeHpgObjectInfo info;
  CHECK(r.objects->info(data, &info) && info.evicted && info.backing.region == XeHpgRegion::System);
  uint64_t pte = 0;
  CHECK(r.vms->entry(vm1, kDataVa + 0x1000, &pte) && (pte & kAddressMask) == info.backing.address + 0x1000 && (pte & kLocalBit) == 0);
  uint64_t value = 0;
  memcpy(&value, hardware::driver::dma_pointer(info.backing.address + 0x100), 8);
  CHECK(value == 0xabcdef);
  XeHpgVmaInfo vma;
  CHECK(r.vms->vma(vm2, kDataVa, &vma) && !vma.mapped);
  CHECK(r.vms->entry(vm2, kDataVa, &pte) && (pte & kAddressMask) != local.address);
  CHECK(r.vms->revalidate(vm2) == XeHpgStatus::Ok);
  CHECK(r.vms->vma(vm2, kDataVa, &vma) && vma.mapped && r.vms->entry(vm2, kDataVa, &pte) && (pte & kAddressMask) == info.backing.address);
  // The GPU writes through the system copy; back to local memory with it.
  CHECK(r.run(vm1, batch, kBatchVa, store(kDataVa + 0x200, 0x777)));
  CHECK(r.bind(vm1, {prefetch(kDataVa, 128 * 1024, data, kPrefetchPreferred)}, &ok) == XeHpgStatus::Ok && ok);
  CHECK(r.objects->info(data, &info) && !info.evicted && info.backing.region == XeHpgRegion::Local);
  CHECK(r.vms->entry(vm1, kDataVa, &pte) && (pte & kLocalBit) != 0 && (pte & kAddressMask) == info.backing.address);
  CHECK(local_qword(r, info.backing.address + 0x100) == 0xabcdef && local_qword(r, info.backing.address + 0x200) == 0x777);
  CHECK(r.vms->revalidate(vm2) == XeHpgStatus::Ok && r.vms->entry(vm2, kDataVa, &pte) && (pte & kAddressMask) == info.backing.address);
  // unbind_object_pages before a move by the caller.
  const uint32_t inv = r.vms->tlb_invalidations();
  CHECK(r.vms->unbind_object_pages(data) == XeHpgStatus::Ok && r.vms->tlb_invalidations() == inv + 1);
  CHECK(r.vms->vma(vm1, kDataVa, &vma) && !vma.mapped && r.vms->vma(vm2, kDataVa, &vma) && !vma.mapped);
  CHECK(r.objects->evict(data) == XeHpgStatus::Ok);
  CHECK(r.vms->revalidate(vm1) == XeHpgStatus::Ok && r.vms->revalidate(vm2) == XeHpgStatus::Ok);
  CHECK(r.objects->info(data, &info) && r.vms->entry(vm1, kDataVa, &pte) && (pte & kAddressMask) == info.backing.address);
  // A deferred object gets its storage at its first bind.
  const uint64_t deferred = r.object(64 * 1024, true, true);
  CHECK(r.objects->info(deferred, &info) && !info.resident);
  CHECK(r.bind(vm1, {map_object(kDataVa + 0x100000, 64 * 1024, deferred)}) == XeHpgStatus::Ok);
  CHECK(r.objects->info(deferred, &info) && info.resident && info.backing.region == XeHpgRegion::Local);
  CHECK(r.board.gpu.faults().empty());
}

// Allocation failure at every index of a bind: the bind fails (at once, or through its fence) and the VM is as before.
void test_allocation_failures() {
  Rig r(kDg2);
  uint32_t vm = 0;
  CHECK(r.vms->create_vm(false, &vm) == XeHpgStatus::Ok);
  const uint64_t a = r.object(256 * 1024, true), b = r.object(64 * 1024, false);
  const uint64_t user = 0x7d0000000000ull;
  r.user.map(user, 2);
  CHECK(r.bind(vm, {map_object(kDataVa, 256 * 1024, a)}) == XeHpgStatus::Ok);
  const XeHpgBacking ab = r.backing(a);
  bool succeeded = false;
  for (uint32_t n = 0; n < 200 && !succeeded; ++n) {
    const uint32_t pins = r.user.pinned - r.user.unpinned;
    r.board.arena.fail_after(n);
    // A cut in the middle (a split), a new object far away (new tables), a userptr range.
    const std::vector<XeBindStep> steps = {unmap(kDataVa + 0x10000, 0x10000), map_object(0x500000000000ull, 64 * 1024, b),
                                           map_user(0x600000000000ull, 2 * 4096, user)};
    FenceRef fence;
    const XeHpgStatus st = r.vms->bind(vm, 0, ArrayView<const XeBindStep>(steps.data(), steps.size()), {}, &fence);
    r.board.arena.clear_failures();
    const bool applied = st == XeHpgStatus::Ok && fence->signaled() && !fence->failed();
    if (applied) {
      succeeded = true;
      CHECK(r.vms->vma_count(vm) == 4);
      break;
    }
    CHECK(st != XeHpgStatus::Ok || (fence && fence->signaled() && fence->failed()));
    CHECK(r.vms->vma_count(vm) == 1);
    XeHpgVmaInfo info;
    CHECK(r.vms->vma(vm, kDataVa + 0x10000, &info) && info.start == kDataVa && info.end == kDataVa + 256 * 1024 && info.mapped);
    uint64_t pte = 0;
    CHECK(r.vms->entry(vm, kDataVa + 0x10000, &pte) && (pte & kAddressMask) == ab.address + 0x10000);
    CHECK(!r.vms->vma(vm, 0x500000000000ull, &info) && !r.vms->vma(vm, 0x600000000000ull, &info));
    CHECK(!r.vms->entry(vm, 0x600000000000ull, &pte) || (pte & kAddressMask) != r.user.bus(user));
    CHECK(r.user.pinned - r.user.unpinned == static_cast<int>(pins));
  }
  CHECK(succeeded);
  // VM creation under failure gives everything back.
  for (uint32_t n = 0; n < 64; ++n) {
    const uint64_t heap = r.board.arena.live_heap_allocations(), dev = r.board.arena.live_device_allocations();
    r.board.arena.fail_after(n);
    uint32_t id = 0;
    const XeHpgStatus st = r.vms->create_vm(false, &id);
    r.board.arena.clear_failures();
    if (st == XeHpgStatus::Ok) {
      r.vms->destroy_vm(id);
      break;
    }
    CHECK(id == 0 && r.board.arena.live_heap_allocations() == heap && r.board.arena.live_device_allocations() == dev);
  }
}

// Meteor Lake: system memory only, PAT bits of 9.5 (index 3: one-way coherent), the TLBs of both GTs (the media GT's plain video registers).
void test_meteor_lake() {
  Rig r(kMtl);
  uint32_t vm = 0;
  CHECK(r.vms->create_vm(false, &vm) == XeHpgStatus::Ok);
  const uint64_t batch = r.object(4096, false), data = r.object(64 * 1024, false);
  CHECK(r.bind(vm, {map_object(kBatchVa, 4096, batch), map_object(kDataVa, 64 * 1024, data, 0, 3)}) == XeHpgStatus::Ok);
  CHECK(r.bind(vm, {map_object(kDataVa + 0x100000, 4096, data, 0, 5)}) == XeHpgStatus::BadArgument);   // five entries (9.5)
  CHECK(r.bind(vm, {prefetch(kDataVa, 4096, data, kPrefetchLocal)}) == XeHpgStatus::BadArgument);       // no local memory
  uint64_t pte = 0;
  CHECK(r.vms->entry(vm, kDataVa + 0x3000, &pte) && (pte & ((1u << 3) | (1u << 4) | (1u << 7))) == 0x18 && (pte & kLocalBit) == 0);
  CHECK(r.run(vm, batch, kBatchVa, store(kDataVa + 0x3008, 99)));
  uint64_t value = 0;
  memcpy(&value, hardware::driver::dma_pointer(r.backing(data).address + 0x3008), 8);
  CHECK(value == 99);
  CHECK(r.bind(vm, {unmap(kDataVa, 4096)}) == XeHpgStatus::Ok);
  CHECK(r.vms->tlb_invalidations() == 1);
  CHECK(!r.board.bar0.regs.writes_to(0xced8).empty());                                           // primary GT
  CHECK(!r.board.bar0.regs.writes_to(kMedia + 0xcedc).empty() && !r.board.bar0.regs.writes_to(kMedia + 0xcee0).empty());
}

// Four threads bind and unbind in their own VMs and in one shared VM with the worker running.
void test_threads() {
  Rig r(kDg2);
  CHECK(r.vms->start_worker());
  uint32_t shared = 0;
  CHECK(r.vms->create_vm(false, &shared) == XeHpgStatus::Ok);
  std::vector<uint64_t> objects;
  for (int i = 0; i < 4; ++i) objects.push_back(r.object(64 * 1024, (i & 1) != 0));
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      uint32_t own = 0;
      if (r.vms->create_vm(false, &own) != XeHpgStatus::Ok) { ++failures; return; }
      for (int i = 0; i < 20; ++i) {
        const uint64_t va = kDataVa + uint64_t(t) * 0x1000000 + uint64_t(i % 4) * 0x10000;
        const XeBindStep m[1] = {map_object(va, 64 * 1024, objects[t])};
        const XeBindStep u[1] = {unmap(va, 64 * 1024)};
        for (uint32_t vm : {own, shared}) {
          FenceRef f1, f2;
          if (r.vms->bind(vm, uint64_t(t), ArrayView<const XeBindStep>(m), {}, &f1) != XeHpgStatus::Ok) ++failures;
          if (r.vms->bind(vm, uint64_t(t), ArrayView<const XeBindStep>(u), {}, &f2) != XeHpgStatus::Ok) ++failures;
          if (!f1 || !f2 || f1->wait_us(1'000'000, r.board.time) != hardware::driver::FenceStatus::Done || f1->failed() ||
              f2->wait_us(1'000'000, r.board.time) != hardware::driver::FenceStatus::Done || f2->failed())
            ++failures;
        }
      }
      if (r.vms->vma_count(own) != 0) ++failures;
      r.vms->destroy_vm(own);
    });
  }
  for (auto& t : threads) t.join();
  r.vms->stop_worker();
  CHECK(failures == 0);
  CHECK(r.vms->vma_count(shared) == 0 && r.vms->idle());
  for (uint64_t o : objects) CHECK(!r.vms->object_busy(o));
}

}  // namespace

int main() {
  test_map_and_unmap_dg2();
  test_refusals();
  test_null();
  test_waits_and_queues();
  test_userptr();
  test_tlb_timeout();
  test_prefetch_and_revalidate();
  test_allocation_failures();
  test_meteor_lake();
  test_threads();
  if (g_failed == 0) printf("IntelXeHpgVmTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
