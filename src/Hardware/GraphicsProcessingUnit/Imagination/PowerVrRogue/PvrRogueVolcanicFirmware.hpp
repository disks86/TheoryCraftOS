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

// The firmware file of a PowerVR Volcanic core (docs/Hardware/Imagination/PowerVrRogue.Volcanic.md section 8), built by Imagination's DDK:
//
//   PvrRogueVolcanicFirmwareFile   the information header in the last 4 KiB (the DDK's checks: size, info version, the DDK version pair, the
//                                  build options against the driver's, the driver count, the BVNC; entry size and count only warned about),
//                                  the layout table with the DDK's numbering (18 section IDs, six types with read-only data), at most eight
//                                  non-empty entries, the objects per type and the address lookup.
//   volcanic_place_objects         the objects in the firmware heap's sub-heaps (section 8, "Firmware memory"): code at the heap base (512 KiB),
//                                  private data at +512 KiB (192 KiB on Volcanic), read-only data at +704 KiB (128 KiB).
//   load_volcanic_image            META: the LDR stream and the boot-configuration list over META_PRIVATE_DATA; RISC-V: the ELF image.
//   write_volcanic_riscv_boot_data RGXRISCVFW_BOOT_DATA at offset 0 of the private data, in the 32-byte default shape or the 40-byte shape of
//                                  builds with SUPPORT_TRUSTED_DEVICE and RGX_PREMAP_FW_HEAPS.
//
// The file is untrusted input: every offset, size and address is checked.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDeviceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmware.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::pvr_rogue {

// rgx_fw_info.h of the DDK (Volcanic section 8, "File layout").
enum class VSectionType : uint32_t { None = 0, Code = 1, Data = 2, RoData = 3, CorememCode = 4, CorememData = 5 };
inline constexpr uint32_t kVSectionTypeCount = 6;

enum class VSectionId : uint32_t {
  MetaCode = 0, MetaPrivateData = 1, MetaPrivateRodata = 2, MetaCorememCode = 3, MetaCorememData = 4,
  MipsCode = 5, MipsExceptionsCode = 6, MipsBootCode = 7, MipsPrivateData = 8, MipsPrivateRodata = 9, MipsBootData = 10, MipsStack = 11,
  RiscvUncachedCode = 12, RiscvCachedCode = 13, RiscvPrivateData = 14, RiscvPrivateRodata = 15, RiscvCorememCode = 16, RiscvCorememData = 17,
};
inline constexpr uint32_t kVSectionIdCount = 18;

// Build options in the header's flags (include/volcanic/rgx_options.h).
namespace vopt {
inline constexpr uint32_t kOpenSource = 1u << 0, kPdump = 1u << 1, kRgx = 1u << 4, kSecureExport = 1u << 5, kInsecureExport = 1u << 6, kVfp = 1u << 7;
inline constexpr uint32_t kWorkloadEstimation = 1u << 8, kPdvfs = 1u << 9, kDebug = 1u << 10, kBufferSync = 1u << 11, kAutovz = 1u << 12;
inline constexpr uint32_t kAutovzHwRegs = 1u << 13, kValidation = 1u << 15, kNoHardware = 1u << 16, kNumDriversSupportedCheck = 1u << 17;
inline constexpr uint32_t kNumDriversShift = 18, kNumDriversMask = 0x1Fu << 18;   // number of drivers - 1
inline constexpr uint32_t kVzGuestGpuWorkPeriod = 1u << 23, kPerContextFreelist = 1u << 31;
inline constexpr uint32_t kDefined = kOpenSource | kPdump | kRgx | kSecureExport | kInsecureExport | kVfp | kWorkloadEstimation | kPdvfs | kDebug |
                                     kBufferSync | kAutovz | kAutovzHwRegs | kValidation | kNoHardware | kNumDriversSupportedCheck | kNumDriversMask |
                                     kVzGuestGpuWorkPeriod | kPerContextFreelist;
inline constexpr uint32_t kMayDiffer = kDebug | kWorkloadEstimation | kPdvfs;
// Compared both ways: every defined option except those that may differ and the driver-count fields (checked on their own).
inline constexpr uint32_t kStrict = kDefined & ~kMayDiffer & ~(kNumDriversSupportedCheck | kNumDriversMask);
}  // namespace vopt

