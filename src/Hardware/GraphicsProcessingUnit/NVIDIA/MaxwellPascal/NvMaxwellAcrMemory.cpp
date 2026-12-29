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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellAcrMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {

namespace {

constexpr uint64_t k4K = 0x1000;

bool power_of_two(uint64_t n) { return n != 0 && (n & (n - 1)) == 0; }

}  // namespace

NvMaxwellAcrMemory::NvMaxwellAcrMemory(allocators::IAllocator& allocator, NvMaxwellMemory& memory, driver::IRegisterSpace& bar0,
                                       driver::ITimeSource& time)
    : allocator_(allocator), memory_(memory), bar0_(bar0), time_(time), space_(allocator, memory.system_tables()), copies_(allocator) {}

bool NvMaxwellAcrMemory::alive() const { return !nvmaxwell_is_dead(bar0_.read32(reg::kPmcBoot0)); }

NvMaxwellStatus NvMaxwellAcrMemory::allocate_wpr(uint64_t bytes, uint64_t alignment, bool video_memory, uint64_t* address) {
  if (!address || !memory_.running() || bytes == 0 || !power_of_two(alignment)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  // 8.5: system memory is the Tegra blob, and Tegra is not this device's.
  if (!video_memory) [[unlikely]] return NvMaxwellStatus::Unsupported;
  if (report_.wpr.valid) [[unlikely]] return NvMaxwellStatus::InUse;
  const Optional<NvMaxwellVramBlock> block = memory_.allocate_vram(bytes, alignment);
  if (!block.has_value()) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  // The allocator rounds to its page; the start must still have the alignment the WPR registers need (8.5: 0x40000).
  if ((block.value().address & (alignment - 1)) != 0) [[unlikely]] {
    NvMaxwellVramBlock wrong = block.value();
    memory_.release_vram(wrong);
    return NvMaxwellStatus::OutOfMemory;
  }
  report_.wpr = block.value();
  *address = report_.wpr.address;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellAcrMemory::write_wpr(uint64_t offset, ConstByteView bytes) {
  if (!report_.wpr.valid || !memory_.running()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (offset > report_.wpr.bytes || bytes.size() > report_.wpr.bytes - offset) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (bytes.empty()) return NvMaxwellStatus::Ok;
  const uint64_t address = report_.wpr.address + offset;
  // An unaligned head (up to the next word), the aligned middle in one window pass, an unaligned tail.
  const uint64_t head = (address & 3) == 0 ? 0 : 4 - (address & 3);
  const uint64_t head_bytes = head < bytes.size() ? head : bytes.size();
  if (head_bytes != 0) {
    if (NvMaxwellStatus s = write_partial(address, bytes.first(head_bytes)); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  const uint64_t rest = bytes.size() - head_bytes;
  const uint64_t middle = rest & ~uint64_t{3};
  if (middle != 0) {
    const NvMaxwellStatus s = memory_.write_vram_bytes(address + head_bytes, bytes.subview(head_bytes, middle));
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  if (rest != middle) {
    const NvMaxwellStatus s = write_partial(address + head_bytes + middle, bytes.subview(head_bytes + middle, rest - middle));
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  return NvMaxwellStatus::Ok;
}

// Up to three bytes inside one word: the word is read, the bytes merged, the word written back (and flushed).
NvMaxwellStatus NvMaxwellAcrMemory::write_partial(uint64_t address, ConstByteView bytes) {
  const uint64_t word_address = address & ~uint64_t{3};
  const uint32_t shift = static_cast<uint32_t>(address & 3);
  if (bytes.empty() || shift + bytes.size() > 4) [[unlikely]] return NvMaxwellStatus::BadArgument;
  uint32_t word = 0;
  if (NvMaxwellStatus s = memory_.read_vram32(word_address, &word); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  uint32_t lane = shift;
  for (uint8_t byte : bytes) {
    word = (word & ~(uint32_t{0xff} << (lane * 8))) | uint32_t{byte} << (lane * 8);
    ++lane;
  }
  const uint32_t words[1] = {word};
  return memory_.write_vram(word_address, ArrayView<const uint32_t>(words, 1));
}

NvMaxwellStatus NvMaxwellAcrMemory::ensure_space() {
  if (space_.ready()) return NvMaxwellStatus::Ok;
  if (!memory_.running()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellSpaceSetup setup;
  setup.start = 0;
  setup.bytes = kNvMaxwellAcrSpaceBytes;
  setup.mode = memory_.report().big_page;
  setup.big_page_bytes = memory_.report().space_big_page_bytes;
  const NvMaxwellStatus s = space_.initialize(memory_.chip(), setup);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  report_.space_ready = true;
  report_.next_va = kNvMaxwellAcrFirstVa;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellAcrMemory::allocate_hs(uint64_t bytes, ByteView* cpu, uint64_t* address) {
  if (!cpu || !address || bytes == 0 || bytes > kNvMaxwellAcrSpaceBytes) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (NvMaxwellStatus s = ensure_space(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  const uint64_t mapped = (bytes + k4K - 1) & ~(k4K - 1);
  // The copy and the guard page after it must fit in the space.
  if (report_.next_va > kNvMaxwellAcrSpaceBytes - k4K || mapped > kNvMaxwellAcrSpaceBytes - k4K - report_.next_va) [[unlikely]]
    return NvMaxwellStatus::OutOfMemory;
  HsCopy* copy = copies_.emplace();
  if (!copy) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  const uint64_t limit = uint64_t{1} << nvmaxwell_sysmem_bits(memory_.chip());
  if (!copy->buffer.allocate(allocator_, mapped, k4K, driver::DmaZone::Anywhere) || copy->buffer.bus() > limit - copy->buffer.size()) [[unlikely]] {
    copies_.erase(copy);
    return NvMaxwellStatus::OutOfMemory;
  }
  NvMaxwellMapRequest map;
  map.va = report_.next_va;
  map.bytes = mapped;
  map.aperture = nv_memfifo::NvMemFifoAperture::SystemCoherent;
  map.physical = copy->buffer.bus();
  map.page_shift = 12;
  map.kind = 0;   // pitch: the falcon DMA reads bytes
  NvMaxwellStatus s = space_.map(map);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    copies_.erase(copy);
    return s;
  }
  if (s = space_.invalidate(bar0_, time_, false); s != NvMaxwellStatus::Ok) [[unlikely]] {
    (void)space_.unmap(map.va, mapped);
    copies_.erase(copy);
    return s;
  }
  copy->va = map.va;
  copy->mapped_bytes = mapped;
  report_.next_va = map.va + mapped + k4K;
  ++report_.hs_images;
  *cpu = copy->buffer.view().first(bytes);
  *address = copy->va;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellAcrMemory::acr_instance(nv_falcon::NvFalconInstanceTarget* target, uint64_t* address) {
  if (!target || !address) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (!report_.instance.valid) {
    if (NvMaxwellStatus s = ensure_space(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
    const Optional<NvMaxwellVramBlock> block = memory_.allocate_vram(k4K, k4K);
    if (!block.has_value()) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
    NvMaxwellVramBlock instance = block.value();
    nv_memfifo::NvMemFifoPdb root;
    NvMaxwellStatus s = space_.root(false, &root);
    if (s == NvMaxwellStatus::Ok) s = memory_.write_instance_block(instance, root);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] {
      memory_.release_vram(instance);
      return s;
    }
    report_.instance = instance;
  }
  *target = nv_falcon::NvFalconInstanceTarget::Vram;
  *address = report_.instance.address;
  return NvMaxwellStatus::Ok;
}

void NvMaxwellAcrMemory::release() {
  const bool live = alive();
  bool unmapped = false;
  ObjectCursor cursor;
  for (bool more = copies_.first(&cursor); more; more = copies_.next(&cursor)) {
    HsCopy* copy = copies_.element(cursor);
    if (copy->mapped_bytes != 0 && space_.ready()) {
      (void)space_.unmap(copy->va, copy->mapped_bytes);
      unmapped = true;
    }
  }
  // Nothing the GPU may still have cached points at the copies once they are freed.
  if (unmapped && live) (void)space_.invalidate(bar0_, time_, false);
  copies_.clear();
  space_.shutdown();
  memory_.system_tables().trim();
  memory_.release_vram(report_.instance);
  memory_.release_vram(report_.wpr);
  report_ = NvMaxwellAcrMemoryReport{};
}

}  // namespace hardware::nv_maxwell
