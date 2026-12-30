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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xUserqDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"

namespace hardware::amd_navi3x {

namespace {

constexpr uint64_t kPage = kGpuPageBytes;

// handle = (chunk + 1) << 16 | first page << 8 | pages: never 0, and every part is checked on free().
constexpr uint64_t encode_handle(uint32_t chunk, uint32_t first, uint32_t pages) {
  return uint64_t{chunk + 1} << 16 | uint64_t{first} << 8 | pages;
}

}  // namespace

// --- the pool -----------------------------------------------------------------------------------------------------------------------------

bool AmdNavi3xUserqPool::take(uint32_t index, uint32_t pages, amd_core::UserqBuffer* out) {
  Chunk& c = chunks_[index];
  const uint64_t mask = run_mask(pages);
  for (uint32_t first = 0; first + pages <= kChunkPages; ++first) {
    const uint64_t run = mask << first;
    if ((c.used & run) != 0) continue;
    ByteView view;
    if (!c.buffer.cpu.try_subview(uint64_t{first} * kPage, uint64_t{pages} * kPage, &view)) [[unlikely]] return false;
    view.fill(0);
    c.used |= run;
    out->cpu = view;
    out->gpu_address = c.buffer.gpu + uint64_t{first} * kPage;
    out->handle = encode_handle(index, first, pages);
    return true;
  }
  return false;
}

bool AmdNavi3xUserqPool::allocate(uint64_t bytes, amd_core::UserqBuffer* out) {
  if (bytes == 0 || bytes > uint64_t{kChunkPages} * kPage) [[unlikely]] return false;
  const uint32_t pages = static_cast<uint32_t>((bytes + kPage - 1) / kPage);
  kernel::ScopedMutex guard(lock_);
  for (uint32_t i = 0; i < kMaxChunks; ++i) {
    if (chunks_[i].buffer.valid() && take(i, pages, out)) return true;
  }
  for (uint32_t i = 0; i < kMaxChunks; ++i) {
    if (chunks_[i].buffer.valid()) continue;
    GttBuffer b;
    const MemoryStatus status = memory_.allocate(uint64_t{kChunkPages} * kPage, &b);
    if (status != MemoryStatus::kOk) [[unlikely]] {
      // A buffer kept after a failed TLB flush is not handed out: the GPU would read through stale entries.
      if (b.valid()) (void)memory_.release(b);
      return false;
    }
    chunks_[i].buffer = b;
    chunks_[i].used = 0;
    return take(i, pages, out);
  }
  return false;
}

void AmdNavi3xUserqPool::free(const amd_core::UserqBuffer& buffer) {
  const uint64_t h = buffer.handle;
  const uint32_t pages = static_cast<uint32_t>(h & 0xFF);
  const uint32_t first = static_cast<uint32_t>((h >> 8) & 0xFF);
  const uint64_t chunk_plus_one = h >> 16;
  kernel::ScopedMutex guard(lock_);
  const bool shape = chunk_plus_one != 0 && chunk_plus_one <= kMaxChunks && pages != 0 && pages <= kChunkPages && first + pages <= kChunkPages;
  if (!shape) [[unlikely]] {
    __atomic_add_fetch(&stray_, 1, __ATOMIC_RELAXED);
    return;
  }
  Chunk& c = chunks_[chunk_plus_one - 1];
  const uint64_t run = run_mask(pages) << first;
  if (!c.buffer.valid() || (c.used & run) != run || buffer.gpu_address != c.buffer.gpu + uint64_t{first} * kPage) [[unlikely]] {
    __atomic_add_fetch(&stray_, 1, __ATOMIC_RELAXED);
    return;
  }
  c.used &= ~run;
  if (c.used == 0) {
    (void)memory_.release(c.buffer);
    c.buffer = GttBuffer{};
  }
}

void AmdNavi3xUserqPool::release_all() {
  kernel::ScopedMutex guard(lock_);
  for (Chunk& c : chunks_) {
    if (c.buffer.valid()) (void)memory_.release(c.buffer);
    c.buffer = GttBuffer{};
    c.used = 0;
  }
}

uint32_t AmdNavi3xUserqPool::pages_used() const {
  kernel::ScopedMutex guard(lock_);
  uint32_t n = 0;
  for (const Chunk& c : chunks_) n += static_cast<uint32_t>(__builtin_popcountll(c.used));
  return n;
}

uint32_t AmdNavi3xUserqPool::chunks() const {
  kernel::ScopedMutex guard(lock_);
  uint32_t n = 0;
  for (const Chunk& c : chunks_) n += c.buffer.valid();
  return n;
}

// --- the device ---------------------------------------------------------------------------------------------------------------------------

const char* userq_device_status_name(UserqDeviceStatus status) {
  switch (status) {
    case UserqDeviceStatus::kOk: return "ok";
    case UserqDeviceStatus::kNotReady: return "kernel memory not ready";
    case UserqDeviceStatus::kNoMemory: return "out of memory";
    case UserqDeviceStatus::kBusy: return "busy";
  }
  return "unknown";
}

AmdNavi3xUserqDevice::AmdNavi3xUserqDevice(allocators::IAllocator& allocator, AmdNavi3xMemory& memory, amd_core::AmdCoreMes* mes,
                                           driver::ITimeSource& time, const UserqDeviceConfig& config)
    : allocator_(allocator), memory_(memory), time_(time), config_(config), pool_(memory), mes_(mes) {}

void AmdNavi3xUserqDevice::set_mes(amd_core::AmdCoreMes* mes) {
  kernel::ScopedMutex guard(mes_lock_);
  mes_ = mes;
}

void AmdNavi3xUserqDevice::pause_mes() {
  mes_lock_.lock();
  mes_ = nullptr;
}

void AmdNavi3xUserqDevice::resume_mes(amd_core::AmdCoreMes* mes) {
  mes_ = mes;
  mes_lock_.unlock();
}

bool AmdNavi3xUserqDevice::has_mes() {
  kernel::ScopedMutex guard(mes_lock_);
  return mes_ != nullptr;
}

int AmdNavi3xUserqDevice::add_queue(amd_core::MesUserQueue& queue, uint32_t userq_flags) {
  kernel::ScopedMutex guard(mes_lock_);
  if (mes_ == nullptr) [[unlikely]] return amd_core::userq::kEnodev;
  amd_core::AmdCoreMesUserq frames(*mes_, config_.context_indices);
  return frames.add_queue(queue, userq_flags);
}

int AmdNavi3xUserqDevice::remove_queue(uint32_t doorbell_offset, uint64_t gang_context_address, amd_core::MesQueueType type, bool context_indices,
                                       uint32_t gang_index) {
  kernel::ScopedMutex guard(mes_lock_);
  if (mes_ == nullptr) [[unlikely]] return amd_core::userq::kEnodev;
  amd_core::AmdCoreMesUserq frames(*mes_, config_.context_indices);
  return frames.remove_queue(doorbell_offset, gang_context_address, type, context_indices, gang_index);
}

AmdNavi3xUserqDevice::~AmdNavi3xUserqDevice() { release(); }

UserqDeviceStatus AmdNavi3xUserqDevice::init(const UserqRegisterDefaults& defaults) {
  if (ready()) [[unlikely]] return UserqDeviceStatus::kBusy;
  if (!memory_.ready()) [[unlikely]] return UserqDeviceStatus::kNotReady;
  defaults_ = defaults;
  GttBuffer b;
  const MemoryStatus status = memory_.allocate(amd_core::AmdCoreSeq64::kBytes, &b);
  if (status != MemoryStatus::kOk) [[unlikely]] {
    if (b.valid()) (void)memory_.release(b);
    return UserqDeviceStatus::kNoMemory;
  }
  seq64_buffer_ = b;
  ArrayView<uint64_t> slots;
  if (!b.cpu.try_cast<uint64_t>(&slots)) [[unlikely]] {
    release();
    return UserqDeviceStatus::kNoMemory;
  }
  const amd_core::ReservedVa va = amd_core::reserved_va(config_.va_bits);
  seq64_ = UniquePointer<amd_core::AmdCoreSeq64>::make(allocator_, slots, b.gpu, b.bus, va.seq64_start);
  if (!seq64_ || !seq64_->valid()) [[unlikely]] {
    release();
    return UserqDeviceStatus::kNoMemory;
  }
  core_ = UniquePointer<amd_core::AmdCoreUserqDevice>::make(allocator_, allocator_, *seq64_, time_);
  if (!core_) [[unlikely]] {
    release();
    return UserqDeviceStatus::kNoMemory;
  }
  return UserqDeviceStatus::kOk;
}

UserqDeviceStatus AmdNavi3xUserqDevice::fini() {
  if (core_ && core_->registered() != 0) [[unlikely]] return UserqDeviceStatus::kBusy;
  release();
  return UserqDeviceStatus::kOk;
}

void AmdNavi3xUserqDevice::release() {
  core_.reset();
  seq64_.reset();
  pool_.release_all();
  if (seq64_buffer_.valid()) (void)memory_.release(seq64_buffer_);
  seq64_buffer_ = GttBuffer{};
  __atomic_store_n(&reset_requested_, false, __ATOMIC_RELEASE);
}

void AmdNavi3xUserqDevice::user_end_of_pipe(uint32_t doorbell) {
  if (!core_) [[unlikely]] return;
  if (!core_->doorbells().find(doorbell).has_value()) {
    __atomic_add_fetch(&unknown_, 1, __ATOMIC_RELAXED);
    return;
  }
  const uint32_t n = core_->on_end_of_pipe(doorbell);
  __atomic_add_fetch(&signalled_, n, __ATOMIC_RELAXED);
}

void AmdNavi3xUserqDevice::user_sdma_fence(uint32_t doorbell) { user_end_of_pipe(doorbell); }

uint32_t AmdNavi3xUserqDevice::check_watchdog() {
  if (!core_) return 0;
  uint32_t ids[16] = {};
  const uint32_t n = core_->expired(ArrayView<uint32_t>(ids, 16));
  if (n == 0) return 0;
  __atomic_store_n(&last_hung_, ids[0], __ATOMIC_RELAXED);
  request_reset();
  return n;
}

}  // namespace hardware::amd_navi3x
