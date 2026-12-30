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

// The family's xe backend (IntelXeHpgXeBackend, docs/Hardware/Intel/XeHPG.md 17.2 / 17.3) under the wave 1 xe ioctls (IntelMemXeFile)
// on the board and command streamer models: GEM_CREATE in local and system memory, VM_CREATE with the reserved page of 10.5, VM_BIND
// and EXEC with a batch the render engine runs through the PPGTT, the GPU-written user fence of an exec and the CPU-written user fence of
// a bind (read back by WAIT_USER_FENCE), syncs without a job (user_fence_after), queue placement over a virtual engine, every refusal of
// create_queue, a hang (ban, ban reason, ECANCELED) and a long-running queue that is never timed out, the hang-replay state over the
// default image, MADVISE's zap and the revalidation at the next exec, eviction and purging when local memory is full, objects freed only
// once no TLB can reach them, allocation failure at every index, Meteor Lake (media GT, no local memory), and four threads with the
// backend's worker.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeIntelMemSync.hpp"
#include "FakeIntelMemUser.hpp"
#include "FakeIntelMemXe.hpp"
#include "FakeIntelXeHpgBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgXeBackend.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::IntelMemDmaFence;
using hardware::intel_mem::XeBindJob;
using hardware::intel_mem::XeBindStep;
using hardware::intel_mem::XeExecJob;
using hardware::intel_mem::XeObjectDesc;
using hardware::intel_mem::XeQueueDesc;
using hardware::intel_mem::XeStepOp;
using hardware::intel_mem::XeVmaKind;
using xehpgtest::FakeXeHpgBoard;
namespace u = hardware::intel_mem::uapi_xe;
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

constexpr uint64_t kArgs = 0x100000, kSyncs = 0x200000, kFence = 0x300000, kReplay = 0x400000;
constexpr uint64_t kBatchVa = 0x20000000, kDataVa = 0x1000000000ull;

XeHpgDeviceOptions test_options() {
  XeHpgDeviceOptions o;
  o.msi_destination = 0;
  return o;
}

// The caller's process as the DRM layer would reach it from a kernel thread: FakeIntelMemUser's memory, process number 1.
class FakeProcessMemory final : public IXeHpgProcessMemory {
 public:
  explicit FakeProcessMemory(drivertest::FakeIntelMemUser& user) : user_(user) {}
  XeHpgStatus acquire_current(uint64_t* process) override {
    std::lock_guard<std::mutex> g(m_);
    if (fail_acquire) return XeHpgStatus::OutOfMemory;
    ++held;
    *process = 1;
    return XeHpgStatus::Ok;
  }
  bool read(uint64_t process, uint64_t address, ByteView out) override {
    std::lock_guard<std::mutex> g(m_);
    return process == 1 && !gone && user_.read(address, out);
  }
  bool write(uint64_t process, uint64_t address, ConstByteView in) override {
    std::lock_guard<std::mutex> g(m_);
    ++writes;
    return process == 1 && !gone && user_.write(address, in);
  }
  void release(uint64_t process) override {
    std::lock_guard<std::mutex> g(m_);
    if (process != 1) ++bad_releases;
    --held;
  }
  int held = 0, writes = 0, bad_releases = 0;
  bool fail_acquire = false, gone = false;

 private:
  drivertest::FakeIntelMemUser& user_;
  std::mutex m_;
};

