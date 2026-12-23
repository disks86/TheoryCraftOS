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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxBufferObjects.hpp"

namespace hardware::adreno_a4xx {

namespace {

constexpr uint32_t kIndexBits = 20;
constexpr uint32_t kIndexMask = (1u << kIndexBits) - 1;
constexpr uint32_t kGenerationMask = 0xFFF;
constexpr uint64_t kDestroyWaitUs = 2'000'000;   // past the hang check (500 ms) and one recovery

uint32_t make_handle(uint32_t index, uint16_t generation) { return ((uint32_t{generation} & kGenerationMask) << kIndexBits) | (index + 1); }

BoError from_submit_error(GpuSubmitError error) {
  switch (error) {
    case GpuSubmitError::None: return BoError::None;
    case GpuSubmitError::Stopped: return BoError::Stopped;
    case GpuSubmitError::BadBuffer: return BoError::Invalid;
    case GpuSubmitError::QueueFull: return BoError::QueueFull;
    case GpuSubmitError::NoPower: return BoError::NoPower;
    case GpuSubmitError::RingStuck: return BoError::RingStuck;
    case GpuSubmitError::OutOfMemory: return BoError::OutOfMemory;
  }
  return BoError::Invalid;
}

}  // namespace

const char* bo_error_name(BoError error) {
  static constexpr const char* kNames[] = {"none", "invalid", "no such buffer", "busy", "timed out", "out of memory", "stopped", "queue full",
                                           "no power", "ring stuck"};
  const uint8_t index = static_cast<uint8_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

AdrenoA4xxBufferObjects::~AdrenoA4xxBufferObjects() {
  kernel::ScopedMutex guard(mutex_);
  for (Object& object : objects_) {
    const uint64_t last = object.last_read > object.last_write ? object.last_read : object.last_write;
    if (last != 0) (void)gpu_.wait(last, kDestroyWaitUs);   // (the hang check fails a fence that never comes)
    gpu_.destroy_buffer(&object.buffer);
  }
  objects_.clear();
}

AdrenoA4xxBufferObjects::Object* AdrenoA4xxBufferObjects::lookup_locked(uint32_t handle) {
  const uint32_t index = handle & kIndexMask;
  if (index == 0) [[unlikely]] return nullptr;
  Slot* slot = slots_.get(index - 1);
  if (!slot || !slot->object || (slot->generation & kGenerationMask) != handle >> kIndexBits) [[unlikely]] return nullptr;
  return slot->object;
}

bool AdrenoA4xxBufferObjects::finished(uint64_t fence) {
  // (a fence the GPU never made, after a restart, counts as finished: nothing can still be using the memory for it)
  return fence == 0 || gpu_.wait(fence, 0) != driver::FenceStatus::TimedOut;
}

void AdrenoA4xxBufferObjects::free_object_locked(Object* object) {
  gpu_.destroy_buffer(&object->buffer);
  (void)objects_.erase(object);
}

void AdrenoA4xxBufferObjects::reap_locked() {
  if (zombie_count_ == 0) return;
  ObjectCursor cursor;
  for (bool more = objects_.first(&cursor); more;) {
    Object* object = objects_.element(cursor);
    const uint64_t last = object->last_read > object->last_write ? object->last_read : object->last_write;
    if (object->closed && finished(last)) {
      gpu_.destroy_buffer(&object->buffer);
      --zombie_count_;
      more = objects_.erase(&cursor);
    } else {
      more = objects_.next(&cursor);
    }
  }
}

BoError AdrenoA4xxBufferObjects::create(uint64_t bytes, BoCache cache, uint32_t* handle) {
  if (bytes == 0 || bytes > kGpuVaEnd - kBoPageBytes || static_cast<uint8_t>(cache) > static_cast<uint8_t>(BoCache::Cached)) [[unlikely]]
    return BoError::Invalid;
  const uint64_t rounded = (bytes + kBoPageBytes - 1) & ~(kBoPageBytes - 1);
  kernel::ScopedMutex guard(mutex_);
  reap_locked();
  if (!gpu_.started()) [[unlikely]] return BoError::Stopped;
  if (free_.count() == 0 && slots_.count() >= kMaxBufferObjects) [[unlikely]] return BoError::OutOfMemory;
  GpuBuffer buffer;
  if (!gpu_.create_buffer(rounded, &buffer)) [[unlikely]] return BoError::OutOfMemory;
  Object* object = objects_.emplace();
  if (!object) [[unlikely]] {
    gpu_.destroy_buffer(&buffer);
    return BoError::OutOfMemory;
  }
  object->buffer = util::move(buffer);
  object->cache = cache;
  uint32_t index = 0;
  if (free_.count() != 0) {
    index = free_[free_.count() - 1];
    (void)free_.remove_at(free_.count() - 1);
  } else {
    // A new slot, and room in the free list for it, so that close() never needs memory.
    if (!slots_.push_back(Slot{}) || !free_.reserve(slots_.count())) [[unlikely]] {
      if (slots_.count() != 0 && !slots_[slots_.count() - 1].object) (void)slots_.remove_at(slots_.count() - 1);
      free_object_locked(object);
      return BoError::OutOfMemory;
    }
    index = static_cast<uint32_t>(slots_.count() - 1);
  }
  Slot& slot = slots_[index];
  slot.object = object;
  ++live_count_;
  *handle = make_handle(index, slot.generation);
  return BoError::None;
}

BoError AdrenoA4xxBufferObjects::close(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  Object* object = lookup_locked(handle);
  if (!object) [[unlikely]] return BoError::NoEntry;
  const uint32_t index = (handle & kIndexMask) - 1;
  Slot& slot = slots_[index];
  slot.object = nullptr;
  ++slot.generation;   // (a stale copy of the handle no longer finds the next buffer in this slot)
  (void)free_.push_back(index);   // (reserved by create)
  --live_count_;
  const uint64_t last = object->last_read > object->last_write ? object->last_read : object->last_write;
  if (finished(last)) {
    free_object_locked(object);
  } else {
    object->closed = true;
    ++zombie_count_;
  }
  reap_locked();
  return BoError::None;
}

BoError AdrenoA4xxBufferObjects::info(uint32_t handle, BoInfo* out) {
  kernel::ScopedMutex guard(mutex_);
  const Object* object = lookup_locked(handle);
  if (!object) [[unlikely]] return BoError::NoEntry;
  out->gpu = object->buffer.gpu;
  out->bytes = object->buffer.memory.size();
  out->cache = object->cache;
  out->last_read_fence = object->last_read;
  out->last_write_fence = object->last_write;
  return BoError::None;
}

ByteView AdrenoA4xxBufferObjects::cpu_view(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  const Object* object = lookup_locked(handle);
  return object ? object->buffer.view() : ByteView();
}

BoError AdrenoA4xxBufferObjects::cpu_prep(uint32_t handle, uint32_t op, uint64_t timeout_us) {
  if ((op & ~(kPrepRead | kPrepWrite | kPrepNoSync | kPrepBoost)) != 0) [[unlikely]] return BoError::Invalid;
  uint64_t fence = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    const Object* object = lookup_locked(handle);
    if (!object) [[unlikely]] return BoError::NoEntry;
    // A CPU read waits for the GPU's writes; a CPU write also for its reads.
    const uint64_t uses = object->last_read > object->last_write ? object->last_read : object->last_write;
    fence = (op & kPrepWrite) != 0 ? uses : object->last_write;
  }
  if ((op & kPrepBoost) != 0) (void)gpu_.boost_frequency();   // (a hint: a refused clock change does not fail the call)
  if (fence != 0) {
    if ((op & kPrepNoSync) != 0) {
      if (!gpu_.interrupt_driven()) gpu_.poll();   // (polled: let a finished submission retire first)
      if (gpu_.wait(fence, 0) == driver::FenceStatus::TimedOut) return BoError::Busy;
    } else if (gpu_.wait(fence, timeout_us) == driver::FenceStatus::TimedOut) {
      return BoError::TimedOut;
    }
  }
  kernel::ScopedMutex guard(mutex_);
  const Object* object = lookup_locked(handle);
  if (!object) [[unlikely]] return BoError::NoEntry;   // (closed by another thread meanwhile)
  object->buffer.invalidate();
  return BoError::None;
}

BoError AdrenoA4xxBufferObjects::cpu_fini(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  const Object* object = lookup_locked(handle);
  if (!object) [[unlikely]] return BoError::NoEntry;
  object->buffer.clean();
  return BoError::None;
}

BoError AdrenoA4xxBufferObjects::submit(const BoSubmit& request, uint64_t* fence) {
  const uint64_t count = request.buffers.size();
  if (count > kMaxSubmitBuffers || request.commands.empty() || request.commands.size() > kMaxCommandBuffers) [[unlikely]] return BoError::Invalid;
  kernel::ScopedMutex guard(mutex_);
  reap_locked();
  List<Object*> objects(allocator_);
  if (!objects.reserve(count == 0 ? 1 : count)) [[unlikely]] return BoError::OutOfMemory;
  // The buffer list: known handles, known flags, each buffer once.
  const uint64_t mark = ++submit_mark_;
  for (const BoSubmitBuffer& entry : request.buffers) {
    if ((entry.flags & ~(kBoRead | kBoWrite)) != 0) [[unlikely]] return BoError::Invalid;
    Object* object = lookup_locked(entry.handle);
    if (!object || object->mark == mark) [[unlikely]] return BoError::Invalid;
    object->mark = mark;
    (void)objects.push_back(object);   // (reserved)
  }
  // The commands and their relocations, all checked before any is applied.
  for (const BoCommand& command : request.commands) {
    const uint8_t type = static_cast<uint8_t>(command.type);
    if (type < static_cast<uint8_t>(CommandBufferType::Buffer) || type > static_cast<uint8_t>(CommandBufferType::ContextRestore)) [[unlikely]]
      return BoError::Invalid;
    if (command.submit_index >= count) [[unlikely]] return BoError::Invalid;
    const uint64_t bytes = objects[command.submit_index]->buffer.memory.size();
    if ((command.submit_offset & 3) != 0 || (command.size & 3) != 0 || command.size == 0 || command.submit_offset > bytes ||
        command.size > bytes - command.submit_offset || command.size / 4 > kMaxIbDwords) [[unlikely]]
      return BoError::Invalid;
    for (const BoRelocation& r : command.relocations) {
      if ((r.submit_offset & 3) != 0 || r.submit_offset > bytes - 4 || r.reloc_index >= count || r.shift < -63 || r.shift > 63) [[unlikely]]
        return BoError::Invalid;
      if (r.reloc_offset > UINT64_MAX - objects[r.reloc_index]->buffer.gpu) [[unlikely]] return BoError::Invalid;
    }
  }
  // Relocations: the address of the target buffer patched into the command buffer, little-endian as the CP reads it.
  for (const BoCommand& command : request.commands) {
    if (command.relocations.empty()) continue;
    const Object* target = objects[command.submit_index];
    const ByteView memory = target->buffer.view();
    for (const BoRelocation& r : command.relocations) {
      const uint64_t address = uint64_t{objects[r.reloc_index]->buffer.gpu} + r.reloc_offset;
      const uint64_t shifted = r.shift < 0 ? address >> static_cast<uint32_t>(-r.shift) : address << static_cast<uint32_t>(r.shift);
      const uint32_t value = static_cast<uint32_t>(shifted) | r.or_value;
      for (uint32_t k = 0; k < 4; ++k) memory[r.submit_offset + k] = static_cast<uint8_t>(value >> (8 * k));
    }
    if (target->cache == BoCache::Cached) target->buffer.clean();   // (the write-combined ones are cleaned below)
  }
  // What the CPU wrote to write-combined buffers is what the GPU reads.
  for (const Object* object : objects)
    if (object->cache == BoCache::WriteCombined) object->buffer.clean();
  GpuSubmit submit;
  for (const BoCommand& command : request.commands) {
    const Object* object = objects[command.submit_index];
    submit.buffers[submit.count++] = CommandBuffer{object->buffer.gpu + command.submit_offset, command.size / 4, command.type};
  }
  submit.context = request.context;
  uint64_t issued = 0;
  const BoError error = from_submit_error(gpu_.submit(submit, &issued));
  if (error != BoError::None) [[unlikely]] return error;
  // Implicit synchronisation: the buffers remember this submit.
  for (uint64_t i = 0; i < count; ++i) {
    Object* object = objects[i];
    if ((request.buffers[i].flags & kBoWrite) != 0) {
      object->last_write = issued;
    } else {
      object->last_read = issued;
    }
  }
  *fence = issued;
  return BoError::None;
}

}  // namespace hardware::adreno_a4xx
