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

// The firmware file of a PowerVR Rogue core and how its processor image is loaded (docs/Hardware/Imagination/PowerVrRogue.md section 8):
//
//   PvrRogueFirmwareFile   validates the information header in the last 4 KiB block, the layout table and the device-information block, and maps
//                          firmware-processor addresses onto the four objects (code, data, coremem code, coremem data).
//   load_elf_image         MIPS and RISC-V: every PT_LOAD program header copied to its p_vaddr, the rest up to p_memsz zeroed.
//   load_meta_image        META: the LDR stream (LOADMEM, ZEROMEM, CONFIG), and the boot-configuration list written into the code object at byte 512.
//   write_riscv_boot_data, write_mips_boot_data   the processor's boot data in the data object.
//
// The file is untrusted input: every offset, size and address is checked, and a failure leaves the objects in an unspecified but bounded state (the
// caller zeroes or frees them).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDeviceInfo.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::pvr_rogue {

enum class SectionType : uint32_t { None = 0, Code = 1, Data = 2, CorememCode = 3, CorememData = 4 };
inline constexpr uint32_t kSectionTypeCount = 5;

enum class SectionId : uint32_t {
  MetaCode = 0, MetaPrivateData = 1, MetaCorememCode = 2, MetaCorememData = 3,
  MipsCode = 4, MipsExceptionsCode = 5, MipsBootCode = 6, MipsPrivateData = 7, MipsBootData = 8, MipsStack = 9,
  RiscvUncachedCode = 10, RiscvCachedCode = 11, RiscvPrivateData = 12, RiscvCorememCode = 13, RiscvCorememData = 14,
};
inline constexpr uint32_t kSectionIdCount = 15;

struct LayoutEntry {
  uint32_t id = 0;
  uint32_t type = 0;
  uint32_t base_addr = 0;      // in the firmware processor's address space
  uint32_t max_size = 0;
  uint32_t alloc_size = 0;
  uint32_t alloc_offset = 0;   // inside the object of its type
};

struct FirmwareHeader {
  uint32_t info_version = 0;
  uint32_t header_len = 0;
  uint32_t layout_entry_num = 0;
  uint32_t layout_entry_size = 0;
  uint64_t bvnc = 0;
  uint32_t fw_page_size = 0;
  uint32_t flags = 0;
  uint16_t version_major = 0;
  uint16_t version_minor = 0;
  uint32_t version_build = 0;
  uint32_t device_info_size = 0;
};

inline constexpr uint64_t kFirmwareBlock = 4096;
inline constexpr uint32_t kMaxLayoutEntries = 8;
inline constexpr uint32_t kFirmwareFlagOpenSource = 1u << 0;

enum class FirmwareError : uint8_t {
  None,
  BadSize,              // not a whole number of 4 KiB blocks, or empty
  BadHeader,            // info_version, header_len, layout_entry_size or layout_entry_num against section 8
  WrongBvnc,            // built for another core
  NotOpenSource,        // flags bit 0 clear
  BadVersion,           // firmware major version other than 1
  BadDeviceInfo,        // device_info_size does not fit, or the block does not parse
  NoProcessor,          // the device information names no firmware processor
  BadLayout,            // an entry wraps, has an unknown type or ID, or lies outside its object
  NoPrivateData,        // the layout lacks the chosen processor's private-data entry
  BadImage,             // the ELF or LDR stream breaks a rule
  AddressOutside,       // a load range lies in no layout entry, or straddles two
  ObjectTooSmall,       // the boot data or boot-configuration list does not fit its object
};
const char* firmware_error_name(FirmwareError error);

class PvrRogueFirmwareFile {
 public:
  // Validates `image` (kept as a view: it must outlive this object) for the core `hardware` (section 8, File layout and Device-information block).
  [[nodiscard]] FirmwareError open(ConstByteView image, const Bvnc& hardware);

  const FirmwareHeader& header() const { return header_; }
  const PvrRogueDeviceInfo& device_info() const { return device_info_; }
  FirmwareProcessor processor() const { return processor_; }
  ArrayView<const LayoutEntry> layout() const { return ArrayView<const LayoutEntry>(layout_, header_.layout_entry_num); }
  // The bytes before the device-information block: the LDR stream or the ELF image.
  ConstByteView processor_image() const { return processor_image_; }

  // Size of the object of each type: the sum of alloc_size over the entries of that type.
  uint64_t object_size(SectionType type) const { return object_sizes_[static_cast<uint32_t>(type)]; }
  // The first entry with this ID, or null.
  const LayoutEntry* entry(SectionId id) const;
  // The first entry of this type, or null.
  const LayoutEntry* first_of_type(SectionType type) const;
  // Where the processor range [address, address + bytes) is stored: the entry's type and the offset in that object. False if the range wraps, lies in no
  // entry or crosses an entry's end (a zero-byte range must still lie at an address of an entry).
  [[nodiscard]] bool locate(uint32_t address, uint64_t bytes, SectionType* type, uint64_t* offset) const;