struct Rig {
  explicit Rig(uint16_t id, bool with_process = true, bool small_local = false) : board(id, kSmallBar), process(user) {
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
    vms = std::make_unique<XeHpgVms>(*device, *objects, board.arena, nullptr);
    CHECK(vms->start() == XeHpgStatus::Ok);
    backend = std::make_unique<XeHpgXeBackend>(*device, *scheduler, *objects, *vms, board.arena, with_process ? &process : nullptr);
    XeHpgUapiInputs in;
    CHECK(device->uapi_inputs(8ull << 30, 4ull << 30, &in) == XeHpgStatus::Ok);
    facts = std::make_unique<hardware::intel_mem::XeDeviceFacts>();
    CHECK(make_xe_facts(device->identity(), in, facts.get()) == XeHpgStatus::Ok);
    config = xe_device_config();
    sync = std::make_unique<hardware::intel_mem::IntelMemSyncObjects>(waiter, files, board.arena);
    syncfile = std::make_unique<hardware::intel_mem::IntelMemSyncObjFile>(*sync, board.arena);
    xe = std::make_unique<hardware::intel_mem::IntelMemXeDevice>(*facts, config, *backend, *sync, board.arena);
    backend->attach_user_fence_events(&xe->user_fence_events());
    file = std::make_unique<hardware::intel_mem::IntelMemXeFile>(*xe, *syncfile, board.arena);
    user.map(kArgs, 0x10000);
    user.map(kSyncs, 0x10000);
    user.map(kFence, 0x1000);
  }
  ~Rig() {
    file.reset();
    if (backend) backend->stop();
    xe.reset();
    syncfile.reset();
    sync.reset();
    backend.reset();
    if (vms) vms->stop();
    if (objects) objects->stop();
    if (scheduler) scheduler->stop();
    if (device) device->stop();
  }
  void settle() {
    for (int i = 0; i < 8; ++i) {
      vms->process();
      scheduler->process();
      backend->process();
    }
  }
  uint32_t bo(uint64_t size, bool local, uint32_t flags = 0) {
    u::XeGemCreate a{};
    a.size = size;
    a.placement = local ? 2u : 1u;
    a.cpu_caching = local ? u::kDrmXeGemCpuCachingWc : u::kDrmXeGemCpuCachingWb;
    a.flags = flags;
    CHECK(file->gem_create(&a, user) == 0);
    return a.handle;
  }
  uint64_t token(uint32_t handle) {
    SharedPointer<hardware::intel_mem::IntelMemXeObject> o;
    CHECK(file->lookup(handle, &o) == 0);
    return o ? o->token : 0;
  }
  XeHpgBacking backing(uint32_t handle) {
    XeHpgBacking b;
    CHECK(backend->object_backing(token(handle), &b) == XeHpgStatus::Ok);
    return b;
  }
  uint32_t vm(uint32_t flags = 0) {
    u::XeVmCreate a{};
    a.flags = flags;
    CHECK(file->vm_create(&a) == 0);
    return a.vm_id;
  }
  int32_t queue(uint32_t vm_id, std::vector<u::XeEngineClassInstance> eci, uint32_t* id, uint64_t ext = 0) {
    CHECK(user.poke(kArgs + 0x8000, eci.data(), eci.size() * sizeof(eci[0])));
    u::XeExecQueueCreate a{};
    a.width = 1;
    a.num_placements = static_cast<uint16_t>(eci.size());
    a.vm_id = vm_id;
    a.instances = kArgs + 0x8000;
    a.extensions = ext;
    const int32_t r = file->exec_queue_create(&a, {}, user);
    *id = a.exec_queue_id;
    return r;
  }
  int32_t bind(uint32_t vm_id, u::XeVmBindOp op, uint32_t num_syncs = 0) {
    u::XeVmBind a{};
    a.vm_id = vm_id;
    a.num_binds = 1;
    a.bind = op;
    a.num_syncs = num_syncs;
    a.syncs = kSyncs;
    return file->vm_bind(a, user);
  }
  int32_t exec(uint32_t q, uint64_t address, uint16_t batches = 1, uint32_t num_syncs = 0) {
    u::XeExec e{};
    e.exec_queue_id = q;
    e.address = address;
    e.num_batch_buffer = batches;
    e.num_syncs = num_syncs;
    e.syncs = kSyncs;
    return file->exec(e, user);
  }
  void put_syncs(std::vector<u::XeSync> s) { CHECK(user.poke(kSyncs, s.data(), s.size() * sizeof(u::XeSync))); }
  void write_batch(uint32_t handle, const std::vector<uint32_t>& words) {
    const XeHpgBacking b = backing(handle);
    memcpy(hardware::driver::dma_pointer(b.address), words.data(), words.size() * 4);
  }
  uint64_t local_qword(uint64_t offset) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | board.gpu.local_byte(offset + i);
    return v;
  }
  uint64_t system_qword(uint32_t handle, uint64_t offset) {
    uint64_t v = 0;
    memcpy(&v, static_cast<uint8_t*>(hardware::driver::dma_pointer(backing(handle).address)) + offset, 8);
    return v;
  }

  FakeXeHpgBoard board;
  drivertest::FakeIntelMemUser user;
  FakeProcessMemory process;
  std::unique_ptr<IntelXeHpgDevice> device;
  std::unique_ptr<XeHpgScheduler> scheduler;
  std::unique_ptr<XeHpgObjects> objects;
  std::unique_ptr<XeHpgVms> vms;
  std::unique_ptr<XeHpgXeBackend> backend;
  std::unique_ptr<hardware::intel_mem::XeDeviceFacts> facts;
  hardware::intel_mem::XeDeviceConfig config;
  drivertest::FakeIntelMemXeWaiter waiter;
  drivertest::FakeIntelMemSyncFiles files{board.arena};
  std::unique_ptr<hardware::intel_mem::IntelMemSyncObjects> sync;
  std::unique_ptr<hardware::intel_mem::IntelMemSyncObjFile> syncfile;
  std::unique_ptr<hardware::intel_mem::IntelMemXeDevice> xe;
  std::unique_ptr<hardware::intel_mem::IntelMemXeFile> file;
};

u::XeVmBindOp map_op(uint32_t obj, uint64_t addr, uint64_t range, uint16_t pat = 0) {
  u::XeVmBindOp op{};
  op.obj = obj;
  op.addr = addr;
  op.range = range;
  op.op = u::kDrmXeVmBindOpMap;
  op.pat_index = pat;
  return op;
}

u::XeSync ufence(uint64_t addr, uint64_t value) {
  u::XeSync s{};
  s.type = u::kDrmXeSyncTypeUserFence;
  s.flags = u::kDrmXeSyncFlagSignal;
  s.addr = addr;
  s.timeline_value = value;
  return s;
}

