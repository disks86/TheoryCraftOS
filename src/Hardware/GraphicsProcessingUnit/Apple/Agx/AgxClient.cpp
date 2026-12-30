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

#include "AgxClient.hpp"
#include "AgxSubmit.hpp"
#include "AgxVm.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

namespace {

constexpr uint64_t kFourGiB = 1ull << 32;

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
constexpr uint64_t page_round(uint64_t bytes) { return align_up(bytes, uapi::kPageBytes); }
// The smallest power of two at or above `value` (value nonzero and at most 2^63).
constexpr uint64_t next_pow2(uint64_t value) { return value <= 1 ? 1 : uint64_t{1} << (64 - __builtin_clzll(value - 1)); }
// The largest power of two at or below `value` (nonzero).
constexpr uint64_t floor_pow2(uint64_t value) { return uint64_t{1} << (63 - __builtin_clzll(value)); }

// The process memory an ioctl sees: the few buffers of the one call, at made-up addresses. Anything else faults, as an unmapped user pointer
// would.
class CallMemory final : public IAgxUserMemory {
 public:
  static constexpr uint64_t kBase = 0x10000000000ull;   // far from 0: a zero or small pointer is never one of these
  static constexpr uint64_t kSpacing = 1ull << 32;
  static constexpr uint32_t kRegions = 3;

  // The address the ioctl gets for a buffer it may write (GET_PARAMS) or only read (VM_BIND's operations, SUBMIT's syncs and commands).
  uint64_t add(ByteView bytes) {
    regions_[count_].read = bytes;
    regions_[count_].write = bytes;
    return kBase + kSpacing * count_++;
  }
  uint64_t add(ConstByteView bytes) {
    regions_[count_].read = bytes;
    return kBase + kSpacing * count_++;
  }
  Status read(uint64_t address, ByteView out) override {
    const Region* region = find(address, out.size());
    if (region == nullptr) [[unlikely]] return Status::Fault;
    (void)out.copy_from(region->read.subview(address_offset(address), out.size()));
    return Status::Ok;
  }
  Status write(uint64_t address, ConstByteView in) override {
    const Region* region = find(address, in.size());
    if (region == nullptr || region->write.size() == 0) [[unlikely]] return Status::Fault;
    (void)region->write.subview(address_offset(address), in.size()).copy_from(in);
    return Status::Ok;
  }

 private:
  struct Region {
    ConstByteView read;
    ByteView write;   // empty for a read-only region
  };
  static uint64_t address_offset(uint64_t address) { return (address - kBase) % kSpacing; }
  const Region* find(uint64_t address, uint64_t bytes) const {
    if (address < kBase) [[unlikely]] return nullptr;
    const uint64_t index = (address - kBase) / kSpacing, offset = address_offset(address);
    if (index >= count_) [[unlikely]] return nullptr;
    const Region& region = regions_[index];
    if (offset > region.read.size() || bytes > region.read.size() - offset) [[unlikely]] return nullptr;
    return &region;
  }
  Region regions_[kRegions];
  uint32_t count_ = 0;
};

// Walks the pages of `gem` that hold [offset, offset + bytes), calling visit(page view, position in the request).
template <class Visit>
Status for_pages(const AgxGemObject& gem, uint64_t offset, uint64_t bytes, Visit&& visit) {
  if (offset > gem.size() || bytes > gem.size() - offset) [[unlikely]] return Status::Range;
  uint64_t done = 0;
  while (done < bytes) {
    const uint64_t at = offset + done;
    const ByteView page = gem.page(at / uapi::kPageBytes);
    const uint64_t within = at % uapi::kPageBytes;
    if (page.size() != uapi::kPageBytes) [[unlikely]] return Status::Range;
    const uint64_t take = bytes - done < uapi::kPageBytes - within ? bytes - done : uapi::kPageBytes - within;
    visit(page.subview(within, take), done);
    done += take;
  }
  return Status::Ok;
}

}  // namespace

