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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFwImage.hpp"

namespace hardware::pvr_rogue {

namespace {

constexpr VSectionType kTypes[PvrRogueVolcanicFwImage::kObjects] = {VSectionType::Code, VSectionType::Data, VSectionType::RoData, VSectionType::CorememCode,
                                                                   VSectionType::CorememData};

// The heap's private sub-heaps and the firmware file's placements describe the same three ranges.
static_assert(kVolcanicPrivateSubHeap[0].offset == vfwheap::kCodeBase - vfwheap::kBase && kVolcanicPrivateSubHeap[0].bytes == vfwheap::kCodeSize);
static_assert(kVolcanicPrivateSubHeap[1].offset == vfwheap::kPrivateDataBase - vfwheap::kBase &&
              kVolcanicPrivateSubHeap[1].bytes == vfwheap::kPrivateDataSize);
static_assert(kVolcanicPrivateSubHeap[2].offset == vfwheap::kRodataBase - vfwheap::kBase && kVolcanicPrivateSubHeap[2].bytes == vfwheap::kRodataSize);

}  // namespace

void PvrRogueVolcanicFwImage::destroy() {
  for (PvrRogueFwObject& object : objects_) object.release();
  for (UniquePointer<ByteBuffer>& copy : saved_) copy = UniquePointer<ByteBuffer>();
  config_writes_ = 0;
}

VolcanicImageStatus PvrRogueVolcanicFwImage::allocate_objects(PvrRogueFirmwareHeap& heap, const PvrRogueVolcanicFirmwareFile& file) {
  VolcanicImageStatus status;
  VolcanicObjectPlacement placement;
  status.firmware = volcanic_place_objects(file, &placement);
  if (status.firmware != VolcanicFirmwareError::None) [[unlikely]] return status;
  if (placement.code == 0) [[unlikely]] {
    status.firmware = VolcanicFirmwareError::NoCode;
    return status;
  }
  // The three fixed objects at the GPU addresses of their sub-heaps.
  const uint64_t fixed[3] = {placement.code, placement.data, placement.rodata};
  for (uint32_t i = 0; i < 3; ++i) {
    if (fixed[i] == 0) continue;
    status.memory = heap.allocate_at(fixed[i] - vfwheap::kBase, file.object_size(kTypes[i]), false, objects_[i]);
    if (status.memory != FwMemoryError::None) [[unlikely]] return status;
  }
  // The core-memory objects anywhere in the main sub-heap (the general part of a Volcanic heap).
  const uint64_t coremem[2] = {placement.coremem_code_bytes, placement.coremem_data_bytes};
  for (uint32_t i = 0; i < 2; ++i) {
    if (coremem[i] == 0) continue;
    status.memory = heap.allocate(coremem[i], false, objects_[3 + i]);
    if (status.memory != FwMemoryError::None) [[unlikely]] return status;
  }
  return status;
}

VolcanicFirmwareError PvrRogueVolcanicFwImage::fill(const PvrRogueVolcanicFirmwareFile& file, const PvrRogueVolcanicInfo& info, bool* out_of_memory) {
  // The saved copies, zero-filled, one per object, as large as the object.
  ByteView views_of[kObjects];
  for (uint32_t i = 0; i < kObjects; ++i) {
    saved_[i] = UniquePointer<ByteBuffer>();
    if (!objects_[i].valid()) continue;
    saved_[i] = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
    if (!saved_[i] || !saved_[i]->put_zeros(objects_[i].size())) [[unlikely]] {
      *out_of_memory = true;
      return VolcanicFirmwareError::None;
    }
    views_of[i] = saved_[i]->writable_view();
  }
  const VolcanicFirmwareObjects views{views_of[0], views_of[1], views_of[2], views_of[3], views_of[4]};
  const PvrRogueFwObject& data = objects_[1];
  const PvrRogueFwObject& coremem_code = objects_[3];
  const PvrRogueFwObject& coremem_data = objects_[4];
  MetaBootInputs meta;
  if (file.processor() == FirmwareProcessor::Meta) {
    meta.data_gpu_address = data.valid() ? data.gpu_address() : 0;
    meta.coremem_code_fw_address = coremem_code.valid() ? coremem_code.fw_address() : 0;
    meta.coremem_code_size = coremem_code.valid() ? static_cast<uint32_t>(coremem_code.size()) : 0;
    // META_COREMEM_SIZE in KiB (96 on every META Volcanic core, section 1).
    const uint32_t coremem_kib = info.value(VValue::MetaCorememSize);
    if (coremem_kib > (UINT32_MAX >> 10)) [[unlikely]] return VolcanicFirmwareError::BadLayout;
    meta.coremem_bytes = coremem_kib << 10;
  }
  uint32_t writes = 0;
  VolcanicFirmwareError error = load_volcanic_image(file, views, meta, &writes);
  if (error != VolcanicFirmwareError::None) [[unlikely]] return error;
  config_writes_ = writes;
  if (file.processor() == FirmwareProcessor::RiscV) {
    // The default (non-trusted) build: the 32-byte boot data.
    VolcanicRiscvBootInputs boot;
    if (coremem_code.valid()) {
      boot.coremem_code_gpu_address = coremem_code.gpu_address();
      boot.coremem_code_size = static_cast<uint32_t>(coremem_code.size());
    }
    if (coremem_data.valid()) {
      boot.coremem_data_gpu_address = coremem_data.gpu_address();
      boot.coremem_data_size = static_cast<uint32_t>(coremem_data.size());
    }
    error = write_volcanic_riscv_boot_data(file, views, boot);
  }
  return error;
}

VolcanicImageStatus PvrRogueVolcanicFwImage::create(PvrRogueFirmwareHeap& heap, const PvrRogueVolcanicFirmwareFile& file, const PvrRogueVolcanicInfo& info) {
  destroy();
  VolcanicImageStatus status;
  if (!heap.ready() || !heap.layout().volcanic || heap.processor() != file.processor() || file.processor() != info.processor()) [[unlikely]] {
    status.memory = FwMemoryError::NotReady;
    return status;
  }
  status = allocate_objects(heap, file);
  bool out_of_memory = false;
  if (status.ok()) status.firmware = fill(file, info, &out_of_memory);
  if (out_of_memory) [[unlikely]] status.memory = FwMemoryError::OutOfMemory;
  if (!status.ok()) [[unlikely]] {
    destroy();
    return status;
  }
  restore();
  return status;
}

void PvrRogueVolcanicFwImage::restore() const {
  for (uint32_t i = 0; i < kObjects; ++i) {
    // (Same size by construction: the saved copy was made for this object.)
    if (objects_[i].valid() && saved_[i]) (void)objects_[i].copy_in(0, saved_[i]->view());
  }
}

}  // namespace hardware::pvr_rogue