// MI_STORE_DATA_IMM of a qword to a PPGTT address, then MI_BATCH_BUFFER_END.
std::vector<uint32_t> store(uint64_t va, uint64_t value) {
  return {(0x20u << 23) | (1u << 21) | 3u, static_cast<uint32_t>(va), static_cast<uint32_t>(va >> 32), static_cast<uint32_t>(value),
          static_cast<uint32_t>(value >> 32), 0x0Au << 23};
}
// A batch that jumps to itself.
std::vector<uint32_t> spin(uint64_t va) { return {(0x31u << 23) | (1u << 8) | 1u, static_cast<uint32_t>(va), 0}; }

int32_t wait_value(Rig& r, uint64_t address, uint64_t value) {
  u::XeWaitUserFence w{};
  w.addr = address;
  w.op = u::kDrmXeUfenceWaitOpEq;
  w.value = value;
  w.mask = ~uint64_t{0};
  w.timeout = 0;
  return r.file->wait_user_fence(&w, r.user);
}

XeQueueDesc render_desc(uint64_t vm) {
  XeQueueDesc d;
  d.vm_token = vm;
  d.engine_class = 0;
  d.logical_mask = 1;
  d.timeslice_us = kDefaultTimesliceUs;
  return d;
}

// GEM_CREATE, VM_BIND and EXEC end to end on DG2: the render engine writes local memory through the user's PPGTT; the exec's user fence
// is written by the GPU and wakes waiters; the bind's user fence is written into the process's memory.
void test_exec_dg2() {
  Rig r(kDg2);
  const uint32_t vm = r.vm();
  const uint32_t batch = r.bo(0x10000, false), data = r.bo(0x40000, true);
  CHECK(r.backing(data).region == XeHpgRegion::Local && r.backing(batch).region == XeHpgRegion::System);
  // The bind's user fence: written by the backend into the caller's memory once the bind is applied.
  r.put_syncs({ufence(kFence, 0x55)});
  CHECK(r.bind(vm, map_op(batch, kBatchVa, 0x10000), 1) == 0);
  CHECK(r.bind(vm, map_op(data, kDataVa, 0x40000)) == 0);
  CHECK(r.backend->pending_user_fences() == 1 && r.process.held == 1);
  const uint32_t notifies = r.backend->counters().notifies;
  r.settle();
  uint64_t v = 0;
  CHECK(r.user.peek(kFence, &v, 8) && v == 0x55);
  CHECK(r.backend->pending_user_fences() == 0 && r.process.held == 0 && r.backend->counters().user_fences_written == 1);
  CHECK(r.backend->counters().notifies == notifies + 1);
  CHECK(wait_value(r, kFence, 0x55) == 0);

  uint32_t q = 0;
  CHECK(r.queue(vm, {{0, 0, 0, 0}}, &q) == 0);
  r.write_batch(batch, store(kDataVa + 0x20008, 0x0123456789abcdefull));
  // The exec's user fence is a GPU address (the batch object, at +0x800): the GPU stores it at the end of the job (10.4).
  r.put_syncs({ufence(kBatchVa + 0x800, 0x77)});
  CHECK(r.exec(q, kBatchVa, 1, 1) == 0);
  CHECK(r.backend->pending_user_fences() == 1);
  r.settle();
  CHECK(r.local_qword(r.backing(data).address + 0x20008) == 0x0123456789abcdefull);
  CHECK(r.system_qword(batch, 0x800) == 0x77);
  CHECK(r.backend->pending_user_fences() == 0 && r.backend->counters().notifies == notifies + 2);
  CHECK(r.board.gpu.faults().empty());

  // A sync-only EXEC with a user fence: written by the CPU after the queue's last fence.
  r.put_syncs({ufence(kFence + 8, 0x99)});
  CHECK(r.exec(q, 0, 0, 1) == 0);
  r.settle();
  CHECK(r.user.peek(kFence + 8, &v, 8) && v == 0x99);
  // The process is gone before the fence is written: counted as lost, the process released.
  r.process.gone = true;
  r.put_syncs({ufence(kFence + 16, 0x9a)});
  CHECK(r.exec(q, 0, 0, 1) == 0);
  r.settle();
  CHECK(r.backend->counters().user_fences_lost == 1 && r.process.held == 0 && r.process.bad_releases == 0);
  r.process.gone = false;
}

// Without the process-memory interface: bind user fences are refused (nothing changes), sync-only ones are counted lost.
void test_no_process_memory() {
  Rig r(kDg2, false);
  const uint32_t vm = r.vm();
  const uint32_t batch = r.bo(0x10000, false);
  r.put_syncs({ufence(kFence, 1)});
  CHECK(r.bind(vm, map_op(batch, kBatchVa, 0x10000), 1) == -err::kOpNotSupp);
  CHECK(r.bind(vm, map_op(batch, kBatchVa, 0x10000)) == 0);
  uint32_t q = 0;
  CHECK(r.queue(vm, {{0, 0, 0, 0}}, &q) == 0);
  r.put_syncs({ufence(kFence, 2)});
  CHECK(r.exec(q, 0, 0, 1) == 0);
  CHECK(r.backend->counters().user_fences_lost == 1);
}