Status agx_address_plan(uint64_t vm_start, uint64_t vm_end, uint64_t kernel_min_size, AgxAddressPlan* out) {
  *out = AgxAddressPlan();
  AgxAddressPlan p;
  if (vm_end <= vm_start || vm_start > p.zero_page || (vm_end & (uapi::kPageBytes - 1)) != 0) [[unlikely]] return Status::Invalid;
  const uint64_t low = vm_start > p.printf_buffer + uapi::kPageBytes ? vm_start : p.printf_buffer + uapi::kPageBytes;
  if (low > UINT64_MAX - kFourGiB) [[unlikely]] return Status::Invalid;
  p.usc_base = align_up(low, kFourGiB);
  const uint64_t kernel_bytes = kernel_min_size > client::kKernelRangeMin ? kernel_min_size : client::kKernelRangeMin;
  if (kernel_bytes > vm_end - vm_start) [[unlikely]] return Status::Invalid;
  p.kernel_end = vm_end;
  p.kernel_start = (vm_end - kernel_bytes) & ~(uapi::kPageBytes - 1);
  const uint64_t s = p.usc_base + p.usc_bytes;
  if (p.kernel_start <= s) [[unlikely]] return Status::Invalid;
  const uint64_t n = p.kernel_start - s;
  if (s > (1ull << 62)) [[unlikely]] return Status::Invalid;
  p.user_start = next_pow2(s);
  p.user_bytes = floor_pow2(n) / 2;
  if (p.user_bytes == p.user_start) p.user_bytes /= 2;
  p.sparse_ro_offset = p.user_bytes;
  // The heap and its read-only mirror (each address with the user_bytes bit set) must lie below the kernel range.
  if (p.user_bytes < uapi::kPageBytes || p.user_start > p.kernel_start || 2 * p.user_bytes > p.kernel_start - p.user_start) [[unlikely]] {
    return Status::Invalid;
  }
  *out = p;
  return Status::Ok;
}

Status agx_decode_params_global(ConstByteView bytes, AgxParamsGlobal* out) {
  *out = AgxParamsGlobal();
  if (bytes.size() < uapi::kParamsGlobalBytes) [[unlikely]] return Status::Invalid;
  ByteReader r(bytes);
  AgxParamsGlobal p;
  p.features = r.le64();
  p.gpu_generation = r.le32();
  p.gpu_variant = r.le32();
  p.gpu_revision = r.le32();
  p.chip_id = r.le32();
  p.num_dies = r.le32();
  p.num_clusters_total = r.le32();
  p.num_cores_per_cluster = r.le32();
  p.max_frequency_khz = r.le32();
  for (uint64_t& mask : p.core_masks) mask = r.le64();
  p.vm_start = r.le64();
  p.vm_end = r.le64();
  p.vm_kernel_min_size = r.le64();
  p.max_commands_per_submission = r.le32();
  p.max_attachments = r.le32();
  p.command_timestamp_frequency_hz = r.le64();
  if (!r.ok()) [[unlikely]] return Status::Invalid;
  *out = p;
  return Status::Ok;
}

Status agx_gem_write(const AgxGemObject& gem, uint64_t offset, ConstByteView in) {
  return for_pages(gem, offset, in.size(), [&](ByteView page, uint64_t at) { (void)page.copy_from(in.subview(at, page.size())); });
}

Status agx_gem_read(const AgxGemObject& gem, uint64_t offset, ByteView out) {
  return for_pages(gem, offset, out.size(), [&](ByteView page, uint64_t at) { (void)out.subview(at, page.size()).copy_from(page); });
}

Status agx_gem_fill(const AgxGemObject& gem, uint64_t offset, uint64_t bytes, uint8_t value) {
  return for_pages(gem, offset, bytes, [&](ByteView page, uint64_t) { page.fill(value); });
}

// --- AgxClient

AgxClient::AgxClient(allocators::IAllocator& allocator, AgxDevice& device) : allocator_(allocator), device_(device) {}

Status AgxClient::ioctl(uint32_t number, ByteView block) {
  CallMemory none;
  return file_->ioctl(number, block, none);
}

