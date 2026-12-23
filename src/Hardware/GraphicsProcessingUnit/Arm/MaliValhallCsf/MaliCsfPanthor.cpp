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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPanthor.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRing.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::mali_csf {

using namespace panthor;

namespace {

// Little-endian fields of an argument structure. The buffers are at least the structure's size (ioctl() checks it), so a failed subview is a
// programming error that reads as 0 / writes nothing rather than a fault.
uint64_t get(ConstByteView bytes, uint64_t offset, uint32_t width) {
  ConstByteView field;
  if (!bytes.try_subview(offset, width, &field)) [[unlikely]] return 0;
  uint64_t value = 0;
  for (uint32_t i = 0; i < width; ++i) value |= uint64_t{field[i]} << (8 * i);
  return value;
}
uint32_t get32(ConstByteView bytes, uint64_t offset) { return static_cast<uint32_t>(get(bytes, offset, 4)); }
uint64_t get64(ConstByteView bytes, uint64_t offset) { return get(bytes, offset, 8); }
uint8_t get8(ConstByteView bytes, uint64_t offset) { return static_cast<uint8_t>(get(bytes, offset, 1)); }

void put(ByteView bytes, uint64_t offset, uint64_t value, uint32_t width) {
  ByteView field;
  if (!bytes.try_subview(offset, width, &field)) [[unlikely]] return;
  for (uint32_t i = 0; i < width; ++i) field[i] = static_cast<uint8_t>(value >> (8 * i));
}
void put32(ByteView bytes, uint64_t offset, uint64_t value) { put(bytes, offset, value, 4); }
void put64(ByteView bytes, uint64_t offset, uint64_t value) { put(bytes, offset, value, 8); }

bool page_aligned(uint64_t value) { return (value & (kPageBytes - 1)) == 0; }

// The largest array copied in for one call (kvmalloc_array would fail far earlier for the element counts this allows).
constexpr uint64_t kMaxArrayBytes = uint64_t{1} << 28;
// Excess user bytes are checked for zero in pieces of this size.
constexpr uint32_t kZeroChunk = 64;

struct CpuSample {
  IPanthorHost* host = nullptr;
  bool wanted = false, raw = false;
  uint64_t ns = 0;
};
void sample_cpu(void* context) {
  CpuSample& c = *static_cast<CpuSample*>(context);
  if (c.wanted) c.ns = c.host->monotonic_ns(c.raw);
}

}  // namespace

int panthor::errno_of(Status status) {
  switch (status) {
    case Status::Ok: return 0;
    case Status::Timeout: return kEtimedout;
    case Status::NotAllowed: return kEperm;
    case Status::Unsupported: return kEopnotsupp;
    case Status::InvalidArgument:
    case Status::NotFound: return kEinval;
    case Status::OutOfMemory: return kEnomem;
    case Status::Busy: return kEbusy;
    case Status::Lost: return kEnodev;
    case Status::NotResponding:
    case Status::MmuStuck:
    case Status::BadFirmware:
    case Status::FirmwareFatal:
    case Status::NoPower: break;
  }
  return kEio;
}

int panthor::ioctl_plan(uint32_t request, IoctlPlan* out) {
  *out = IoctlPlan{};
  const uint32_t direction = request >> 30, size = (request >> 16) & 0x3FFF, type = (request >> 8) & 0xFF, nr = request & 0xFF;
  if (type != kDrmIoctlType) [[unlikely]] return kEnotty;
  if (nr < kDrmCommandBase || nr >= kDrmCommandEnd) return kDrmCoreIoctl;
  const uint32_t index = nr - kDrmCommandBase;
  if (index >= kIoctlCount) [[unlikely]] return kEinval;
  // Every panthor ioctl is DRM_IOWR: the caller's code decides what is copied, and only in the directions both codes have.
  constexpr uint32_t kernel_direction = kIocRead | kIocWrite;
  out->nr = index;
  out->in_bytes = (direction & kernel_direction & kIocWrite) ? size : 0;
  out->out_bytes = (direction & kernel_direction & kIocRead) ? size : 0;
  uint32_t bytes = kIoctlBytes[index];
  bytes = out->in_bytes > bytes ? out->in_bytes : bytes;
  bytes = out->out_bytes > bytes ? out->out_bytes : bytes;
  out->kernel_bytes = bytes;
  return 0;
}

// --- The file.

MaliCsfPanthorFile::MaliCsfPanthorFile(const PanthorFileConfig& config)
    : device_(*config.device),
      host_(*config.host),
      allocator_(*config.device->allocator()),
      privileged_(config.privileged),
      user_mmio_offset_(config.compat32 ? kUserMmioOffset32 : kUserMmioOffset64),
      bos_(*config.device->allocator()),
      stale_(*config.device->allocator()) {}

MaliCsfPanthorFile::~MaliCsfPanthorFile() {
  kernel::ScopedMutex guard(mutex_);
  for (Group& g : groups_) {
    if (g.device == 0) continue;
    (void)device_.destroy_group(g.device);
    g = Group{};
  }
  for (uint32_t i = 0; i < kMaxFileVms; ++i)
    if (vms_[i]) release_vm(i);
  for (uint32_t& zombie : zombie_vms_) {
    if (zombie == 0) continue;
    (void)device_.destroy_vm(zombie);
    zombie = 0;
  }
  bos_.clear();
  stale_.clear();
}

int MaliCsfPanthorFile::ioctl_user(uint32_t request, uint64_t argument) {
  IoctlPlan plan;
  const int planned = ioctl_plan(request, &plan);
  if (planned != 0) [[unlikely]] return planned == kDrmCoreIoctl ? kEinval : planned;   // (DRM core numbers are not this layer's)
  ByteBuffer buffer(allocator_);
  if (!buffer.put_zeros(plan.kernel_bytes)) [[unlikely]] return kEnomem;
  ByteView kernel = buffer.writable_view();
  if (plan.in_bytes && !host_.copy_from_user(argument, kernel.first(plan.in_bytes))) [[unlikely]] return kEfault;
  int result = ioctl(plan.nr, kernel);
  if (plan.out_bytes && !host_.copy_to_user(argument, ConstByteView(kernel.first(plan.out_bytes)))) [[unlikely]] result = kEfault;
  return result;
}

int MaliCsfPanthorFile::ioctl(uint32_t nr, ByteView argument) {
  if (nr >= kIoctlCount || argument.size() < kIoctlBytes[nr]) [[unlikely]] return kEinval;
  if (device_.state() == DeviceState::Off) [[unlikely]] return kEnodev;
  switch (nr) {
    case kDevQuery: return dev_query(argument);
    case kVmCreate: return vm_create(argument);
    case kVmDestroy: return vm_destroy(argument);
    case kVmBind: return vm_bind(argument);
    case kVmGetState: return vm_get_state(argument);
    case kBoCreate: return bo_create(argument);
    case kBoMmapOffset: return bo_mmap_offset(argument);
    case kGroupCreate: return group_create(argument);
    case kGroupDestroy: return group_destroy(argument);
    case kGroupSubmit: return group_submit(argument);
    case kGroupGetState: return group_get_state(argument);
    case kTilerHeapCreate: return heap_create(argument);
    case kTilerHeapDestroy: return heap_destroy(argument);
    case kBoSetLabel: return bo_set_label(argument);
    case kSetUserMmioOffset: return set_user_mmio_offset(argument);
    case kBoSync: return bo_sync(argument);
    case kBoQueryInfo: return bo_query_info(argument);
    default: break;
  }
  return kEinval;
}

// --- User copies.

int MaliCsfPanthorFile::read_array(uint32_t stride, uint32_t count, uint64_t address, uint32_t element, ByteBuffer& out) {
  out.clear();
  if (count == 0) return 0;
  if (stride < element) [[unlikely]] return kEinval;
  if (uint64_t{count} * stride > kMaxArrayBytes) [[unlikely]] return kEnomem;
  if (address > UINT64_MAX - uint64_t{count} * stride) [[unlikely]] return kEfault;
  if (!out.put_zeros(uint64_t{count} * element)) [[unlikely]] return kEnomem;
  ByteView all = out.writable_view();
  if (stride == element) return host_.copy_from_user(address, all) ? 0 : kEfault;
  uint8_t excess[kZeroChunk];
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t at = address + uint64_t{i} * stride;
    if (!host_.copy_from_user(at, all.subview(uint64_t{i} * element, element))) [[unlikely]] return kEfault;
    // A newer user structure: its extra fields must be zero (copy_struct_from_user).
    for (uint64_t done = element; done < stride;) {
      const uint64_t piece = stride - done < kZeroChunk ? stride - done : kZeroChunk;
      const ByteView chunk(excess, piece);
      if (!host_.copy_from_user(at + done, chunk)) [[unlikely]] return kEfault;
      for (uint8_t b : chunk)
        if (b != 0) [[unlikely]] return kE2big;
      done += piece;
    }
  }
  return 0;
}