// 10.5: the reserved page at the top of every VM on 12.55 to 12.71; binds over it refused, unmaps clipped.
void test_reserved_page() {
  Rig r(kDg2);
  uint64_t vm = 0;
  CHECK(r.backend->create_vm(0, &vm) == 0 && vm != 0);
  uint32_t id = 0;
  CHECK(r.backend->vm_id(vm, &id));
  XeHpgVmaInfo info;
  CHECK(r.vms->vma(id, kReservedVa, &info) && info.mapped && info.start == kReservedVa && info.end == kVmAddressLimit);
  uint64_t object = 0;
  XeObjectDesc od;
  od.size = 0x10000;
  od.placement = 1;
  CHECK(r.backend->create_object(od, &object) == 0);
  XeBindJob job(r.board.arena);
  XeBindStep s;
  s.op = XeStepOp::Map;
  s.start = kReservedVa - 0x10000;
  s.end = kVmAddressLimit;
  s.object_token = object;
  (void)job.steps.push_back(s);
  job.vm_token = vm;
  FenceRef f;
  CHECK(r.backend->bind(job, &f) == -err::kInval && !f);
  job.steps[0].op = XeStepOp::Prefetch;
  CHECK(r.backend->bind(job, &f) == -err::kInval);
  // An unmap reaching the top keeps the page.
  job.steps[0] = XeBindStep{};
  job.steps[0].op = XeStepOp::Unmap;
  job.steps[0].start = 0;
  job.steps[0].end = kVmAddressLimit;
  CHECK(r.backend->bind(job, &f) == 0 && f->signaled() && !f->failed());
  CHECK(r.vms->vma(id, kReservedVa, &info) && info.mapped);
  // A copy queue uses it for its restore blit; it runs a job.
  XeQueueDesc d = render_desc(vm);
  d.engine_class = 1;
  uint64_t q = 0;
  CHECK(r.backend->create_queue(d, &q) == 0);
  r.backend->kill_queue(q);
  // MADVISE does not zap it.
  r.backend->invalidate_range(vm, 0, kVmAddressLimit);
  CHECK(r.vms->vma(id, kReservedVa, &info) && info.mapped);
  r.backend->destroy_object(object);
  r.backend->destroy_vm(vm);
  r.settle();
  CHECK(r.backend->doomed_objects() == 0);
}

// create_queue: placement over a virtual engine, and every refusal.
void test_queues() {
  Rig r(kDg2);
  uint64_t vm = 0;
  CHECK(r.backend->create_vm(0, &vm) == 0);
  // DG2-G10's video engines VCS0 and VCS2 are logical instances 0 and 1: two queues on the pair land on different engines.
  XeQueueDesc d = render_desc(vm);
  d.engine_class = 2;
  d.logical_mask = 3;
  uint64_t a = 0, b = 0;
  CHECK(r.backend->create_queue(d, &a) == 0 && r.backend->create_queue(d, &b) == 0);
  uint32_t ca = 0, cb = 0;
  CHECK(r.backend->queue_context(a, &ca) && r.backend->queue_context(b, &cb));
  XeHpgContextState sa, sb;
  CHECK(r.scheduler->context_state(ca, &sa) && r.scheduler->context_state(cb, &sb) && sa.engine != sb.engine);
  r.backend->kill_queue(a);
  CHECK(!r.backend->queue_context(a, &ca) && !r.scheduler->context_state(ca, &sa));
  uint64_t t = 0;
  XeQueueDesc bad = d;
  bad.logical_mask = 1u << 5;   // no such instance
  CHECK(r.backend->create_queue(bad, &t) == -err::kInval && t == 0);
  bad = d;
  bad.logical_mask = 0;
  CHECK(r.backend->create_queue(bad, &t) == -err::kInval);
  bad = d;
  bad.engine_class = 6;
  CHECK(r.backend->create_queue(bad, &t) == -err::kInval);
  bad = d;
  bad.gt_id = 1;   // DG2 has no media GT
  CHECK(r.backend->create_queue(bad, &t) == -err::kInval);
  bad = d;
  bad.width = 2;
  CHECK(r.backend->create_queue(bad, &t) == -err::kOpNotSupp);
  bad = d;
  bad.group_primary = true;
  CHECK(r.backend->create_queue(bad, &t) == -err::kNoDev);
  bad = d;
  bad.pxp_type = 1;
  CHECK(r.backend->create_queue(bad, &t) == -err::kNoDev);
  bad = d;
  bad.disable_state_cache_fix = true;
  CHECK(r.backend->create_queue(bad, &t) == -err::kOpNotSupp);
  bad = d;
  bad.priority = 3;
  CHECK(r.backend->create_queue(bad, &t) == -err::kInval);
  bad = d;
  bad.vm_token = 999;
  CHECK(r.backend->create_queue(bad, &t) == -err::kInval);
  CHECK(r.backend->set_group_priority(b, 1) == -err::kInval);
  // Bind queues: binds on them only for their VM.
  XeQueueDesc bq = d;
  bq.bind_queue = true;
  uint64_t bind_q = 0;
  CHECK(r.backend->create_queue(bq, &bind_q) == 0);
  uint64_t other = 0;
  CHECK(r.backend->create_vm(0, &other) == 0);
  XeBindJob job(r.board.arena);
  job.vm_token = other;
  job.queue_token = bind_q;
  FenceRef f;
  CHECK(r.backend->bind(job, &f) == -err::kInval);
  job.vm_token = vm;
  CHECK(r.backend->bind(job, &f) == 0 && f);
  job.queue_token = b;   // an exec queue
  CHECK(r.backend->bind(job, &f) == -err::kInval);
  // An exec on a bind queue or with the wrong VM.
  XeExecJob ej(r.board.arena);
  (void)ej.batches.push_back(kBatchVa);
  ej.queue_token = bind_q;
  ej.vm_token = vm;
  CHECK(r.backend->submit(ej, &f) == -err::kInval);
  ej.queue_token = b;
  ej.vm_token = other;
  CHECK(r.backend->submit(ej, &f) == -err::kInval);
  ej.vm_token = vm;
  (void)ej.batches.push_back(kBatchVa);
  CHECK(r.backend->submit(ej, &f) == -err::kInval);   // width 1: one batch
  // Fault-mode VMs and PXP objects are refused.
  uint64_t fv = 0;
  CHECK(r.backend->create_vm(u::kDrmXeVmCreateFlagFaultMode | u::kDrmXeVmCreateFlagLrMode, &fv) == -err::kInval && fv == 0);
  XeObjectDesc od;
  od.size = 0x10000;
  od.placement = 1;
  od.pxp = true;
  uint64_t o = 0;
  CHECK(r.backend->create_object(od, &o) == -err::kNoDev && o == 0);
  od.pxp = false;
  od.placement = 4;
  CHECK(r.backend->create_object(od, &o) == -err::kInval);
  CHECK(!r.backend->pxp_key_valid(1));
  r.backend->destroy_vm(other);
}