Status AgxClient::bind(uint32_t handle, uint64_t offset, uint64_t range, uint64_t address, uint32_t flags) {
  uint8_t op[uapi::kBindOpBytes] = {};
  ByteWriter w{ByteView(op, sizeof(op))};
  w.le32(flags);
  w.le32(handle);
  w.le64(offset);
  w.le64(range);
  w.le64(address);
  CallMemory memory;
  const uint64_t pointer = memory.add(ConstByteView(op, sizeof(op)));
  uint8_t block[uapi::kVmBindBytes] = {};
  ByteWriter b{ByteView(block, sizeof(block))};
  b.le32(vm_id_);
  b.le32(1);
  b.le32(uapi::kBindOpBytes);
  b.le32(0);
  b.le64(pointer);
  return file_->ioctl(uapi::kVmBind, ByteView(block, sizeof(block)), memory);
}

Status AgxClient::make_sync() {
  if (sync_ != 0) (void)file_->sync_objects().destroy(sync_);
  sync_ = 0;
  return file_->sync_objects().create(false, &sync_);
}

Status AgxClient::open(uint32_t priority) {
  if (opened()) [[unlikely]] return Status::Busy;
  file_ = UniquePointer<AgxFile>::make(allocator_, device_);
  if (!file_) [[unlikely]] return Status::OutOfMemory;
  Status status = Status::Ok;
  {
    // GET_PARAMS (17.2).
    uint8_t params[uapi::kParamsGlobalBytes] = {};
    CallMemory memory;
    const uint64_t pointer = memory.add(ByteView(params, sizeof(params)));
    uint8_t block[uapi::kGetParamsBytes] = {};
    ByteWriter w{ByteView(block, sizeof(block))};
    w.le32(0);
    w.le32(0);
    w.le64(pointer);
    w.le64(sizeof(params));
    status = file_->ioctl(uapi::kGetParams, ByteView(block, sizeof(block)), memory);
    if (status == Status::Ok) status = agx_decode_params_global(ConstByteView(params, sizeof(params)), &params_);
  }
  // 7.3 step 2: generation 13 and up only.
  if (status == Status::Ok && params_.gpu_generation < 13) [[unlikely]] status = Status::NoDevice;
  if (status == Status::Ok) status = agx_address_plan(params_.vm_start, params_.vm_end, params_.vm_kernel_min_size, &plan_);
  if (status == Status::Ok) {
    uint8_t block[uapi::kVmCreateBytes] = {};
    ByteWriter w{ByteView(block, sizeof(block))};
    w.le64(plan_.kernel_start);
    w.le64(plan_.kernel_end);
    status = ioctl(uapi::kVmCreate, ByteView(block, sizeof(block)));
    if (status == Status::Ok) vm_id_ = ByteReader(ConstByteView(block, sizeof(block)).subview(16, 4)).le32();
  }
  // The USC heap's first page stays unused: no program or USC block has offset 0, which the structures use for "none" (11.3, 17.4 helper).
  if (status == Status::Ok && (!general_.reset(plan_.user_start, plan_.user_bytes) || !usc_.reset(plan_.usc_base + uapi::kPageBytes, plan_.usc_bytes - uapi::kPageBytes))) [[unlikely]] {
    status = Status::Invalid;
  }
  // The zero and scratch pages at their fixed addresses (7.3 step 5), outside both heaps.
  const struct {
    AgxClientBuffer* buffer;
    uint64_t address;
    uint32_t flags;
  } fixed[] = {{&zero_, plan_.zero_page, vm::kBindRead}, {&scratch_, plan_.scratch_page, vm::kBindRead | vm::kBindWrite}};
  for (const auto& page : fixed) {
    if (status != Status::Ok) break;
    uint8_t block[uapi::kGemCreateBytes] = {};
    ByteWriter w{ByteView(block, sizeof(block))};
    w.le64(uapi::kPageBytes);
    w.le32(uapi::kGemWriteback | uapi::kGemVmPrivate);
    w.le32(vm_id_);
    status = ioctl(uapi::kGemCreate, ByteView(block, sizeof(block)));
    if (status != Status::Ok) [[unlikely]] break;
    page.buffer->handle = ByteReader(ConstByteView(block, sizeof(block)).subview(16, 4)).le32();
    uint64_t within = 0;
    status = file_->mmap_lookup(uint64_t{page.buffer->handle} << AgxFile::kMmapShift, &page.buffer->gem, &within);
    if (status == Status::Ok) status = agx_gem_fill(*page.buffer->gem, 0, uapi::kPageBytes, 0);
    if (status == Status::Ok) status = bind(page.buffer->handle, 0, uapi::kPageBytes, page.address, page.flags);
    page.buffer->gpu = page.address;
    page.buffer->bytes = page.buffer->mapped = uapi::kPageBytes;
  }
  if (status == Status::Ok) {
    uint8_t block[uapi::kQueueCreateBytes] = {};
    ByteWriter w{ByteView(block, sizeof(block))};
    w.le32(0);
    w.le32(vm_id_);
    w.le32(priority);
    w.le32(0);
    w.le64(plan_.usc_base);
    status = ioctl(uapi::kQueueCreate, ByteView(block, sizeof(block)));
    if (status == Status::Ok) queue_id_ = ByteReader(ConstByteView(block, sizeof(block)).subview(12, 4)).le32();
  }
  if (status == Status::Ok) status = make_sync();
  if (status != Status::Ok) [[unlikely]] {
    close();
    return status;
  }
  return Status::Ok;
}