int MaliCsfPanthorFile::read_syncs(ConstByteView obj_array, List<SyncOp>& out, uint32_t* first, uint32_t* count) {
  *first = static_cast<uint32_t>(out.count());
  *count = 0;
  ByteBuffer raw(allocator_);
  const int r = read_array(get32(obj_array, 0), get32(obj_array, 4), get64(obj_array, 8), kSyncOpBytes, raw);
  if (r != 0) [[unlikely]] return r;
  const uint32_t n = static_cast<uint32_t>(raw.size() / kSyncOpBytes);
  for (uint32_t i = 0; i < n; ++i) {
    const ConstByteView e = raw.view().subview(uint64_t{i} * kSyncOpBytes, kSyncOpBytes);
    SyncOp op;
    op.flags = get32(e, 0);
    op.handle = get32(e, 4);
    op.point = get64(e, 8);
    // panthor_check_sync_op.
    if ((op.flags & ~(kSyncHandleTypeMask | kSyncSignal)) != 0) [[unlikely]] return kEinval;
    const uint32_t type = op.flags & kSyncHandleTypeMask;
    if (type != kSyncHandleSyncobj && type != kSyncHandleTimeline) [[unlikely]] return kEinval;
    if (type == kSyncHandleSyncobj && op.point != 0) [[unlikely]] return kEinval;
    // A signal needs its syncobj now (the wait side is looked up when the dependencies are resolved).
    if (op.signal() && !host_.syncobj_exists(op.handle)) [[unlikely]] return kEinval;
    if (!out.push_back(op)) [[unlikely]] return kEnomem;
  }
  *count = n;
  return 0;
}

int MaliCsfPanthorFile::write_query(uint64_t pointer, uint32_t user_size, ConstByteView value) {
  if (user_size < value.size()) [[unlikely]] return kEinval;
  if (!host_.copy_to_user(pointer, value)) [[unlikely]] return kEfault;
  // A newer, larger user structure: the fields this driver does not know read as zero.
  static constexpr uint8_t kZeros[kZeroChunk] = {};
  for (uint64_t done = value.size(); done < user_size;) {
    const uint64_t piece = user_size - done < kZeroChunk ? user_size - done : kZeroChunk;
    if (pointer > UINT64_MAX - done || !host_.copy_to_user(pointer + done, ConstByteView(kZeros, piece))) [[unlikely]] return kEfault;
    done += piece;
  }
  return 0;
}

// --- DEV_QUERY.

int MaliCsfPanthorFile::dev_query(ByteView argument) {
  const uint32_t type = get32(argument, 0), size = get32(argument, 4);
  const uint64_t pointer = get64(argument, 8);
  static constexpr uint32_t kSizes[] = {kGpuInfoBytes, kCsifInfoBytes, kTimestampInfoBytes, kPrioritiesInfoBytes, kMmuInfoBytes};
  if (type >= sizeof(kSizes) / sizeof(kSizes[0])) [[unlikely]] return kEinval;
  if (pointer == 0) {
    put32(argument, 4, kSizes[type]);
    return 0;
  }
  uint8_t storage[kGpuInfoBytes] = {};
  const ByteView value(storage, kSizes[type]);
  switch (type) {
    case kQueryGpuInfo: {
      const GpuId& id = device_.id();
      const GpuInfo& info = device_.info();
      const uint32_t words[] = {id.raw32,           info.revidr,         info.csf_id,          info.l2_features,        info.tiler_features,
                                info.mem_features,  info.mmu_features,   info.thread_features, info.thread_max_threads, info.thread_max_workgroup_size,
                                info.thread_max_barrier_size, info.coherency_features};
      uint64_t at = 0;
      for (uint32_t w : words) {
        put32(value, at, w);
        at += 4;
      }
      for (uint32_t t : info.texture_features) {
        put32(value, at, t);
        at += 4;
      }
      put32(value, 64, info.as_present);
      put32(value, 68, device_.coherent() ? kCoherencyAceLite : kCoherencyNone);
      put64(value, 72, info.shader_present);
      put64(value, 80, info.l2_present);
      put64(value, 88, info.tiler_present);
      put32(value, 96, info.core_features);
      put64(value, 104, info.gpu_features);
      break;
    }
    case kQueryCsifInfo: {
      MaliCsfMcu* mcu = device_.mcu();
      if (!mcu) [[unlikely]] return kEnodev;
      const InterfaceLayout& layout = mcu->layout();
      const CsInterface& cs = layout.stream(0, 0);
      put32(value, 0, layout.group_num);
      put32(value, 4, layout.groups[0].stream_num);
      put32(value, 8, cs.work_registers());
      put32(value, 12, cs.scoreboards());
      put32(value, 16, kUnpreservedRegisters);
      break;
    }
    case kQueryTimestampInfo: return query_timestamp(pointer, size);
    case kQueryGroupPrioritiesInfo:
      // LOW and MEDIUM for everyone, HIGH and REALTIME with CAP_SYS_NICE or DRM master.
      value[0] = static_cast<uint8_t>(privileged_ ? 0xF : 0x3);
      break;
    case kQueryMmuInfo: put64(value, 0, kPageBytes | kBlockBytes); break;
    default: return kEinval;
  }
  return write_query(pointer, size, ConstByteView(value));
}