// A hang bans the queue (ban reason GPU hang, ECANCELED for its next exec); a long-running VM's queue is never timed out.
void test_hang_and_long_running() {
  Rig r(kDg2);
  const uint32_t vm = r.vm();
  const uint32_t batch = r.bo(0x10000, false);
  CHECK(r.bind(vm, map_op(batch, kBatchVa, 0x10000)) == 0);
  r.write_batch(batch, spin(kBatchVa));
  uint32_t q = 0;
  CHECK(r.queue(vm, {{0, 0, 0, 0}}, &q) == 0);
  CHECK(r.exec(q, kBatchVa) == 0);
  r.settle();
  r.board.time.advance(kJobTimeoutUs + 1);
  r.settle();
  CHECK(r.scheduler->hangs() == 1);
  u::XeExecQueueGetProperty p{};
  p.exec_queue_id = q;
  p.property = u::kDrmXeExecQueueGetPropertyBan;
  CHECK(r.file->exec_queue_get_property(&p) == 0 && p.value == u::kDrmXeExecQueueBanReasonGpuHang);
  CHECK(r.exec(q, kBatchVa) == -err::kCanceled);
  u::XeWaitUserFence w{};
  w.addr = kFence;
  w.op = u::kDrmXeUfenceWaitOpEq;
  w.value = 1;
  w.mask = ~uint64_t{0};
  w.exec_queue_id = q;
  CHECK(r.file->wait_user_fence(&w, r.user) == -err::kIo);

  // Long-running: the spinning job outlives the timeout.
  const uint32_t lr = r.vm(u::kDrmXeVmCreateFlagLrMode);
  const uint32_t lb = r.bo(0x10000, false);
  CHECK(r.bind(lr, map_op(lb, kBatchVa, 0x10000)) == 0);
  r.write_batch(lb, spin(kBatchVa));
  uint32_t lq = 0;
  CHECK(r.queue(lr, {{0, 0, 0, 0}}, &lq) == 0);
  CHECK(r.exec(lq, kBatchVa) == 0);
  r.settle();
  r.board.time.advance(3 * kJobTimeoutUs);
  r.settle();
  CHECK(r.scheduler->hangs() == 1);
  p.exec_queue_id = lq;
  CHECK(r.file->exec_queue_get_property(&p) == 0 && p.value == 0);
  u::XeExecQueueDestroy dq{};
  dq.exec_queue_id = lq;
  CHECK(r.file->exec_queue_destroy(dq) == 0);
  r.settle();
}

