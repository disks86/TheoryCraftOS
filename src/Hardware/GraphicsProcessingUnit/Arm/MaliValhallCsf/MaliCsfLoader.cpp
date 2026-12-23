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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfLoader.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_csf {

namespace {
// The word at the start of `word`: four bytes of a section buffer at a 4-byte aligned VA (every buffer is page aligned), so the pointer is aligned
// and inside the buffer, which lives until unload(). The loader's only cast; it gives the MCU's words one whole access each.
uint32_t* word_pointer(ByteView word) { return reinterpret_cast<uint32_t*>(word.data()); }
}  // namespace

void MaliCsfFirmwareLoader::fill(Loaded& loaded, bool first) {
  const FirmwareSection& section = image_.sections[loaded.section];
  const ByteView memory = loaded.buffer.view();
  const uint64_t data = section.data.size();   // (<= bytes(): checked by the parser)
  if (data) memory.first(data).copy_from(section.data);
  // ZERO: the part past the data is zeroed; without it, it is left as it is (a new buffer is zero already).
  if (section.zero_fill() && !first) memory.subview(data).fill(0);
  apply_overrides(loaded);
  driver::dma_clean(memory);
}

void MaliCsfFirmwareLoader::apply_overrides(const Loaded& loaded) {
  const FirmwareSection& section = image_.sections[loaded.section];
  for (uint32_t i = 0; i < override_count_; ++i) {
    const Override& o = overrides_[i];
    if (!section.contains(o.va, 4)) continue;
    const uint64_t offset = o.va - section.va_start;
    const uint8_t bytes[4] = {static_cast<uint8_t>(o.value), static_cast<uint8_t>(o.value >> 8), static_cast<uint8_t>(o.value >> 16),
                              static_cast<uint8_t>(o.value >> 24)};
    (void)loaded.buffer.view().subview(offset, 4).copy_from(ConstByteView(bytes));
  }
}

void MaliCsfFirmwareLoader::release_all(MaliCsfVm* vm) {
  for (uint32_t i = 0; i < FirmwareImage::kMaxSections; ++i) {
    Loaded& loaded = loaded_[i];
    if (loaded.mapped && vm) {
      const FirmwareSection& section = image_.sections[loaded.section];
      (void)vm->unmap(section.va_start, loaded.buffer.size());   // (the VM is not active: no AS command can fail)
    }
    loaded.buffer.release();
    loaded.mapped = false;
    loaded.section = 0;
  }
  loaded_count_ = 0;
  skipped_protected_ = 0;
}

Status MaliCsfFirmwareLoader::load(ConstByteView file, MaliCsfVm& vm, FirmwareError* error) {
  *error = FirmwareError::None;
  if (!vm.ready() || !vm.is_mcu()) [[unlikely]] return Status::InvalidArgument;
  if (vm.active_as() >= 0 || loaded() || file_.size() != 0) [[unlikely]] return Status::Busy;
  skipped_protected_ = 0;
  if (!file_.append(file)) [[unlikely]] {
    file_.clear();
    return Status::OutOfMemory;
  }
  const FirmwareError parsed = parse_firmware(file_.view(), &image_);
  if (parsed != FirmwareError::None) [[unlikely]] {
    *error = parsed;
    file_.clear();
    image_ = FirmwareImage{};
    return Status::BadFirmware;
  }
  Status result = Status::Ok;
  for (uint32_t i = 0; i < image_.section_count; ++i) {
    const FirmwareSection& section = image_.sections[i];
    if (section.protected_mode()) {
      ++skipped_protected_;   // (10.11: no protected memory in this OS)
      continue;
    }
    Loaded& loaded = loaded_[loaded_count_];
    loaded.section = i;
    if (!loaded.buffer.allocate(allocator_, section.bytes(), kPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] {
      result = Status::OutOfMemory;
      break;
    }
    ++loaded_count_;
    fill(loaded, true);
    result = vm.map(section.va_start, loaded.buffer.bus(), loaded.buffer.size(), section.map_flags());
    if (result != Status::Ok) [[unlikely]] break;
    loaded.mapped = true;
  }
  if (result != Status::Ok) [[unlikely]] {
    release_all(&vm);
    file_.clear();
    image_ = FirmwareImage{};
    override_count_ = 0;
    return result;
  }
  return Status::Ok;
}

Status MaliCsfFirmwareLoader::reload() {
  if (!loaded()) [[unlikely]] return Status::InvalidArgument;
  for (uint32_t i = 0; i < loaded_count_; ++i) fill(loaded_[i], false);
  ++reloads_;
  return Status::Ok;
}

Status MaliCsfFirmwareLoader::unload(MaliCsfVm& vm) {
  if (vm.active_as() >= 0) [[unlikely]] return Status::Busy;
  release_all(&vm);
  file_.clear();
  image_ = FirmwareImage{};
  override_count_ = 0;
  return Status::Ok;
}

const MaliCsfFirmwareLoader::Loaded* MaliCsfFirmwareLoader::loaded_at(uint32_t va, uint32_t length) const {
  for (uint32_t i = 0; i < loaded_count_; ++i) {
    const Loaded& loaded = loaded_[i];
    if (image_.sections[loaded.section].contains(va, length)) return &loaded;
  }
  return nullptr;
}

ByteView MaliCsfFirmwareLoader::host_view(uint32_t va, uint32_t length) const {
  const Loaded* loaded = loaded_at(va, length);
  if (loaded == nullptr || length == 0) return ByteView();
  return loaded->buffer.view().subview(va - image_.sections[loaded->section].va_start, length);
}

ByteView MaliCsfFirmwareLoader::shared_view() const {
  const Loaded* loaded = loaded_at(kSharedSectionVa, 1);
  if (loaded == nullptr || image_.sections[loaded->section].va_start != kSharedSectionVa) return ByteView();
  return loaded->buffer.view();
}

uint64_t MaliCsfFirmwareLoader::bus_address(uint32_t va) const {
  const Loaded* loaded = loaded_at(va, 1);
  return loaded && image_.sections[loaded->section].va_start == va ? loaded->buffer.bus() : 0;
}

bool MaliCsfFirmwareLoader::read_word(uint32_t va, uint32_t* out) const {
  if (va & 3) [[unlikely]] return false;
  const ByteView word = host_view(va, 4);
  if (word.empty()) [[unlikely]] return false;
  driver::dma_invalidate(word);
  *out = __atomic_load_n(word_pointer(word), __ATOMIC_ACQUIRE);
  return true;
}

bool MaliCsfFirmwareLoader::write_word(uint32_t va, uint32_t value) {
  if (va & 3) [[unlikely]] return false;
  const ByteView word = host_view(va, 4);
  if (word.empty()) [[unlikely]] return false;
  // (one aligned 32-bit store, then the line to memory for the MCU, which maps these sections without the CPU's caches)
  __atomic_store_n(word_pointer(word), value, __ATOMIC_RELEASE);
  driver::dma_clean(word);
  return true;
}

Status MaliCsfFirmwareLoader::set_override(uint32_t va, uint32_t value) {
  if ((va & 3) || host_view(va, 4).empty()) [[unlikely]] return Status::InvalidArgument;
  uint32_t slot = override_count_;
  for (uint32_t i = 0; i < override_count_; ++i)
    if (overrides_[i].va == va) slot = i;
  if (slot == kMaxOverrides) [[unlikely]] return Status::OutOfMemory;
  overrides_[slot] = Override{va, value};
  if (slot == override_count_) ++override_count_;
  if (!write_word(va, value)) [[unlikely]] return Status::InvalidArgument;
  return Status::Ok;
}

}  // namespace hardware::mali_csf