int MaliCsfPanthorFile::query_timestamp(uint64_t pointer, uint32_t size) {
  uint8_t storage[kTimestampInfoBytes] = {};
  const ByteView value(storage);
  // copy_struct_from_user: the caller's bytes (fewer: the rest zero; more: the excess must be zero).
  const uint32_t in = size < kTimestampInfoBytes ? size : kTimestampInfoBytes;
  if (in && !host_.copy_from_user(pointer, value.first(in))) [[unlikely]] return kEfault;
  uint8_t excess[kZeroChunk];
  for (uint64_t done = kTimestampInfoBytes; done < size;) {
    const uint64_t piece = size - done < kZeroChunk ? size - done : kZeroChunk;
    const ByteView chunk(excess, piece);
    if (pointer > UINT64_MAX - done || !host_.copy_from_user(pointer + done, chunk)) [[unlikely]] return kEfault;
    for (uint8_t b : chunk)
      if (b != 0) [[unlikely]] return kE2big;
    done += piece;
  }
  const uint32_t given = get32(value, 24);
  const uint32_t flags = given ? given : (kTimeGpu | kTimeGpuOffset | kTimeFrequency);
  const uint32_t cpu = flags & kTimeCpuMask;
  if (cpu != 0 && cpu != kTimeCpuMonotonic && cpu != kTimeCpuMonotonicRaw) [[unlikely]] return kEinval;
  if ((flags & ~kTimeValid) != 0) [[unlikely]] return kEinval;
  if (size < kTimestampInfoBytes) [[unlikely]] return kEinval;   // (PANTHOR_UOBJ_SET's minimum, checked before the GPU is woken)

  // The GPU is woken before the measured part, so a resume does not count in the duration.
  const Status woken = device_.wake();
  if (woken != Status::Ok) [[unlikely]] return errno_of(woken);
  CpuSample cpu_sample;
  cpu_sample.host = &host_;
  cpu_sample.wanted = cpu != 0;
  cpu_sample.raw = cpu == kTimeCpuMonotonicRaw;
  TimeRequest request;
  request.timestamp = (flags & kTimeGpu) != 0;
  request.offset = (flags & kTimeGpuOffset) != 0;
  request.cycles = (flags & kTimeCycleCount) != 0;
  request.between = &sample_cpu;
  request.context = &cpu_sample;
  const bool duration = (flags & kTimeDuration) != 0;
  const uint64_t started = duration ? host_.monotonic_ns(true) : 0;
  TimeSample sample;
  const Status s = device_.sample_time(request, &sample);
  const uint64_t ended = duration ? host_.monotonic_ns(true) : 0;
  if (s != Status::Ok) [[unlikely]] return errno_of(s);
  const uint64_t elapsed = ended - started;
  put64(value, 0, (flags & kTimeFrequency) ? device_.system_timer_hz() : 0);
  put64(value, 8, sample.timestamp);
  put64(value, 16, sample.offset);
  // (the flags field is left as the caller wrote it)
  put32(value, 28, elapsed > UINT32_MAX ? UINT32_MAX : elapsed);
  put64(value, 32, sample.cycles);
  put64(value, 40, cpu ? cpu_sample.ns / 1'000'000'000u : 0);
  put64(value, 48, cpu ? cpu_sample.ns % 1'000'000'000u : 0);
  return write_query(pointer, size, ConstByteView(value));
}

// --- VMs.

MaliCsfPanthorFile::Vm* MaliCsfPanthorFile::file_vm(uint32_t id) {
  if (id == 0 || id > kMaxFileVms) [[unlikely]] return nullptr;
  return vms_[id - 1].get();
}

uint32_t MaliCsfPanthorFile::device_vm(uint32_t vm_id) {
  kernel::ScopedMutex guard(mutex_);
  Vm* v = file_vm(vm_id);
  return v ? v->device : 0;
}

uint32_t MaliCsfPanthorFile::mapping_count(uint32_t vm_id) {
  kernel::ScopedMutex guard(mutex_);
  Vm* v = file_vm(vm_id);
  return v ? static_cast<uint32_t>(v->mappings.count()) : 0;
}

int MaliCsfPanthorFile::vm_create(ByteView argument) {
  if (get32(argument, 0) != 0) [[unlikely]] return kEinval;   // flags: MBZ
  const uint64_t requested = get64(argument, 8);
  kernel::ScopedMutex guard(mutex_);
  uint32_t index = kMaxFileVms;
  for (uint32_t i = 0; i < kMaxFileVms; ++i) {
    if (!vms_[i]) {
      index = i;
      break;
    }
  }
  if (index == kMaxFileVms) [[unlikely]] return kEbusy;
  UniquePointer<Vm> v = UniquePointer<Vm>::make(allocator_, allocator_);
  if (!v) [[unlikely]] return kEnomem;
  v->binds = SharedPointer<driver::FenceTimeline>::make(allocator_);
  if (!v->binds) [[unlikely]] return kEnomem;
  uint32_t id = 0;
  const Status s = device_.create_vm(requested, &id);
  if (s != Status::Ok) [[unlikely]] return errno_of(s);
  v->device = id;
  const MaliCsfVm* vm = device_.vm(id);
  vms_[index] = static_cast<UniquePointer<Vm>&&>(v);
  put32(argument, 4, index + 1);
  put64(argument, 8, vm ? vm->layout().kernel_start : 0);   // (9.3: VM_CREATE returns the start of the kernel range)
  return 0;
}

void MaliCsfPanthorFile::release_vm(uint32_t index) {
  Vm& v = *vms_[index];
  MaliCsfVm* vm = device_.vm(v.device);
  // Every mapping goes (panthor unmaps the whole range at VM_DESTROY); a BO whose TLB entries could not be flushed is kept (MmuStuck).
  for (Mapping& m : v.mappings) {
    if (!vm) break;
    const Status s = vm->unmap(m.va, m.size);
    if (s == Status::MmuStuck && m.bo) (void)stale_.push_back(m.bo);
  }
  v.mappings.clear();
  bool used = false;
  for (const Group& g : groups_) used |= g.device != 0 && g.device_vm == v.device;
  if (used || device_.destroy_vm(v.device) != Status::Ok) {
    // (a group still runs on it: the device VM goes with the file's last group of it)
    for (uint32_t& zombie : zombie_vms_) {
      if (zombie == 0) {
        zombie = v.device;
        break;
      }
    }
  }
  vms_[index] = UniquePointer<Vm>();
}

void MaliCsfPanthorFile::drop_device_vm_if_unused(uint32_t device_vm) {
  for (const Group& g : groups_)
    if (g.device != 0 && g.device_vm == device_vm) return;
  for (uint32_t& zombie : zombie_vms_) {
    if (zombie != device_vm) continue;
    if (device_.destroy_vm(zombie) == Status::Ok) zombie = 0;
    return;
  }
}

int MaliCsfPanthorFile::vm_destroy(ByteView argument) {
  const uint32_t id = get32(argument, 0);
  if (get32(argument, 4) != 0) [[unlikely]] return kEinval;
  kernel::ScopedMutex guard(mutex_);
  if (!file_vm(id)) [[unlikely]] return kEinval;
  release_vm(id - 1);
  return 0;
}

int MaliCsfPanthorFile::vm_get_state(ByteView argument) {
  kernel::ScopedMutex guard(mutex_);
  Vm* v = file_vm(get32(argument, 0));
  if (!v) [[unlikely]] return kEinval;
  put32(argument, 4, (v->unusable || device_.vm_unusable(v->device)) ? 1 : 0);
  return 0;
}

Status MaliCsfPanthorFile::sparse_page(uint64_t* bus) {
  if (!sparse_.valid() && !sparse_.allocate(allocator_, kBlockBytes, kBlockBytes)) [[unlikely]] return Status::OutOfMemory;
  *bus = sparse_.bus();
  return Status::Ok;
}

Status MaliCsfPanthorFile::map_range(MaliCsfVm& vm, const Mapping& m) {
  if (m.bo) return vm.map(m.va, m.bo->memory.bus() + m.bo_offset, m.size, m.flags);
  // MAP_SPARSE: every page of the range on the one dummy object, as 2 MiB blocks where the VA allows it.
  uint64_t dummy = 0;
  Status s = sparse_page(&dummy);
  if (s != Status::Ok) [[unlikely]] return s;
  const uint64_t end = m.va + m.size;
  for (uint64_t at = m.va; at < end;) {
    const bool block = (at & (kBlockBytes - 1)) == 0 && end - at >= kBlockBytes;
    const uint64_t bytes = block ? kBlockBytes : kPageBytes;
    s = vm.map(at, dummy + (block ? 0 : (at & (kBlockBytes - 1))), bytes, m.flags);
    if (s != Status::Ok) [[unlikely]] {
      if (at > m.va) (void)vm.unmap(m.va, at - m.va);
      return s;
    }
    at += bytes;
  }
  return Status::Ok;
}

int MaliCsfPanthorFile::bind_unmap(Vm& v, uint64_t va, uint64_t size) {
  MaliCsfVm* vm = device_.vm(v.device);
  if (!vm) [[unlikely]] return kEinval;
  const uint64_t end = va + size;
  int result = 0;
  uint64_t i = 0;
  while (i < v.mappings.count()) {
    const Mapping m = v.mappings[i];
    const uint64_t m_end = m.va + m.size;
    if (m.va >= end) break;
    if (m_end <= va) {
      ++i;
      continue;
    }
    const uint64_t low = m.va > va ? m.va : va, high = m_end < end ? m_end : end;
    Mapping head = m, tail = m;
    head.size = low - m.va;
    tail.va = high;
    tail.size = m_end - high;
    tail.bo_offset = m.bo_offset + (high - m.va);
    bool remap = false;
    Status s = vm->unmap(low, high - low);
    if (s == Status::InvalidArgument) {
      // The piece cuts a 2 MiB block: the whole mapping goes and what stays is mapped again.
      s = vm->unmap(m.va, m.size);
      remap = true;
    }
    if (s == Status::MmuStuck && m.bo) (void)stale_.push_back(m.bo);
    if (s != Status::Ok && s != Status::MmuStuck) [[unlikely]] return errno_of(s);   // (nothing of this mapping changed)
    if (s == Status::MmuStuck) result = errno_of(s);
    (void)v.mappings.remove_at(i);
    Mapping* pieces[2] = {&head, &tail};
    for (Mapping* piece : pieces) {
      if (piece->size == 0) continue;
      if (remap) {
        const Status r = map_range(*vm, *piece);
        if (r != Status::Ok) [[unlikely]] {
          // The page tables no longer hold what stays of the mapping: the VM can no longer be trusted (9.5 would fault on it).
          v.unusable = true;
          (void)device_.mark_vm_unusable(v.device);
          result = errno_of(r);
          continue;
        }
      }
      if (!v.mappings.insert(i, *piece)) [[unlikely]] {
        (void)vm->unmap(piece->va, piece->size);
        v.unusable = true;
        (void)device_.mark_vm_unusable(v.device);
        result = kEnomem;
        continue;
      }
      ++i;
    }
  }
  return result;
}

int MaliCsfPanthorFile::bind_map(Vm& v, const BindOp& op) {
  MaliCsfVm* vm = device_.vm(v.device);
  if (!vm) [[unlikely]] return kEinval;
  if (v.unusable || device_.vm_unusable(v.device)) [[unlikely]] return kEinval;
  Mapping m;
  m.va = op.va;
  m.size = op.size;
  m.bo_offset = op.bo_offset;
  m.flags = ((op.flags & kBindMapReadOnly) ? kMapReadOnly : 0) | ((op.flags & kBindMapNoExec) ? kMapNoExec : 0) |
            ((op.flags & kBindMapUncached) ? kMapUncached : 0);
  if ((op.flags & kBindMapSparse) == 0) {
    m.bo = bo(op.bo_handle);
    if (!m.bo || op.bo_offset > m.bo->memory.size() || op.size > m.bo->memory.size() - op.bo_offset) [[unlikely]] return kEinval;
    if (m.bo->exclusive_vm != 0 && vms_[m.bo->exclusive_vm - 1].get() != &v) [[unlikely]] return kEinval;
  }
  // A map over existing mappings replaces them (drm_gpuvm's split and merge): the old ones go first.
  const int r = bind_unmap(v, op.va, op.size);
  if (r != 0) [[unlikely]] return r;
  if (!v.mappings.reserve(v.mappings.count() + 1)) [[unlikely]] return kEnomem;
  const Status s = map_range(*vm, m);
  if (s != Status::Ok) [[unlikely]] return errno_of(s);
  uint64_t at = 0;
  while (at < v.mappings.count() && v.mappings[at].va < m.va) ++at;
  (void)v.mappings.insert(at, m);   // (room was reserved)
  return 0;
}

int MaliCsfPanthorFile::vm_bind(ByteView argument) {
  const uint32_t vm_id = get32(argument, 0), flags = get32(argument, 4);
  if ((flags & ~kBindAsync) != 0) [[unlikely]] return kEinval;
  const bool async = (flags & kBindAsync) != 0;
  const ConstByteView ops_array = ConstByteView(argument).subview(8, 16);
  ByteBuffer raw(allocator_);
  int r = read_array(get32(ops_array, 0), get32(ops_array, 4), get64(ops_array, 8), kVmBindOpBytes, raw);
  if (r != 0) [[unlikely]] return r;
  const uint32_t count = static_cast<uint32_t>(raw.size() / kVmBindOpBytes);
  List<BindOp> ops(allocator_);
  List<SyncOp> syncs(allocator_);
  if (!ops.reserve(count)) [[unlikely]] return kEnomem;
  uint64_t user_end = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    Vm* v = file_vm(vm_id);
    if (!v) [[unlikely]] return kEinval;
    const MaliCsfVm* vm = device_.vm(v->device);
    if (!vm) [[unlikely]] return kEinval;
    user_end = vm->layout().user;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const ConstByteView e = raw.view().subview(uint64_t{i} * kVmBindOpBytes, kVmBindOpBytes);
    BindOp op;
    op.flags = get32(e, 0);
    op.bo_handle = get32(e, 4);
    op.bo_offset = get64(e, 8);
    op.va = get64(e, 16);
    op.size = get64(e, 24);
    r = read_syncs(e.subview(32, 16), syncs, &op.sync_first, &op.sync_count);
    if (r != 0) [[unlikely]] return r;
    if (!async && op.sync_count != 0) [[unlikely]] return kEinval;
    const uint32_t type = op.flags & kBindTypeMask;
    const uint32_t extra = op.flags & ~kBindTypeMask;
    const bool range_ok = op.size != 0 && page_aligned(op.va) && page_aligned(op.size) && op.va <= user_end && op.size <= user_end - op.va;
    if (type == kBindTypeMap) {
      if ((extra & ~(kBindMapReadOnly | kBindMapNoExec | kBindMapUncached | kBindMapSparse)) != 0 || !range_ok || !page_aligned(op.bo_offset))
        [[unlikely]] return kEinval;
      if ((extra & kBindMapSparse) && (op.bo_handle != 0 || op.bo_offset != 0 || (extra & kBindMapNoExec) == 0)) [[unlikely]] return kEinval;
      if ((extra & kBindMapSparse) == 0) {
        kernel::ScopedMutex guard(mutex_);
        SharedPointer<Bo> b = bo(op.bo_handle);
        if (!b || op.bo_offset > b->memory.size() || op.size > b->memory.size() - op.bo_offset) [[unlikely]] return kEinval;
        if (b->exclusive_vm != 0 && b->exclusive_vm != vm_id) [[unlikely]] return kEinval;
      }
    } else if (type == kBindTypeUnmap) {
      if (extra != 0 || op.bo_handle != 0 || op.bo_offset != 0 || !range_ok) [[unlikely]] return kEinval;
    } else if (type == kBindTypeSyncOnly) {
      if (!async || op.sync_count == 0 || extra != 0 || op.bo_handle != 0 || op.bo_offset != 0 || op.va != 0 || op.size != 0) [[unlikely]]
        return kEinval;
    } else [[unlikely]] {
      return kEinval;
    }
    (void)ops.push_back(op);   // (reserved)
  }
  driver::ITimeSource* time = device_.time();
  for (const BindOp& op : ops) {
    const ArrayView<const SyncOp> op_syncs = syncs.view().subview(op.sync_first, op.sync_count);
    if (async) {
      // The dependencies first (the VM queue of panthor runs a bind once they signalled).
      List<Dependency> deps(allocator_);
      for (const SyncOp& sync : op_syncs) {
        if (sync.signal()) continue;
        Dependency d;
        r = host_.syncobj_find_fence(sync.handle, sync.point, &d.fence);
        if (r != 0) [[unlikely]] return r;
        if (!deps.push_back(d)) [[unlikely]] return kEnomem;
      }
      r = wait_dependencies(deps.view(), ArrayView<const PanthorFence>(), time->now_us() + kDependencyTimeoutUs);
      if (r != 0) [[unlikely]] return r;
    }
    const uint32_t type = op.flags & kBindTypeMask;
    int result = 0;
    SharedPointer<driver::FenceTimeline> binds;
    {
      kernel::ScopedMutex guard(mutex_);
      Vm* v = file_vm(vm_id);
      if (!v) [[unlikely]] return kEinval;   // (destroyed meanwhile)
      binds = v->binds;
      if (type == kBindTypeMap) result = bind_map(*v, op);
      else if (type == kBindTypeUnmap) result = bind_unmap(*v, op.va, op.size);
      if (result != 0 && async) {
        v->unusable = true;
        (void)device_.mark_vm_unusable(v->device);
      }
    }
    if (!async) {
      if (result != 0) [[unlikely]] return result;
      continue;
    }
    PanthorFence fence;
    fence.timeline = binds;
    fence.value = binds->create();
    binds->signal(fence.value, result != 0);
    r = signal_syncs(op_syncs, fence);
    if (r != 0) [[unlikely]] return r;
  }
  return 0;
}

// --- BOs.

SharedPointer<MaliCsfPanthorFile::Bo> MaliCsfPanthorFile::bo(uint32_t handle) {
  if (handle == 0 || handle > bos_.count()) [[unlikely]] return SharedPointer<Bo>();
  return bos_[handle - 1];
}

uint64_t MaliCsfPanthorFile::bo_bus_address(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Bo> b = bo(handle);
  return b ? b->memory.bus() : 0;
}

uint32_t MaliCsfPanthorFile::bo_count() {
  kernel::ScopedMutex guard(mutex_);
  uint32_t n = 0;
  for (const SharedPointer<Bo>& b : bos_) n += b ? 1u : 0u;
  return n;
}

int MaliCsfPanthorFile::bo_create(ByteView argument) {
  const uint64_t size = get64(argument, 0);
  const uint32_t flags = get32(argument, 8), exclusive = get32(argument, 12);
  if (get32(argument, 20) != 0 || size == 0 || (flags & ~(kBoNoMmap | kBoWbMmap)) != 0) [[unlikely]] return kEinval;
  if (size > UINT64_MAX - (kPageBytes - 1)) [[unlikely]] return kEinval;
  const uint64_t rounded = (size + kPageBytes - 1) & ~(kPageBytes - 1);
  kernel::ScopedMutex guard(mutex_);
  if (exclusive != 0 && !file_vm(exclusive)) [[unlikely]] return kEinval;
  SharedPointer<Bo> b = SharedPointer<Bo>::make(allocator_, allocator_);
  if (!b) [[unlikely]] return kEnomem;
  if (!b->memory.allocate(allocator_, rounded, kPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] return kEnomem;
  b->memory.clean();   // (the zeroes reach memory before the GPU reads it)
  b->flags = flags;
  b->exclusive_vm = exclusive;
  uint64_t slot = bos_.count();
  for (uint64_t i = 0; i < bos_.count(); ++i) {
    if (!bos_[i]) {
      slot = i;
      break;
    }
  }
  if (slot >= UINT32_MAX) [[unlikely]] return kEnomem;
  if (slot == bos_.count()) {
    if (!bos_.push_back(b)) [[unlikely]] return kEnomem;
  } else {
    bos_[slot] = b;
  }
  put64(argument, 0, rounded);
  put32(argument, 16, slot + 1);
  return 0;
}

int MaliCsfPanthorFile::close_bo(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  if (!bo(handle)) [[unlikely]] return kEinval;
  bos_[handle - 1] = SharedPointer<Bo>();
  return 0;
}

int MaliCsfPanthorFile::bo_mmap_offset(ByteView argument) {
  if (get32(argument, 4) != 0) [[unlikely]] return kEinval;
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Bo> b = bo(get32(argument, 0));
  if (!b) [[unlikely]] return kEnoent;
  if (b->flags & kBoNoMmap) [[unlikely]] return kEperm;
  if (b->mmap_offset == 0) {
    // (below the 32-bit user MMIO offset, so neither MMIO offset can ever fall inside a BO)
    if (b->memory.size() > kUserMmioOffset32 - next_mmap_offset_) [[unlikely]] return kEnospc;
    b->mmap_offset = next_mmap_offset_;
    next_mmap_offset_ += b->memory.size();
  }
  put64(argument, 8, b->mmap_offset);
  return 0;
}

int MaliCsfPanthorFile::mmap_target(uint64_t offset, uint64_t bytes, bool writable, PanthorMmapTarget* out) {
  *out = PanthorMmapTarget{};
  if (bytes == 0 || !page_aligned(offset) || !page_aligned(bytes)) [[unlikely]] return kEinval;
  kernel::ScopedMutex guard(mutex_);
  if (offset == user_mmio_offset_) {
    if (bytes != kPageBytes || writable) [[unlikely]] return kEinval;
    UserMmioPage page;
    const Status s = device_.user_mmio_page(&page);
    if (s != Status::Ok) [[unlikely]] return errno_of(s);
    out->physical = page.physical;
    out->bytes = kPageBytes;
    out->device_memory = page.device_memory;
    out->read_only = true;
    out->user_mmio = true;
    return 0;
  }
  for (const SharedPointer<Bo>& b : bos_) {
    if (!b || b->mmap_offset == 0 || offset < b->mmap_offset || offset - b->mmap_offset >= b->memory.size()) continue;
    const uint64_t delta = offset - b->mmap_offset;
    if (bytes > b->memory.size() - delta) [[unlikely]] return kEinval;
    out->physical = b->memory.bus() + delta;
    out->bytes = bytes;
    out->write_back = device_.coherent() || (b->flags & kBoWbMmap) != 0;
    return 0;
  }
  return kEinval;
}

int MaliCsfPanthorFile::bo_set_label(ByteView argument) {
  if (get32(argument, 4) != 0) [[unlikely]] return kEinval;
  const uint64_t pointer = get64(argument, 8);
  ByteBuffer label(allocator_);
  if (pointer != 0) {
    // strndup_user(label, 4096): read up to the NUL, in pieces that never cross a 64-byte boundary (so never into a page past the string).
    uint8_t chunk[kZeroChunk];
    bool ended = false;
    uint64_t at = pointer;
    while (!ended) {
      if (label.size() >= kMaxLabelBytes) [[unlikely]] return kEinval;
      const uint64_t piece = kZeroChunk - (at & (kZeroChunk - 1));
      const uint64_t take = piece < kMaxLabelBytes - label.size() ? piece : kMaxLabelBytes - label.size();
      const ByteView view(chunk, take);
      if (at > UINT64_MAX - take || !host_.copy_from_user(at, view)) [[unlikely]] return kEfault;
      uint64_t used = take;
      for (uint64_t i = 0; i < take; ++i) {
        if (view[i] == 0) {
          used = i;
          ended = true;
          break;
        }
      }
      if (!label.append(ConstByteView(view.first(used)))) [[unlikely]] return kEnomem;
      at += take;
    }
  }
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Bo> b = bo(get32(argument, 0));
  if (!b) [[unlikely]] return kEnoent;
  b->label.clear();
  if (!b->label.append(label.view())) [[unlikely]] return kEnomem;
  return 0;
}

int MaliCsfPanthorFile::bo_sync(ByteView argument) {
  ByteBuffer raw(allocator_);
  int r = read_array(get32(argument, 0), get32(argument, 4), get64(argument, 8), kBoSyncOpBytes, raw);
  if (r != 0) [[unlikely]] return r;
  const uint32_t count = static_cast<uint32_t>(raw.size() / kBoSyncOpBytes);
  kernel::ScopedMutex guard(mutex_);
  // Every operation is checked before any cache is touched.
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint32_t i = 0; i < count; ++i) {
      const ConstByteView e = raw.view().subview(uint64_t{i} * kBoSyncOpBytes, kBoSyncOpBytes);
      SharedPointer<Bo> b = bo(get32(e, 0));
      const uint32_t type = get32(e, 4);
      const uint64_t offset = get64(e, 8), size = get64(e, 16);
      if (!b) [[unlikely]] return kEnoent;
      if (type != kBoSyncFlush && type != kBoSyncFlushInvalidate) [[unlikely]] return kEinval;
      if (offset > b->memory.size() || size > b->memory.size() - offset) [[unlikely]] return kEinval;
      if (pass == 0 || size == 0) continue;
      // Rounded out to whole cache lines (the BO is page aligned, so the lines stay inside it).
      const uint64_t first = cache_line_round_down(offset);
      const uint64_t last = cache_line_round_up(offset + size);
      const ConstByteView range = ConstByteView(b->memory.view()).subview(first, last - first);
      if (type == kBoSyncFlush) driver::dma_clean(range);
      else driver::dma_invalidate(range);   // (write back and drop: the same line operation on every architecture here)
    }
  }
  return 0;
}