// What the driver was built as: the layouts of PvrRogueVolcanicFwif.hpp are those of the DDK default build of DDK 26.1 (the companion), so these
// defaults describe this unit; the open-source pair is the one the DDK's main branch sets (9999.9999).
struct VolcanicDriverBuild {
  uint32_t options = vopt::kRgx;
  uint16_t ddk_major = 26, ddk_minor = 1;
  uint16_t open_source_major = 9999, open_source_minor = 9999;
  uint32_t ddk_build = 0;
  bool strict_build = false;          // a build-number mismatch is fatal (else a warning)
  bool virtualisation_host = false;   // the driver-count check applies
  uint32_t num_drivers = 1;           // RGX_NUM_DRIVERS_SUPPORTED
};

enum class VolcanicFirmwareError : uint8_t {
  None,
  BadSize,         // not larger than 4 KiB
  BadHeader,       // info version 0, a header or layout table that does not fit the last block, an entry shorter than 24 bytes, a
                   // device-information size past the file
  DdkVersion,      // the DDK version pair differs from the driver's (or an info version 1 header, which carries none)
  DdkBuild,        // the build number differs and the driver is built strict
  BuildOptions,    // a strict build option set on one side only
  DriverCount,     // a virtualisation host whose firmware was built for another number of drivers
  WrongBvnc,       // built for another core
  NoProcessor,     // the core's processor is not META or RISC-V
  BadLayout,       // an entry with an unknown ID or type, a wrapping range, or outside its object
  NoPrivateData,   // no private-data entry for the processor
  NoCode,          // no code entry
  ObjectTooLarge,  // an object does not fit its firmware sub-heap
  BadImage,        // the LDR stream or the ELF image breaks a rule
  AddressOutside,  // a load range in no layout entry
  ObjectTooSmall,  // an object shorter than the layout or the boot data says
};
const char* volcanic_firmware_error_name(VolcanicFirmwareError error);

// Conditions the DDK only warns about (bits of PvrRogueVolcanicFirmwareFile::warnings()).
namespace vfw_warning {
inline constexpr uint32_t kEntrySize = 1u << 0;     // layout_entry_size is not 24 (entries read with its stride, first 24 bytes)
inline constexpr uint32_t kEntryCount = 1u << 1;    // more than 8 entries, or more than 8 non-empty ones (the rest dropped)
inline constexpr uint32_t kDdkBuild = 1u << 2;      // build number differs (driver not strict)
inline constexpr uint32_t kNewerHeader = 1u << 3;   // info version above 3 or a longer header: fields appended, read as version 3
}  // namespace vfw_warning

struct VolcanicFirmwareHeader {
  uint32_t info_version = 0;
  uint32_t header_len = 0;
  uint32_t layout_entry_num = 0;
  uint32_t layout_entry_size = 0;
  uint64_t bvnc = 0;
  uint32_t fw_page_size = 0;
  uint32_t flags = 0;
  uint16_t ddk_major = 0;
  uint16_t ddk_minor = 0;
  uint32_t ddk_build = 0;
  uint32_t device_info_size = 0;
};

inline constexpr uint32_t kVolcanicInfoVersion = 3;
inline constexpr uint32_t kVolcanicHeaderBytes = 48;   // the version-3 fields
inline constexpr uint32_t kVolcanicLayoutEntryBytes = 24;
inline constexpr uint32_t kVolcanicMaxLayoutEntries = 8;

class PvrRogueVolcanicFirmwareFile {
 public:
  // Validates `image` (kept as a view: it must outlive this object) for the core `hardware` with firmware processor `processor` (from the core
  // tables, PvrRogueVolcanicInfo::processor()), against the driver's build.
  [[nodiscard]] VolcanicFirmwareError open(ConstByteView image, const Bvnc& hardware, FirmwareProcessor processor, const VolcanicDriverBuild& build);

  const VolcanicFirmwareHeader& header() const { return header_; }
  uint32_t warnings() const { return warnings_; }
  FirmwareProcessor processor() const { return processor_; }
  ArrayView<const LayoutEntry> layout() const { return ArrayView<const LayoutEntry>(layout_, entry_count_); }
  ConstByteView processor_image() const { return processor_image_; }
  ConstByteView device_info() const { return device_info_; }   // the device-information block (not read: the DDK uses its core tables)
  uint64_t object_size(VSectionType type) const { return object_sizes_[static_cast<uint32_t>(type)]; }
  const LayoutEntry* entry(VSectionId id) const;
  // The processor's private-data entry (META_PRIVATE_DATA or RISCV_PRIVATE_DATA).
  const LayoutEntry* private_data() const;
  // Where [address, address + bytes) is stored: the entry's type and the offset in that object. False if the range wraps or is in no entry.
  [[nodiscard]] bool locate(uint32_t address, uint64_t bytes, VSectionType* type, uint64_t* offset) const;