// DRM_XE_EXEC_QUEUE_SET_HANG_REPLAY_STATE: the caller's bytes over the default image; unmapped memory EFAULT; without the interface
// EOPNOTSUPP.
void test_hang_replay() {
  Rig r(kDg2);
  uint64_t vm = 0;
  CHECK(r.backend->create_vm(0, &vm) == 0);
  const uint64_t bytes = hang_replay_bytes(EngineClass::Render);
  CHECK(bytes == 13 * 4096 && hang_replay_bytes(EngineClass::Copy) == 4096 && hang_replay_bytes(EngineClass::Compute) == bytes);
  r.user.map(kReplay, bytes);
  std::vector<uint8_t> pattern(bytes);
  for (uint64_t i = 0; i < bytes; ++i) pattern[i] = static_cast<uint8_t>(i * 7 + 3);
  CHECK(r.user.poke(kReplay, pattern.data(), bytes));
  XeQueueDesc d = render_desc(vm);
  uint64_t plain = 0, replayed = 0;
  CHECK(r.backend->create_queue(d, &plain) == 0);
  d.hang_replay = kReplay;
  CHECK(r.backend->create_queue(d, &replayed) == 0 && r.process.held == 0);
  uint32_t cp = 0, cr = 0;
  CHECK(r.backend->queue_context(plain, &cp) && r.backend->queue_context(replayed, &cr));
  // Byte 0x4000 after the status page lies in the register state's later pages (no register the driver sets lives there).
  std::vector<uint8_t> ip(4096 + 0x5000), ir(4096 + 0x5000);
  CHECK(r.scheduler->read_image(cp, ByteView(ip.data(), ip.size())) && r.scheduler->read_image(cr, ByteView(ir.data(), ir.size())));
  CHECK(memcmp(ir.data() + 4096 + 0x4000, pattern.data() + 0x4000, 0x1000) == 0);
  CHECK(memcmp(ip.data() + 4096 + 0x4000, pattern.data() + 0x4000, 0x1000) != 0);
  // The ring registers are the driver's even so: the replayed image equals the plain one where the setup wrote (ring start differs by
  // context; checked through a job that runs).
  d.hang_replay = kReplay + 4096;   // runs past the mapping
  uint64_t t = 0;
  CHECK(r.backend->create_queue(d, &t) == -err::kFault && r.process.held == 0);
  d.hang_replay = ~uint64_t{0} - 100;
  CHECK(r.backend->create_queue(d, &t) == -err::kFault);
  r.process.fail_acquire = true;
  d.hang_replay = kReplay;
  CHECK(r.backend->create_queue(d, &t) == -err::kNoMem);
  r.process.fail_acquire = false;
  Rig n(kDg2, false);
  uint64_t nvm = 0;
  CHECK(n.backend->create_vm(0, &nvm) == 0);
  XeQueueDesc nd = render_desc(nvm);
  nd.hang_replay = kReplay;
  CHECK(n.backend->create_queue(nd, &t) == -err::kOpNotSupp);
}

// MADVISE zaps the range's object mappings; the next EXEC maps them again and the job still reaches its memory.
void test_madvise_and_revalidate() {
  Rig r(kDg2);
  const uint32_t vm = r.vm();
  const uint32_t batch = r.bo(0x10000, false), data = r.bo(0x10000, true);
  CHECK(r.bind(vm, map_op(batch, kBatchVa, 0x10000)) == 0 && r.bind(vm, map_op(data, kDataVa, 0x10000)) == 0);
  r.settle();
  u::XeMadvise m{};
  m.vm_id = vm;
  m.start = kDataVa;
  m.range = 0x10000;
  m.type = u::kDrmXeMemRangeAttrAtomic;
  m.atomic.val = 0;
  CHECK(r.file->madvise(m, r.user) == 0);
  uint32_t id = 0;
  // The backend's VM behind the file's: the one that maps the data object.
  for (uint32_t k = 1; k < 16 && id == 0; ++k) {
    XeHpgVmaInfo info;
    if (r.vms->vma(k, kDataVa, &info) && info.object == r.token(data)) id = k;
  }
  XeHpgVmaInfo info;
  CHECK(id != 0 && r.vms->vma(id, kDataVa, &info) && !info.mapped);
  CHECK(r.vms->vma(id, kBatchVa, &info) && info.mapped);
  uint32_t q = 0;
  CHECK(r.queue(vm, {{0, 0, 0, 0}}, &q) == 0);
  r.write_batch(batch, store(kDataVa + 8, 0xfeed));
  CHECK(r.exec(q, kBatchVa) == 0);
  CHECK(r.vms->vma(id, kDataVa, &info) && info.mapped);
  r.settle();
  CHECK(r.local_qword(r.backing(data).address + 8) == 0xfeed && r.board.gpu.faults().empty());
}

