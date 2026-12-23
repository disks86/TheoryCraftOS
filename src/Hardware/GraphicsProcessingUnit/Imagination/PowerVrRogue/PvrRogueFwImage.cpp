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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwImage.hpp"

namespace hardware::pvr_rogue {

namespace {
constexpr SectionType kTypes[4] = {SectionType::Code, SectionType::Data, SectionType::CorememCode, SectionType::CorememData};
}  // namespace

void PvrRogueFwImage::destroy() {
  for (PvrRogueFwObject& object : objects_) object.release();
  for (UniquePointer<ByteBuffer>& copy : saved_) copy = UniquePointer<ByteBuffer>();
  processor_ = FirmwareProcessor::None;
  mips_boot_code_ = mips_boot_data_ = mips_exception_code_ = 0;
}

FwImageStatus PvrRogueFwImage::allocate_objects(PvrRogueFirmwareHeap& heap, const PvrRogueFirmwareFile& file) {
  FwImageStatus status;
  const uint64_t code_bytes = file.object_size(SectionType::Code);
  if (code_bytes == 0) [[unlikely]] {
    status.firmware = FirmwareError::BadLayout;   // a firmware without code
    return status;
  }
  // Section 8: the code object at heap offset 0 (the META segment 2 and the RISC-V remap region 12 point at the heap base).
  status.memory = heap.allocate_at(0, code_bytes, false, objects_[0]);
  if (status.memory != FwMemoryError::None) [[unlikely]] return status;
  const uint64_t data_bytes = file.object_size(SectionType::Data);
  if (data_bytes != 0) {
    if (file.processor() == FirmwareProcessor::Mips) {
      // MIPS: the data object at the fixed offset of the MIPS_PRIVATE_DATA entry.
      const LayoutEntry* entry = file.entry(SectionId::MipsPrivateData);
      if (!entry || entry->type != static_cast<uint32_t>(SectionType::Data)) [[unlikely]] {
        status.firmware = FirmwareError::NoPrivateData;
        return status;
      }
      const uint64_t offset = uint64_t{entry->base_addr} & (heap.layout().size - 1);
      // The entry sits alloc_offset bytes into the data object: the object starts that much lower.
      if (offset < entry->alloc_offset) [[unlikely]] {
        status.firmware = FirmwareError::BadLayout;
        return status;
      }
      status.memory = heap.allocate_at(offset - entry->alloc_offset, data_bytes, false, objects_[1]);
    } else {
      status.memory = heap.allocate(data_bytes, false, objects_[1]);
    }
    if (status.memory != FwMemoryError::None) [[unlikely]] return status;
  }
  for (uint32_t i = 2; i < 4; ++i) {
    const uint64_t bytes = file.object_size(kTypes[i]);
    if (bytes == 0) continue;
    status.memory = heap.allocate(bytes, false, objects_[i]);
    if (status.memory != FwMemoryError::None) [[unlikely]] return status;
  }
  return status;
}

uint64_t PvrRogueFwImage::section_physical(const PvrRogueFirmwareFile& file, SectionId id) const {
  const LayoutEntry* entry = file.entry(id);
  if (!entry) [[unlikely]] return 0;
  SectionType type = SectionType::None;
  uint64_t offset = 0;
  if (!file.locate(entry->base_addr, 0, &type, &offset)) [[unlikely]] return 0;
  const PvrRogueFwObject& target = object(type);
  if (type == SectionType::None || !target.valid() || offset >= target.size()) [[unlikely]] return 0;
  return target.physical() + offset;   // (the object is physically contiguous)
}

FirmwareError PvrRogueFwImage::fill(const PvrRogueFirmwareHeap& heap, const PvrRogueFirmwareFile& file, uint64_t register_physical, bool* out_of_memory) {
  // The saved copies, zero-filled, one per object, as large as the object.
  ByteView views_of[4];
  for (uint32_t i = 0; i < 4; ++i) {
    saved_[i] = UniquePointer<ByteBuffer>();
    if (!objects_[i].valid()) continue;
    saved_[i] = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
    if (!saved_[i] || !saved_[i]->put_zeros(objects_[i].size())) [[unlikely]] {
      *out_of_memory = true;
      return FirmwareError::None;
    }
    views_of[i] = saved_[i]->writable_view();
  }
  const FirmwareObjects views{views_of[0], views_of[1], views_of[2], views_of[3]};
  const PvrRogueFwObject& coremem_code = objects_[2];
  const PvrRogueFwObject& coremem_data = objects_[3];
  FirmwareError error = FirmwareError::None;
  switch (file.processor()) {
    case FirmwareProcessor::Meta: {
      MetaBootInputs inputs;
      inputs.data_gpu_address = objects_[1].valid() ? objects_[1].gpu_address() : 0;
      inputs.coremem_code_fw_address = coremem_code.valid() ? coremem_code.fw_address() : 0;
      inputs.coremem_code_size = coremem_code.valid() ? static_cast<uint32_t>(coremem_code.size()) : 0;
      const uint64_t coremem_kib = file.device_info().value(Feature::MetaCorememSize);
      if (coremem_kib > (uint64_t{UINT32_MAX} >> 10)) [[unlikely]] return FirmwareError::BadDeviceInfo;
      inputs.coremem_bytes = static_cast<uint32_t>(coremem_kib << 10);
      error = load_meta_image(file, views, inputs);
      break;
    }
    case FirmwareProcessor::RiscV: {
      error = load_elf_image(file, views);
      if (error != FirmwareError::None) [[unlikely]] return error;
      RiscvBootInputs inputs;
      if (coremem_code.valid()) {
        inputs.coremem_code_gpu_address = coremem_code.gpu_address();
        inputs.coremem_code_fw_address = coremem_code.fw_address();
        inputs.coremem_code_size = static_cast<uint32_t>(coremem_code.size());
      }
      if (coremem_data.valid()) {
        inputs.coremem_data_gpu_address = coremem_data.gpu_address();
        inputs.coremem_data_fw_address = coremem_data.fw_address();
        inputs.coremem_data_size = static_cast<uint32_t>(coremem_data.size());
      }
      error = write_riscv_boot_data(file, views, inputs);
      break;
    }
    case FirmwareProcessor::Mips: {
      error = load_elf_image(file, views);
      if (error != FirmwareError::None) [[unlikely]] return error;
      if (!objects_[1].valid()) [[unlikely]] return FirmwareError::NoPrivateData;
      const PvrRogueMipsPageTable& table = heap.mips_page_table();
      if (table.page_count() != PvrRogueMipsPageTable::kMaxPages) [[unlikely]] return FirmwareError::BadLayout;
      MipsBootInputs inputs;
      inputs.data_physical = objects_[1].physical();
      inputs.register_physical = register_physical;
      for (uint32_t i = 0; i < PvrRogueMipsPageTable::kMaxPages; ++i) inputs.page_table_physical[i] = table.page_physical(i);
      error = write_mips_boot_data(file, views, inputs);
      if (error != FirmwareError::None) [[unlikely]] return error;
      mips_boot_code_ = section_physical(file, SectionId::MipsBootCode);
      mips_boot_data_ = section_physical(file, SectionId::MipsBootData);
      mips_exception_code_ = section_physical(file, SectionId::MipsExceptionsCode);
      if (mips_boot_code_ == 0 || mips_boot_data_ == 0 || mips_exception_code_ == 0) [[unlikely]] return FirmwareError::BadLayout;
      break;
    }
    case FirmwareProcessor::None: return FirmwareError::NoProcessor;
  }
  return error;
}

FwImageStatus PvrRogueFwImage::create(PvrRogueFirmwareHeap& heap, const PvrRogueFirmwareFile& file, uint64_t register_physical) {
  destroy();
  FwImageStatus status;
  if (!heap.ready() || heap.processor() != file.processor()) [[unlikely]] {
    status.memory = FwMemoryError::NotReady;
    return status;
  }
  status = allocate_objects(heap, file);
  bool out_of_memory = false;
  if (status.ok()) status.firmware = fill(heap, file, register_physical, &out_of_memory);
  if (out_of_memory) [[unlikely]] status.memory = FwMemoryError::OutOfMemory;
  if (!status.ok()) [[unlikely]] {
    destroy();
    return status;
  }
  processor_ = file.processor();
  restore();
  return status;
}

void PvrRogueFwImage::restore() const {
  for (uint32_t i = 0; i < 4; ++i) {
    if (!objects_[i].valid()) continue;
    // (Same size by construction: the saved copy was made for this object.)
    if (saved_[i]) (void)objects_[i].copy_in(0, saved_[i]->view());
  }
}

void PvrRogueFwImage::start_config(const PvrRogueFirmwareHeap& heap, StartConfig& config) const {
  config.processor = processor_;
  config.catalogue_physical = heap.catalogue_physical();
  config.code_gpu_address = code().valid() ? code().gpu_address() : 0;
  config.data_gpu_address = data().valid() ? data().gpu_address() : 0;
  config.boot_code_physical = mips_boot_code_;
  config.boot_data_physical = mips_boot_data_;
  config.exception_code_physical = mips_exception_code_;
}

}  // namespace hardware::pvr_rogue