int MaliCsfPanthorFile::bo_query_info(ByteView argument) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Bo> b = bo(get32(argument, 0));
  if (!b) [[unlikely]] return kEnoent;
  put32(argument, 4, 0);   // extra_flags: this unit imports no foreign buffers
  put32(argument, 8, b->flags);
  put32(argument, 12, 0);
  return 0;
}

int MaliCsfPanthorFile::set_user_mmio_offset(ByteView argument) {
  const uint64_t offset = get64(argument, 0);
  if (offset != kUserMmioOffset32 && offset != kUserMmioOffset64) [[unlikely]] return kEinval;
  kernel::ScopedMutex guard(mutex_);
  user_mmio_offset_ = offset;
  return 0;
}

// --- Groups.

uint32_t MaliCsfPanthorFile::device_group(uint32_t group_handle) {
  kernel::ScopedMutex guard(mutex_);
  if (group_handle == 0 || group_handle > kMaxFileGroups) [[unlikely]] return 0;
  return groups_[group_handle - 1].device;
}

int MaliCsfPanthorFile::group_create(ByteView argument) {
  const uint32_t priority = get8(argument, 19);
  if (get32(argument, 20) != 0) [[unlikely]] return kEinval;
  if (priority > static_cast<uint32_t>(GroupPriority::Realtime)) [[unlikely]] return kEinval;
  if (priority > static_cast<uint32_t>(GroupPriority::Medium) && !privileged_) [[unlikely]] return kEacces;
  ByteBuffer raw(allocator_);
  const int r = read_array(get32(argument, 0), get32(argument, 4), get64(argument, 8), kQueueCreateBytes, raw);
  if (r != 0) [[unlikely]] return r;
  const uint32_t count = static_cast<uint32_t>(raw.size() / kQueueCreateBytes);
  if (count == 0 || count > kMaxCsSlots) [[unlikely]] return kEinval;
  DeviceQueue queues[kMaxCsSlots];
  for (uint32_t i = 0; i < count; ++i) {
    const ConstByteView e = raw.view().subview(uint64_t{i} * kQueueCreateBytes, kQueueCreateBytes);
    if (get8(e, 1) != 0 || get8(e, 2) != 0 || get8(e, 3) != 0) [[unlikely]] return kEinval;
    queues[i].priority = get8(e, 0);
    queues[i].ring_bytes = get32(e, 4);
  }
  kernel::ScopedMutex guard(mutex_);
  Vm* v = file_vm(get32(argument, 48));
  if (!v) [[unlikely]] return kEinval;
  uint32_t index = kMaxFileGroups;
  for (uint32_t i = 0; i < kMaxFileGroups; ++i) {
    if (groups_[i].device == 0) {
      index = i;
      break;
    }
  }
  if (index == kMaxFileGroups) [[unlikely]] return kEbusy;
  DeviceGroup group;
  group.vm = v->device;
  group.priority = static_cast<GroupPriority>(priority);
  group.max_compute_cores = get8(argument, 16);
  group.max_fragment_cores = get8(argument, 17);
  group.max_tiler_cores = get8(argument, 18);
  group.compute_core_mask = get64(argument, 24);
  group.fragment_core_mask = get64(argument, 32);
  group.tiler_core_mask = get64(argument, 40);
  group.queues = ArrayView<const DeviceQueue>(queues, count);
  uint32_t handle = 0;
  const Status s = device_.create_group(group, &handle);
  if (s != Status::Ok) [[unlikely]] return errno_of(s);
  groups_[index].device = handle;
  groups_[index].device_vm = v->device;
  groups_[index].queue_count = count;
  put32(argument, 52, index + 1);
  return 0;
}