void AgxClient::close() {
  if (!file_) return;
  if (queue_id_ != 0) {
    uint8_t block[uapi::kQueueDestroyBytes] = {};
    ByteWriter(ByteView(block, sizeof(block))).le32(queue_id_);
    (void)ioctl(uapi::kQueueDestroy, ByteView(block, sizeof(block)));
  }
  if (vm_id_ != 0) {
    uint8_t block[uapi::kVmDestroyBytes] = {};
    ByteWriter(ByteView(block, sizeof(block))).le32(vm_id_);
    (void)ioctl(uapi::kVmDestroy, ByteView(block, sizeof(block)));
  }
  // The file's destructor closes every handle and syncobj; the VM went with VM_DESTROY.
  zero_ = AgxClientBuffer();
  scratch_ = AgxClientBuffer();
  file_ = UniquePointer<AgxFile>();
  queue_id_ = vm_id_ = sync_ = 0;
  (void)general_.reset(0, 1);
  (void)usc_.reset(0, 1);
  plan_ = AgxAddressPlan();
  params_ = AgxParamsGlobal();
}

Status AgxClient::allocate(uint64_t bytes, AgxHeapKind heap, bool read_only, AgxClientBuffer* out) {
  *out = AgxClientBuffer();
  if (!opened()) [[unlikely]] return Status::Invalid;
  if (bytes == 0 || bytes > (1ull << 40)) [[unlikely]] return Status::Invalid;
  const uint64_t mapped = page_round(bytes);
  RangeAllocator<client::kGeneralAllocations>* general = heap == AgxHeapKind::General ? &general_ : nullptr;
  // The guard page is part of the address range taken, never bound.
  const Optional<uint64_t> address =
      general ? general->allocate(mapped + client::kGuardBytes, uapi::kPageBytes) : usc_.allocate(mapped + client::kGuardBytes, uapi::kPageBytes);
  if (!address) [[unlikely]] return Status::OutOfMemory;
  AgxClientBuffer b;
  b.heap = heap;
  b.gpu = *address;
  b.bytes = bytes;
  b.mapped = mapped;
  uint8_t block[uapi::kGemCreateBytes] = {};
  ByteWriter w{ByteView(block, sizeof(block))};
  w.le64(mapped);
  w.le32(uapi::kGemWriteback | uapi::kGemVmPrivate);
  w.le32(vm_id_);
  Status status = ioctl(uapi::kGemCreate, ByteView(block, sizeof(block)));
  if (status == Status::Ok) {
    b.handle = ByteReader(ConstByteView(block, sizeof(block)).subview(16, 4)).le32();
    uint64_t within = 0;
    status = file_->mmap_lookup(uint64_t{b.handle} << AgxFile::kMmapShift, &b.gem, &within);
  }
  // Fresh pages hold whatever the allocator left: a buffer starts zeroed, as a GEM object does on Linux.
  if (status == Status::Ok) status = agx_gem_fill(*b.gem, 0, b.gem->size(), 0);
  if (status == Status::Ok) status = bind(b.handle, 0, mapped, b.gpu, read_only ? vm::kBindRead : vm::kBindRead | vm::kBindWrite);
  if (status != Status::Ok) [[unlikely]] {
    if (b.handle != 0) (void)file_->gem_close(b.handle);
    (void)(general ? general->release(b.gpu) : usc_.release(b.gpu));
    return status;
  }
  *out = util::move(b);
  return Status::Ok;
}

