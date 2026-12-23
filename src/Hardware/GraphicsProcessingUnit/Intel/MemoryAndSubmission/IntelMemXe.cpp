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

// The xe objects, mappings of objects, VMs, exec queues and user-fence waits (17.2, IoctlSemantics 2.2 and 2.4). VM_BIND, EXEC and
// MADVISE are in IntelMemXeSubmit.cpp.
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPatTables.hpp"

namespace hardware::intel_mem {

namespace u = uapi_xe;

// ---------------------------------------------------------------- PAT (9.5)

bool xe_pat_entry(const IntelMemDevice& device, uint32_t index, XePatEntry* out) {
  const uint32_t gv = device.graphics_version;
  *out = XePatEntry{};
  if (gv >= 2000) {
    // Graphics 20.01 programs only the first 28 entries.
    const uint32_t count = gv == 2001 ? 28u : 32u;
    if (index >= count) [[unlikely]] return false;
    for (const pattable::Entry& e : pattable::kXe2) {
      if (e.index != index) continue;
      if ((e.xe3_only && gv < 3000) || (e.xe3p_only && gv < 3500)) [[unlikely]] return false;
      out->coherent = e.coherency != 0;
      out->two_way = e.coherency == 3;
      out->compressed = e.compression != 0;
      return true;
    }
    return false;   // a reserved index
  }
  if (device.platform == Platform::MeteorLake || device.platform == Platform::ArrowLake) {
    // 0 WB, 1 WT, 2 UC, 3 WB 1-way coherent, 4 WB 2-way coherent.
    if (index > 4) [[unlikely]] return false;
    out->coherent = index >= 3;
    out->two_way = index == 4;
    return true;
  }
  if (device.platform == Platform::PonteVecchio) {
    // 0 UC, 1 WC, 2 WT, 3 WB, then WT/WB in classes of service 1 and 2: the write-back entries are coherent.
    if (index > 7) [[unlikely]] return false;
    out->coherent = index == 3 || index == 5 || index == 7;
    return true;
  }
  if (gv >= 1200) {
    // Xe_LP and DG2: 0 WB (coherent), 1 WC, 2 WT, 3 UC.
    if (index > 3) [[unlikely]] return false;
    out->coherent = index == 0;
    return true;
  }
  return false;
}

// ---------------------------------------------------------------- device, objects, VMs

IntelMemXeObject::~IntelMemXeObject() {
  device_.drop_mmap_offset(*this);
  if (token != 0) device_.backend().destroy_object(token);
}

IntelMemXeVm::~IntelMemXeVm() {
  vmas.clear();
  if (token != 0) backend_.destroy_vm(token);
}

bool IntelMemXeFaultLog::add(const XeVmFaultRecord& record) {
  kernel::ScopedMutex lock(mutex_);
  if (closed_ || entries_.count() >= kMaxFaults) return false;   // (a full log is normal operation: later faults are not kept)
  return entries_.push_back(record);
}

uint32_t IntelMemXeFaultLog::count() {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(entries_.count());
}

uint32_t IntelMemXeFaultLog::copy(ArrayView<XeVmFaultRecord> out) {
  kernel::ScopedMutex lock(mutex_);
  const uint64_t n = entries_.count() < out.size() ? entries_.count() : out.size();
  for (uint64_t i = 0; i < n; ++i) out[i] = entries_[i];
  return static_cast<uint32_t>(n);
}

void IntelMemXeFaultLog::close() {
  kernel::ScopedMutex lock(mutex_);
  closed_ = true;
  entries_.clear();
}

void IntelMemXeUserFenceEvents::notify() {
  SharedPointer<IntelMemDmaFence> old;
  {
    kernel::ScopedMutex lock(mutex_);
    old = util::move(generation_);
  }
  if (old) (void)old->signal();
}

SharedPointer<IntelMemDmaFence> IntelMemXeUserFenceEvents::current() {
  kernel::ScopedMutex lock(mutex_);
  if (!generation_) generation_ = SharedPointer<IntelMemDmaFence>::make(allocator_, allocator_, false);
  return generation_;
}

SharedPointer<IntelMemXeObject> IntelMemXeDevice::make_imported(uint64_t backend_token, uint64_t size) {
  SharedPointer<IntelMemXeObject> object = SharedPointer<IntelMemXeObject>::make(allocator_, *this, allocator_);
  if (!object) [[unlikely]] return object;
  object->token = backend_token;
  object->size = size;
  object->imported = true;
  return object;
}

uint64_t IntelMemXeDevice::find_node_locked(uint64_t page) const {
  uint64_t lo = 0, hi = nodes_.count();
  while (lo < hi) {
    const uint64_t mid = lo + (hi - lo) / 2;
    if (nodes_[mid].start_page + nodes_[mid].pages <= page) lo = mid + 1;
    else hi = mid;
  }
  if (lo < nodes_.count() && nodes_[lo].start_page <= page) return lo;
  return nodes_.count();
}

int32_t IntelMemXeDevice::mmap_offset(IntelMemXeObject& object, uint64_t* offset) {
  kernel::ScopedMutex lock(mutex_);
  if (object.mmap_page == 0) {
    const uint64_t pages = object.size / kXePageSize + (object.size % kXePageSize != 0);
    // First fit above the PCI-barrier page.
    uint64_t start = kXePciBarrierOffset / kXePageSize + 1;
    uint64_t index = 0;
    for (; index < nodes_.count(); ++index) {
      if (nodes_[index].start_page >= start && nodes_[index].start_page - start >= pages) break;
      start = nodes_[index].start_page + nodes_[index].pages;
    }
    // The space is the 44-bit page range of a 64-bit file offset; running out of it is ENOSPC.
    constexpr uint64_t kLastPage = uint64_t{1} << 44;
    if (start > kLastPage || pages > kLastPage - start) [[unlikely]] return -err::kNoSpc;
    MmapNode node;
    node.start_page = start;
    node.pages = pages;
    node.object = &object;
    if (!nodes_.insert(index, node)) [[unlikely]] return -err::kNoMem;
    object.mmap_page = start;
  }
  *offset = object.mmap_page * kXePageSize;
  return 0;
}

void IntelMemXeDevice::drop_mmap_offset(IntelMemXeObject& object) {
  kernel::ScopedMutex lock(mutex_);
  if (object.mmap_page == 0) return;
  const uint64_t index = find_node_locked(object.mmap_page);
  if (index < nodes_.count()) (void)nodes_.remove_at(index);
  object.mmap_page = 0;
}

// ---------------------------------------------------------------- file

IntelMemXeFile::~IntelMemXeFile() {
  kernel::ScopedMutex lock(mutex_);
  for (auto& entry : queues_) entry.value->kill();
  queues_.clear();
  for (auto& entry : vms_) entry.value->closed = true;
  vms_.clear();
  handles_.clear();
}

uint32_t IntelMemXeFile::vm_count() {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(vms_.count());
}

uint32_t IntelMemXeFile::queue_count() {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(queues_.count());
}

bool IntelMemXeFile::vmas(uint32_t vm_id, List<XeVma>* out) {
  kernel::ScopedMutex lock(mutex_);
  const SharedPointer<IntelMemXeVm>* vm = vms_.find(vm_id);
  if (!vm) [[unlikely]] return false;
  out->clear();
  for (const XeVma& v : (*vm)->vmas) {
    if (!out->push_back(v)) [[unlikely]] return false;
  }
  return true;
}

int32_t IntelMemXeFile::lookup_vm_locked(uint32_t id, SharedPointer<IntelMemXeVm>* out) {
  const SharedPointer<IntelMemXeVm>* vm = vms_.find(id);
  if (!vm) [[unlikely]] return -err::kNoEnt;
  *out = *vm;
  return 0;
}

namespace {

template <class Table>
uint32_t lowest_free(const Table& table) {
  uint32_t id = 1;
  while (id != 0 && table.contains(id)) ++id;
  return id;
}

// Walks an xe extension chain (drm_xe_user_extension): at most kXeMaxExtensions links (E2BIG), each readable (EFAULT) with pad 0
// (EINVAL); `handle(name, address)` returns 0 or the negated errno that ends the walk.
template <class Handler>
int32_t walk_xe_extensions(IIntelMemUserMemory& user, uint64_t first, Handler&& handle) {
  uint64_t address = first;
  for (uint32_t links = 0; address != 0; ++links) {
    if (links == kXeMaxExtensions) [[unlikely]] return -err::kTooBig;
    u::XeUserExtension ext{};
    if (!user_read(user, address, &ext)) [[unlikely]] return -err::kFault;
    if (ext.pad != 0) [[unlikely]] return -err::kInval;
    const int32_t r = handle(ext.name, address);
    if (r != 0) [[unlikely]] return r;
    address = ext.next_extension;
  }
  return 0;
}

uint64_t vram_mask(const XeDeviceFacts& f) {
  uint64_t mask = 0;
  for (uint32_t i = 0; i < f.region_count; ++i) {
    if (f.regions[i].mem_class == u::kDrmXeMemRegionClassVram) mask |= uint64_t{1} << f.regions[i].instance;
  }
  return mask;
}

}  // namespace

// ---------------------------------------------------------------- GEM

int32_t IntelMemXeFile::gem_create(u::XeGemCreate* arg, IIntelMemUserMemory& user) {
  const XeDeviceFacts& f = device_.facts();
  constexpr uint32_t kKnown = u::kDrmXeGemCreateFlagDeferBacking | u::kDrmXeGemCreateFlagScanout | u::kDrmXeGemCreateFlagNeedsVisibleVram |
                              u::kDrmXeGemCreateFlagNoCompression;
  if ((arg->pad[0] | arg->pad[1] | arg->pad[2]) != 0 || (arg->reserved[0] | arg->reserved[1]) != 0) [[unlikely]] return -err::kInval;
  if ((arg->flags & ~kKnown) != 0) [[unlikely]] return -err::kInval;
  if (arg->handle != 0) [[unlikely]] return -err::kInval;
  if (arg->size == 0 || arg->size % kXePageSize != 0) [[unlikely]] return -err::kInval;
  const uint64_t regions = f.region_mask();
  if (arg->placement == 0 || (arg->placement & ~regions) != 0) [[unlikely]] return -err::kInval;
  if (arg->cpu_caching != u::kDrmXeGemCpuCachingWb && arg->cpu_caching != u::kDrmXeGemCpuCachingWc) [[unlikely]] return -err::kInval;
  const bool in_vram = (arg->placement & vram_mask(f)) != 0;
  // Local memory and scan-out buffers are mapped write-combined; "needs CPU-visible" only means something for local memory.
  if (in_vram && arg->cpu_caching != u::kDrmXeGemCpuCachingWc) [[unlikely]] return -err::kInval;
  if ((arg->flags & u::kDrmXeGemCreateFlagScanout) && arg->cpu_caching == u::kDrmXeGemCpuCachingWb) [[unlikely]] return -err::kInval;
  if ((arg->flags & u::kDrmXeGemCreateFlagNeedsVisibleVram) && !in_vram) [[unlikely]] return -err::kInval;
  if ((arg->flags & u::kDrmXeGemCreateFlagNoCompression) && f.device.graphics_version < 2000) [[unlikely]] return -err::kOpNotSupp;

  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemXeVm> vm;
  if (arg->vm_id != 0) {
    if (lookup_vm_locked(arg->vm_id, &vm) != 0 || vm->closed) [[unlikely]] return -err::kNoEnt;
  }
  XeObjectDesc desc;
  desc.size = arg->size;
  desc.placement = arg->placement;
  desc.flags = arg->flags;
  desc.cpu_caching = arg->cpu_caching;
  desc.vm_token = vm ? vm->token : 0;
  // The one extension: SET_PROPERTY with the PXP type.
  bool pxp_set = false;
  const int32_t ext = walk_xe_extensions(user, arg->extensions, [&](uint32_t name, uint64_t address) -> int32_t {
    if (name != u::kDrmXeGemCreateExtensionSetProperty) [[unlikely]] return -err::kInval;
    u::XeExtSetProperty p{};
    if (!user_read(user, address, &p)) [[unlikely]] return -err::kFault;
    if (p.pad != 0 || (p.reserved[0] | p.reserved[1]) != 0) [[unlikely]] return -err::kInval;
    if (p.property != u::kDrmXeGemCreateSetPropertyPxpType || pxp_set) [[unlikely]] return -err::kInval;
    pxp_set = true;
    if (p.value == u::kDrmXePxpTypeNone) return 0;
    if (p.value != u::kDrmXePxpTypeHwdrm) [[unlikely]] return -err::kInval;
    if (f.pxp_status < 0) [[unlikely]] return f.pxp_status;
    desc.pxp = true;
    return 0;
  });
  if (ext != 0) [[unlikely]] return ext;

  const uint32_t handle = lowest_free(handles_);
  if (handle == 0) [[unlikely]] return -err::kNoSpc;
  SharedPointer<IntelMemXeObject> object = SharedPointer<IntelMemXeObject>::make(allocator_, device_, allocator_);
  if (!object) [[unlikely]] return -err::kNoMem;
  uint64_t token = 0;
  const int32_t r = device_.backend().create_object(desc, &token);
  if (r != 0) [[unlikely]] return r;
  object->token = token;
  object->size = desc.size;
  object->placement = desc.placement;
  object->flags = desc.flags;
  object->cpu_caching = desc.cpu_caching;
  object->pxp = desc.pxp;
  object->vm_serial = vm ? vm->serial : 0;
  if (!handles_.put(handle, object)) [[unlikely]] return -err::kNoMem;
  arg->handle = handle;
  return 0;
}

int32_t IntelMemXeFile::gem_mmap_offset(u::XeGemMmapOffset* arg) {
  if (arg->extensions != 0 || (arg->reserved[0] | arg->reserved[1]) != 0) [[unlikely]] return -err::kInval;
  if ((arg->flags & ~u::kDrmXeMmapOffsetFlagPciBarrier) != 0) [[unlikely]] return -err::kInval;
  if (arg->flags & u::kDrmXeMmapOffsetFlagPciBarrier) {
    // The PCI-barrier page belongs to no object.
    if (arg->handle != 0) [[unlikely]] return -err::kInval;
    arg->offset = kXePciBarrierOffset;
    return 0;
  }
  SharedPointer<IntelMemXeObject> object;
  {
    kernel::ScopedMutex lock(mutex_);
    const SharedPointer<IntelMemXeObject>* held = handles_.find(arg->handle);
    if (!held) [[unlikely]] return -err::kNoEnt;
    object = *held;
  }
  uint64_t offset = 0;
  const int32_t r = device_.mmap_offset(*object, &offset);
  if (r != 0) [[unlikely]] return r;
  arg->offset = offset;
  return 0;
}

int32_t IntelMemXeFile::close(uint32_t handle) {
  SharedPointer<IntelMemXeObject> dropped;   // released after the lock
  kernel::ScopedMutex lock(mutex_);
  const SharedPointer<IntelMemXeObject>* held = handles_.find(handle);
  if (!held) [[unlikely]] return -err::kInval;
  dropped = *held;
  (void)handles_.remove(handle);
  return 0;
}

int32_t IntelMemXeFile::add_handle(const SharedPointer<IntelMemXeObject>& object, uint32_t* handle) {
  if (!object) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex lock(mutex_);
  const uint32_t id = lowest_free(handles_);
  if (id == 0) [[unlikely]] return -err::kNoSpc;
  if (!handles_.put(id, object)) [[unlikely]] return -err::kNoMem;
  *handle = id;
  return 0;
}

int32_t IntelMemXeFile::lookup(uint32_t handle, SharedPointer<IntelMemXeObject>* out) {
  kernel::ScopedMutex lock(mutex_);
  const SharedPointer<IntelMemXeObject>* held = handles_.find(handle);
  if (!held) [[unlikely]] return -err::kNoEnt;
  *out = *held;
  return 0;
}

int32_t IntelMemXeFile::mmap_lookup(uint64_t offset, uint64_t size, SharedPointer<IntelMemXeObject>* out, uint64_t* object_offset) {
  if (offset % kXePageSize != 0 || size == 0) [[unlikely]] return -err::kInval;
  const uint64_t page = offset / kXePageSize;
  const uint64_t pages = size / kXePageSize + (size % kXePageSize != 0);
  SharedPointer<IntelMemXeObject> found;
  {
    kernel::ScopedMutex lock(mutex_);
    IntelMemXeObject* object = nullptr;
    {
      kernel::ScopedMutex dlock(device_.mutex_);
      const uint64_t index = device_.find_node_locked(page);
      if (index == device_.nodes_.count()) [[unlikely]] return -err::kInval;
      const IntelMemXeDevice::MmapNode& node = device_.nodes_[index];
      if (pages > node.pages - (page - node.start_page)) [[unlikely]] return -err::kInval;
      object = node.object;
      *object_offset = (page - node.start_page) * kXePageSize;
    }
    // Any file that holds a handle of the object may map it.
    for (auto& entry : handles_) {
      if (entry.value.get() == object) found = entry.value;
    }
    if (!found) [[unlikely]] return -err::kAccess;
  }
  *out = found;
  return 0;
}

// ---------------------------------------------------------------- VMs

int32_t IntelMemXeFile::vm_create(u::XeVmCreate* arg) {
  const XeDeviceConfig& c = device_.config();
  if (arg->extensions != 0 || (arg->reserved[0] | arg->reserved[1]) != 0) [[unlikely]] return -err::kInval;
  constexpr uint32_t kKnown = u::kDrmXeVmCreateFlagScratchPage | u::kDrmXeVmCreateFlagLrMode | u::kDrmXeVmCreateFlagFaultMode |
                              u::kDrmXeVmCreateFlagNoVmOvercommit;
  uint32_t flags = arg->flags;
  // Wa_22014953428: the kernel adds the scratch page itself.
  if (c.force_scratch) flags |= u::kDrmXeVmCreateFlagScratchPage;
  const bool fault = (flags & u::kDrmXeVmCreateFlagFaultMode) != 0;
  if (fault && !c.page_faults) [[unlikely]] return -err::kInval;
  if ((flags & ~kKnown) != 0) [[unlikely]] return -err::kInval;
  if ((flags & u::kDrmXeVmCreateFlagScratchPage) && fault && !c.scratch_with_faults) [[unlikely]] return -err::kInval;
  if (fault && !(flags & u::kDrmXeVmCreateFlagLrMode)) [[unlikely]] return -err::kInval;
  if ((flags & u::kDrmXeVmCreateFlagNoVmOvercommit) && !fault) [[unlikely]] return -err::kInval;

  kernel::ScopedMutex lock(mutex_);
  const uint32_t id = lowest_free(vms_);
  if (id == 0) [[unlikely]] return -err::kNoSpc;
  SharedPointer<IntelMemXeVm> vm = SharedPointer<IntelMemXeVm>::make(allocator_, device_.backend(), allocator_);
  if (!vm) [[unlikely]] return -err::kNoMem;
  uint64_t token = 0;
  const int32_t r = device_.backend().create_vm(flags, &token);
  if (r != 0) [[unlikely]] return r;
  vm->token = token;
  vm->faults = SharedPointer<IntelMemXeFaultLog>::make(allocator_, allocator_);
  if (!vm->faults) [[unlikely]] return -err::kNoMem;   // (the VM's destructor gives the page tables back)
  device_.backend().attach_fault_log(token, vm->faults);
  vm->serial = device_.next_vm_serial();
  vm->flags = flags;
  const uint32_t bits = device_.facts().va_bits < 64 ? device_.facts().va_bits : 63;
  vm->size = uint64_t{1} << bits;
  if (!vms_.put(id, vm)) [[unlikely]] return -err::kNoMem;
  arg->vm_id = id;
  return 0;
}

int32_t IntelMemXeFile::vm_destroy(const u::XeVmDestroy& arg) {
  if (arg.pad != 0 || (arg.reserved[0] | arg.reserved[1]) != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemXeVm> vm;   // released after the lock
  kernel::ScopedMutex lock(mutex_);
  if (lookup_vm_locked(arg.vm_id, &vm) != 0) [[unlikely]] return -err::kNoEnt;
  vm->closed = true;
  if (vm->faults) vm->faults->close();   // (the reference empties the fault list when the VM is closed)
  (void)vms_.remove(arg.vm_id);
  return 0;
}

// ---------------------------------------------------------------- exec queues

struct IntelMemXeFile::QueueProps {
  uint32_t set = 0;              // bit per property seen
  bool group = false;
  bool group_primary = false;
  SharedPointer<IntelMemXeQueue> primary;
};

int32_t IntelMemXeFile::queue_property(QueueProps& props, const u::XeExtSetProperty& ext, const IntelMemCaller& caller,
                                       IntelMemXeQueue& queue) {
  const XeDeviceConfig& c = device_.config();
  XeQueueDesc& d = queue.desc;
  if (ext.pad != 0 || (ext.reserved[0] | ext.reserved[1]) != 0) [[unlikely]] return -err::kInval;
  if (ext.property > u::kDrmXeExecQueueSetDisableStateCachePerfFix) [[unlikely]] return -err::kInval;
  const uint32_t bit = 1u << ext.property;
  if (props.set & bit) [[unlikely]] return -err::kInval;
  props.set |= bit;
  const uint64_t value = ext.value;
  switch (ext.property) {
    case u::kDrmXeExecQueueSetPropertyPriority:
      if (value > kXeQueuePriorityHigh) [[unlikely]] return -err::kInval;
      if (value > kXeQueuePriorityNormal && !caller.sys_nice) [[unlikely]] return -err::kPerm;
      d.priority = value;
      return 0;
    case u::kDrmXeExecQueueSetPropertyTimeslice: {
      const uint32_t cls = d.engine_class < kXeEngineClassCount ? d.engine_class : 0;
      uint64_t lo = c.timeslice_min_us[cls], hi = c.timeslice_max_us[cls];
      bool check = true;
      if (caller.sys_nice) {
        // Privileged callers are held to the fixed limits instead, and to none without the limit option.
        lo = c.timeslice_fixed_min_us;
        hi = c.timeslice_fixed_max_us;
        check = c.schedtimeout_limit;
      }
      if (check && (value < lo || value > hi)) [[unlikely]] return -err::kInval;
      d.timeslice_us = value;
      return 0;
    }
    case u::kDrmXeExecQueueSetPropertyPxpType:
      if (value > u::kDrmXePxpTypeHwdrm) [[unlikely]] return -err::kInval;
      if (value == u::kDrmXePxpTypeHwdrm && device_.facts().pxp_status < 0) [[unlikely]] return device_.facts().pxp_status;
      d.pxp_type = static_cast<uint32_t>(value);
      return 0;
    case u::kDrmXeExecQueueSetHangReplayState:
      d.hang_replay = value;
      return 0;
    case u::kDrmXeExecQueueSetPropertyMultiGroup: {
      if (!c.multi_queue) [[unlikely]] return -err::kNoDev;
      if (!c.has_uc) [[unlikely]] return -err::kOpNotSupp;
      if (d.width > 1) [[unlikely]] return -err::kInval;
      props.group = true;
      if (value == u::kDrmXeMultiGroupCreate) {
        props.group_primary = true;
        return 0;
      }
      if ((value >> 32) != 0) [[unlikely]] return -err::kInval;
      const SharedPointer<IntelMemXeQueue>* primary = queues_.find(static_cast<uint32_t>(value));
      if (!primary) [[unlikely]] return -err::kNoEnt;
      IntelMemXeQueue& p = **primary;
      if (p.group_primary_id != p.id) [[unlikely]] return -err::kInval;   // not a group's primary
      if (p.vm.get() != queue.vm.get() || p.desc.logical_mask != d.logical_mask) [[unlikely]] return -err::kInval;
      if (p.group_members >= kXeMaxGroupQueues) [[unlikely]] return -err::kInval;
      props.primary = *primary;
      return 0;
    }
    case u::kDrmXeExecQueueSetPropertyMultiQueuePriority:
      if (value > kXeQueuePriorityHigh) [[unlikely]] return -err::kInval;
      d.group_priority = value;
      return 0;
    default:   // disable the state-cache performance fix
      if (!device_.facts().disable_state_cache_fix || d.engine_class != static_cast<uint16_t>(XeEngineClass::Render)) [[unlikely]]
        return -err::kOpNotSupp;
      d.disable_state_cache_fix = value != 0;
      return 0;
  }
}

int32_t IntelMemXeFile::exec_queue_create(u::XeExecQueueCreate* arg, const IntelMemCaller& caller, IIntelMemUserMemory& user) {
  const XeDeviceFacts& f = device_.facts();
  const XeDeviceConfig& c = device_.config();
  if ((arg->flags & ~u::kDrmXeExecQueueLowLatencyHint) != 0 || (arg->reserved[0] | arg->reserved[1]) != 0) [[unlikely]]
    return -err::kInval;
  const uint32_t len = uint32_t{arg->width} * arg->num_placements;
  if (len == 0 || len > c.max_class_instances) [[unlikely]] return -err::kInval;
  uapi_xe::XeEngineClassInstance eci[64] = {};
  if (len > 64) [[unlikely]] return -err::kInval;
  if (arg->instances > ~uint64_t{0} - uint64_t{len} * sizeof(eci[0])) [[unlikely]] return -err::kFault;
  if (!user.read(arg->instances, bytes_of(eci).first(len * sizeof(eci[0])))) [[unlikely]] return -err::kFault;

  SharedPointer<IntelMemXeQueue> queue = SharedPointer<IntelMemXeQueue>::make(allocator_, device_.backend());
  if (!queue) [[unlikely]] return -err::kNoMem;
  XeQueueDesc& d = queue->desc;
  d.engine_class = eci[0].engine_class;
  d.gt_id = eci[0].gt_id;
  d.width = arg->width;
  d.num_placements = arg->num_placements;
  d.flags = arg->flags;
  if (eci[0].engine_class == static_cast<uint16_t>(XeEngineClass::VmBind)) {
    if (arg->width != 1 || arg->num_placements != 1 || eci[0].engine_instance != 0) [[unlikely]] return -err::kInval;
    d.bind_queue = true;
  } else {
    if (f.find_gt(eci[0].gt_id) == nullptr) [[unlikely]] return -err::kInval;
    // Every placement an engine of one class on one GT; for parallel queues batch i's placements are the logical instances of batch
    // i - 1 shifted by one (logically contiguous).
    uint32_t mask = 0, previous = 0;
    for (uint32_t i = 0; i < arg->width; ++i) {
      uint32_t current = 0;
      for (uint32_t j = 0; j < arg->num_placements; ++j) {
        const uapi_xe::XeEngineClassInstance& e = eci[i * arg->num_placements + j];
        const XeEngineFacts* hw = f.find_engine(e.engine_class, e.engine_instance, e.gt_id);
        if (hw == nullptr || e.gt_id != d.gt_id || e.engine_class != d.engine_class || hw->logical_instance >= 32) [[unlikely]]
          return -err::kInval;
        const uint32_t b = 1u << hw->logical_instance;
        if (arg->width == 1 || i == 0) mask |= b;
        current |= b;
      }
      if (i != 0 && current != previous << 1) [[unlikely]] return -err::kInval;
      previous = current;
    }
    if (mask == 0) [[unlikely]] return -err::kInval;
    d.logical_mask = mask;
    if (arg->width > 1 && !(c.parallel_class_mask & (1u << d.engine_class))) [[unlikely]] return -err::kOpNotSupp;
  }
  d.timeslice_us = c.timeslice_default_us;

  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemXeVm> vm;
  if (lookup_vm_locked(arg->vm_id, &vm) != 0 || vm->closed || vm->banned) [[unlikely]] return -err::kNoEnt;
  queue->vm = vm;
  d.vm_token = vm->token;
  d.long_running = vm->long_running();
  QueueProps props;
  const int32_t ext = walk_xe_extensions(user, arg->extensions, [&](uint32_t name, uint64_t address) -> int32_t {
    if (name != u::kDrmXeExecQueueExtensionSetProperty) [[unlikely]] return -err::kInval;
    u::XeExtSetProperty p{};
    if (!user_read(user, address, &p)) [[unlikely]] return -err::kFault;
    return queue_property(props, p, caller, *queue);
  });
  if (ext != 0) [[unlikely]] return ext;
  constexpr uint32_t kGroupBits = (1u << u::kDrmXeExecQueueSetPropertyMultiGroup) | (1u << u::kDrmXeExecQueueSetPropertyMultiQueuePriority);
  if (props.group && d.pxp_type != 0) [[unlikely]] return -err::kInval;
  if ((props.set & (1u << u::kDrmXeExecQueueSetPropertyMultiQueuePriority)) && !props.group) [[unlikely]] return -err::kInval;
  // A secondary queue takes everything else from its group.
  if (props.primary && (props.set & ~kGroupBits) != 0) [[unlikely]] return -err::kInval;

  const uint32_t id = lowest_free(queues_);
  if (id == 0) [[unlikely]] return -err::kNoSpc;
  d.group_primary = props.group_primary;
  d.group_token = props.primary ? props.primary->token : 0;
  uint64_t token = 0;
  const int32_t r = device_.backend().create_queue(d, &token);
  if (r != 0) [[unlikely]] return r;
  queue->token = token;
  queue->id = id;
  if (props.group_primary) {
    queue->group_primary_id = id;
    queue->group_members = 1;
  } else if (props.primary) {
    queue->group_primary_id = props.primary->id;
  }
  if (!queues_.put(id, queue)) [[unlikely]] return -err::kNoMem;
  if (props.primary) ++props.primary->group_members;
  arg->exec_queue_id = id;
  return 0;
}

int32_t IntelMemXeFile::exec_queue_destroy(const u::XeExecQueueDestroy& arg) {
  if (arg.pad != 0 || (arg.reserved[0] | arg.reserved[1]) != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemXeQueue> queue;   // released after the lock
  kernel::ScopedMutex lock(mutex_);
  const SharedPointer<IntelMemXeQueue>* held = queues_.find(arg.exec_queue_id);
  if (!held) [[unlikely]] return -err::kNoEnt;
  queue = *held;
  (void)queues_.remove(arg.exec_queue_id);
  if (queue->group_primary_id != 0 && queue->group_primary_id != queue->id) {
    SharedPointer<IntelMemXeQueue>* primary = queues_.find(queue->group_primary_id);
    if (primary && (*primary)->group_members > 0) --(*primary)->group_members;
  }
  queue->kill();
  return 0;
}

int32_t IntelMemXeFile::exec_queue_get_property(u::XeExecQueueGetProperty* arg) {
  if (arg->extensions != 0 || (arg->reserved[0] | arg->reserved[1]) != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemXeQueue> queue;
  {
    kernel::ScopedMutex lock(mutex_);
    const SharedPointer<IntelMemXeQueue>* held = queues_.find(arg->exec_queue_id);
    if (!held) [[unlikely]] return -err::kNoEnt;
    queue = *held;
  }
  if (arg->property != u::kDrmXeExecQueueGetPropertyBan) [[unlikely]] return -err::kInval;
  const XeQueueStatus s = device_.backend().queue_status(queue->token);
  arg->value = s.ban_reasons | ((s.banned && s.ban_reasons == 0) ? uint64_t{u::kDrmXeExecQueueBanReasonGpuHang} : 0);
  return 0;
}

int32_t IntelMemXeFile::exec_queue_set_property(const u::XeExecQueueSetProperty& arg) {
  if (arg.extensions != 0 || (arg.reserved[0] | arg.reserved[1]) != 0) [[unlikely]] return -err::kInval;
  if (arg.property != u::kDrmXeExecQueueSetPropertyMultiQueuePriority) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex lock(mutex_);
  SharedPointer<IntelMemXeQueue>* held = queues_.find(arg.exec_queue_id);
  if (!held) [[unlikely]] return -err::kNoEnt;
  IntelMemXeQueue& q = **held;
  if (q.group_primary_id == 0) [[unlikely]] return -err::kInval;
  if (arg.value > kXeQueuePriorityHigh) [[unlikely]] return -err::kInval;
  const int32_t r = device_.backend().set_group_priority(q.token, arg.value);
  if (r != 0) [[unlikely]] return r;
  q.desc.group_priority = arg.value;
  return 0;
}

// ---------------------------------------------------------------- WAIT_USER_FENCE (IoctlSemantics 2.2)

namespace {

bool ufence_compare(uint16_t op, uint64_t value, uint64_t argument, uint64_t mask) {
  const uint64_t a = value & mask, b = argument & mask;
  switch (op) {
    case u::kDrmXeUfenceWaitOpEq: return a == b;
    case u::kDrmXeUfenceWaitOpNeq: return a != b;
    case u::kDrmXeUfenceWaitOpGt: return a > b;
    case u::kDrmXeUfenceWaitOpGte: return a >= b;
    case u::kDrmXeUfenceWaitOpLt: return a < b;
    default: return a <= b;
  }
}

}  // namespace

int32_t IntelMemXeFile::wait_user_fence(u::XeWaitUserFence* arg, IIntelMemUserMemory& user) {
  if (arg->extensions != 0 || arg->pad != 0 || arg->pad2 != 0 || (arg->reserved[0] | arg->reserved[1]) != 0) [[unlikely]]
    return -err::kInval;
  if ((arg->flags & ~u::kDrmXeUfenceWaitFlagAbstime) != 0) [[unlikely]] return -err::kInval;
  if (arg->op > u::kDrmXeUfenceWaitOpLte) [[unlikely]] return -err::kInval;
  if (arg->addr & 7u) [[unlikely]] return -err::kInval;
  uint64_t queue_token = 0;
  SharedPointer<IntelMemXeQueue> queue;
  if (arg->exec_queue_id != 0) {
    kernel::ScopedMutex lock(mutex_);
    const SharedPointer<IntelMemXeQueue>* held = queues_.find(arg->exec_queue_id);
    if (!held) [[unlikely]] return -err::kNoEnt;
    queue = *held;
    queue_token = queue->token;
  }
  IIntelMemFenceWaiter& waiter = device_.sync().waiter();
  const bool forever = arg->timeout < 0;
  const bool absolute = (arg->flags & u::kDrmXeUfenceWaitFlagAbstime) != 0;
  const uint64_t start = waiter.now_ns();
  const uint64_t timeout = forever ? 0 : static_cast<uint64_t>(arg->timeout);
  const uint64_t deadline = absolute ? timeout : (timeout > ~uint64_t{0} - start ? ~uint64_t{0} : start + timeout);
  int32_t result = 0;
  for (;;) {
    // Take the wake-up generation before reading, so that a notify() after the read is not missed.
    SharedPointer<IntelMemDmaFence> generation = device_.user_fence_events().current();
    if (!generation) [[unlikely]] {
      result = -err::kNoMem;
      break;
    }
    uint64_t value = 0;
    if (!user_read(user, arg->addr, &value)) [[unlikely]] {
      result = -err::kFault;
      break;
    }
    if (ufence_compare(arg->op, value, arg->value, arg->mask)) break;
    if (queue_token != 0 && device_.backend().queue_status(queue_token).reset) [[unlikely]] {
      result = -err::kIo;
      break;
    }
    uint64_t remaining = IIntelMemFenceWaiter::kForeverNs;
    if (!forever) {
      const uint64_t now = waiter.now_ns();
      if (now >= deadline) {
        result = -err::kTime;
        break;
      }
      remaining = deadline - now;
    }
    if (waiter.wait(*generation, remaining) == IIntelMemFenceWaiter::Result::Interrupted) {
      result = -err::kRestartSys;
      break;
    }
  }
  if (forever) {
    arg->timeout = INT64_MAX;
  } else if (!absolute) {
    const uint64_t elapsed = waiter.now_ns() - start;
    arg->timeout = elapsed >= timeout ? 0 : static_cast<int64_t>(timeout - elapsed);
  }
  return result;
}

}  // namespace hardware::intel_mem
