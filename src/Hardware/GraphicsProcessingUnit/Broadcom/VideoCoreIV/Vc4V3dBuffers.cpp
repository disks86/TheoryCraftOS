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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dBuffers.hpp"

namespace hardware::vc4_v3d {

const char* buffer_error_name(BufferError error) {
  static constexpr const char* kNames[] = {"none", "bad size", "out of memory", "outside the DMA window", "bad shader", "bad advice", "not supported",
                                           "not found"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

namespace {
constexpr uint32_t round_to_pages(uint32_t bytes) { return (bytes + (kPageBytes - 1)) & ~(kPageBytes - 1); }
}  // namespace

bool Vc4V3dBufferManager::owns(const Vc4V3dBuffer* buffer) const {
  kernel::ScopedMutex guard(mutex_);
  return buffer && buffers_.contains(buffer);
}

bool Vc4V3dBufferManager::take_cached(uint32_t bytes, driver::DmaBuffer* memory, uint32_t* bus) {
  // Newest first: its lines are the likeliest to be cached still.
  for (uint32_t i = cache_count_; i-- > 0;) {
    if (cache_[i].memory.size() != bytes) continue;
    *memory = static_cast<driver::DmaBuffer&&>(cache_[i].memory);
    *bus = cache_[i].bus;
    for (uint32_t k = i; k + 1 < cache_count_; ++k) {
      cache_[k].memory = static_cast<driver::DmaBuffer&&>(cache_[k + 1].memory);
      cache_[k].bus = cache_[k + 1].bus;
    }
    --cache_count_;
    cache_bytes_ -= bytes;
    // Zeroed again: the last owner's data must not reach the next one, through the CPU or through the GPU.
    memory->view().fill(0);
    memory->clean();
    return true;
  }
  return false;
}

BufferError Vc4V3dBufferManager::try_allocate(uint32_t bytes, driver::DmaBuffer* memory, uint32_t* bus) {
  if (!memory->allocate(allocator_, bytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return BufferError::OutOfMemory;
  const Optional<uint32_t> address = bus_address(window_, memory->bus(), memory->size());
  if (!address) [[unlikely]] {
    memory->release();
    return BufferError::OutsideWindow;
  }
  memory->clean();   // (the allocator zeroed it through the CPU's caches)
  *bus = *address;
  return BufferError::None;
}

BufferError Vc4V3dBufferManager::allocate_memory(uint32_t bytes, driver::DmaBuffer* memory, uint32_t* bus) {
  if (take_cached(bytes, memory, bus)) {
    ++statistics_.cache_hits;
    return BufferError::None;
  }
  ++statistics_.cache_misses;
  BufferError error = try_allocate(bytes, memory, bus);
  if (error != BufferError::OutOfMemory) return error;
  // Memory pressure (9, "Purgeable buffers"): give back what nobody needs and try once more.
  if (purge_locked() == 0) [[unlikely]] return error;
  return try_allocate(bytes, memory, bus);
}

BufferError Vc4V3dBufferManager::create(uint32_t bytes, BufferKind kind, Vc4V3dBuffer** out) {
  *out = nullptr;
  if (bytes == 0 || bytes > kMaxBufferBytes || kind == BufferKind::Shader) [[unlikely]] return BufferError::BadSize;
  const uint32_t rounded = round_to_pages(bytes);
  kernel::ScopedMutex guard(mutex_);
  Vc4V3dBuffer* buffer = buffers_.emplace(kind);
  if (!buffer) [[unlikely]] return BufferError::OutOfMemory;
  const BufferError error = allocate_memory(rounded, &buffer->memory_, &buffer->bus_);
  if (error != BufferError::None) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return error;
  }
  buffer->bytes_ = rounded;
  buffer->madvise_ = kind == BufferKind::User ? Madvise::WillNeed : Madvise::NotSupported;
  ++statistics_.created;
  ++statistics_.live;
  statistics_.live_bytes += rounded;
  *out = buffer;
  return BufferError::None;
}

BufferError Vc4V3dBufferManager::create_shader(ConstByteView code, Vc4V3dBuffer** out) {
  *out = nullptr;
  if (code.empty() || code.size() > kMaxBufferBytes - kShaderPlacementSlack) [[unlikely]] return BufferError::BadSize;
  UniquePointer<Vc4V3dValidatedShader> shader = UniquePointer<Vc4V3dValidatedShader>::make(allocator_, allocator_);
  if (!shader) [[unlikely]] return BufferError::OutOfMemory;
  const ShaderError checked = validate_shader(code, shader.get());
  kernel::ScopedMutex guard(mutex_);
  last_shader_error_ = checked;
  last_shader_error_ip_ = shader->error_ip;
  if (checked == ShaderError::OutOfMemory) [[unlikely]] return BufferError::OutOfMemory;
  if (checked != ShaderError::None) [[unlikely]] return BufferError::BadShader;
  const uint32_t offset = shader_placement_offset(++shader_counter_);
  const uint32_t code_bytes = shader->instructions * 8;   // (validate_shader() bounded it by code.size())
  const uint32_t rounded = round_to_pages(offset + code_bytes);
  Vc4V3dBuffer* buffer = buffers_.emplace(BufferKind::Shader);
  if (!buffer) [[unlikely]] return BufferError::OutOfMemory;
  const BufferError error = allocate_memory(rounded, &buffer->memory_, &buffer->bus_);
  if (error != BufferError::None) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return error;
  }
  if (!place_shader(code, shader->instructions, offset, buffer->memory_.view())) [[unlikely]] {   // (cannot happen: the buffer was sized for it)
    buffer->memory_.release();
    (void)buffers_.erase(buffer);
    return BufferError::BadSize;
  }
  buffer->memory_.clean();
  buffer->bytes_ = rounded;
  buffer->shader_offset_ = offset;
  buffer->madvise_ = Madvise::NotSupported;
  buffer->shader_ = static_cast<UniquePointer<Vc4V3dValidatedShader>&&>(shader);
  ++statistics_.created;
  ++statistics_.live;
  statistics_.live_bytes += rounded;
  *out = buffer;
  return BufferError::None;
}

void Vc4V3dBufferManager::free_buffer(Vc4V3dBuffer* buffer) {
  --statistics_.live;
  if (buffer->madvise_ != Madvise::Purged) statistics_.live_bytes -= buffer->bytes_;
  ++statistics_.destroyed;
  driver::DmaBuffer& memory = buffer->memory_;
  const uint64_t bytes = memory.size();
  if (memory.valid() && bytes <= kCacheBytes) {
    // Make room: the oldest entries go first.
    while (cache_count_ > 0 && (cache_count_ == kCacheEntries || cache_bytes_ + bytes > kCacheBytes)) {
      cache_bytes_ -= cache_[0].memory.size();
      cache_[0].memory.release();
      for (uint32_t k = 0; k + 1 < cache_count_; ++k) {
        cache_[k].memory = static_cast<driver::DmaBuffer&&>(cache_[k + 1].memory);
        cache_[k].bus = cache_[k + 1].bus;
      }
      --cache_count_;
    }
    cache_[cache_count_].memory = static_cast<driver::DmaBuffer&&>(memory);
    cache_[cache_count_].bus = buffer->bus_;
    ++cache_count_;
    cache_bytes_ += bytes;
  }
  memory.release();
  (void)buffers_.erase(buffer);
}

BufferError Vc4V3dBufferManager::destroy(Vc4V3dBuffer* buffer) {
  kernel::ScopedMutex guard(mutex_);
  if (!buffer || !buffers_.contains(buffer) || buffer->destroy_pending_) [[unlikely]] return BufferError::NotFound;
  if (buffer->uses_ > 0) {
    buffer->destroy_pending_ = true;
    return BufferError::None;
  }
  free_buffer(buffer);
  return BufferError::None;
}

bool Vc4V3dBufferManager::acquire(Vc4V3dBuffer* buffer) {
  kernel::ScopedMutex guard(mutex_);
  if (!buffer || !buffers_.contains(buffer) || buffer->destroy_pending_ || buffer->madvise_ == Madvise::Purged) [[unlikely]] return false;
  ++buffer->uses_;
  return true;
}

void Vc4V3dBufferManager::release(Vc4V3dBuffer* buffer) {
  kernel::ScopedMutex guard(mutex_);
  if (!buffer || !buffers_.contains(buffer) || buffer->uses_ == 0) [[unlikely]] return;
  if (--buffer->uses_ == 0 && buffer->destroy_pending_) free_buffer(buffer);
}

BufferError Vc4V3dBufferManager::madvise(Vc4V3dBuffer* buffer, Madvise advice, bool* retained) {
  *retained = false;
  if (advice != Madvise::WillNeed && advice != Madvise::DontNeed) [[unlikely]] return BufferError::BadAdvice;
  kernel::ScopedMutex guard(mutex_);
  if (!buffer || !buffers_.contains(buffer) || buffer->destroy_pending_) [[unlikely]] return BufferError::NotFound;
  if (buffer->madvise_ == Madvise::NotSupported) [[unlikely]] return BufferError::NotSupported;
  if (buffer->madvise_ != Madvise::Purged) buffer->madvise_ = advice;
  *retained = buffer->madvise_ != Madvise::Purged;
  return BufferError::None;
}

void Vc4V3dBufferManager::drop_cache() {
  for (uint32_t i = 0; i < cache_count_; ++i) cache_[i].memory.release();
  cache_count_ = 0;
  cache_bytes_ = 0;
}

uint64_t Vc4V3dBufferManager::purge_locked() {
  uint64_t freed = cache_bytes_;
  drop_cache();
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) {
    Vc4V3dBuffer* buffer = buffers_.element(cursor);
    if (buffer->madvise_ != Madvise::DontNeed || buffer->uses_ != 0) continue;
    freed += buffer->memory_.size();
    statistics_.live_bytes -= buffer->bytes_;
    buffer->memory_.release();   // (the bus address and size stay as they were, for the client's bookkeeping; view() is empty)
    buffer->madvise_ = Madvise::Purged;
    ++statistics_.purged;
  }
  return freed;
}

uint64_t Vc4V3dBufferManager::purge() {
  kernel::ScopedMutex guard(mutex_);
  return purge_locked();
}

Vc4V3dBufferStatistics Vc4V3dBufferManager::statistics() const {
  kernel::ScopedMutex guard(mutex_);
  Vc4V3dBufferStatistics s = statistics_;
  s.cached = cache_count_;
  s.cached_bytes = cache_bytes_;
  return s;
}

void Vc4V3dBufferManager::release_all() {
  kernel::ScopedMutex guard(mutex_);
  drop_cache();
  buffers_.clear();
  statistics_.live = 0;
  statistics_.live_bytes = 0;
}

}  // namespace hardware::vc4_v3d