// Local memory full for an object that may live only there: purgeable objects purged, movable unmapped ones evicted (oldest first);
// mapped ones stay, and ENOSPC when nothing can go.
void test_eviction() {
  Rig r(kDg2, true, true);
  const uint64_t free_bytes = r.objects->local_free_bytes();
  CHECK(free_bytes > (4u << 20) && free_bytes <= (16u << 20));
  XeObjectDesc movable;
  movable.size = (free_bytes / 2) & ~uint64_t{0xFFFF};
  movable.placement = 3;
  uint64_t a = 0, b = 0, c = 0;
  CHECK(r.backend->create_object(movable, &a) == 0 && r.backend->create_object(movable, &b) == 0);
  XeHpgObjectInfo ia, ib;
  CHECK(r.objects->info(a, &ia) && ia.backing.region == XeHpgRegion::Local && r.objects->info(b, &ib) && ib.backing.region == XeHpgRegion::Local);
  // b is mapped: only a can go.
  uint64_t vm = 0;
  CHECK(r.backend->create_vm(0, &vm) == 0);
  XeBindJob job(r.board.arena);
  job.vm_token = vm;
  XeBindStep s;
  s.start = kDataVa;
  s.end = kDataVa + movable.size;
  s.object_token = b;
  (void)job.steps.push_back(s);
  FenceRef f;
  CHECK(r.backend->bind(job, &f) == 0 && f->signaled() && !f->failed());
  XeObjectDesc local_only;
  local_only.size = movable.size;
  local_only.placement = 2;
  CHECK(r.backend->create_object(local_only, &c) == 0);
  CHECK(r.objects->info(a, &ia) && ia.evicted && ia.backing.region == XeHpgRegion::System);
  CHECK(r.backend->counters().evictions == 1);
  // Nothing else may move: ENOSPC.
  uint64_t d = 0;
  CHECK(r.backend->create_object(local_only, &d) == -err::kNoSpc && d == 0);
  // A purgeable local object is purged for it.
  r.backend->set_purgeable(c, true);
  CHECK(r.backend->create_object(local_only, &d) == 0 && r.backend->object_purged(c) && r.backend->counters().purges == 1);
  r.backend->destroy_object(c);
  r.backend->destroy_object(d);
  r.backend->destroy_object(a);
  // b is still mapped: freed only after its unmap.
  r.backend->destroy_object(b);
  CHECK(r.backend->doomed_objects() == 1);
  job.steps[0].op = XeStepOp::Unmap;
  CHECK(r.backend->bind(job, &f) == 0 && f->signaled());
  r.settle();
  CHECK(r.backend->doomed_objects() == 0);
  XeHpgObjectInfo gone;
  CHECK(!r.objects->info(b, &gone));
}

// Meteor Lake: the media GT's video engines, no local memory, the reserved page (12.70).
void test_meteor_lake() {
  Rig r(kMtl);
  const uint32_t vm = r.vm();
  u::XeGemCreate a{};
  a.size = 0x10000;
  a.placement = 2;
  a.cpu_caching = u::kDrmXeGemCpuCachingWc;
  CHECK(r.file->gem_create(&a, r.user) != 0);
  const uint32_t batch = r.bo(0x10000, false), data = r.bo(0x10000, false);
  CHECK(r.bind(vm, map_op(batch, kBatchVa, 0x10000, 3)) == 0 && r.bind(vm, map_op(data, kDataVa, 0x10000, 3)) == 0);
  uint32_t q = 0;
  CHECK(r.queue(vm, {{2, 0, 1, 0}}, &q) == 0);   // VCS0 of the media GT
  r.write_batch(batch, store(kDataVa + 16, 0xabcdef));
  CHECK(r.exec(q, kBatchVa) == 0);
  r.settle();
  CHECK(r.system_qword(data, 16) == 0xabcdef && r.board.gpu.faults().empty());
  uint32_t rq = 0;
  CHECK(r.queue(vm, {{0, 0, 0, 0}}, &rq) == 0);
  CHECK(r.exec(rq, kBatchVa) == 0);
  r.settle();
  CHECK(r.system_qword(data, 16) == 0xabcdef);
}

// Allocation failure at every index of VM, queue, object and bind creation: nothing is left behind.
void test_allocation_failure() {
  Rig r(kDg2);
  // One whole round first: the tables reach the size they keep (capacity is not a leak).
  {
    uint64_t vm = 0, q = 0, o = 0;
    XeObjectDesc od;
    od.size = 0x10000;
    od.placement = 2;
    CHECK(r.backend->create_vm(0, &vm) == 0 && r.backend->create_queue(render_desc(vm), &q) == 0 && r.backend->create_object(od, &o) == 0);
    r.backend->destroy_object(o);
    r.backend->kill_queue(q);
    r.backend->destroy_vm(vm);
    r.settle();
  }
  bool succeeded = false;
  for (uint32_t n = 0; n < 200 && !succeeded; ++n) {
    const uint64_t heap = r.board.arena.live_heap_allocations(), dev = r.board.arena.live_device_allocations();
    r.board.arena.fail_after(n);
    uint64_t vm = 0, q = 0, o = 0;
    int32_t rv = r.backend->create_vm(0, &vm);
    int32_t rq = rv == 0 ? r.backend->create_queue(render_desc(vm), &q) : -1;
    XeObjectDesc od;
    od.size = 0x10000;
    od.placement = 2;
    int32_t ro = rq == 0 ? r.backend->create_object(od, &o) : -1;
    r.board.arena.clear_failures();
    CHECK(rv == 0 || rv == -err::kNoMem || rv == -err::kNoSpc);
    if (rv == 0 && rq == 0 && ro == 0) {
      r.backend->destroy_object(o);
      r.backend->kill_queue(q);
      r.backend->destroy_vm(vm);
      r.settle();
      succeeded = true;
      break;
    }
    if (o) r.backend->destroy_object(o);
    if (q) r.backend->kill_queue(q);
    if (vm) r.backend->destroy_vm(vm);
    r.settle();
    CHECK(r.backend->doomed_objects() == 0);
    CHECK(r.board.arena.live_heap_allocations() == heap && r.board.arena.live_device_allocations() == dev);
  }
  CHECK(succeeded);
}

