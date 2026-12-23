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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Instmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pbus.hpp"

namespace hardware::nv_nv30 {

namespace mf = nv_memfifo;

Optional<uint64_t> nv30_instance_vram_address(uint64_t vram_bytes, uint32_t unit, uint32_t instance) {
  if (unit == 0 || (unit & (unit - 1)) != 0) [[unlikely]] return {};
  const uint64_t block = (uint64_t{instance} / unit + 1) * unit;
  if (block > vram_bytes) [[unlikely]] return {};
  return vram_bytes - block + instance % unit;
}

Optional<uint64_t> Nv30Instmem::vram_address(uint32_t instance) const {
  if (!ready_ || instance >= bytes_) [[unlikely]] return {};
  return nv30_instance_vram_address(vram_bytes_, chip_.ramin_reversal_unit, instance);
}

Nv30Status Nv30Instmem::initialize(const Nv30Chip& chip, driver::IRegisterSpace& bar0, const Nv30InstmemConfig& config) {
  ready_ = false;
  shadow_.clear();
  if (!chip.rankine && !chip.curie) [[unlikely]] return Nv30Status::Unsupported;
  if (!mf::nvmf_describe_chip(chip.chipset, &fifo_chip_) || !mf::nvmf_pramin_layout(fifo_chip_, config.pbus_units, &layout_)) [[unlikely]]
    return Nv30Status::Unsupported;
  const uint32_t bytes = nv30_instance_bytes(chip, config.pbus_units);
  // Both units size the area from the same section of their documents; a difference is a bug in one of them.
  if (bytes != layout_.reserved_bytes) [[unlikely]] return Nv30Status::Unsupported;
  if (config.vram_bytes < bytes || config.vram_bytes > (uint64_t{1} << 29)) [[unlikely]] return Nv30Status::BadArgument;
  if (config.aperture && config.aperture->length() < bytes) [[unlikely]] return Nv30Status::BadArgument;
  if (bar0.length() < uint64_t{kNv30PraminBase} + kNv30PraminBytes) [[unlikely]] return Nv30Status::BadArgument;

  const uint32_t window = bytes < kNv30PraminBytes ? bytes : kNv30PraminBytes;
  if (!shadow_.put_zeros(window)) [[unlikely]] return Nv30Status::OutOfMemory;
  bar0_ = &bar0;
  aperture_ = config.aperture;
  chip_ = chip;
  vram_bytes_ = config.vram_bytes;
  bytes_ = bytes;

  if (chip.rankine) {
    if (!objects_.reset(layout_.objects_offset, bytes - layout_.objects_offset)) [[unlikely]] return Nv30Status::BadArgument;
  } else {
    if (bytes <= kNv30CurieContextsStart || layout_.objects_offset >= kNv30CurieObjectsEnd) [[unlikely]] return Nv30Status::BadArgument;
    if (!objects_.reset(layout_.objects_offset, kNv30CurieObjectsEnd - layout_.objects_offset) ||
        !contexts_.reset(kNv30CurieContextsStart, bytes - kNv30CurieContextsStart)) [[unlikely]]
      return Nv30Status::BadArgument;
  }
  ready_ = true;

  // Step 9: RAMHT, RAMFC and RAMRO start zeroed (the shadow already is).
  if (!commit(layout_.ramht_offset, layout_.ramht_bytes) || !commit(layout_.ramfc_offset, layout_.ramfc_bytes) ||
      !commit(layout_.ramro_offset, layout_.ramro_bytes)) [[unlikely]] {
    ready_ = false;
    return Nv30Status::BadArgument;
  }
  return Nv30Status::Ok;
}

Optional<uint32_t> Nv30Instmem::allocate(Nv30InstRegion region, uint32_t bytes, uint32_t alignment) {
  if (!ready_ || bytes == 0 || alignment < 16 || (alignment & (alignment - 1)) != 0) [[unlikely]] return {};
  const uint32_t rounded = (bytes + 15u) & ~15u;
  if (rounded < bytes) [[unlikely]] return {};
  Optional<uint64_t> at;
  if (region == Nv30InstRegion::Contexts && chip_.curie) {
    at = contexts_.allocate(rounded, alignment);
  } else {
    at = objects_.allocate(rounded, alignment);
  }
  if (!at.has_value()) [[unlikely]] return {};
  return static_cast<uint32_t>(at.value());
}

bool Nv30Instmem::release(uint32_t instance) {
  if (!ready_) [[unlikely]] return false;
  if (chip_.curie && instance >= kNv30CurieContextsStart) return contexts_.release(instance);
  return objects_.release(instance);
}

Optional<uint32_t> Nv30Instmem::curie_gart_block() const {
  if (!ready_ || !chip_.curie) return {};
  return kNv30CurieGartBlock;
}

bool Nv30Instmem::in_area(uint32_t offset, uint32_t bytes) const {
  return ready_ && (offset & 3) == 0 && (bytes & 3) == 0 && offset <= bytes_ && bytes_ - offset >= bytes;
}

ByteView Nv30Instmem::shadow(uint32_t offset, uint32_t bytes) {
  ByteView view;
  if (!ready_ || !shadow_.writable_view().try_subview(offset, bytes, &view)) [[unlikely]] return {};
  return view;
}

bool Nv30Instmem::hw_write(uint32_t offset, uint32_t value) {
  if (offset < kNv30PraminBytes) {
    bar0_->write32(kNv30PraminBase + offset, value);
    return true;
  }
  if (aperture_) {
    aperture_->write32(offset, value);
    return true;
  }
  const Optional<uint64_t> vram = vram_address(offset);
  if (!vram.has_value()) [[unlikely]] return false;
  const uint32_t words[1] = {value};
  return nv30_peephole_write(*bar0_, static_cast<uint32_t>(vram.value()), ArrayView<const uint32_t>(words)) == Nv30Status::Ok;
}

bool Nv30Instmem::hw_read(uint32_t offset, uint32_t* value) {
  if (offset < kNv30PraminBytes) {
    *value = bar0_->read32(kNv30PraminBase + offset);
    return true;
  }
  if (aperture_) {
    *value = aperture_->read32(offset);
    return true;
  }
  const Optional<uint64_t> vram = vram_address(offset);
  if (!vram.has_value()) [[unlikely]] return false;
  uint32_t words[1] = {0};
  if (nv30_peephole_read(*bar0_, static_cast<uint32_t>(vram.value()), ArrayView<uint32_t>(words)) != Nv30Status::Ok) [[unlikely]] return false;
  *value = words[0];
  return true;
}

bool Nv30Instmem::commit(uint32_t offset, uint32_t bytes) {
  const ByteView view = shadow(offset, bytes);
  if (bytes == 0 || view.empty() || (offset & 3) != 0 || (bytes & 3) != 0) [[unlikely]] return false;
  for (uint32_t i = 0; i < bytes; i += 4) {
    uint32_t word = 0;
    if (!mf::nvmf_load32(view, i, &word) || !hw_write(offset + i, word)) [[unlikely]] return false;
  }
  uint32_t last = 0;
  return hw_read(offset + bytes - 4, &last);
}

bool Nv30Instmem::refresh(uint32_t offset, uint32_t bytes) {
  const ByteView view = shadow(offset, bytes);
  if (bytes == 0 || view.empty() || (offset & 3) != 0 || (bytes & 3) != 0) [[unlikely]] return false;
  for (uint32_t i = 0; i < bytes; i += 4) {
    uint32_t word = 0;
    if (!hw_read(offset + i, &word) || !mf::nvmf_store32(view, i, word)) [[unlikely]] return false;
  }
  return true;
}

bool Nv30Instmem::write32(uint32_t offset, uint32_t value) {
  if (!in_area(offset, 4)) [[unlikely]] return false;
  if (offset < shadow_.size() && !mf::nvmf_store32(shadow_.writable_view(), offset, value)) [[unlikely]] return false;
  return hw_write(offset, value);
}

bool Nv30Instmem::read32(uint32_t offset, uint32_t* value) {
  if (!in_area(offset, 4)) [[unlikely]] return false;
  return hw_read(offset, value);
}

bool Nv30Instmem::fill(uint32_t offset, uint32_t bytes, uint32_t value) {
  if (bytes == 0 || !in_area(offset, bytes)) [[unlikely]] return false;
  for (uint32_t i = 0; i < bytes; i += 4) {
    if (!write32(offset + i, value)) [[unlikely]] return false;
  }
  uint32_t last = 0;
  return hw_read(offset + bytes - 4, &last);
}

bool Nv30Instmem::write_words(uint32_t offset, ArrayView<const uint32_t> words) {
  if (words.empty() || words.size() > (uint64_t{1} << 28) || !in_area(offset, static_cast<uint32_t>(words.size() * 4))) [[unlikely]]
    return false;
  uint32_t at = offset;
  for (const uint32_t word : words) {
    if (!write32(at, word)) [[unlikely]] return false;
    at += 4;
  }
  uint32_t last = 0;
  return hw_read(at - 4, &last);
}

}  // namespace hardware::nv_nv30
