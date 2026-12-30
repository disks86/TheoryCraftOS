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

// The firmware processor's image in the firmware heap of a PowerVR Volcanic core (docs/Hardware/Imagination/PowerVrRogue.Volcanic.md section 7, probe
// step 2, checklist step 4, and section 8, "Loading the image" and "Firmware memory"): the code, private-data, read-only-data, core-memory code and
// core-memory data objects, filled from the firmware file.
//
//   create()   places the objects (code at the heap base, private data at +512 KiB, read-only data at +704 KiB, each in its sub-heap; the core-memory
//              objects in the main sub-heap), builds each object's contents in a saved copy (META: the LDR stream with the boot-configuration list over
//              META_PRIVATE_DATA; RISC-V: the ELF image and RGXRISCVFW_BOOT_DATA), and copies the saved copies in.
//   restore()  hard reset step 5: copies the saved copies in again.
//
// Every object is mapped uncached on the device side, as the interface objects are (the document gives no cache attribute for the image).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmwareMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanic.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFirmware.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::pvr_rogue {

struct VolcanicImageStatus {
  VolcanicFirmwareError firmware = VolcanicFirmwareError::None;   // the file broke a rule while it was placed or loaded
  FwMemoryError memory = FwMemoryError::None;                     // an object or a saved copy could not be allocated or placed
  bool ok() const { return firmware == VolcanicFirmwareError::None && memory == FwMemoryError::None; }
};

class PvrRogueVolcanicFwImage {
 public:
  static constexpr uint32_t kObjects = 5;   // by VSectionType - 1: code, data, read-only data, core-memory code, core-memory data

  explicit PvrRogueVolcanicFwImage(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~PvrRogueVolcanicFwImage() { destroy(); }
  PvrRogueVolcanicFwImage(const PvrRogueVolcanicFwImage&) = delete;
  PvrRogueVolcanicFwImage& operator=(const PvrRogueVolcanicFwImage&) = delete;

  // `heap` must have been initialised for this Volcanic core (volcanic = true, the core's processor). A failure frees everything this call allocated.
  [[nodiscard]] VolcanicImageStatus create(PvrRogueFirmwareHeap& heap, const PvrRogueVolcanicFirmwareFile& file, const PvrRogueVolcanicInfo& info);
  void destroy();
  bool created() const { return objects_[0].valid(); }
  // Copies the saved images into the objects again.
  void restore() const;

  const PvrRogueFwObject& object(VSectionType type) const { return objects_[index(type)]; }
  const PvrRogueFwObject& code() const { return objects_[0]; }
  // The saved copy of an object (what restore() writes); empty for an absent object.
  ConstByteView saved(VSectionType type) const { return saved_[index(type)] ? saved_[index(type)]->view() : ConstByteView(); }
  // RISC-V: the code object's GPU address for the boot windows (VolcanicStartConfig::code_gpu_address).
  uint64_t code_gpu_address() const { return code().valid() ? code().gpu_address() : 0; }
  // META: the CONFIG WRITE pairs the LDR stream added to the boot-configuration list.
  uint32_t config_writes() const { return config_writes_; }

 private:
  static uint32_t index(VSectionType type) {
    const uint32_t i = static_cast<uint32_t>(type);
    return i >= 1 && i <= kObjects ? i - 1 : 0;
  }
  [[nodiscard]] VolcanicImageStatus allocate_objects(PvrRogueFirmwareHeap& heap, const PvrRogueVolcanicFirmwareFile& file);
  // `out_of_memory` is set when a saved copy could not be allocated (the result is then None and meaningless).
  [[nodiscard]] VolcanicFirmwareError fill(const PvrRogueVolcanicFirmwareFile& file, const PvrRogueVolcanicInfo& info, bool* out_of_memory);

  allocators::IAllocator& allocator_;
  PvrRogueFwObject objects_[kObjects];
  UniquePointer<ByteBuffer> saved_[kObjects];   // (owned through a pointer: a ByteBuffer keeps its storage until it is destroyed)
  uint32_t config_writes_ = 0;
};

}  // namespace hardware::pvr_rogue
