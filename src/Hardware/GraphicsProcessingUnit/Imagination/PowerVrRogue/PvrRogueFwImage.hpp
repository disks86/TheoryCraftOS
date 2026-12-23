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

// The firmware processor's image in the firmware heap of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md section 7, probe step 9, and
// section 8, "Loading the image"): the code, data, coremem code and coremem data objects, filled from the firmware file.
//
//   create()   allocates the objects (code at heap offset 0; on MIPS the data object at base_addr & (heap_size - 1) of the MIPS_PRIVATE_DATA entry; the
//              others anywhere in the general part), builds each object's contents in a saved copy (the LDR stream with the boot-configuration list on
//              META, the ELF image and the RISC-V or MIPS boot data otherwise), and copies the saved copies in.
//   restore()  section 15, hard reset step 5: copies the saved copies in again.
//   start_config()  what the start sequence of section 7 needs from the image (the data object's and code object's GPU addresses on RISC-V, the
//              physical addresses of the MIPS boot code, boot data and exception code), with the kernel VM context's catalogue.
//
// The objects are mapped uncached on the device side, as every other object this driver allocates: section 6 states it for the interface objects
// and gives nothing else for the image (an open gap of the status file).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmwareMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStartStop.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::pvr_rogue {

struct FwImageStatus {
  FirmwareError firmware = FirmwareError::None;   // the file broke a rule while it was loaded
  FwMemoryError memory = FwMemoryError::None;     // an object could not be allocated or placed
  bool ok() const { return firmware == FirmwareError::None && memory == FwMemoryError::None; }
};

class PvrRogueFwImage {
 public:
  explicit PvrRogueFwImage(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~PvrRogueFwImage() { destroy(); }
  PvrRogueFwImage(const PvrRogueFwImage&) = delete;
  PvrRogueFwImage& operator=(const PvrRogueFwImage&) = delete;

  // `register_physical`: the register bank's physical address (MIPS boot data reg_base). A failure frees everything this call allocated.
  [[nodiscard]] FwImageStatus create(PvrRogueFirmwareHeap& heap, const PvrRogueFirmwareFile& file, uint64_t register_physical);
  void destroy();
  bool created() const { return code().valid(); }
  // Copies the saved images into the objects again (and cleans them).
  void restore() const;

  const PvrRogueFwObject& object(SectionType type) const { return objects_[index(type)]; }
  const PvrRogueFwObject& code() const { return objects_[0]; }
  const PvrRogueFwObject& data() const { return objects_[1]; }
  // The firmware address of the coremem data object, 0 if the core has none (sysinit coremem data store).
  uint32_t coremem_data_fw_address() const { return objects_[3].valid() ? objects_[3].fw_address() : 0; }
  // The saved copy of an object (what restore() writes).
  ConstByteView saved(SectionType type) const { return saved_[index(type)] ? saved_[index(type)]->view() : ConstByteView(); }

  // The image's part of the start configuration (StartConfig::info, vendor_additions and meta_slave_boot are the caller's).
  void start_config(const PvrRogueFirmwareHeap& heap, StartConfig& config) const;

 private:
  static uint32_t index(SectionType type) {
    const uint32_t i = static_cast<uint32_t>(type);
    return i >= 1 && i <= 4 ? i - 1 : 0;
  }
  [[nodiscard]] FwImageStatus allocate_objects(PvrRogueFirmwareHeap& heap, const PvrRogueFirmwareFile& file);
  // `out_of_memory` is set when a saved copy could not be allocated (the result is then None and meaningless).
  [[nodiscard]] FirmwareError fill(const PvrRogueFirmwareHeap& heap, const PvrRogueFirmwareFile& file, uint64_t register_physical, bool* out_of_memory);
  // Physical address of the section `id` (MIPS boot remap targets), 0 if it is not in an object.
  uint64_t section_physical(const PvrRogueFirmwareFile& file, SectionId id) const;

  allocators::IAllocator& allocator_;
  PvrRogueFwObject objects_[4];         // code, data, coremem code, coremem data (by SectionType - 1)
  UniquePointer<ByteBuffer> saved_[4];  // (owned through a pointer: a ByteBuffer keeps its storage until it is destroyed)
  FirmwareProcessor processor_ = FirmwareProcessor::None;
  uint64_t mips_boot_code_ = 0, mips_boot_data_ = 0, mips_exception_code_ = 0;
};

}  // namespace hardware::pvr_rogue
