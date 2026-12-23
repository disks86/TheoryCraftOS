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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostVm.hpp"

namespace hardware::mali_bifrost {

namespace {

constexpr uint64_t round_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// The smallest power of two at least `value` (value at most 2^63).
constexpr uint64_t power_of_two_at_least(uint64_t value) { return value <= 1 ? 1 : uint64_t{1} << (64 - __builtin_clzll(value - 1)); }

constexpr uint64_t k16MiB = 16 * vm_layout::kMiB;
constexpr uint64_t k4GiB = 4 * vm_layout::kGiB;

}  // namespace

const char* vm_error_name(VmError error) {
  static constexpr const char* kNames[] = {"none", "not ready", "bad flags", "bad size", "out of memory", "out of address space", "address too wide"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

bool exec_placement_ok(uint64_t start, uint64_t bytes) {
  if (bytes == 0 || bytes > UINT64_MAX - start) [[unlikely]] return false;
  const uint64_t last = start + bytes - 1;
  const bool crosses_16m = (start / k16MiB) != (last / k16MiB);
  const bool crosses_4g = (start / k4GiB) != (last / k4GiB);
  const bool starts_on_4g = (start % k4GiB) == 0;
  const bool ends_on_4g = ((last + 1) % k4GiB) == 0;
  // "Its start lies 16 MiB or less below a 4 GiB boundary": the distance from the start up to the next boundary.
  const uint64_t to_boundary = k4GiB - (start % k4GiB);
  const bool near_4g = !starts_on_4g && to_boundary <= k16MiB;
  return !(crosses_16m | crosses_4g | starts_on_4g | ends_on_4g | near_4g);
}

uint64_t MaliBifrostBuffer::backed_chunks() const {
  uint64_t n = 0;
  for (const driver::DmaBuffer& chunk : chunks) n += chunk.valid();
  return n;
}

MaliBifrostVm::MaliBifrostVm(allocators::IAllocator& allocator, const VmConfig& config)
    : allocator_(allocator),
      config_(config),
      lpae_(config.coherent),
      aarch64_(config.coherent),
      tables_(allocator, config.format == PageFormat::Aarch64 ? static_cast<const driver::IPageTableFormat&>(aarch64_)
                                                              : static_cast<const driver::IPageTableFormat&>(lpae_)),
      buffers_(allocator) {}

bool MaliBifrostVm::initialize() {
  if (tables_.ready()) return true;
  const driver::PageTableShape shape = config_.format == PageFormat::Aarch64 ? MaliAarch64Format::shape() : MaliLpaeFormat::shape();
  if (!tables_.initialize(shape)) [[unlikely]] return false;
  zones_ready_ = exec_space_.reset(vm_layout::kExecStart, vm_layout::kExecEnd - vm_layout::kExecStart) &&
                 data_space_.reset(vm_layout::kDataStart, vm_layout::kDataEnd - vm_layout::kDataStart);
  if (!zones_ready_) [[unlikely]] {
    tables_.shutdown();
    return false;
  }
  return true;
}

void MaliBifrostVm::shutdown() {
  buffers_.clear();   // (their memory goes with them; the tables are dropped whole below)
  tables_.shutdown();
  zones_ready_ = false;
  bound_as = -1;
}

bool MaliBifrostVm::physical_ok(uint64_t pa, uint64_t bytes) const {
  const uint64_t format_limit = config_.format == PageFormat::Aarch64 ? aarch64::kOutputLimit : lpae::kOutputLimit;
  const uint64_t gpu_limit = config_.pa_bits >= 1 && config_.pa_bits < 64 ? uint64_t{1} << config_.pa_bits : format_limit;
  const uint64_t limit = gpu_limit < format_limit ? gpu_limit : format_limit;
  return bytes <= limit && pa <= limit - bytes;
}

VmError MaliBifrostVm::place(uint64_t bytes, uint32_t flags, uint64_t* va) {
  const bool executable = (flags & bo_flag::kNoExec) == 0;
  if (executable) {
    // Aligned to its own size rounded up to a power of two (at most 16 MiB): it cannot cross a 16 MiB boundary; the zone ends far below 4 GiB.
    const uint64_t alignment = power_of_two_at_least(bytes);
    const Optional<uint64_t> found = exec_space_.allocate(bytes, alignment < kPageBytes ? kPageBytes : alignment);
    if (!found.has_value()) return VmError::OutOfAddressSpace;
    if (!exec_placement_ok(found.value(), bytes)) [[unlikely]] {   // (cannot happen with the zone above; kept as the rule's guard)
      (void)exec_space_.release(found.value());
      return VmError::OutOfAddressSpace;
    }
    *va = found.value();
    return VmError::None;
  }
  const uint64_t alignment = bytes >= vm_layout::kBlockAlignFrom ? kBlockBytes : kPageBytes;
  const Optional<uint64_t> found = data_space_.allocate(bytes, alignment);
  if (!found.has_value()) return VmError::OutOfAddressSpace;
  *va = found.value();
  return VmError::None;
}

void MaliBifrostVm::release_place(uint64_t va, bool executable) {
  if (executable) {
    (void)exec_space_.release(va);
  } else {
    (void)data_space_.release(va);
  }
}

VmError MaliBifrostVm::map(uint64_t va, uint64_t pa, uint64_t bytes, uint64_t flags) {
  if (!physical_ok(pa, bytes)) [[unlikely]] return VmError::AddressTooWide;
  uint64_t done = 0;
  while (done < bytes) {
    const uint64_t left = bytes - done;
    const bool block = ((va + done) % kBlockBytes) == 0 && ((pa + done) % kBlockBytes) == 0 && left >= kBlockBytes;
    // A run of blocks, or the pages up to the next block boundary (or the end).
    uint64_t run = 0;
    if (block) {
      run = left - (left % kBlockBytes);
    } else {
      const uint64_t to_boundary = kBlockBytes - ((va + done) % kBlockBytes);
      run = left < to_boundary ? left : to_boundary;
    }
    const driver::PageTableBuilder::Result result = tables_.map(va + done, pa + done, run, flags, block ? 2 : UINT32_MAX);
    if (result != driver::PageTableBuilder::Result::Done) [[unlikely]] {
      if (done) (void)tables_.unmap(va, done);
      return result == driver::PageTableBuilder::Result::OutOfMemory ? VmError::OutOfMemory : VmError::OutOfAddressSpace;
    }
    done += run;
  }
  return VmError::None;
}

VmError MaliBifrostVm::create_buffer(uint64_t bytes, uint32_t flags, MaliBifrostBuffer** out, VmRange* changed) {
  *out = nullptr;
  *changed = VmRange{};
  if (!tables_.ready() || !zones_ready_) [[unlikely]] return VmError::NotReady;
  if ((flags & ~bo_flag::kAll) != 0) [[unlikely]] return VmError::BadFlags;
  const bool heap = (flags & bo_flag::kHeap) != 0;
  if (heap && ((flags & bo_flag::kNoExec) == 0 || (flags & bo_flag::kWbMmap) != 0)) [[unlikely]] return VmError::BadFlags;
  if (bytes == 0 || bytes > vm_layout::kDataEnd - vm_layout::kDataStart) [[unlikely]] return VmError::BadSize;
  const uint64_t size = round_up(bytes, heap ? vm_layout::kHeapChunkBytes : kPageBytes);
  const bool executable = (flags & bo_flag::kNoExec) == 0;
  if (executable && size > vm_layout::kExecMaxBytes) [[unlikely]] return VmError::BadSize;

  MaliBifrostBuffer* buffer = buffers_.emplace(allocator_);
  if (!buffer) [[unlikely]] return VmError::OutOfMemory;
  buffer->bytes = size;
  buffer->flags = flags;
  uint64_t va = 0;
  const VmError placed = place(size, flags, &va);
  if (placed != VmError::None) {
    (void)buffers_.erase(buffer);
    return placed;
  }
  buffer->gpu_va = va;
  if (heap) {
    if (!buffer->chunks.resize(size / vm_layout::kHeapChunkBytes)) [[unlikely]] {
      release_place(va, false);
      (void)buffers_.erase(buffer);
      return VmError::OutOfMemory;
    }
    *out = buffer;
    return VmError::None;   // (nothing mapped: nothing to flush)
  }
  // Physical memory aligned so that 2 MiB blocks can map it where the virtual placement is (from 2 MiB up), else pages.
  const uint64_t alignment = size >= vm_layout::kBlockAlignFrom ? kBlockBytes : kPageBytes;
  if (!buffer->memory.allocate(allocator_, size, alignment) && !(alignment != kPageBytes && buffer->memory.allocate(allocator_, size, kPageBytes))) [[unlikely]] {
    release_place(va, executable);
    (void)buffers_.erase(buffer);
    return VmError::OutOfMemory;
  }
  const uint64_t map_flags = map_flag::kDefault | (executable ? map_flag::kExecute : 0);
  const VmError mapped = map(va, buffer->memory.bus(), size, map_flags);
  if (mapped != VmError::None) [[unlikely]] {
    release_place(va, executable);
    (void)buffers_.erase(buffer);
    return mapped;
  }
  *changed = VmRange{va, size};
  *out = buffer;
  return VmError::None;
}

void MaliBifrostVm::destroy_buffer(MaliBifrostBuffer* buffer, VmRange* changed) {
  *changed = VmRange{};
  if (!owns(buffer)) [[unlikely]] return;
  // Pages not mapped (heap chunks never backed) are passed over by unmap; blocks lie wholly inside the buffer.
  if (!buffer->heap() || buffer->backed_chunks() != 0) {
    if (tables_.unmap(buffer->gpu_va, buffer->bytes)) *changed = VmRange{buffer->gpu_va, buffer->bytes};
  }
  release_place(buffer->gpu_va, buffer->executable());
  (void)buffers_.erase(buffer);
}

MaliBifrostBuffer* MaliBifrostVm::find(uint64_t address) {
  for (MaliBifrostBuffer& buffer : buffers_)
    if (address >= buffer.gpu_va && address - buffer.gpu_va < buffer.bytes) return &buffer;
  return nullptr;
}

MaliBifrostVm::Grow MaliBifrostVm::grow_heap(uint64_t address, VmRange* changed) {
  *changed = VmRange{};
  MaliBifrostBuffer* buffer = find(address);
  if (!buffer || !buffer->heap()) return Grow::NotHeap;
  const uint64_t chunk_va = address & ~(vm_layout::kHeapChunkBytes - 1);
  const uint64_t index = (chunk_va - buffer->gpu_va) / vm_layout::kHeapChunkBytes;
  driver::DmaBuffer* chunk = buffer->chunks.get(index);
  if (!chunk) [[unlikely]] return Grow::NotHeap;
  if (chunk->valid()) return Grow::AlreadyBacked;
  driver::DmaBuffer memory;
  if (!memory.allocate(allocator_, vm_layout::kHeapChunkBytes, kBlockBytes) && !memory.allocate(allocator_, vm_layout::kHeapChunkBytes, kPageBytes)) [[unlikely]]
    return Grow::OutOfMemory;
  // Read, write, cached, never executable (section 9 step 2.2).
  const VmError mapped = map(chunk_va, memory.bus(), vm_layout::kHeapChunkBytes, map_flag::kDefault);
  if (mapped != VmError::None) [[unlikely]] return Grow::OutOfMemory;
  *chunk = static_cast<driver::DmaBuffer&&>(memory);
  ++heap_growths;
  *changed = VmRange{chunk_va, vm_layout::kHeapChunkBytes};
  return Grow::Grown;
}

AsSetup MaliBifrostVm::setup() const {
  return config_.format == PageFormat::Aarch64 ? aarch64_setup(tables_.root(), config_.va_bits, config_.coherent) : lpae_setup(tables_.root(), config_.coherent);
}

}  // namespace hardware::mali_bifrost