int MaliCsfPanthorFile::group_destroy(ByteView argument) {
  const uint32_t handle = get32(argument, 0);
  if (get32(argument, 4) != 0) [[unlikely]] return kEinval;
  kernel::ScopedMutex guard(mutex_);
  if (handle == 0 || handle > kMaxFileGroups || groups_[handle - 1].device == 0) [[unlikely]] return kEinval;
  Group& g = groups_[handle - 1];
  const Status s = device_.destroy_group(g.device);
  if (s != Status::Ok) [[unlikely]] return errno_of(s);
  const uint32_t vm = g.device_vm;
  g = Group{};
  drop_device_vm_if_unused(vm);
  return 0;
}

int MaliCsfPanthorFile::group_get_state(ByteView argument) {
  const uint32_t handle = get32(argument, 0);
  if (get32(argument, 12) != 0) [[unlikely]] return kEinval;
  uint32_t device = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    if (handle == 0 || handle > kMaxFileGroups || groups_[handle - 1].device == 0) [[unlikely]] return kEinval;
    device = groups_[handle - 1].device;
  }
  MaliCsfScheduler* scheduler = device_.scheduler();
  if (!scheduler) [[unlikely]] return kEnodev;
  uint32_t state = 0, fatal = 0;
  const Status s = scheduler->group_state(device, &state, &fatal);
  if (s != Status::Ok) [[unlikely]] return errno_of(s);
  put32(argument, 4, state);
  put32(argument, 8, fatal);
  return 0;
}

