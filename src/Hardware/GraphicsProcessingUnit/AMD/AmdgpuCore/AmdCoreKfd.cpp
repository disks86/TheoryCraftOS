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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfd.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::amd_core {

using namespace uapi_err;
namespace k = uapi::kfd;

namespace {

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

// Rounds up to a multiple of `align` (a power of two). False when the result does not fit in 64 bits.
bool align_up(uint64_t value, uint64_t align, uint64_t* out) {
  const uint64_t mask = align - 1;
  if (value > UINT64_MAX - mask) [[unlikely]] return false;
  *out = (value + mask) & ~mask;
  return true;
}

// The reference's access_ok: [address, address + bytes) inside the caller's address space.
constexpr bool reachable(uint64_t address, uint64_t bytes, uint64_t limit) { return bytes <= limit && address <= limit - bytes; }

uint32_t page_shift(uint32_t page_bytes) { return static_cast<uint32_t>(__builtin_ctz(page_bytes)); }

}  // namespace

// --- gpu_id --------------------------------------------------------------------------------------------------------------------------

uint16_t kfd_crc16(uint16_t crc, ConstByteView bytes) {
  for (const uint8_t byte : bytes) {
    crc ^= byte;
    for (uint32_t bit = 0; bit < 8; ++bit) {
      const uint16_t mask = static_cast<uint16_t>(0 - (crc & 1u));   // the polynomial when the low bit is set, without a branch
      crc = static_cast<uint16_t>((crc >> 1) ^ (0xA001u & mask));
    }
  }
  return crc;
}

uint32_t kfd_gpu_id_hash(const KfdGpuIdentity& gpu) {
  const uint32_t words[8] = {
      gpu.devfn,
      uint32_t{gpu.subsystem_vendor} | uint32_t{gpu.subsystem_device} << 16,
      gpu.domain,
      gpu.device_id,
      gpu.bus,
      static_cast<uint32_t>(gpu.local_mem_bytes),
      static_cast<uint32_t>(gpu.local_mem_bytes >> 32),
      gpu.first_xcc | gpu.xcc_count << 16,
  };
  uint8_t bytes[32];
  for (uint32_t i = 0; i < 8; ++i) {
    for (uint32_t b = 0; b < 4; ++b) bytes[i * 4 + b] = static_cast<uint8_t>(words[i] >> (8 * b));
  }
  return kfd_crc16(0, ConstByteView(bytes, sizeof(bytes))) & 0xFFFFu;
}

Optional<uint32_t> kfd_assign_gpu_id(uint32_t hash, ArrayView<const uint32_t> in_use) {
  uint32_t id = hash & 0xFFFFu;
  // Among in_use.size() + 1 consecutive non-zero candidates one is free (unless all 0xFFFF values are taken).
  const uint64_t bound = in_use.size() < 0xFFFFu ? in_use.size() + 1 : 0xFFFFu;
  for (uint64_t tries = 0; tries < bound; ++tries) {
    id = id == 0 ? 1 : id;
    bool taken = false;
    for (const uint32_t used : in_use) taken |= used == id;
    if (!taken) return id;
    id = (id + 1) & 0xFFFFu;
  }
  return {};
}

// --- node sizes ----------------------------------------------------------------------------------------------------------------------

Optional<KfdNodeSizes> kfd_node_sizes(const KfdNodeShape& node) {
  const uint32_t v = node.gfx_target_version;
  if (!power_of_two(node.page_bytes)) [[unlikely]] return {};
  KfdNodeSizes sizes;
  if (v < 80001) return sizes;   // no CWSR before Carrizo
  const uint64_t cus = node.cu_per_xcc;
  uint64_t waves = 0;
  if (v < 100100) {
    if (node.simd_arrays_per_engine == 0) [[unlikely]] return {};
    const uint64_t engines = node.array_count / node.simd_arrays_per_engine;
    const uint64_t by_cu = cus * 40, by_engine = engines * 512;
    waves = by_cu < by_engine ? by_cu : by_engine;
  } else if (v < 120500) {
    waves = cus * 32;
  } else if (v == 120500 || v == 120501) {
    waves = cus * 64;
  } else [[unlikely]] {
    return {};
  }
  const uint64_t page = node.page_bytes;
  const uint64_t per_wave = v < 100100 ? 8 : 12;
  uint64_t ctl = 0;
  if (!align_up(40 + waves * per_wave + 8, page, &ctl)) [[unlikely]] return {};
  if (v >= 100000 && v <= 109999) ctl = ctl < 0x7000 ? ctl : 0x7000;

  const bool big_vgpr = v == 90008 || v == 90010 || v == 90402 || v == 90500 || v == 120500 || v == 120501;
  const bool mid_vgpr = v == 110000 || v == 110001 || v == 110501 || v == 120000 || v == 120001;
  const bool gc12_5 = v == 120500 || v == 120501;
  const uint64_t vgpr = big_vgpr ? 512 * 1024 : (mid_vgpr ? 384 * 1024 : 256 * 1024);
  const uint64_t sgpr = gc12_5 ? 32 * 1024 : 16 * 1024;
  const uint64_t lds = (v == 90500 || gc12_5) ? uint64_t{node.lds_size_kb} * 1024 : 64 * 1024;
  const uint64_t hwreg = gc12_5 ? 32 * 1024 : 4 * 1024;
  const uint64_t wg = vgpr + sgpr + lds + hwreg;

  uint64_t data = 0, cwsr = 0, debug = 0;
  if (!align_up(cus * wg, page, &data) || !align_up(ctl + data, page, &cwsr) || !align_up(waves * 32, 64, &debug)) [[unlikely]] {
    return {};
  }
  if ((cwsr | waves | debug | wg) > UINT32_MAX) [[unlikely]] return {};
  sizes.cwsr = true;
  sizes.waves = static_cast<uint32_t>(waves);
  sizes.ctl_stack_bytes = static_cast<uint32_t>(ctl);
  sizes.wg_data_bytes = static_cast<uint32_t>(wg);
  sizes.cwsr_bytes = static_cast<uint32_t>(cwsr);
  sizes.debug_memory_bytes = static_cast<uint32_t>(debug);
  return sizes;
}

// --- apertures -----------------------------------------------------------------------------------------------------------------------

KfdApertures kfd_apertures(const KfdApertureInputs& in) {
  KfdApertures a;
  a.gpuvm_base = kKfdGpuvmBase;
  switch (in.gpu) {
    case KfdApertureClass::kCikVi:
      a.lds_base = 0x2000000000000000ull;
      a.lds_limit = 0x20000000FFFFFFFFull;
      a.scratch_base = 0x2000000100000000ull;
      a.scratch_limit = 0x20000001FFFFFFFFull;
      a.gpuvm_limit = in.vm_bytes - 1;
      return a;
    case KfdApertureClass::kGc9To12_0:
      a.lds_base = 0x0001000000000000ull;
      a.lds_limit = 0x00010000FFFFFFFFull;
      a.scratch_base = 0x0002000000000000ull;
      a.scratch_limit = 0x00020000FFFFFFFFull;
      break;
    case KfdApertureClass::kGc12_1:
      a.lds_base = in.shared_base;
      a.lds_limit = in.shared_limit;
      a.scratch_base = in.private_base;
      a.scratch_limit = in.private_limit;
      break;
  }
  // A hole start of 0 means the VM has no hole below its end.
  const uint64_t top = (in.hole_start != 0 && in.hole_start < in.vm_bytes) ? in.hole_start : in.vm_bytes;
  a.gpuvm_limit = top - 1;
  return a;
}

bool kfd_encode_apertures(const KfdApertures& a, uint32_t gpu_id, ByteView out) {
  namespace f = k::kfd_process_device_apertures;
  if (out.size() < f::kSize) [[unlikely]] return false;
  out.first(f::kSize).fill(0);
  bool ok = uapi_put(out, f::lds_base, a.lds_base);
  ok &= uapi_put(out, f::lds_limit, a.lds_limit);
  ok &= uapi_put(out, f::scratch_base, a.scratch_base);
  ok &= uapi_put(out, f::scratch_limit, a.scratch_limit);
  ok &= uapi_put(out, f::gpuvm_base, a.gpuvm_base);
  ok &= uapi_put(out, f::gpuvm_limit, a.gpuvm_limit);
  ok &= uapi_put(out, f::gpu_id, gpu_id);
  return ok;
}

// --- mmap and doorbells --------------------------------------------------------------------------------------------------------------

int kfd_check_mmap(uint64_t offset, uint64_t length, bool gpu_known, uint64_t doorbell_slice_bytes, uint32_t page_bytes) {
  switch (kfd_mmap_type(offset)) {
    case KfdMmapType::kDoorbell:
      if (!gpu_known) [[unlikely]] return kEnodev;
      if (length != doorbell_slice_bytes) [[unlikely]] return kEinval;
      return 0;
    case KfdMmapType::kEvents:
    case KfdMmapType::kReservedMem:
      return kEinval;   // no longer supported
    case KfdMmapType::kMmio:
      if (!gpu_known) [[unlikely]] return kEnodev;
      if (length != page_bytes || page_bytes > 4096) [[unlikely]] return kEinval;
      return 0;
  }
  return kEfault;
}

uint64_t kfd_doorbell_slice_bytes(bool soc15, bool mes, uint64_t mes_slice_bytes, uint32_t page_bytes) {
  if (mes) return mes_slice_bytes;
  const uint64_t raw = uint64_t{soc15 ? 8u : 4u} * kKfdMaxQueuesPerProcess;
  uint64_t out = raw;
  if (power_of_two(page_bytes) && !align_up(raw, page_bytes, &out)) [[unlikely]] return 0;
  return out;
}

uint64_t kfd_queue_doorbell_offset(uint32_t gpu_id, bool soc15, uint32_t doorbell_dword, uint64_t slice_bytes) {
  uint64_t offset = kfd_mmap_offset(KfdMmapType::kDoorbell, gpu_id);
  if (soc15 && slice_bytes != 0) offset |= (uint64_t{doorbell_dword} * 4) % slice_bytes;
  return offset;
}

// --- CREATE_QUEUE --------------------------------------------------------------------------------------------------------------------

bool kfd_decode_create_queue(ConstByteView bytes, KfdCreateQueueArgs& out) {
  namespace f = k::kfd_ioctl_create_queue_args;
  if (bytes.size() < f::kSize) [[unlikely]] return false;
  KfdCreateQueueArgs a;
  a.ring_base_address = *uapi_get(bytes, f::ring_base_address);
  a.write_pointer_address = *uapi_get(bytes, f::write_pointer_address);
  a.read_pointer_address = *uapi_get(bytes, f::read_pointer_address);
  a.doorbell_offset = *uapi_get(bytes, f::doorbell_offset);
  a.ring_size = static_cast<uint32_t>(*uapi_get(bytes, f::ring_size));
  a.gpu_id = static_cast<uint32_t>(*uapi_get(bytes, f::gpu_id));
  a.queue_type = static_cast<uint32_t>(*uapi_get(bytes, f::queue_type));
  a.queue_percentage = static_cast<uint32_t>(*uapi_get(bytes, f::queue_percentage));
  a.queue_priority = static_cast<uint32_t>(*uapi_get(bytes, f::queue_priority));
  a.queue_id = static_cast<uint32_t>(*uapi_get(bytes, f::queue_id));
  a.eop_buffer_address = *uapi_get(bytes, f::eop_buffer_address);
  a.eop_buffer_size = *uapi_get(bytes, f::eop_buffer_size);
  a.ctx_save_restore_address = *uapi_get(bytes, f::ctx_save_restore_address);
  a.ctx_save_restore_size = static_cast<uint32_t>(*uapi_get(bytes, f::ctx_save_restore_size));
  a.ctl_stack_size = static_cast<uint32_t>(*uapi_get(bytes, f::ctl_stack_size));
  a.sdma_engine_id = static_cast<uint32_t>(*uapi_get(bytes, f::sdma_engine_id));
  a.metadata_ring_size = static_cast<uint32_t>(*uapi_get(bytes, f::metadata_ring_size));
  out = a;
  return true;
}

bool kfd_encode_create_queue_result(ByteView bytes, uint32_t queue_id, uint64_t doorbell_offset) {
  namespace f = k::kfd_ioctl_create_queue_args;
  return uapi_put(bytes, f::queue_id, queue_id) && uapi_put(bytes, f::doorbell_offset, doorbell_offset);
}

int kfd_queue_properties(const KfdCreateQueueArgs& args, uint64_t user_limit, KfdQueueProperties& out) {
  if ((args.queue_percentage & 0xFF) > k::kKfdMaxQueuePercentage) [[unlikely]] return kEinval;
  if (args.queue_priority > k::kKfdMaxQueuePriority) [[unlikely]] return kEinval;
  if (args.ring_base_address != 0 && !reachable(args.ring_base_address, 8, user_limit)) [[unlikely]] return kEfault;
  if (args.ring_size != 0 && !power_of_two(args.ring_size)) [[unlikely]] return kEinval;
  const uint32_t ring_size = args.ring_size < k::kKfdMinQueueRingSize ? k::kKfdMinQueueRingSize : args.ring_size;
  if (args.metadata_ring_size != 0 && !power_of_two(args.metadata_ring_size)) [[unlikely]] return kEinval;
  if (!reachable(args.read_pointer_address, 4, user_limit)) [[unlikely]] return kEfault;
  if (!reachable(args.write_pointer_address, 4, user_limit)) [[unlikely]] return kEfault;
  if (args.eop_buffer_address != 0 && !reachable(args.eop_buffer_address, 4, user_limit)) [[unlikely]] return kEfault;
  if (args.ctx_save_restore_address != 0 && !reachable(args.ctx_save_restore_address, 4, user_limit)) [[unlikely]] return kEfault;

  KfdQueueProperties q;
  switch (args.queue_type) {
    case k::kKfdIocQueueTypeCompute: q.kind = KfdQueueKind::kCompute; break;
    case k::kKfdIocQueueTypeComputeAql: q.kind = KfdQueueKind::kCompute; q.aql = true; break;
    case k::kKfdIocQueueTypeSdma: q.kind = KfdQueueKind::kSdma; break;
    case k::kKfdIocQueueTypeSdmaXgmi: q.kind = KfdQueueKind::kSdmaXgmi; break;
    case k::kKfdIocQueueTypeSdmaByEngId: q.kind = KfdQueueKind::kSdmaByEngineId; break;
    default: [[unlikely]] return kEnotsupp;
  }
  q.percentage = args.queue_percentage & 0xFF;
  q.target_xcc = (args.queue_percentage >> 8) & 0xFF;
  q.priority = args.queue_priority;
  q.ring_address = args.ring_base_address;
  q.ring_size = ring_size;
  q.metadata_ring_size = q.aql ? args.metadata_ring_size : 0;
  q.read_pointer = args.read_pointer_address;
  q.write_pointer = args.write_pointer_address;
  q.eop_address = args.eop_buffer_address;
  q.eop_size = args.eop_buffer_size;
  q.ctx_save_address = args.ctx_save_restore_address;
  q.ctx_save_size = args.ctx_save_restore_size;
  q.ctl_stack_size = args.ctl_stack_size;
  q.sdma_engine_id = args.sdma_engine_id;
  q.active = q.ring_size != 0 && q.ring_address != 0 && q.percentage != 0;
  out = q;
  return 0;
}

int kfd_check_sdma_engine(const KfdQueueProperties& queue, const KfdNodeQueueInfo& node) {
  if (queue.kind != KfdQueueKind::kSdmaByEngineId) return 0;
  const uint64_t engines = uint64_t{node.sdma_engines} + node.xgmi_sdma_engines;
  if (uint64_t{queue.sdma_engine_id} >= engines) [[unlikely]] return kEinval;
  return 0;
}

int kfd_check_queue_buffer(IKfdVm& vm, uint64_t va, uint64_t expected_bytes) {
  const Optional<KfdMapping> mapping = vm.lookup(va);
  if (!mapping) [[unlikely]] return kEinval;
  const uint64_t pfn = va >> 12;
  const uint64_t pages = expected_bytes >> 12;
  if (pfn != mapping->first_page) [[unlikely]] return kEinval;
  if (pages != 0 && pfn + pages - 1 != mapping->last_page) [[unlikely]] return kEinval;
  return 0;
}

int kfd_check_queue_buffers(IKfdVm& vm, const KfdQueueProperties& queue, const KfdNodeQueueInfo& node, IKfdQueueSvm* svm) {
  if (!power_of_two(node.page_bytes)) [[unlikely]] return kEinval;
  const uint64_t page = node.page_bytes;
  const bool gfx7_8_aql = queue.kind == KfdQueueKind::kCompute && queue.aql && node.gfx_target_version >= 70000 &&
                          node.gfx_target_version < 90000;
  uint64_t ring_bytes = 0;
  const uint64_t raw_ring = gfx7_8_aql ? queue.ring_size / 2 : uint64_t{queue.ring_size} + queue.metadata_ring_size;
  if (!align_up(raw_ring, page, &ring_bytes)) [[unlikely]] return kEinval;

  int err = kfd_check_queue_buffer(vm, queue.write_pointer, page);
  if (err != 0) [[unlikely]] return err;
  err = kfd_check_queue_buffer(vm, queue.read_pointer, page);
  if (err != 0) [[unlikely]] return err;
  err = kfd_check_queue_buffer(vm, queue.ring_address, ring_bytes);
  if (err != 0) [[unlikely]] return err;
  if (queue.kind != KfdQueueKind::kCompute) return 0;   // only compute queues have an EOP buffer and a CWSR area

  if (queue.eop_address != 0) {
    if (queue.eop_size < node.eop_bytes) [[unlikely]] return kEinval;
    uint64_t eop_bytes = 0;
    if (!align_up(queue.eop_size, page, &eop_bytes)) [[unlikely]] return kEinval;
    err = kfd_check_queue_buffer(vm, queue.eop_address, eop_bytes);
    if (err != 0) [[unlikely]] return err;
  }
  if (queue.ctl_stack_size != node.ctl_stack_bytes) [[unlikely]] return kEinval;
  if (queue.ctx_save_size < node.cwsr_bytes) [[unlikely]] return kEinval;
  uint64_t total = uint64_t{queue.ctx_save_size} + node.debug_memory_bytes;
  if (__builtin_mul_overflow(total, uint64_t{node.xcc_count}, &total)) [[unlikely]] return kEinval;
  if (!align_up(total, page, &total)) [[unlikely]] return kEinval;
  if (kfd_check_queue_buffer(vm, queue.ctx_save_address, total) == 0) return 0;
  // Not a buffer mapping: the CWSR area may live in SVM memory.
  const uint32_t shift = page_shift(node.page_bytes);
  if (svm != nullptr && svm->cwsr_covered(queue.ctx_save_address >> shift, total >> shift)) return 0;
  return kEinval;
}

// --- ALLOC_MEMORY_OF_GPU -------------------------------------------------------------------------------------------------------------

bool kfd_decode_alloc_memory(ConstByteView bytes, KfdAllocArgs& out) {
  namespace f = k::kfd_ioctl_alloc_memory_of_gpu_args;
  if (bytes.size() < f::kSize) [[unlikely]] return false;
  KfdAllocArgs a;
  a.va_addr = *uapi_get(bytes, f::va_addr);
  a.size = *uapi_get(bytes, f::size_);
  a.handle = *uapi_get(bytes, f::handle);
  a.mmap_offset = *uapi_get(bytes, f::mmap_offset);
  a.gpu_id = static_cast<uint32_t>(*uapi_get(bytes, f::gpu_id));
  a.flags = static_cast<uint32_t>(*uapi_get(bytes, f::flags));
  out = a;
  return true;
}

bool kfd_encode_alloc_memory_result(ByteView bytes, uint64_t handle, uint64_t mmap_offset) {
  namespace f = k::kfd_ioctl_alloc_memory_of_gpu_args;
  return uapi_put(bytes, f::handle, handle) && uapi_put(bytes, f::mmap_offset, mmap_offset);
}

int kfd_check_alloc_memory(const KfdAllocArgs& args, const KfdAllocDevice& device, IKfdSvmRanges& svm) {
  const int request = kfd_check_alloc_memory_request(args, device, svm);
  if (request != 0) [[unlikely]] return request;
  return kfd_check_alloc_memory_kind(args, device);
}

int kfd_check_alloc_memory_request(const KfdAllocArgs& args, const KfdAllocDevice& device, IKfdSvmRanges& svm) {
  const uint32_t flags = args.flags;
  if (args.size == 0) [[unlikely]] return kEinval;
  if (!device.primary_context && (flags & k::kKfdIocAllocMemFlagsUserptr) != 0) [[unlikely]] return kEopnotsupp;
  if (!power_of_two(device.page_bytes)) [[unlikely]] return kEinval;
  const uint32_t shift = page_shift(device.page_bytes);
  // The last byte of a range: a range that wraps past the top of the address space is refused.
  uint64_t last = 0;
  const bool vram_without_va = args.va_addr == 0 && (flags & k::kKfdIocAllocMemFlagsVram) != 0;
  if (!vram_without_va) {
    if (__builtin_add_overflow(args.va_addr, args.size - 1, &last)) [[unlikely]] return kEinval;
    if (svm.overlaps(args.va_addr >> shift, last >> shift)) [[unlikely]] return kEaddrinuse;
  }
  if ((flags & k::kKfdIocAllocMemFlagsUserptr) != 0) {
    if (__builtin_add_overflow(args.mmap_offset, args.size - 1, &last)) [[unlikely]] return kEinval;
    if (svm.overlaps(args.mmap_offset >> shift, last >> shift)) [[unlikely]] return kEaddrinuse;
  }
  if (!device.gpu_known) [[unlikely]] return kEinval;
  const bool vram = (flags & k::kKfdIocAllocMemFlagsVram) != 0;
  if ((flags & k::kKfdIocAllocMemFlagsPublic) != 0 && vram && !device.large_bar) [[unlikely]] return kEinval;
  return 0;
}

int kfd_check_alloc_memory_kind(const KfdAllocArgs& args, const KfdAllocDevice& device) {
  const uint32_t flags = args.flags;
  if ((flags & k::kKfdIocAllocMemFlagsDoorbell) != 0) {
    if (args.size != device.doorbell_slice_bytes) [[unlikely]] return kEinval;
  } else if ((flags & k::kKfdIocAllocMemFlagsMmioRemap) != 0) {
    if (args.size != device.page_bytes) [[unlikely]] return kEinval;
    if (!device.mmio_remap_available || device.page_bytes > 4096) [[unlikely]] return kEnomem;
  }
  const uint32_t types = flags & (k::kKfdIocAllocMemFlagsVram | k::kKfdIocAllocMemFlagsGtt | k::kKfdIocAllocMemFlagsUserptr |
                                  k::kKfdIocAllocMemFlagsDoorbell | k::kKfdIocAllocMemFlagsMmioRemap);
  if (__builtin_popcount(types) != 1) [[unlikely]] return kEinval;
  return 0;
}

// --- events --------------------------------------------------------------------------------------------------------------------------

bool kfd_decode_event_data(ConstByteView bytes, KfdWaitEntry& out) {
  namespace f = k::kfd_event_data;
  if (bytes.size() < f::kSize) [[unlikely]] return false;
  KfdWaitEntry e;
  e.event_id = static_cast<uint32_t>(*uapi_get(bytes, f::event_id));
  e.last_event_age = *uapi_get(bytes, f::signal_event_data_last_event_age);
  out = e;
  return true;
}

bool kfd_encode_event_data(const KfdWaitEntry& entry, uint32_t type, ByteView out) {
  namespace f = k::kfd_event_data;
  if (out.size() < f::kSize) [[unlikely]] return false;
  bool ok = uapi_put(out, f::event_id, entry.event_id);
  if (type == k::kKfdIocEventMemory) {
    ok &= uapi_put(out, f::memory_exception_data_failure_notpresent, entry.memory.not_present);
    ok &= uapi_put(out, f::memory_exception_data_failure_readonly, entry.memory.read_only);
    ok &= uapi_put(out, f::memory_exception_data_failure_noexecute, entry.memory.no_execute);
    ok &= uapi_put(out, f::memory_exception_data_failure_imprecise, entry.memory.imprecise);
    ok &= uapi_put(out, f::memory_exception_data_va, entry.memory.va);
    ok &= uapi_put(out, f::memory_exception_data_gpu_id, entry.memory.gpu_id);
    ok &= uapi_put(out, f::memory_exception_data_errortype, entry.memory.error_type);
  } else if (type == k::kKfdIocEventHwException) {
    ok &= uapi_put(out, f::hw_exception_data_reset_type, entry.hw.reset_type);
    ok &= uapi_put(out, f::hw_exception_data_reset_cause, entry.hw.reset_cause);
    ok &= uapi_put(out, f::hw_exception_data_memory_lost, entry.hw.memory_lost);
    ok &= uapi_put(out, f::hw_exception_data_gpu_id, entry.hw.gpu_id);
  } else if (type == k::kKfdIocEventSignal) {
    ok &= uapi_put(out, f::signal_event_data_last_event_age, entry.last_event_age);
  }
  return ok;
}

namespace {

constexpr bool gpu_signalable(uint32_t type) { return type == k::kKfdIocEventSignal || type == k::kKfdIocEventDebugEvent; }

}  // namespace

AmdCoreKfdEvents::AmdCoreKfdEvents(allocators::IAllocator& allocator, const driver::ITimeSource& time)
    : allocator_(allocator), time_(time), events_(allocator) {}

int AmdCoreKfdEvents::set_signal_page(ArrayView<uint64_t> slots) {
  kernel::ScopedMutex hold(lock_);
  if (page_.size() != 0) [[unlikely]] return kEinval;
  if (slots.size() == 0) [[unlikely]] return kEinval;
  page_ = slots.size() > kKfdSignalEventLimit ? slots.first(kKfdSignalEventLimit) : slots;
  for (uint64_t& slot : page_) __atomic_store_n(&slot, kKfdUnsignaledSlot, __ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_RELEASE);
  return 0;
}

bool AmdCoreKfdEvents::has_signal_page() const {
  kernel::ScopedMutex hold(lock_);
  return page_.size() != 0;
}

uint64_t AmdCoreKfdEvents::slot(uint32_t id) const {
  if (id >= page_.size()) return kKfdUnsignaledSlot;
  return __atomic_load_n(&page_[id], __ATOMIC_ACQUIRE);
}

int AmdCoreKfdEvents::create(uint32_t type, bool auto_reset, KfdEventCreated& out) {
  if (type > k::kKfdIocEventMemory) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  uint32_t id = 0;
  if (gpu_signalable(type)) {
    if (page_.size() == 0) [[unlikely]] return kEnomem;   // signal events need the page from user mode
    const uint32_t mapped = static_cast<uint32_t>(page_.size());
    if (signal_count_ >= mapped) [[unlikely]] return kEnospc;
    id = 1;
    while (id < mapped && events_.contains(id)) ++id;
    if (id >= mapped) [[unlikely]] return kEnospc;
  } else {
    id = kKfdFirstNonSignalEventId;
    while (id <= kKfdLastNonSignalEventId && events_.contains(id)) ++id;
    if (id > kKfdLastNonSignalEventId) [[unlikely]] return kEnospc;
  }
  Event event;
  event.type = type;
  event.auto_reset = auto_reset;
  event.serial = next_serial_++;
  if (!events_.put(id, event)) [[unlikely]] return kEnomem;
  KfdEventCreated created;
  created.event_id = id;
  created.trigger_data = id;
  if (gpu_signalable(type)) {
    ++signal_count_;
    __atomic_store_n(&page_[id], kKfdUnsignaledSlot, __ATOMIC_RELEASE);
    created.page_offset = kfd_mmap_offset(KfdMmapType::kEvents, 0);
    created.slot_index = id;
  }
  out = created;
  return 0;
}

int AmdCoreKfdEvents::destroy(uint32_t event_id) {
  kernel::ScopedMutex hold(lock_);
  const Event* event = events_.find(event_id);
  if (event == nullptr) [[unlikely]] return kEinval;
  const bool signal = gpu_signalable(event->type);
  events_.remove(event_id);
  if (signal) --signal_count_;
  changed_.notify_all();   // waiters on it end with FAIL
  return 0;
}

void AmdCoreKfdEvents::set_locked(Event& event) {
  // An auto-reset event that wakes a waiter is consumed by it.
  event.signaled = !event.auto_reset || event.waiters == 0;
  ++event.age;
  event.age = event.age == 0 ? 2 : event.age;   // never back to the reserved ages 0 and 1
  changed_.notify_all();
}

int AmdCoreKfdEvents::set(uint32_t event_id) {
  kernel::ScopedMutex hold(lock_);
  Event* event = events_.find(event_id);
  if (event == nullptr || event->type != k::kKfdIocEventSignal) [[unlikely]] return kEinval;
  set_locked(*event);
  return 0;
}

int AmdCoreKfdEvents::reset(uint32_t event_id) {
  kernel::ScopedMutex hold(lock_);
  Event* event = events_.find(event_id);
  if (event == nullptr || event->type != k::kKfdIocEventSignal) [[unlikely]] return kEinval;
  event->signaled = false;
  return 0;
}

bool AmdCoreKfdEvents::set_from_interrupt_locked(uint32_t id) {
  Event* event = events_.find(id);
  if (event == nullptr || !gpu_signalable(event->type)) return false;
  if (id < page_.size()) __atomic_store_n(&page_[id], kKfdUnsignaledSlot, __ATOMIC_RELEASE);   // acknowledge
  set_locked(*event);
  return true;
}

uint32_t AmdCoreKfdEvents::signal_from_interrupt(uint32_t partial_id, uint32_t valid_bits, bool mailbox_updated) {
  kernel::ScopedMutex hold(lock_);
  if (page_.size() == 0) return 0;
  if (valid_bits != 0 && partial_id < kKfdSignalEventLimit) {
    Optional<uint32_t> candidate;
    if (valid_bits > 31 || (1u << valid_bits) >= kKfdSignalEventLimit) {
      // The whole ID: one lookup.
      if (!(mailbox_updated && slot(partial_id) == kKfdUnsignaledSlot)) candidate = partial_id;
    } else {
      // Low bits only: the first signalled event among the IDs that share them.
      for (uint32_t id = partial_id; id < kKfdSignalEventLimit; id += 1u << valid_bits) {
        if (slot(id) == kKfdUnsignaledSlot || !events_.contains(id)) continue;
        candidate = id;
        break;
      }
    }
    if (candidate && set_from_interrupt_locked(*candidate)) return 1;
  }
  // The partial ID did not lead to an event: every signalled slot.
  uint32_t count = 0;
  const uint32_t limit = static_cast<uint32_t>(page_.size());
  for (uint32_t id = 1; id < limit; ++id) {
    if (slot(id) != kKfdUnsignaledSlot) count += set_from_interrupt_locked(id) ? 1 : 0;
  }
  return count;
}

void AmdCoreKfdEvents::signal_reset(uint32_t gpu_id, bool ecc, bool memory_lost) {
  kernel::ScopedMutex hold(lock_);
  ObjectCursor cursor;
  for (bool more = events_.first(&cursor); more; more = events_.next(&cursor)) {
    Event& event = events_.element(cursor)->value;
    if (event.type == k::kKfdIocEventHwException) {
      event.hw.reset_type = k::kKfdHwExceptionWholeGpuReset;
      event.hw.reset_cause = ecc ? k::kKfdHwExceptionEcc : k::kKfdHwExceptionGpuHang;
      event.hw.memory_lost = memory_lost ? 1 : 0;
      event.hw.gpu_id = gpu_id;
      set_locked(event);
    } else if (ecc && event.type == k::kKfdIocEventMemory) {
      event.memory = KfdMemoryException{};
      event.memory.gpu_id = gpu_id;
      event.memory.imprecise = 1;
      event.memory.error_type = k::kKfdMemErrSramEcc;
      set_locked(event);
    }
  }
}

void AmdCoreKfdEvents::signal_vm_fault(const KfdMemoryException& fault) {
  kernel::ScopedMutex hold(lock_);
  ObjectCursor cursor;
  for (bool more = events_.first(&cursor); more; more = events_.next(&cursor)) {
    Event& event = events_.element(cursor)->value;
    if (event.type != k::kKfdIocEventMemory) continue;
    event.memory = fault;
    set_locked(event);
  }
}

uint32_t AmdCoreKfdEvents::count() const {
  kernel::ScopedMutex hold(lock_);
  return static_cast<uint32_t>(events_.count());
}

Optional<AmdCoreKfdEvents::State> AmdCoreKfdEvents::state(uint32_t event_id) const {
  kernel::ScopedMutex hold(lock_);
  const Event* event = events_.find(event_id);
  if (event == nullptr) return {};
  State s;
  s.type = event->type;
  s.auto_reset = event->auto_reset;
  s.signaled = event->signaled;
  s.age = event->age;
  return s;
}

int AmdCoreKfdEvents::wait(ArrayView<KfdWaitEntry> entries, bool all, uint32_t timeout_ms, uint32_t& result) {
  struct Waiter {
    uint64_t serial = 0, age = 0;
    bool activated = false, registered = false, age_enabled = false, destroyed = false;
  };
  if (entries.size() > kKfdSignalEventLimit) [[unlikely]] return kEnomem;
  List<Waiter> waiters(allocator_);
  if (!waiters.resize(entries.size())) [[unlikely]] return kEnomem;

  const bool forever = timeout_ms == kKfdWaitInfinite;
  const uint64_t start = time_.now_us();
  const uint64_t deadline = start + uint64_t{timeout_ms} * 1000;

  lock_.lock();
  // Drops the waiters' registrations (events that still exist with the same serial).
  auto unregister = [&]() {
    for (uint64_t i = 0; i < entries.size(); ++i) {
      Waiter& w = waiters[i];
      if (!w.registered) continue;
      Event* event = events_.find(entries[i].event_id);
      if (event != nullptr && event->serial == w.serial && event->waiters != 0) --event->waiters;
      w.registered = false;
    }
  };
  for (uint64_t i = 0; i < entries.size(); ++i) {
    Event* event = events_.find(entries[i].event_id);
    if (event == nullptr) [[unlikely]] {
      unregister();
      lock_.unlock();
      return kEinval;
    }
    Waiter& w = waiters[i];
    w.serial = event->serial;
    w.age = event->age;
    w.activated = event->signaled;
    event->signaled = event->signaled && !event->auto_reset;
    if (event->type == k::kKfdIocEventSignal && entries[i].last_event_age != 0) {
      // Age 0 is the old interface (no age); an age that moved on since the caller saw it means the event fired in between.
      w.age_enabled = true;
      w.activated |= event->age != entries[i].last_event_age;
    }
    if (!w.activated) {
      ++event->waiters;
      w.registered = true;
    }
  }

  uint32_t outcome = k::kKfdIocWaitResultTimeout;
  for (;;) {
    uint32_t activated = 0;
    bool failed = false;
    for (uint64_t i = 0; i < entries.size(); ++i) {
      Waiter& w = waiters[i];
      const Event* event = events_.find(entries[i].event_id);
      if (event == nullptr || event->serial != w.serial) {
        w.destroyed = true;
        failed = true;
        continue;
      }
      w.activated |= event->age != w.age;
      activated += w.activated ? 1 : 0;
    }
    if (failed) {
      outcome = k::kKfdIocWaitResultFail;
      break;
    }
    if (all ? activated == entries.size() : activated != 0) {
      outcome = k::kKfdIocWaitResultComplete;
      break;
    }
    if (timeout_ms == 0) break;
    uint64_t slice = 0;   // 0: until notified
    if (!forever) {
      const uint64_t now = time_.now_us();
      if (now >= deadline) break;
      slice = deadline - now;
    }
    changed_.wait(lock_, slice);
  }

  if (outcome == k::kKfdIocWaitResultComplete) {
    for (uint64_t i = 0; i < entries.size(); ++i) {
      const Waiter& w = waiters[i];
      if (!w.activated) continue;
      const Event* event = events_.find(entries[i].event_id);
      if (event == nullptr) continue;
      if (event->type == k::kKfdIocEventMemory) entries[i].memory = event->memory;
      if (event->type == k::kKfdIocEventHwException) entries[i].hw = event->hw;
      if (w.age_enabled) entries[i].last_event_age = event->age;
    }
  }
  unregister();
  lock_.unlock();
  result = outcome;
  return 0;
}

}  // namespace hardware::amd_core