 private:
  ConstByteView processor_image_;
  ConstByteView device_info_;
  VolcanicFirmwareHeader header_;
  LayoutEntry layout_[kVolcanicMaxLayoutEntries];
  uint32_t entry_count_ = 0;
  uint64_t object_sizes_[kVSectionTypeCount] = {};
  uint32_t warnings_ = 0;
  FirmwareProcessor processor_ = FirmwareProcessor::None;
};

// The firmware heap of a Volcanic driver (rgx_heap_firmware.h, core_volcanic.mk; Volcanic section 8 "Firmware memory").
namespace vfwheap {
inline constexpr uint64_t kBase = 0xE1C0000000ull, kSize = 32ull << 20;
inline constexpr uint64_t kCodeBase = kBase, kCodeSize = 512ull << 10;
inline constexpr uint64_t kPrivateDataBase = kBase + kCodeSize, kPrivateDataSize = 192ull << 10;
inline constexpr uint64_t kRodataBase = kPrivateDataBase + kPrivateDataSize, kRodataSize = 128ull << 10;
inline constexpr uint64_t kConfigSize = 192ull << 10, kConfigBase = kBase + kSize - kConfigSize;
inline constexpr uint64_t kMainBase = kRodataBase + kRodataSize, kMainSize = kConfigBase - kMainBase;
inline constexpr uint64_t kConnectionCtlOffset = 0, kOsinitOffset = 64ull << 10, kSysinitOffset = 128ull << 10;   // in the config sub-heap
inline constexpr uint64_t kCustomBase = 0xE200000000ull, kCustomSize = 256ull << 20;
static_assert(kRodataBase == 0xE1C00B0000ull && kMainBase == 0xE1C00D0000ull && kConfigBase == 0xE1C1FD0000ull && kMainSize == 31ull << 20,
              "the sub-heap bases of the document");
}  // namespace vfwheap

// GPU virtual addresses of the fixed objects (0 for an absent one) and the sizes the main sub-heap must still hold (the core-memory objects).
struct VolcanicObjectPlacement {
  uint64_t code = 0, data = 0, rodata = 0;
  uint64_t coremem_code_bytes = 0, coremem_data_bytes = 0;
};
[[nodiscard]] VolcanicFirmwareError volcanic_place_objects(const PvrRogueVolcanicFirmwareFile& file, VolcanicObjectPlacement* out);

struct VolcanicFirmwareObjects {
  ByteView code;
  ByteView data;
  ByteView rodata;
  ByteView coremem_code;
  ByteView coremem_data;
  ByteView of(VSectionType type) const;
};

// META: the LDR stream, then the boot-configuration list in the code object with segment 1 over META_PRIVATE_DATA (`meta` gives the data
// object's GPU address and the core memory); RISC-V: the ELF image.
[[nodiscard]] VolcanicFirmwareError load_volcanic_image(const PvrRogueVolcanicFirmwareFile& file, const VolcanicFirmwareObjects& objects,
                                                        const MetaBootInputs& meta, uint32_t* config_write_count = nullptr);

struct VolcanicRiscvBootInputs {
  uint64_t coremem_code_gpu_address = 0;
  uint64_t coremem_data_gpu_address = 0;
  uint32_t coremem_code_size = 0;
  uint32_t coremem_data_size = 0;
  bool trusted_premap_layout = false;   // SUPPORT_TRUSTED_DEVICE and RGX_PREMAP_FW_HEAPS: the 40-byte shape
};
inline constexpr uint32_t kVolcanicRiscvBootDataBytes = 32, kVolcanicRiscvBootDataTrustedBytes = 40;
// The words the DDK writes; the reserved word (and the two unused words of the 40-byte shape) are left as the image has them.
[[nodiscard]] VolcanicFirmwareError write_volcanic_riscv_boot_data(const PvrRogueVolcanicFirmwareFile& file, const VolcanicFirmwareObjects& objects,
                                                                   const VolcanicRiscvBootInputs& inputs);

}  // namespace hardware::pvr_rogue