int MaliCsfPanthorFile::wait_dependencies(ArrayView<const Dependency> dependencies, ArrayView<const PanthorFence> jobs, uint64_t deadline) {
  driver::ITimeSource* time = device_.time();
  for (const Dependency& d : dependencies) {
    const PanthorFence* fence = &d.fence;
    if (d.job >= 0) {
      fence = jobs.try_at(static_cast<uint64_t>(d.job));
      if (!fence) [[unlikely]] return kEinval;
    }
    if (!fence->timeline || fence->timeline->finished(fence->value)) continue;
    const uint64_t now = time->now_us();
    if (now >= deadline) [[unlikely]] return kEtimedout;
    if (fence->timeline->wait(fence->value, deadline - now) == driver::FenceStatus::TimedOut) [[unlikely]] return kEtimedout;
  }
  return 0;
}

int MaliCsfPanthorFile::signal_syncs(ArrayView<const SyncOp> syncs, const PanthorFence& fence) {
  for (const SyncOp& sync : syncs) {
    if (!sync.signal()) continue;
    const int r = host_.syncobj_signal(sync.handle, sync.point, fence);
    if (r != 0) [[unlikely]] return r;
  }
  return 0;
}

int MaliCsfPanthorFile::group_submit(ByteView argument) {
  const uint32_t handle = get32(argument, 0);
  if (get32(argument, 4) != 0) [[unlikely]] return kEinval;
  Group group;
  {
    kernel::ScopedMutex guard(mutex_);
    if (handle == 0 || handle > kMaxFileGroups || groups_[handle - 1].device == 0) [[unlikely]] return kEinval;
    group = groups_[handle - 1];
  }
  const ConstByteView submits = ConstByteView(argument).subview(8, 16);
  ByteBuffer raw(allocator_);
  int r = read_array(get32(submits, 0), get32(submits, 4), get64(submits, 8), kQueueSubmitBytes, raw);
  if (r != 0) [[unlikely]] return r;
  const uint32_t count = static_cast<uint32_t>(raw.size() / kQueueSubmitBytes);
  List<Job> jobs(allocator_);
  List<SyncOp> syncs(allocator_);
  if (!jobs.reserve(count)) [[unlikely]] return kEnomem;
  for (uint32_t i = 0; i < count; ++i) {
    const ConstByteView e = raw.view().subview(uint64_t{i} * kQueueSubmitBytes, kQueueSubmitBytes);
    Job job;
    job.queue = get32(e, 0);
    job.stream_size = get32(e, 4);
    job.stream_addr = get64(e, 8);
    job.latest_flush = get32(e, 16);
    if (get32(e, 20) != 0 || job.queue >= group.queue_count) [[unlikely]] return kEinval;
    if ((job.stream_size & 7) != 0 || (job.stream_addr & 63) != 0 || ((job.stream_size == 0) != (job.stream_addr == 0))) [[unlikely]] return kEinval;
    r = read_syncs(e.subview(24, 16), syncs, &job.sync_first, &job.sync_count);
    if (r != 0) [[unlikely]] return r;
    (void)jobs.push_back(job);   // (reserved)
  }
  // The dependencies of every job, before anything is queued: a wait on a point an earlier job of this submit signals depends on that job;
  // any other is the syncobj's fence now (a missing one fails the whole call).
  List<Dependency> deps(allocator_);
  List<uint32_t> dep_first(allocator_);
  if (!dep_first.reserve(uint64_t{count} + 1)) [[unlikely]] return kEnomem;
  for (uint32_t i = 0; i < count; ++i) {
    (void)dep_first.push_back(static_cast<uint32_t>(deps.count()));
    for (const SyncOp& wait : syncs.view().subview(jobs[i].sync_first, jobs[i].sync_count)) {
      if (wait.signal()) continue;
      Dependency d;
      for (uint32_t j = i; j-- > 0 && d.job < 0;) {
        for (const SyncOp& s : syncs.view().subview(jobs[j].sync_first, jobs[j].sync_count)) {
          if (s.signal() && s.handle == wait.handle && s.point == wait.point) {
            d.job = static_cast<int32_t>(j);
            break;
          }
        }
      }
      if (d.job < 0) {
        r = host_.syncobj_find_fence(wait.handle, wait.point, &d.fence);
        if (r != 0) [[unlikely]] return r;
      }
      if (!deps.push_back(d)) [[unlikely]] return kEnomem;
    }
  }
  (void)dep_first.push_back(static_cast<uint32_t>(deps.count()));

  MaliCsfScheduler* scheduler = device_.scheduler();
  if (!scheduler) [[unlikely]] return kEnodev;
  driver::ITimeSource* time = device_.time();
  List<PanthorFence> fences(allocator_);
  if (!fences.reserve(count)) [[unlikely]] return kEnomem;
  int result = 0;
  for (uint32_t i = 0; i < count && result == 0; ++i) {
    const Job& job = jobs[i];
    const uint64_t deadline = time->now_us() + kDependencyTimeoutUs;
    result = wait_dependencies(deps.view().subview(dep_first[i], dep_first[i + 1] - dep_first[i]), fences.view(), deadline);
    if (result != 0) [[unlikely]] break;
    SharedPointer<driver::FenceTimeline> timeline = scheduler->timeline(group.device, job.queue);
    if (!timeline) [[unlikely]] {
      result = kEinval;   // (the group was destroyed meanwhile)
      break;
    }
    SubmitRequest request;
    request.stream_addr = job.stream_addr;
    request.stream_size = job.stream_size;
    request.latest_flush = job.latest_flush;
    SubmitResult submitted;
    Status s = device_.submit(group.device, job.queue, request, &submitted);
    while (s == Status::Busy) {
      // A full ring (or too many jobs in flight): the queue's oldest job has to finish first.
      const uint64_t now = time->now_us();
      if (now >= deadline || timeline->wait(timeline->last_signalled() + 1, deadline - now) == driver::FenceStatus::TimedOut) [[unlikely]] {
        s = Status::Timeout;
        break;
      }
      s = device_.submit(group.device, job.queue, request, &submitted);
    }
    if (s != Status::Ok) [[unlikely]] {
      result = s == Status::Lost ? kEcanceled : errno_of(s);
      break;
    }
    PanthorFence fence;
    fence.timeline = timeline;
    fence.value = submitted.fence;
    (void)fences.push_back(fence);   // (reserved)
  }
  // The signals of every job that was queued (also when a later one failed).
  for (uint64_t i = 0; i < fences.count(); ++i) {
    const int s = signal_syncs(syncs.view().subview(jobs[i].sync_first, jobs[i].sync_count), fences[i]);
    if (s != 0 && result == 0) [[unlikely]] result = s;
  }
  return result;
}

