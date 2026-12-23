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

// The xe sync entries, VM_BIND, EXEC and MADVISE (17.2, IoctlSemantics 2.1, 2.5, 2.6).
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp"

namespace hardware::intel_mem {

namespace u = uapi_xe;

// ---------------------------------------------------------------- sync entries (xe_sync.c)

struct IntelMemXeFile::SyncEntry {
  uint32_t type = 0;
  bool signal = false;
  SharedPointer<IntelMemSyncObj> object;
  SharedPointer<IntelMemDmaFence> fence;   // a wait: the fence to wait for
  SharedPointer<IntelMemDmaFence> chain;   // a timeline signal: the node made beforehand
  uint64_t point = 0;
  uint64_t address = 0;                    // a user fence
  uint64_t value = 0;
};

int32_t IntelMemXeFile::parse_syncs(uint64_t address, uint32_t count, bool long_running, bool user_fence_allowed, IIntelMemUserMemory& user,
                                    List<SyncEntry>* out, uint32_t* user_fences) {
  *user_fences = 0;
  if (count == 0) return 0;
  if (!out->reserve(count)) [[unlikely]] return -err::kNoMem;
  if (address > ~uint64_t{0} - uint64_t{count} * sizeof(u::XeSync)) [[unlikely]] return -err::kFault;
  for (uint32_t i = 0; i < count; ++i) {
    u::XeSync in{};
    if (!user_read(user, address + uint64_t{i} * sizeof(u::XeSync), &in)) [[unlikely]] return -err::kFault;
    if ((in.flags & ~u::kDrmXeSyncFlagSignal) != 0 || in.extensions != 0 || (in.reserved[0] | in.reserved[1]) != 0) [[unlikely]]
      return -err::kInval;
    SyncEntry e;
    e.type = in.type;
    e.signal = (in.flags & u::kDrmXeSyncFlagSignal) != 0;
    switch (in.type) {
      case u::kDrmXeSyncTypeSyncobj:
      case u::kDrmXeSyncTypeTimelineSyncobj: {
        const bool timeline = in.type == u::kDrmXeSyncTypeTimelineSyncobj;
        // Long-running VMs have no dma-fences to put into a sync object.
        if (long_running && e.signal) [[unlikely]] return -err::kOpNotSupp;
        if ((in.addr >> 32) != 0) [[unlikely]] return -err::kInval;
        if (timeline && in.timeline_value == 0) [[unlikely]] return -err::kInval;
        const int32_t r = syncobjs_.lookup(in.handle, &e.object);
        if (r != 0) [[unlikely]] return r;
        e.point = timeline ? in.timeline_value : 0;
        if (e.signal) {
          if (timeline) {
            e.chain = device_.sync().new_chain_node();
            if (!e.chain) [[unlikely]] return -err::kNoMem;
          }
        } else if (timeline) {
          const int32_t f = device_.sync().find_fence(*e.object, e.point, false, 0, &e.fence);
          if (f != 0) [[unlikely]] return f;
        } else {
          e.fence = e.object->fence();
          if (!e.fence) [[unlikely]] return -err::kInval;
        }
        break;
      }
      case u::kDrmXeSyncTypeUserFence:
        if (!user_fence_allowed) [[unlikely]] return -err::kOpNotSupp;
        if (!e.signal) [[unlikely]] return -err::kOpNotSupp;
        if (in.addr & 7u) [[unlikely]] return -err::kInval;
        e.address = in.addr;
        e.value = in.timeline_value;
        ++*user_fences;
        break;
      default:
        [[unlikely]] return -err::kInval;
    }
    if (!out->push_back(util::move(e))) [[unlikely]] return -err::kNoMem;
  }
  return 0;
}

void IntelMemXeFile::signal_syncs(List<SyncEntry>& syncs, const SharedPointer<IntelMemDmaFence>& fence, XeUserFence* user_fence) {
  for (SyncEntry& e : syncs) {
    if (!e.signal) continue;
    if (e.type == u::kDrmXeSyncTypeSyncobj) {
      device_.sync().replace_fence(*e.object, fence);
    } else if (e.type == u::kDrmXeSyncTypeTimelineSyncobj) {
      device_.sync().add_point(*e.object, util::move(e.chain), fence, e.point);
    } else if (user_fence != nullptr) {
      user_fence->present = true;
      user_fence->address = e.address;
      user_fence->value = e.value;
    } else {
      device_.backend().user_fence_after(fence, e.address, e.value);
    }
  }
}

namespace {

// Drops the fences that have signalled, so that a list a VM or object keeps does not grow without bound.
void prune(List<SharedPointer<IntelMemDmaFence>>& fences) {
  uint64_t kept = 0;
  for (uint64_t i = 0; i < fences.count(); ++i) {
    if (fences[i]->signaled()) continue;
    if (kept != i) fences[kept] = util::move(fences[i]);
    ++kept;
  }
  (void)fences.resize(kept);   // shrinking cannot fail
}

}  // namespace

// ---------------------------------------------------------------- VM_BIND (17.2, IoctlSemantics 2.6)

namespace {

constexpr uint32_t kBindFlags = u::kDrmXeVmBindFlagReadonly | u::kDrmXeVmBindFlagImmediate | u::kDrmXeVmBindFlagNull |
                                u::kDrmXeVmBindFlagDumpable | u::kDrmXeVmBindFlagCheckPxp | u::kDrmXeVmBindFlagCpuAddrMirror |
                                u::kDrmXeVmBindFlagMadviseAutoreset | u::kDrmXeVmBindFlagDecompress;
constexpr uint32_t kConsultPrefetchRegion = static_cast<uint32_t>(u::kDrmXeConsultMemAdvisePrefLoc);

uint64_t vram_regions(const XeDeviceFacts& f) {
  uint64_t mask = 0;
  for (uint32_t i = 0; i < f.region_count; ++i) {
    if (f.regions[i].mem_class == u::kDrmXeMemRegionClassVram) mask |= uint64_t{1} << f.regions[i].instance;
  }
  return mask;
}

// Splits the VMA that strictly contains `address` in two. False when out of memory.
bool split_at(List<XeVma>& vmas, uint64_t address) {
  for (uint64_t i = 0; i < vmas.count(); ++i) {
    XeVma& v = vmas[i];
    if (v.start >= address) return true;
    if (v.end <= address) continue;
    XeVma right = v;
    right.start = address;
    if (v.kind != XeVmaKind::Null) right.offset = v.offset + (address - v.start);
    v.end = address;
    return vmas.insert(i + 1, util::move(right));
  }
  return true;
}

// Removes everything in [start, end), adding an unmap step per piece. False when out of memory.
bool remove_range(List<XeVma>& vmas, uint64_t start, uint64_t end, List<XeBindStep>& steps) {
  if (!split_at(vmas, start) || !split_at(vmas, end)) [[unlikely]] return false;
  uint64_t i = 0;
  while (i < vmas.count()) {
    const XeVma& v = vmas[i];
    if (v.end <= start || v.start >= end) {
      ++i;
      continue;
    }
    XeBindStep step;
    step.op = XeStepOp::Unmap;
    step.kind = v.kind;
    step.start = v.start;
    step.end = v.end;
    step.object_token = v.object ? v.object->token : 0;
    step.offset = v.offset;
    if (!steps.push_back(step)) [[unlikely]] return false;
    (void)vmas.remove_at(i);
  }
  return true;
}

bool insert_sorted(List<XeVma>& vmas, XeVma&& vma) {
  uint64_t i = 0;
  while (i < vmas.count() && vmas[i].start < vma.start) ++i;
  return vmas.insert(i, util::move(vma));
}

}  // namespace

int32_t IntelMemXeFile::check_bind_op(const u::XeVmBindOp& op) {
  const XeDeviceFacts& f = device_.facts();
  if (op.extensions != 0 || op.pad != 0 || op.pad2 != 0 || (op.reserved[0] | op.reserved[1] | op.reserved[2]) != 0) [[unlikely]]
    return -err::kInval;
  XePatEntry pat;
  if (!xe_pat_entry(f.device, op.pat_index, &pat)) [[unlikely]] return -err::kInval;
  if (op.op > u::kDrmXeVmBindOpPrefetch) [[unlikely]] return -err::kInval;
  if ((op.flags & ~kBindFlags) != 0) [[unlikely]] return -err::kInval;
  const bool null = (op.flags & u::kDrmXeVmBindFlagNull) != 0;
  const bool mirror = (op.flags & u::kDrmXeVmBindFlagCpuAddrMirror) != 0;
  const bool decompress = (op.flags & u::kDrmXeVmBindFlagDecompress) != 0;
  const bool map = op.op == u::kDrmXeVmBindOpMap;
  if ((null || mirror) && (op.obj != 0 || op.obj_offset != 0)) [[unlikely]] return -err::kInval;
  if ((null || mirror || decompress) && !map) [[unlikely]] return -err::kInval;
  if (mirror && !f.cpu_addr_mirror) [[unlikely]] return -err::kInval;
  if ((op.flags & u::kDrmXeVmBindFlagMadviseAutoreset) && !(map && mirror)) [[unlikely]] return -err::kInval;
  if (map && op.obj == 0 && !null && !mirror) [[unlikely]] return -err::kInval;
  if (op.op == u::kDrmXeVmBindOpUnmapAll && (op.obj == 0 || op.addr != 0 || op.range != 0)) [[unlikely]] return -err::kInval;
  if ((op.op == u::kDrmXeVmBindOpMapUserptr || op.op == u::kDrmXeVmBindOpUnmap) && op.obj != 0) [[unlikely]] return -err::kInval;
  if (op.op == u::kDrmXeVmBindOpMapUserptr && (!pat.coherent || pat.compressed)) [[unlikely]] return -err::kInval;
  if (op.op == u::kDrmXeVmBindOpPrefetch && op.obj != 0) [[unlikely]] return -err::kInval;
  if (op.op != u::kDrmXeVmBindOpPrefetch && op.prefetch_mem_region_instance != 0) [[unlikely]] return -err::kInval;
  if (op.op == u::kDrmXeVmBindOpPrefetch && op.prefetch_mem_region_instance != kConsultPrefetchRegion &&
      (op.prefetch_mem_region_instance >= 64 || !(f.region_mask() & (uint64_t{1} << op.prefetch_mem_region_instance)))) [[unlikely]]
    return -err::kInval;
  if (decompress) {
    // Bind-time decompression needs discrete Xe2 or later with flat CCS, and an uncompressed PAT entry to write through.
    if (!(f.discrete && f.device.graphics_version >= 2000 && device_.config().has_flat_ccs)) [[unlikely]] return -err::kOpNotSupp;
    if (pat.compressed) [[unlikely]] return -err::kInval;
  }
  if ((op.obj_offset | op.addr | op.range) % kXePageSize != 0) [[unlikely]] return -err::kInval;
  if (op.range == 0 && op.op != u::kDrmXeVmBindOpUnmapAll) [[unlikely]] return -err::kInval;
  return 0;
}

int32_t IntelMemXeFile::check_bind_object(const u::XeVmBindOp& op, const IntelMemXeVm& vm, const IntelMemXeObject& object) {
  const XeDeviceFacts& f = device_.facts();
  XePatEntry pat;
  (void)xe_pat_entry(f.device, op.pat_index, &pat);   // checked in check_bind_op
  if (object.vm_serial != 0 && object.vm_serial != vm.serial) [[unlikely]] return -err::kInval;   // private to another VM
  if (pat.compressed && (object.flags & u::kDrmXeGemCreateFlagNoCompression)) [[unlikely]] return -err::kInval;
  if (op.range > object.size || op.obj_offset > object.size - op.range) [[unlikely]] return -err::kInval;
  if (f.needs_64k_vram_pages && (object.placement & vram_regions(f)) != 0 && ((op.obj_offset | op.addr | op.range) & 0xffffu) != 0)
    [[unlikely]] return -err::kInval;
  if (object.cpu_caching != 0) {
    if (!pat.coherent && object.cpu_caching == u::kDrmXeGemCpuCachingWb) [[unlikely]] return -err::kInval;
  } else if (!pat.coherent) [[unlikely]] {
    return -err::kInval;   // an imported buffer of unknown CPU caching needs a coherent entry
  }
  if (object.imported && pat.compressed) [[unlikely]] return -err::kInval;
  if (object.imported && device_.config().l2_flush_opt && op.pat_index != 19 && !pat.two_way) [[unlikely]] return -err::kInval;
  if ((op.flags & u::kDrmXeVmBindFlagCheckPxp) && object.pxp && !device_.backend().pxp_key_valid(object.token)) [[unlikely]]
    return -err::kNoExec;
  return 0;
}

int32_t IntelMemXeFile::plan_bind(IntelMemXeVm& vm, const u::XeVmBindOp& op, const SharedPointer<IntelMemXeObject>& object,
                                  List<XeVma>& vmas, List<XeBindStep>& steps) {
  (void)vm;
  const uint64_t start = op.addr, end = op.addr + op.range;
  switch (op.op) {
    case u::kDrmXeVmBindOpMap:
    case u::kDrmXeVmBindOpMapUserptr: {
      if (!remove_range(vmas, start, end, steps)) [[unlikely]] return -err::kNoMem;
      XeVma v;
      v.start = start;
      v.end = end;
      v.pat_index = op.pat_index;
      v.flags = op.flags;
      if (op.op == u::kDrmXeVmBindOpMapUserptr) {
        v.kind = XeVmaKind::Userptr;
        v.offset = op.userptr;
      } else if (op.flags & u::kDrmXeVmBindFlagNull) {
        v.kind = XeVmaKind::Null;
      } else if (op.flags & u::kDrmXeVmBindFlagCpuAddrMirror) {
        v.kind = XeVmaKind::Mirror;
      } else {
        v.kind = XeVmaKind::Object;
        v.object = object;
        v.offset = op.obj_offset;
      }
      XeBindStep step;
      step.op = XeStepOp::Map;
      step.kind = v.kind;
      step.start = start;
      step.end = end;
      step.object_token = object ? object->token : 0;
      step.offset = v.offset;
      step.pat_index = op.pat_index;
      step.flags = op.flags;
      if (!steps.push_back(step) || !insert_sorted(vmas, util::move(v))) [[unlikely]] return -err::kNoMem;
      return 0;
    }
    case u::kDrmXeVmBindOpUnmap:
      if (!remove_range(vmas, start, end, steps)) [[unlikely]] return -err::kNoMem;
      return 0;
    case u::kDrmXeVmBindOpUnmapAll: {
      uint64_t i = 0;
      while (i < vmas.count()) {
        if (vmas[i].object.get() != object.get()) {
          ++i;
          continue;
        }
        XeBindStep step;
        step.op = XeStepOp::Unmap;
        step.start = vmas[i].start;
        step.end = vmas[i].end;
        step.object_token = object->token;
        step.offset = vmas[i].offset;
        if (!steps.push_back(step)) [[unlikely]] return -err::kNoMem;
        (void)vmas.remove_at(i);
      }
      return 0;
    }
    default:   // prefetch: every mapping that overlaps the range, as far as it overlaps
      for (const XeVma& v : vmas) {
        if (v.end <= start || v.start >= end || v.kind == XeVmaKind::Null) continue;
        XeBindStep step;
        step.op = XeStepOp::Prefetch;
        step.kind = v.kind;
        step.start = v.start > start ? v.start : start;
        step.end = v.end < end ? v.end : end;
        step.object_token = v.object ? v.object->token : 0;
        step.offset = v.offset + (step.start - v.start);
        step.pat_index = v.pat_index;
        step.region = op.prefetch_mem_region_instance;
        if (!steps.push_back(step)) [[unlikely]] return -err::kNoMem;
      }
      return 0;
  }
}

int32_t IntelMemXeFile::vm_bind(const u::XeVmBind& arg, IIntelMemUserMemory& user) {
  if (arg.extensions != 0 || arg.pad != 0 || arg.pad2 != 0 || (arg.reserved[0] | arg.reserved[1]) != 0) [[unlikely]] return -err::kInval;
  if (arg.num_syncs > u::kDrmXeMaxSyncs) [[unlikely]] return -err::kInval;
  List<u::XeVmBindOp> ops(allocator_);
  if (arg.num_binds == 1) {
    if (!ops.push_back(arg.bind)) [[unlikely]] return -err::kNoMem;
  } else if (arg.num_binds > 1) {
    // An array too large to allocate is ENOBUFS, so that user space can split it.
    if (arg.num_binds > kXeMaxBindOps || !ops.reserve(arg.num_binds)) [[unlikely]] return -err::kNoBufs;
    if (arg.vector_of_binds > ~uint64_t{0} - uint64_t{arg.num_binds} * sizeof(u::XeVmBindOp)) [[unlikely]] return -err::kFault;
    for (uint32_t i = 0; i < arg.num_binds; ++i) {
      u::XeVmBindOp op{};
      if (!user_read(user, arg.vector_of_binds + uint64_t{i} * sizeof(op), &op)) [[unlikely]] return -err::kFault;
      if (!ops.push_back(op)) [[unlikely]] return -err::kNoBufs;
    }
  }
  for (const u::XeVmBindOp& op : ops) {
    const int32_t r = check_bind_op(op);
    if (r != 0) [[unlikely]] return r;
  }

  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemXeVm> vm;
  if (lookup_vm_locked(arg.vm_id, &vm) != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemXeQueue> queue;
  if (arg.exec_queue_id != 0) {
    const SharedPointer<IntelMemXeQueue>* held = queues_.find(arg.exec_queue_id);
    if (!held) [[unlikely]] return -err::kNoEnt;
    if (!(*held)->desc.bind_queue || (*held)->vm.get() != vm.get()) [[unlikely]] return -err::kInval;
    queue = *held;
  }
  if (vm->closed) [[unlikely]] return -err::kNoEnt;
  List<SharedPointer<IntelMemXeObject>> objects(allocator_);
  if (!objects.reserve(ops.count())) [[unlikely]] return -err::kNoMem;
  for (const u::XeVmBindOp& op : ops) {
    if (op.addr > vm->size || op.range > vm->size - op.addr) [[unlikely]] return -err::kInval;
    SharedPointer<IntelMemXeObject> object;
    if (op.obj != 0) {
      const SharedPointer<IntelMemXeObject>* held = handles_.find(op.obj);
      if (!held) [[unlikely]] return -err::kNoEnt;
      object = *held;
      if (op.op == u::kDrmXeVmBindOpMap) {
        const int32_t r = check_bind_object(op, *vm, *object);
        if (r != 0) [[unlikely]] return r;
      }
    }
    (void)objects.push_back(util::move(object));
  }
  List<SyncEntry> syncs(allocator_);
  uint32_t user_fences = 0;
  int32_t r = parse_syncs(arg.syncs, arg.num_syncs, vm->long_running(), arg.num_binds != 0, user, &syncs, &user_fences);
  if (r != 0) [[unlikely]] return r;
  if (user_fences > 1) [[unlikely]] return -err::kInval;

  SharedPointer<IntelMemDmaFence>& last = queue ? queue->last_fence : vm->last_bind;
  // Plan every operation on a copy of the mappings: nothing changes until the job is accepted.
  List<XeVma> vmas(allocator_);
  if (!vmas.reserve(vm->vmas.count() + 2 * ops.count() + 1)) [[unlikely]] return -err::kNoMem;
  for (const XeVma& v : vm->vmas) (void)vmas.push_back(v);
  XeBindJob job(allocator_);
  for (uint64_t i = 0; i < ops.count(); ++i) {
    r = plan_bind(*vm, ops[i], objects[i], vmas, job.steps);
    if (r != 0) [[unlikely]] return r;
  }
  if (job.steps.count() == 0) {
    // Nothing to do: the out-syncs get the queue's last fence.
    SharedPointer<IntelMemDmaFence> fence = last ? last : IntelMemDmaFence::make_signaled(allocator_);
    if (!fence) [[unlikely]] return -err::kNoMem;
    signal_syncs(syncs, fence, nullptr);
    return 0;
  }
  job.vm_token = vm->token;
  job.queue_token = queue ? queue->token : 0;
  if (!job.waits.reserve(syncs.count() + 1)) [[unlikely]] return -err::kNoMem;
  for (const SyncEntry& e : syncs) {
    if (!e.signal) (void)job.waits.push_back(e.fence);
  }
  prune(vm->kernel_fences);
  if (!vm->kernel_fences.reserve(vm->kernel_fences.count() + 1)) [[unlikely]] return -err::kNoMem;
  // The user fence goes with the job (written by a CPU worker when it is done).
  for (const SyncEntry& e : syncs) {
    if (e.type == u::kDrmXeSyncTypeUserFence) {
      job.user_fence.present = true;
      job.user_fence.address = e.address;
      job.user_fence.value = e.value;
    }
  }
  SharedPointer<IntelMemDmaFence> fence;
  r = device_.backend().bind(job, &fence);
  if (r != 0) [[unlikely]] return r;
  // Accepted: the new mappings replace the old ones (the reserve above makes these steps unable to fail).
  (void)vm->vmas.swap(vmas);   // (both lists use the file's allocator, so the swap cannot fail)
  (void)vm->kernel_fences.push_back(fence);
  last = fence;
  XeUserFence handled;
  signal_syncs(syncs, fence, &handled);
  return 0;
}

// ---------------------------------------------------------------- EXEC (IoctlSemantics 2.1)

int32_t IntelMemXeFile::exec(const u::XeExec& arg, IIntelMemUserMemory& user) {
  if (arg.extensions != 0 || (arg.pad[0] | arg.pad[1] | arg.pad[2]) != 0 || (arg.reserved[0] | arg.reserved[1]) != 0) [[unlikely]]
    return -err::kInval;
  if (arg.num_syncs > u::kDrmXeMaxSyncs) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex lock(mutex_);
  const SharedPointer<IntelMemXeQueue>* held = queues_.find(arg.exec_queue_id);
  if (!held) [[unlikely]] return -err::kNoEnt;
  SharedPointer<IntelMemXeQueue> queue = *held;
  if (queue->desc.bind_queue) [[unlikely]] return -err::kInval;
  if (arg.num_batch_buffer != 0 && arg.num_batch_buffer != queue->desc.width) [[unlikely]] return -err::kInval;
  IIntelMemXeBackend& backend = device_.backend();
  const XeQueueStatus status = backend.queue_status(queue->token);
  if (status.banned || status.reset) [[unlikely]] return -err::kCanceled;
  if (status.jobs_in_flight >= kXeMaxJobsInFlight) [[unlikely]] return -err::kAgain;
  IntelMemXeVm& vm = *queue->vm;
  const bool lr = vm.long_running();
  List<SyncEntry> syncs(allocator_);
  uint32_t user_fences = 0;
  int32_t r = parse_syncs(arg.syncs, arg.num_syncs, lr, true, user, &syncs, &user_fences);
  if (r != 0) [[unlikely]] return r;
  if (user_fences > 1) [[unlikely]] return -err::kInval;
  XeExecJob job(allocator_);
  if (!job.batches.reserve(queue->desc.width)) [[unlikely]] return -err::kNoMem;
  if (arg.num_batch_buffer != 0) {
    if (queue->desc.width > 1) {
      // A parallel queue: `address` points to one address per batch.
      if (arg.address > ~uint64_t{0} - uint64_t{queue->desc.width} * 8u) [[unlikely]] return -err::kFault;
      for (uint32_t i = 0; i < queue->desc.width; ++i) {
        uint64_t a = 0;
        if (!user_read(user, arg.address + uint64_t{i} * 8u, &a)) [[unlikely]] return -err::kFault;
        (void)job.batches.push_back(a);
      }
    } else {
      (void)job.batches.push_back(arg.address);
    }
  }
  bool waits = false;
  for (const SyncEntry& e : syncs) waits = waits || !e.signal;
  if (arg.num_batch_buffer == 0) {
    // Only syncs: they are chained to the queue's last fence. Not in long-running mode, and not with fences to wait for.
    if (lr || waits) [[unlikely]] return -err::kOpNotSupp;
    SharedPointer<IntelMemDmaFence> fence = queue->last_fence ? queue->last_fence : IntelMemDmaFence::make_signaled(allocator_);
    if (!fence) [[unlikely]] return -err::kNoMem;
    signal_syncs(syncs, fence, nullptr);
    return 0;
  }
  r = backend.repin_userptrs(vm.token);
  if (r != 0) [[unlikely]] return r;
  if (vm.closed || vm.banned) [[unlikely]] return -err::kCanceled;
  // Dependencies: the VM's pending bind jobs (kernel usage), then the input syncs.
  prune(vm.kernel_fences);
  if (!job.waits.reserve(vm.kernel_fences.count() + syncs.count())) [[unlikely]] return -err::kNoMem;
  for (const SharedPointer<IntelMemDmaFence>& f : vm.kernel_fences) (void)job.waits.push_back(f);
  for (const SyncEntry& e : syncs) {
    if (!e.signal) (void)job.waits.push_back(e.fence);
    if (e.type == u::kDrmXeSyncTypeUserFence) {
      job.user_fence.present = true;
      job.user_fence.address = e.address;
      job.user_fence.value = e.value;
    }
  }
  job.queue_token = queue->token;
  job.vm_token = vm.token;
  job.long_running = lr;
  // Make room for the bookkeeping fence in the VM and in every shared object it maps, so that nothing can fail after submission.
  prune(vm.fences);
  if (!vm.fences.reserve(vm.fences.count() + 1)) [[unlikely]] return -err::kNoMem;
  {
    kernel::ScopedMutex dlock(device_.mutex_);
    for (const XeVma& v : vm.vmas) {
      if (!v.object || v.object->vm_serial != 0) continue;
      prune(v.object->fences);
      if (!v.object->fences.reserve(v.object->fences.count() + 1)) [[unlikely]] return -err::kNoMem;
    }
  }
  SharedPointer<IntelMemDmaFence> fence;
  r = backend.submit(job, &fence);
  if (r != 0) [[unlikely]] return r;
  (void)vm.fences.push_back(fence);
  {
    kernel::ScopedMutex dlock(device_.mutex_);
    for (const XeVma& v : vm.vmas) {
      if (!v.object || v.object->vm_serial != 0) continue;
      const List<SharedPointer<IntelMemDmaFence>>& list = v.object->fences;
      bool present = false;
      for (const SharedPointer<IntelMemDmaFence>& f : list) present = present || f.get() == fence.get();
      if (!present) (void)v.object->fences.push_back(fence);
    }
  }
  queue->last_fence = fence;
  XeUserFence handled;
  signal_syncs(syncs, fence, &handled);
  return 0;
}

// ---------------------------------------------------------------- MADVISE (IoctlSemantics 2.5)

int32_t IntelMemXeFile::madvise(const u::XeMadvise& arg, IIntelMemUserMemory& user) {
  const XeDeviceFacts& f = device_.facts();
  if (arg.extensions != 0 || (arg.reserved[0] | arg.reserved[1]) != 0) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemXeVm> vm;
  if (lookup_vm_locked(arg.vm_id, &vm) != 0) [[unlikely]] return -err::kInval;
  if (arg.start % kXePageSize != 0 || arg.range % kXePageSize != 0 || arg.range < kXePageSize || arg.start > ~uint64_t{0} - arg.range)
    [[unlikely]] return -err::kInval;
  XePatEntry pat;
  uint64_t retained_ptr = 0;
  switch (arg.type) {
    case u::kDrmXeMemRangeAttrPreferredLoc: {
      const int32_t fd = static_cast<int32_t>(arg.preferred_mem_loc.devmem_fd);
      if (fd < static_cast<int32_t>(u::kDrmXePreferredLocDefaultSystem)) [[unlikely]] return -err::kInval;
      if (fd <= 0 && arg.preferred_mem_loc.region_instance != 0) [[unlikely]] return -err::kInval;
      if (arg.preferred_mem_loc.migration_policy > u::kDrmXeMigrateOnlySystemPages) [[unlikely]] return -err::kInval;
      if (arg.preferred_mem_loc.reserved != 0) [[unlikely]] return -err::kInval;
      break;
    }
    case u::kDrmXeMemRangeAttrAtomic:
      if (arg.atomic.val > u::kDrmXeAtomicCpu || arg.atomic.pad != 0 || arg.atomic.reserved != 0) [[unlikely]] return -err::kInval;
      break;
    case u::kDrmXeMemRangeAttrPat:
      if (!xe_pat_entry(f.device, arg.pat_index.val, &pat) || arg.pat_index.pad != 0 || arg.pat_index.reserved != 0) [[unlikely]]
        return -err::kInval;
      break;
    case u::kDrmXeVmaAttrPurgeableState: {
      const uint32_t v = arg.purge_state_val.val;
      if ((v != u::kDrmXeVmaPurgeableStateWillneed && v != u::kDrmXeVmaPurgeableStateDontneed) || arg.purge_state_val.pad != 0)
        [[unlikely]] return -err::kInval;
      retained_ptr = arg.purge_state_val.retained_ptr;
      if (retained_ptr != 0) {
        uint32_t retained = 0;
        if (!user_read(user, retained_ptr, &retained)) [[unlikely]] return -err::kFault;
        if (retained != 0) [[unlikely]] return -err::kInval;
      }
      break;
    }
    default:
      [[unlikely]] return -err::kInval;
  }
  if (vm->closed || vm->banned) [[unlikely]] return -err::kNoEnt;
  const uint64_t start = arg.start, end = arg.start + arg.range;
  // On integrated parts an entry without coherency cannot be used for memory the CPU caches or for CPU-managed ranges.
  if (arg.type == u::kDrmXeMemRangeAttrPat && !f.discrete && !pat.coherent) {
    for (const XeVma& v : vm->vmas) {
      if (v.end <= start || v.start >= end) continue;
      if (v.kind == XeVmaKind::Userptr || v.kind == XeVmaKind::Mirror) [[unlikely]] return -err::kInval;
      if (v.kind == XeVmaKind::Object && (v.object->cpu_caching == u::kDrmXeGemCpuCachingWb || v.object->cpu_caching == 0)) [[unlikely]]
        return -err::kInval;
    }
  }
  // The attribute applies exactly to [start, end): split the mappings at its ends on a copy, then set it.
  List<XeVma> vmas(allocator_);
  if (!vmas.reserve(vm->vmas.count() + 2)) [[unlikely]] return -err::kNoMem;
  for (const XeVma& v : vm->vmas) (void)vmas.push_back(v);
  if (!split_at(vmas, start) || !split_at(vmas, end)) [[unlikely]] return -err::kNoMem;
  bool retained = true;
  for (XeVma& v : vmas) {
    if (v.end <= start || v.start >= end) continue;
    switch (arg.type) {
      case u::kDrmXeMemRangeAttrPreferredLoc:
        v.preferred_fd = static_cast<int32_t>(arg.preferred_mem_loc.devmem_fd);
        v.migration_policy = arg.preferred_mem_loc.migration_policy;
        v.preferred_region = arg.preferred_mem_loc.region_instance;
        break;
      case u::kDrmXeMemRangeAttrAtomic: v.atomic = arg.atomic.val; break;
      case u::kDrmXeMemRangeAttrPat: v.pat_index = static_cast<uint16_t>(arg.pat_index.val); break;
      default: {
        const bool dontneed = arg.purge_state_val.val == u::kDrmXeVmaPurgeableStateDontneed;
        v.purgeable = dontneed;
        if (v.object) {
          device_.backend().set_purgeable(v.object->token, dontneed);
          retained = retained && !device_.backend().object_purged(v.object->token);
        }
        break;
      }
    }
  }
  (void)vm->vmas.swap(vmas);   // (both lists use the file's allocator)
  if (arg.type != u::kDrmXeVmaAttrPurgeableState) device_.backend().invalidate_range(vm->token, start, end);
  if (retained_ptr != 0) {
    const uint32_t value = retained ? 1u : 0u;
    if (!user_write(user, retained_ptr, value)) [[unlikely]] return -err::kFault;
  }
  return 0;
}

// ---------------------------------------------------------------- VM_QUERY_MEM_RANGE_ATTRS, VM_GET_PROPERTY

// UapiXe gives the structures and 17.2 the purpose; the counting, size and error rules are the reference's (see the status file).
int32_t IntelMemXeFile::vm_query_mem_range_attrs(u::XeVmQueryMemRangeAttr* arg, IIntelMemUserMemory& user) {
  // Every reserved and unused extensions field must be 0 (17.2).
  if (arg->extensions != 0 || (arg->reserved[0] | arg->reserved[1]) != 0) [[unlikely]] return -err::kInval;
  // The size call has neither an array nor an entry size; the fill call has both, with this interface's entry size.
  const bool size_call = arg->num_mem_ranges == 0;
  if (size_call && (arg->vector_of_mem_attr != 0 || arg->sizeof_mem_range_attr != 0)) [[unlikely]] return -err::kInval;
  if (!size_call && (arg->vector_of_mem_attr == 0 || arg->sizeof_mem_range_attr != sizeof(u::XeMemRangeAttr))) [[unlikely]]
    return -err::kInval;
  if (arg->range > ~uint64_t{0} - arg->start) [[unlikely]] return -err::kInval;   // (the range must not wrap)
  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemXeVm> vm;
  if (lookup_vm_locked(arg->vm_id, &vm) != 0) [[unlikely]] return -err::kInval;
  const uint64_t start = arg->start, end = arg->start + arg->range;
  uint64_t overlapping = 0;
  for (const XeVma& v : vm->vmas) overlapping += (v.start < end) & (v.end > start);
  if (size_call) {
    arg->num_mem_ranges = static_cast<uint32_t>(overlapping);
    arg->sizeof_mem_range_attr = sizeof(u::XeMemRangeAttr);
    return 0;
  }
  // More mappings than room: nothing is written.
  if (overlapping > arg->num_mem_ranges) [[unlikely]] return -err::kNoSpc;
  if (arg->vector_of_mem_attr > ~uint64_t{0} - overlapping * sizeof(u::XeMemRangeAttr)) [[unlikely]] return -err::kFault;
  uint64_t at = arg->vector_of_mem_attr;
  for (const XeVma& v : vm->vmas) {
    if (v.start >= end || v.end <= start) continue;
    u::XeMemRangeAttr out{};
    out.start = v.start;
    out.end = v.end;
    out.preferred_mem_loc.devmem_fd = static_cast<uint32_t>(v.preferred_fd);
    out.preferred_mem_loc.migration_policy = v.migration_policy;
    out.atomic.val = v.atomic;
    out.pat_index.val = v.pat_index;
    if (!user_write(user, at, out)) [[unlikely]] return -err::kFault;
    at += sizeof(out);
  }
  arg->num_mem_ranges = static_cast<uint32_t>(overlapping);
  return 0;
}

int32_t IntelMemXeFile::vm_get_property(u::XeVmGetProperty* arg, IIntelMemUserMemory& user) {
  if (arg->extensions != 0 || arg->pad != 0 || (arg->reserved[0] | arg->reserved[1] | arg->reserved[2]) != 0) [[unlikely]]
    return -err::kInval;
  SharedPointer<IntelMemXeFaultLog> log;
  {
    kernel::ScopedMutex lock(mutex_);
    SharedPointer<IntelMemXeVm> vm;
    if (lookup_vm_locked(arg->vm_id, &vm) != 0) [[unlikely]] return -err::kNoEnt;
    log = vm->faults;
  }
  if (arg->property != u::kDrmXeVmGetPropertyFaults) [[unlikely]] return -err::kInval;
  constexpr uint32_t kEntry = sizeof(u::XeVmFault);
  // Faults keep arriving between the size call and the fill call: the fill call may ask for fewer than there are now, never more.
  XeVmFaultRecord records[IntelMemXeFaultLog::kMaxFaults];
  const uint32_t have = log ? log->copy(ArrayView<XeVmFaultRecord>(records)) : 0u;
  if (arg->size == 0) {
    arg->size = have * kEntry;
    return 0;
  }
  if (arg->size > have * kEntry || arg->size % kEntry != 0) [[unlikely]] return -err::kInval;
  const uint32_t n = arg->size / kEntry;
  if (arg->data > ~uint64_t{0} - arg->size) [[unlikely]] return -err::kFault;
  // Addresses are reported in canonical form: sign-extended from the VM's top address bit.
  const uint32_t va_bits = device_.facts().va_bits;
  const uint32_t shift = va_bits >= 1 && va_bits < 64 ? 64 - va_bits : 0;
  uint64_t at = arg->data;
  for (const XeVmFaultRecord& r : ArrayView<const XeVmFaultRecord>(records).first(n)) {
    u::XeVmFault out{};
    out.address = static_cast<uint64_t>(static_cast<int64_t>(r.address << shift) >> shift);
    out.address_precision = r.address_precision;
    out.access_type = r.access_type;
    out.fault_type = r.fault_type;
    out.fault_level = r.fault_level;
    out.srcid = r.srcid;
    if (!user_write(user, at, out)) [[unlikely]] return -err::kFault;
    at += kEntry;
  }
  return 0;
}

}  // namespace hardware::intel_mem