void AgxClient::release(AgxClientBuffer& buffer) {
  if (!buffer.valid()) return;
  if (opened()) {
    // An unbind that fails (a cache flush the firmware did not finish, 9.1.4) leaves the pages mapped and the VM keeps them; the address
    // range then stays taken too, so nothing else is bound over pages the GPU may still reach.
    const Status unbound = bind(0, 0, buffer.mapped, buffer.gpu, vm::kBindUnbind);
    (void)file_->gem_close(buffer.handle);
    if (unbound == Status::Ok) (void)(buffer.heap == AgxHeapKind::General ? general_.release(buffer.gpu) : usc_.release(buffer.gpu));
  }
  buffer = AgxClientBuffer();
}

bool AgxClient::usc_offset(uint64_t gpu, uint32_t* out) const {
  if (gpu < plan_.usc_base || gpu - plan_.usc_base >= plan_.usc_bytes) [[unlikely]] return false;
  *out = static_cast<uint32_t>(gpu - plan_.usc_base);
  return true;
}

Status AgxClient::submit(ConstByteView cmdbuf, uint64_t timeout_us) {
  if (!opened()) [[unlikely]] return Status::Invalid;
  if (cmdbuf.size() == 0 || cmdbuf.size() > UINT32_MAX) [[unlikely]] return Status::Invalid;
  Status status = file_->sync_objects().reset(sync_);
  if (status != Status::Ok) [[unlikely]] return status;
  uint8_t sync[submit::kSyncBytes] = {};
  ByteWriter s{ByteView(sync, sizeof(sync))};
  s.le32(uapi::kSyncBinary);
  s.le32(sync_);
  s.le64(0);
  CallMemory memory;
  const uint64_t syncs = memory.add(ConstByteView(sync, sizeof(sync)));
  const uint64_t commands = memory.add(cmdbuf);
  uint8_t block[uapi::kSubmitBytes] = {};
  ByteWriter w{ByteView(block, sizeof(block))};
  w.le64(syncs);
  w.le64(commands);
  w.le32(0);
  w.le32(queue_id_);
  w.le32(0);
  w.le32(1);
  w.le32(static_cast<uint32_t>(cmdbuf.size()));
  status = file_->ioctl(uapi::kSubmit, ByteView(block, sizeof(block)), memory);
  if (status != Status::Ok) [[unlikely]] return status;
  ++submits_;
  List<AgxFenceRef> fences(allocator_);
  status = file_->sync_objects().wait_fences(sync_, uapi::kSyncBinary, 0, fences);
  if (status != Status::Ok) [[unlikely]] return status;
  for (const AgxFenceRef& fence : fences) {
    if (!fence) [[unlikely]] return Status::Invalid;
    status = fence->wait(timeout_us);
    if (status == Status::TimedOut) [[unlikely]] {
      // The late signal must not complete the next submit's wait.
      (void)make_sync();
      return Status::TimedOut;
    }
    if (fence->error() != Status::Ok) [[unlikely]] return fence->error();
  }
  return Status::Ok;
}

}  // namespace hardware::agx