// --- Tiler heaps.

int MaliCsfPanthorFile::heap_create(ByteView argument) {
  const uint32_t vm_id = get32(argument, 0);
  HeapCreate request;
  request.initial_chunk_count = get32(argument, 4);
  request.chunk_size = get32(argument, 8);
  request.max_chunks = get32(argument, 12);
  request.target_in_flight = get32(argument, 16);
  kernel::ScopedMutex guard(mutex_);
  Vm* v = file_vm(vm_id);
  if (!v) [[unlikely]] return kEinval;
  HeapInfo info;
  const Status s = device_.create_heap(v->device, request, &info);
  if (s != Status::Ok) [[unlikely]] return errno_of(s);
  if (info.id > 0xFFFF) [[unlikely]] {
    (void)device_.destroy_heap(v->device, info.id);
    return kEnomem;
  }
  put32(argument, 20, vm_id << 16 | info.id);
  put64(argument, 24, info.context_va);
  put64(argument, 32, info.first_chunk_va);
  return 0;
}

int MaliCsfPanthorFile::heap_destroy(ByteView argument) {
  const uint32_t handle = get32(argument, 0);
  if (get32(argument, 4) != 0) [[unlikely]] return kEinval;
  kernel::ScopedMutex guard(mutex_);
  Vm* v = file_vm(handle >> 16);
  if (!v) [[unlikely]] return kEinval;
  const Status s = device_.destroy_heap(v->device, handle & 0xFFFF);
  return errno_of(s);
}

}  // namespace hardware::mali_csf