 private:
  ConstByteView image_;
  ConstByteView processor_image_;
  FirmwareHeader header_;
  LayoutEntry layout_[kMaxLayoutEntries];
  uint64_t object_sizes_[kSectionTypeCount] = {};
  PvrRogueDeviceInfo device_info_;
  FirmwareProcessor processor_ = FirmwareProcessor::None;
};

// The four objects a loader writes, as views of the memory the caller allocated with PvrRogueFirmwareFile::object_size() bytes each (an absent type is an
// empty view).
struct FirmwareObjects {
  ByteView code;
  ByteView data;
  ByteView coremem_code;
  ByteView coremem_data;
  ByteView of(SectionType type) const;
};

// Where a loader puts a range [address, address + bytes) of the firmware processor's address space: the bytes of the object that holds it,
// AddressOutside when no layout entry holds the whole range, ObjectTooSmall when the object is shorter than the layout says. The Rogue file
// below and the Volcanic one (PvrRogueVolcanicFirmware.hpp) implement it over their own layout tables.
class FirmwareImageTarget {
 public:
  [[nodiscard]] virtual FirmwareError resolve(uint32_t address, uint64_t bytes, ByteView* out) const = 0;

 protected:
  FirmwareImageTarget() = default;
  ~FirmwareImageTarget() = default;
};

// MIPS, RISC-V: the processor image is an ELF32 file (little-endian); each PT_LOAD header is placed at p_vaddr through the layout.
[[nodiscard]] FirmwareError load_elf_image(const PvrRogueFirmwareFile& file, const FirmwareObjects& objects);
[[nodiscard]] FirmwareError load_elf_stream(ConstByteView image, const FirmwareImageTarget& target);

// One (register, value) pair of the META boot-configuration list.
struct MetaRegisterWrite {
  uint32_t reg = 0;
  uint32_t value = 0;
};
// What the META boot-configuration list needs from the memory layout.
struct MetaBootInputs {
  uint64_t data_gpu_address = 0;          // GPU virtual address of the data object
  uint32_t coremem_code_fw_address = 0;   // firmware address of the coremem code object (0: none)
  uint32_t coremem_code_size = 0;
  uint32_t coremem_bytes = 0;             // META_COREMEM_SIZE in bytes (coremem code at META 0x80000000, data at 0x82000000)
};
inline constexpr uint32_t kMetaBootConfigOffset = 512;     // byte offset of the list in the code object
inline constexpr uint32_t kMetaMaxConfigWrites = 256;      // CONFIG WRITE entries this loader keeps (more is refused as a bad image)

// META: runs the LDR stream into the objects and writes the boot-configuration list (section 8, "META LDR stream" and "META boot-configuration list").
// `config_write_count`, when given, receives the number of CONFIG WRITE pairs the stream added to the list (for tests and the boot log).
[[nodiscard]] FirmwareError load_meta_image(const PvrRogueFirmwareFile& file, const FirmwareObjects& objects, const MetaBootInputs& inputs,
                                            uint32_t* config_write_count = nullptr);
// The two halves of load_meta_image for any layout: the LDR stream through `target` (CONFIG WRITE pairs collected into `config`, at most its
// size; `*config_count` how many), then the boot-configuration list in the code object (segment 1 over `data_entry`, the pairs, the cache set-up).
[[nodiscard]] FirmwareError run_meta_ldr(ConstByteView image, uint32_t coremem_bytes, const FirmwareImageTarget& target, ArrayView<MetaRegisterWrite> config,
                                         uint32_t* config_count);
[[nodiscard]] FirmwareError write_meta_boot_config(ByteView code, const LayoutEntry& data_entry, const MetaBootInputs& inputs,
                                                   ArrayView<const MetaRegisterWrite> config);

// RISC-V boot data at the start of the RISC-V private data (section 8, "RISC-V boot data").
struct RiscvBootInputs {
  uint64_t coremem_code_gpu_address = 0;
  uint64_t coremem_data_gpu_address = 0;
  uint32_t coremem_code_fw_address = 0;
  uint32_t coremem_data_fw_address = 0;
  uint32_t coremem_code_size = 0;
  uint32_t coremem_data_size = 0;
};
[[nodiscard]] FirmwareError write_riscv_boot_data(const PvrRogueFirmwareFile& file, const FirmwareObjects& objects, const RiscvBootInputs& inputs);

// MIPS boot data at the start of the MIPS_BOOT_DATA section (section 8, "MIPS"). The stack address is the physical address of the MIPS_STACK section
// inside the data object, which starts at `data_physical` (the object is physically contiguous).
struct MipsBootInputs {
  uint64_t data_physical = 0;
  uint64_t register_physical = 0;
  uint64_t page_table_physical[4] = {};
};
[[nodiscard]] FirmwareError write_mips_boot_data(const PvrRogueFirmwareFile& file, const FirmwareObjects& objects, const MipsBootInputs& inputs);

}  // namespace hardware::pvr_rogue