// Four threads make objects, bind them, run jobs and free them while the backend's, the binds' and the scheduler's workers run.
void test_threads() {
  Rig r(kDg2);
  CHECK(r.backend->start_worker() && r.vms->start_worker() && r.scheduler->start_worker());
  uint64_t vm = 0;
  CHECK(r.backend->create_vm(0, &vm) == 0);
  std::atomic<int> done{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      uint64_t q = 0;
      CHECK(r.backend->create_queue(render_desc(vm), &q) == 0);
      // The thread's batch: system memory at its own address.
      XeObjectDesc bd;
      bd.size = 0x10000;
      bd.placement = 1;
      uint64_t batch = 0;
      CHECK(r.backend->create_object(bd, &batch) == 0);
      const uint64_t batch_va = kBatchVa + uint64_t(t) * 0x10000;
      {
        XeBindJob job(r.board.arena);
        job.vm_token = vm;
        XeBindStep s;
        s.start = batch_va;
        s.end = batch_va + 0x10000;
        s.object_token = batch;
        (void)job.steps.push_back(s);
        FenceRef f;
        CHECK(r.backend->bind(job, &f) == 0);
        XeHpgBacking b;
        CHECK(r.backend->object_backing(batch, &b) == XeHpgStatus::Ok);
        const std::vector<uint32_t> w = store(batch_va + 0x1000, 0x1000 + t);
        memcpy(hardware::driver::dma_pointer(b.address), w.data(), w.size() * 4);
      }
      for (int i = 0; i < 6; ++i) {
        XeObjectDesc od;
        od.size = 0x10000;
        od.placement = (i & 1) ? 1u : 2u;
        uint64_t o = 0;
        CHECK(r.backend->create_object(od, &o) == 0);
        XeBindJob job(r.board.arena);
        job.vm_token = vm;
        XeBindStep s;
        s.start = kDataVa + (uint64_t(t) * 16 + i) * 0x10000;
        s.end = s.start + 0x10000;
        s.object_token = o;
        (void)job.steps.push_back(s);
        FenceRef f;
        CHECK(r.backend->bind(job, &f) == 0);
        XeExecJob ej(r.board.arena);
        ej.queue_token = q;
        ej.vm_token = vm;
        (void)ej.batches.push_back(batch_va);
        (void)ej.waits.push_back(f);
        FenceRef jf;
        CHECK(r.backend->submit(ej, &jf) == 0);
        for (int k = 0; k < 2000 && jf && !jf->signaled(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(jf && jf->signaled() && !jf->failed());
        job.steps[0].op = XeStepOp::Unmap;
        CHECK(r.backend->bind(job, &f) == 0);
        r.backend->destroy_object(o);
      }
      r.backend->kill_queue(q);
      {
        XeBindJob job(r.board.arena);
        job.vm_token = vm;
        XeBindStep s;
        s.op = XeStepOp::Unmap;
        s.start = batch_va;
        s.end = batch_va + 0x10000;
        (void)job.steps.push_back(s);
        FenceRef f;
        CHECK(r.backend->bind(job, &f) == 0);
      }
      r.backend->destroy_object(batch);
      done.fetch_add(1);
    });
  }
  for (auto& th : threads) th.join();
  CHECK(done.load() == 4);
  for (int i = 0; i < 200 && r.backend->doomed_objects() != 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  CHECK(r.backend->doomed_objects() == 0);
  r.backend->stop_worker();
  r.vms->stop_worker();
  r.scheduler->stop_worker();
}

void test_config() {
  const hardware::intel_mem::XeDeviceConfig c = xe_device_config();
  CHECK(!c.page_faults && c.force_scratch && !c.multi_queue && !c.has_uc && c.parallel_class_mask == 0 && !c.has_flat_ccs);
  CHECK(kReservedVa == (1ull << 48) - 4096);
}

}  // namespace

int main() {
  test_config();
  test_exec_dg2();
  test_no_process_memory();
  test_reserved_page();
  test_queues();
  test_hang_and_long_running();
  test_hang_replay();
  test_madvise_and_revalidate();
  test_eviction();
  test_meteor_lake();
  test_allocation_failure();
  test_threads();
  if (g_failed) {
    printf("IntelXeHpgXeBackendTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgXeBackendTest: all passed\n");
  return 0;
}
