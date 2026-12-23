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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfdProcess.hpp"

namespace hardware::amd_core {

using namespace uapi_err;
namespace k = uapi::kfd;

namespace {

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr bool reachable(uint64_t address, uint64_t bytes, uint64_t limit) { return bytes <= limit && address <= limit - bytes; }

// A field the caller's buffer is known to hold (the size was checked against the structure first).
uint64_t field(ConstByteView args, const uapi::UapiField& f) { return uapi_get(args, f).value_or(0); }
uint32_t field32(ConstByteView args, const uapi::UapiField& f) { return static_cast<uint32_t>(field(args, f)); }
void store(ByteView args, const uapi::UapiField& f, uint64_t value) { (void)uapi_put(args, f, value); }

uint32_t word_at(ConstByteView bytes, uint64_t index) {
  const uint64_t at = index * 4;
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}

// The caller's view of a kernel table: `count` little-endian words.
[[nodiscard]] bool put_words(ArrayView<const uint32_t> words, uint32_t count, ByteBuffer& out) {
  out.clear();
  for (uint32_t i = 0; i < count; ++i) {
    if (!out.put32(words[i])) [[unlikely]] return false;
  }
  return true;
}

}  // namespace

bool kfd_flush_tlb_after_unmap(IpVersion gc, uint32_t sdma_fw_version) {
  const uint32_t v = gc.base();
  return v >= ip_version(9, 4, 2) || (v == ip_version(9, 4, 1) && sdma_fw_version >= 18) || v == ip_version(9, 4, 0);
}

bool kfd_gws_needs_memory(IpVersion gc, bool mes) {
  const uint32_t v = gc.base();
  const bool formality = v == ip_version(9, 4, 3) || v == ip_version(9, 4, 4) || v == ip_version(9, 5, 0);
  return !formality && !mes;
}

AmdCoreKfdProcess::AmdCoreKfdProcess(allocators::IAllocator& allocator, IKfdProcessPlatform& platform, IKfdQueues& queues,
                                     ArrayView<const KfdProcessGpuInfo> gpus, bool primary, uint32_t page_bytes)
    : allocator_(allocator), platform_(platform), queues_(queues), primary_(primary), page_bytes_(page_bytes),
      memory_(allocator) {
  for (const KfdProcessGpuInfo& info : gpus) {
    if (gpu_count_ == kKfdMaxProcessGpus) break;
    gpus_[gpu_count_].info = info;
    ++gpu_count_;
  }
}

AmdCoreKfdProcess::Gpu* AmdCoreKfdProcess::gpu(uint32_t gpu_id) {
  for (uint32_t i = 0; i < gpu_count_; ++i) {
    if (gpus_[i].info.gpu_id == gpu_id) return &gpus_[i];
  }
  return nullptr;
}

const AmdCoreKfdProcess::Gpu* AmdCoreKfdProcess::gpu(uint32_t gpu_id) const {
  for (uint32_t i = 0; i < gpu_count_; ++i) {
    if (gpus_[i].info.gpu_id == gpu_id) return &gpus_[i];
  }
  return nullptr;
}

// kfd_bind_process_to_device: the GPU needs the render-node VM of ACQUIRE_VM (ENODEV), and is kept awake from the first binding.
int AmdCoreKfdProcess::bind(Gpu& g) {
  if (!g.state.vm_acquired) [[unlikely]] return kEnodev;
  if (!g.state.runtime_inuse) {
    const int r = platform_.runtime_get(g.info.gpu_id);
    if (r < 0) [[unlikely]] return r;
    g.state.runtime_inuse = true;
  }
  return 0;
}

Optional<uint32_t> AmdCoreKfdProcess::new_index(Gpu& g) const {
  for (uint64_t i = g.free_hint; i <= kKfdMaxHandleIndex; ++i) {
    if (!memory_.contains(kfd_memory_handle(g.info.gpu_id, static_cast<uint32_t>(i)))) return static_cast<uint32_t>(i);
  }
  return {};
}

int AmdCoreKfdProcess::copy_words(uint64_t address, uint32_t count, ByteBuffer& out) {
  out.clear();
  const uint64_t bytes = uint64_t{count} * 4;
  if (!out.append_unwritten(bytes)) [[unlikely]] return kEnomem;
  if (!platform_.copy_from_user(address, out.writable_view())) [[unlikely]] return kEfault;
  return 0;
}

void AmdCoreKfdProcess::set_signal_handle(uint64_t handle) {
  kernel::ScopedMutex hold(lock_);
  signal_handle_ = handle;
}

void AmdCoreKfdProcess::set_debug_trap_enabled(bool enabled) {
  kernel::ScopedMutex hold(lock_);
  debug_trap_enabled_ = enabled;
}

Optional<uint64_t> AmdCoreKfdProcess::memory_of(uint64_t handle) const {
  kernel::ScopedMutex hold(lock_);
  const uint64_t* memory = memory_.find(handle);
  if (memory == nullptr) return {};
  return *memory;
}

uint64_t AmdCoreKfdProcess::memory_count() const {
  kernel::ScopedMutex hold(lock_);
  return memory_.count();
}

Optional<KfdProcessGpuState> AmdCoreKfdProcess::gpu_state(uint32_t gpu_id) const {
  kernel::ScopedMutex hold(lock_);
  const Gpu* g = gpu(gpu_id);
  if (g == nullptr) return {};
  return g->state;
}

// --- ACQUIRE_VM ------------------------------------------------------------------------------------------------------------------------

int AmdCoreKfdProcess::ioctl_acquire_vm(ByteView args) {
  namespace f = k::kfd_ioctl_acquire_vm_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const Optional<uint64_t> file = platform_.get_file(field32(args, f::drm_fd));
  if (!file.has_value()) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  Gpu* g = gpu(field32(args, f::gpu_id));
  int r = 0;
  if (g == nullptr) [[unlikely]] {
    r = kEinval;
  } else if (g->state.vm_acquired) {
    // The same render-node file again is accepted; another one is refused.
    r = g->state.drm_file == *file ? 0 : kEbusy;
  } else {
    r = platform_.init_vm(g->info.gpu_id, *file);
    if (r == 0) {
      g->state.vm_acquired = true;
      g->state.drm_file = *file;
      return 0;   // the GPU keeps the file reference
    }
  }
  platform_.put_file(*file);
  return r;
}

// --- memory ----------------------------------------------------------------------------------------------------------------------------

int AmdCoreKfdProcess::ioctl_alloc_memory(ByteView args, IKfdSvmRanges& svm) {
  KfdAllocArgs a;
  if (!kfd_decode_alloc_memory(args, a)) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  Gpu* g = gpu(a.gpu_id);
  KfdAllocDevice device;
  device.primary_context = primary_;
  device.gpu_known = g != nullptr;
  device.page_bytes = page_bytes_;
  if (g != nullptr) {
    device.large_bar = g->info.large_bar;
    device.doorbell_slice_bytes = g->info.doorbell_slice_bytes;
    device.mmio_remap_available = g->info.mmio_remap_bus_address != 0;
  }
  int r = kfd_check_alloc_memory_request(a, device, svm);
  if (r != 0) [[unlikely]] return r;
  r = bind(*g);
  if (r != 0) [[unlikely]] return r;
  r = kfd_check_alloc_memory_kind(a, device);
  if (r != 0) [[unlikely]] return r;

  KfdMemoryRequest request;
  request.gpu_id = a.gpu_id;
  request.flags = a.flags;
  request.va_addr = a.va_addr;
  request.size = a.size;
  request.offset = a.mmap_offset;
  if ((a.flags & k::kKfdIocAllocMemFlagsDoorbell) != 0) {
    request.offset = platform_.process_doorbells(a.gpu_id);
    if (request.offset == 0) [[unlikely]] return kEnomem;
  } else if ((a.flags & k::kKfdIocAllocMemFlagsMmioRemap) != 0) {
    request.offset = g->info.mmio_remap_bus_address;
  }
  KfdMemoryCreated created;
  r = platform_.create_memory(request, &created);
  if (r != 0) [[unlikely]] return r;

  const Optional<uint32_t> index = new_index(*g);
  const uint64_t handle = kfd_memory_handle(a.gpu_id, index.value_or(0));
  if (!index.has_value() || !memory_.put(handle, created.memory)) [[unlikely]] {
    uint64_t freed = 0;
    (void)platform_.free_memory(a.gpu_id, created.memory, &freed);
    return kEfault;   // the reference's answer to a handle that could not be made
  }
  g->free_hint = *index + 1;
  if ((a.flags & k::kKfdIocAllocMemFlagsVram) != 0) {
    // An AQL queue buffer is mapped twice: only half of it is allocated.
    const uint64_t size = (a.flags & k::kKfdIocAllocMemFlagsAqlQueueMem) != 0 ? a.size >> 1 : a.size;
    const uint64_t mask = uint64_t{page_bytes_} - 1;
    const uint64_t aligned = size > UINT64_MAX - mask ? UINT64_MAX & ~mask : (size + mask) & ~mask;
    g->state.vram_usage += aligned;
  }
  const uint64_t mmap_offset =
      (a.flags & k::kKfdIocAllocMemFlagsMmioRemap) != 0 ? kfd_mmap_offset(KfdMmapType::kMmio, a.gpu_id) : created.mmap_offset;
  (void)kfd_encode_alloc_memory_result(args, handle, mmap_offset);
  return 0;
}

int AmdCoreKfdProcess::ioctl_free_memory(ByteView args) {
  namespace f = k::kfd_ioctl_free_memory_of_gpu_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint64_t handle = field(args, f::handle);
  kernel::ScopedMutex hold(lock_);
  // The signal page lives until the process ends.
  if (signal_handle_ != 0 && signal_handle_ == handle) [[unlikely]] return kEperm;
  Gpu* g = gpu(kfd_handle_gpu_id(handle));
  if (g == nullptr) [[unlikely]] return kEinval;
  const uint64_t* memory = memory_.find(handle);
  if (memory == nullptr) [[unlikely]] return kEinval;
  const uint64_t object = *memory;
  platform_.wait_reset_complete();
  uint64_t freed = 0;
  const int r = platform_.free_memory(g->info.gpu_id, object, &freed);
  if (r == 0) {
    // A buffer that could not be freed keeps its handle for the clean-up at process end.
    (void)memory_.remove(handle);
    const uint32_t index = kfd_handle_index(handle);
    g->free_hint = index < g->free_hint ? index : g->free_hint;
  }
  g->state.vram_usage = freed > g->state.vram_usage ? 0 : g->state.vram_usage - freed;
  return r;
}

int AmdCoreKfdProcess::ioctl_map_memory(ByteView args) {
  namespace f = k::kfd_ioctl_map_memory_to_gpu_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint64_t handle = field(args, f::handle);
  const uint32_t n_devices = field32(args, f::n_devices);
  const uint32_t n_success = field32(args, f::n_success);
  if (n_devices == 0) [[unlikely]] return kEinval;
  if (n_success > n_devices) [[unlikely]] return kEinval;
  ByteBuffer ids(allocator_);
  int r = copy_words(field(args, f::device_ids_array_ptr), n_devices, ids);
  if (r != 0) [[unlikely]] return r;
  const ConstByteView list = ids.view();

  uint32_t owner_id = 0;
  uint64_t object = 0;
  {
    kernel::ScopedMutex hold(lock_);
    Gpu* owner = gpu(kfd_handle_gpu_id(handle));
    if (owner == nullptr) [[unlikely]] return kEinval;
    r = bind(*owner);
    if (r != 0) [[unlikely]] return r;
    const uint64_t* memory = memory_.find(handle);
    if (memory == nullptr) [[unlikely]] return kEnomem;
    object = *memory;
    owner_id = owner->info.gpu_id;
    for (uint32_t i = n_success; i < n_devices; ++i) {
      Gpu* peer = gpu(word_at(list, i));
      if (peer == nullptr) [[unlikely]] return kEinval;
      r = bind(*peer);
      if (r != 0) [[unlikely]] return r;
      r = platform_.map_memory(peer->info.gpu_id, object);
      if (r != 0) [[unlikely]] return r;
      store(args, f::n_success, i + 1);
    }
    r = platform_.sync_memory(owner_id, object);
    if (r != 0) [[unlikely]] return r;
  }
  // The TLBs are flushed after the page-table updates have completed, on every GPU of the list.
  for (uint32_t i = 0; i < n_devices; ++i) {
    const uint32_t id = word_at(list, i);
    bool known = false;
    {
      kernel::ScopedMutex hold(lock_);
      known = gpu(id) != nullptr;
    }
    if (known) platform_.flush_tlb(id);
  }
  return 0;
}

int AmdCoreKfdProcess::ioctl_unmap_memory(ByteView args) {
  namespace f = k::kfd_ioctl_unmap_memory_from_gpu_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint64_t handle = field(args, f::handle);
  const uint32_t n_devices = field32(args, f::n_devices);
  const uint32_t n_success = field32(args, f::n_success);
  if (n_devices == 0) [[unlikely]] return kEinval;
  if (n_success > n_devices) [[unlikely]] return kEinval;
  ByteBuffer ids(allocator_);
  int r = copy_words(field(args, f::device_ids_array_ptr), n_devices, ids);
  if (r != 0) [[unlikely]] return r;
  const ConstByteView list = ids.view();

  kernel::ScopedMutex hold(lock_);
  Gpu* owner = gpu(kfd_handle_gpu_id(handle));
  if (owner == nullptr) [[unlikely]] return kEinval;
  const uint64_t* memory = memory_.find(handle);
  if (memory == nullptr) [[unlikely]] return kEnomem;
  const uint64_t object = *memory;
  for (uint32_t i = n_success; i < n_devices; ++i) {
    Gpu* peer = gpu(word_at(list, i));
    if (peer == nullptr) [[unlikely]] return kEinval;
    r = platform_.unmap_memory(peer->info.gpu_id, object);
    if (r != 0) [[unlikely]] return r;
    store(args, f::n_success, i + 1);
  }
  const bool flush = kfd_flush_tlb_after_unmap(owner->info.gc, owner->info.sdma_fw_version);
  if (flush) {
    r = platform_.sync_memory(owner->info.gpu_id, object);
    if (r != 0) [[unlikely]] return r;
  }
  for (uint32_t i = 0; i < n_devices; ++i) {
    Gpu* peer = gpu(word_at(list, i));
    if (peer == nullptr) continue;
    if (flush) platform_.flush_tlb(peer->info.gpu_id);
    // The DMA mapping goes only after the flush, so the GPU cannot fault on an address the IOMMU no longer translates.
    r = platform_.dma_unmap(peer->info.gpu_id, object);
    if (r != 0) [[unlikely]] return r;
  }
  return 0;
}

int AmdCoreKfdProcess::ioctl_available_memory(ByteView args) {
  namespace f = k::kfd_ioctl_get_available_memory_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  Gpu* g = gpu(field32(args, f::gpu_id));
  if (g == nullptr) [[unlikely]] return kEinval;
  const uint64_t available = platform_.available_memory(g->info.gpu_id);
  const uint64_t align = g->info.apu_prefer_gtt ? uint64_t{page_bytes_} : kKfdVramAvailabilityAlign;
  store(args, f::available, available & ~(align - 1));
  return 0;
}

// --- per-GPU settings ------------------------------------------------------------------------------------------------------------------

int AmdCoreKfdProcess::ioctl_set_memory_policy(ByteView args) {
  namespace f = k::kfd_ioctl_set_memory_policy_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  KfdCachePolicy policy;
  policy.default_policy = field32(args, f::default_policy);
  policy.alternate_policy = field32(args, f::alternate_policy);
  policy.alternate_aperture_base = field(args, f::alternate_aperture_base);
  policy.alternate_aperture_size = field(args, f::alternate_aperture_size);
  policy.misc_process_flag = field32(args, f::misc_process_flag);
  const auto valid = [](uint32_t p) { return p == k::kKfdIocCachePolicyCoherent || p == k::kKfdIocCachePolicyNoncoherent; };
  if (!valid(policy.default_policy)) [[unlikely]] return kEinval;
  if (!valid(policy.alternate_policy)) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  Gpu* g = gpu(field32(args, f::gpu_id));
  if (g == nullptr) [[unlikely]] return kEinval;
  if (bind(*g) != 0) [[unlikely]] return kEsrch;
  if (!platform_.set_cache_policy(g->info.gpu_id, policy)) [[unlikely]] return kEinval;
  return 0;
}

int AmdCoreKfdProcess::ioctl_set_scratch_backing_va(ByteView args) {
  namespace f = k::kfd_ioctl_set_scratch_backing_va_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint64_t va = field(args, f::va_addr);
  uint32_t gpu_id = 0;
  {
    kernel::ScopedMutex hold(lock_);
    Gpu* g = gpu(field32(args, f::gpu_id));
    if (g == nullptr) [[unlikely]] return kEinval;
    const int r = bind(*g);
    if (r != 0) [[unlikely]] return r;
    g->state.scratch_backing_va = va;
    gpu_id = g->info.gpu_id;
  }
  platform_.set_scratch_backing(gpu_id, va);
  return 0;
}

int AmdCoreKfdProcess::ioctl_get_tile_config(ByteView args) {
  namespace f = k::kfd_ioctl_get_tile_config_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t gpu_id = field32(args, f::gpu_id);
  {
    kernel::ScopedMutex hold(lock_);
    if (gpu(gpu_id) == nullptr) [[unlikely]] return kEinval;
  }
  KfdTileConfig config;
  platform_.tile_config(gpu_id, &config);
  store(args, f::gb_addr_config, config.gb_addr_config);
  store(args, f::num_banks, config.num_banks);
  store(args, f::num_ranks, config.num_ranks);

  ByteBuffer bytes(allocator_);
  // The caller's count, lowered to the device's: as many entries as both have.
  uint32_t count = field32(args, f::num_tile_configs);
  count = count > config.tile_config.size() ? static_cast<uint32_t>(config.tile_config.size()) : count;
  store(args, f::num_tile_configs, count);
  if (!put_words(config.tile_config, count, bytes)) [[unlikely]] return kEnomem;
  if (count != 0 && !platform_.copy_to_user(field(args, f::tile_config_ptr), bytes.view())) [[unlikely]] {
    store(args, f::num_tile_configs, 0);
    return kEfault;
  }
  count = field32(args, f::num_macro_tile_configs);
  count = count > config.macro_tile_config.size() ? static_cast<uint32_t>(config.macro_tile_config.size()) : count;
  store(args, f::num_macro_tile_configs, count);
  if (!put_words(config.macro_tile_config, count, bytes)) [[unlikely]] return kEnomem;
  if (count != 0 && !platform_.copy_to_user(field(args, f::macro_tile_config_ptr), bytes.view())) [[unlikely]] {
    store(args, f::num_macro_tile_configs, 0);
    return kEfault;
  }
  return 0;
}

int AmdCoreKfdProcess::ioctl_set_trap_handler(ByteView args) {
  namespace f = k::kfd_ioctl_set_trap_handler_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  Gpu* g = gpu(field32(args, f::gpu_id));
  if (g == nullptr) [[unlikely]] return kEinval;
  if (bind(*g) != 0) [[unlikely]] return kEsrch;
  g->state.tba = field(args, f::tba_addr);
  g->state.tma = field(args, f::tma_addr);
  platform_.set_trap_handler(g->info.gpu_id, g->state.tba, g->state.tma);
  return 0;
}

int AmdCoreKfdProcess::ioctl_get_clock_counters(ByteView args) {
  namespace f = k::kfd_ioctl_get_clock_counters_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t gpu_id = field32(args, f::gpu_id);
  bool known = false;
  {
    kernel::ScopedMutex hold(lock_);
    known = gpu(gpu_id) != nullptr;
  }
  // A node without a GPU (a CPU node) reads 0 for the GPU counter; the call itself never fails.
  store(args, f::gpu_clock_counter, known ? platform_.gpu_clock_counter(gpu_id) : 0);
  store(args, f::cpu_clock_counter, platform_.raw_monotonic_ns());
  store(args, f::system_clock_counter, platform_.boot_time_ns());
  store(args, f::system_clock_freq, kKfdSystemClockFrequency);
  return 0;
}

// --- queues ----------------------------------------------------------------------------------------------------------------------------

int AmdCoreKfdProcess::ioctl_destroy_queue(ByteView args) {
  namespace f = k::kfd_ioctl_destroy_queue_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  return queues_.destroy(field32(args, f::queue_id));
}

int AmdCoreKfdProcess::ioctl_update_queue(ByteView args, uint64_t user_limit) {
  namespace f = k::kfd_ioctl_update_queue_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t percentage = field32(args, f::queue_percentage);
  const uint32_t priority = field32(args, f::queue_priority);
  const uint64_t ring = field(args, f::ring_base_address);
  const uint32_t ring_size = field32(args, f::ring_size);
  if ((percentage & 0xFF) > k::kKfdMaxQueuePercentage) [[unlikely]] return kEinval;
  if (priority > k::kKfdMaxQueuePriority) [[unlikely]] return kEinval;
  if (ring != 0 && !reachable(ring, sizeof(uint64_t), user_limit)) [[unlikely]] return kEfault;
  if (ring_size != 0 && !power_of_two(ring_size)) [[unlikely]] return kEinval;
  KfdQueueUpdate update;
  update.ring_address = ring;
  update.ring_size = ring_size < k::kKfdMinQueueRingSize ? k::kKfdMinQueueRingSize : ring_size;
  update.percentage = percentage & 0xFF;
  update.target_xcc = (percentage >> 8) & 0xFF;   // bits 15:8: the PM4 target XCC
  update.priority = priority;
  kernel::ScopedMutex hold(lock_);
  return queues_.update(field32(args, f::queue_id), update);
}

int AmdCoreKfdProcess::ioctl_set_cu_mask(ByteView args) {
  namespace f = k::kfd_ioctl_set_cu_mask_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  uint32_t bits = field32(args, f::num_cu_mask);
  if (bits % 32 != 0) [[unlikely]] return kEinval;
  if (bits == 0) [[unlikely]] return kEinval;
  // A longer mask is cut to its first 1024 bits.
  bits = bits > kKfdMaxCuMaskBits ? kKfdMaxCuMaskBits : bits;
  const uint32_t words = bits / 32;
  ByteBuffer bytes(allocator_);
  const int r = copy_words(field(args, f::cu_mask_ptr), words, bytes);
  if (r != 0) [[unlikely]] return r;
  uint32_t mask[kKfdMaxCuMaskBits / 32] = {};
  for (uint32_t i = 0; i < words; ++i) mask[i] = word_at(bytes.view(), i);
  kernel::ScopedMutex hold(lock_);
  return queues_.set_cu_mask(field32(args, f::queue_id), ArrayView<const uint32_t>(mask, words), bits);
}

int AmdCoreKfdProcess::ioctl_get_queue_wave_state(ByteView args) {
  namespace f = k::kfd_ioctl_get_queue_wave_state_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  uint32_t ctl_used = field32(args, f::ctl_stack_used_size);
  uint32_t save_used = field32(args, f::save_area_used_size);
  kernel::ScopedMutex hold(lock_);
  const int r = queues_.wave_state(field32(args, f::queue_id), field(args, f::ctl_stack_address), &ctl_used, &save_used);
  store(args, f::ctl_stack_used_size, ctl_used);
  store(args, f::save_area_used_size, save_used);
  return r;
}

int AmdCoreKfdProcess::ioctl_alloc_queue_gws(ByteView args) {
  namespace f = k::kfd_ioctl_alloc_queue_gws_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t queue_id = field32(args, f::queue_id);
  const bool attach = field32(args, f::num_gws) != 0;
  int r = 0;
  {
    kernel::ScopedMutex hold(lock_);
    const Optional<uint32_t> gpu_id = queues_.queue_gpu(queue_id);
    if (!gpu_id.has_value()) [[unlikely]] return kEinval;
    Gpu* g = gpu(*gpu_id);
    if (g == nullptr) [[unlikely]] return kEinval;
    if (g->info.gws_size == 0) [[unlikely]] return kEnodev;
    if (g->info.no_hws) [[unlikely]] return kEnodev;
    if (debug_trap_enabled_ && !g->info.debugger_keeps_gws) [[unlikely]] return kEbusy;
    // One queue of the process per GPU may hold GWS; detaching needs a holder.
    if (attach && g->state.num_gws != 0) [[unlikely]] return kEbusy;
    if (!attach && g->state.num_gws == 0) [[unlikely]] return kEinval;
    uint64_t gws_memory = 0;
    if (kfd_gws_needs_memory(g->info.gc, g->info.mes)) {
      if (attach) {
        r = platform_.add_gws(g->info.gpu_id, &gws_memory);
      } else {
        // The queue's own object: a queue that does not hold GWS has none.
        r = platform_.remove_gws(g->info.gpu_id, g->state.gws_queue == queue_id ? g->gws_memory : 0);
      }
      if (r != 0) [[unlikely]] return r;
    }
    g->state.num_gws = attach ? g->info.gws_size : 0;
    g->state.gws_queue = attach ? queue_id : 0;
    g->gws_memory = attach ? gws_memory : 0;
    r = queues_.set_gws(queue_id, attach, gws_memory);
  }
  store(args, f::first_gws, 0);
  return r;
}

}  // namespace hardware::amd_core
