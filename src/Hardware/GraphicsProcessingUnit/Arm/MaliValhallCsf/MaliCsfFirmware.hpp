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

// The Mali CSF firmware container (docs/Hardware/Arm/MaliValhallCsf.md section 8.2): the header, the entry walk and every entry type the
// document describes, decoded into fixed-capacity tables that point into the file (nothing is copied and nothing allocated). The file is
// untrusted: every offset and size is checked before use.
//
//   FirmwareImage image;
//   if (const FirmwareError e = parse_firmware(file, &image); e != FirmwareError::None) ... firmware_error_name(e)
//   const FirmwareSection* shared = image.shared_section();      // 0x04000000, SHARED: guaranteed by the parser (8.3 step 3)
//
// The layout of container v1.0 (arch15.x) is not described by any source (8.2, 19): it is refused with UnsupportedVersion.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMmu.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_csf {

inline constexpr uint32_t kFirmwareMagic = 0xC3F13A6E;
inline constexpr uint32_t kFirmwareHeaderBytes = 20;
inline constexpr uint32_t kSharedSectionVa = 0x0400'0000;

enum class FirmwareEntryType : uint8_t {
  Iface = 0, Config = 1, FutfTest = 2, TraceBuffer = 3, TimelineMetadata = 4, Unnamed5 = 5, BuildInfoMetadata = 6, FuncCallList = 7,
  PageFaultCount = 8, CoreDump = 9,
};
inline constexpr uint32_t kEntryUpdate = 1u << 30, kEntryOptional = 1u << 31;

// IFACE flags (8.2).
namespace iface {
inline constexpr uint32_t kRead = 1u << 0, kWrite = 1u << 1, kExecute = 1u << 2, kCacheShift = 3, kCacheMask = 3u << 3, kProtected = 1u << 5;
inline constexpr uint32_t kShared = 1u << 30, kZero = 1u << 31;
inline constexpr uint32_t kKnown = kRead | kWrite | kExecute | kCacheMask | kProtected | kShared | kZero;
inline constexpr uint32_t kCacheNone = 0, kCacheCached = 1, kCacheUncachedCoherent = 2, kCacheCachedCoherent = 3;
}  // namespace iface

enum class FirmwareError : uint8_t {
  None,
  Truncated,            // shorter than the header
  BadMagic,
  UnsupportedVersion,   // major != 0 (v1.0: layout unknown, 8.2)
  BadImageSize,         // size < header or > file size
  BadEntry,             // an entry size below 4 or not a multiple of 4
  EntryPastEnd,         // an entry runs past `size`
  UnknownEntry,         // an unknown type without OPTIONAL
  BadIfaceEntry,        // an IFACE body shorter than its 20 bytes
  BadSectionFlags,      // an IFACE flag bit outside kKnown
  BadSectionRange,      // va_end < va_start, unaligned VAs, data_end < data_start, data longer than the section
  SectionDataPastFile,  // data_end > file size
  TooManyEntries,       // more entries of a kind than the tables hold
  NoSharedSection,      // no section at 0x04000000 with SHARED (8.3 step 3)
  OverlappingSections,  // two non-empty sections overlap in the MCU VA space
};
const char* firmware_error_name(FirmwareError error);

struct FirmwareSection {
  uint32_t flags = 0, va_start = 0, va_end = 0, data_start = 0, data_end = 0;
  ConstByteView data;          // the file's data_start..data_end
  ConstByteView name;          // the bytes after the 20-byte body (opaque, 8.2)
  Optional<uint32_t> exec_address;   // kbase's reading: the u32 after the name's NUL, when there is room for it
  uint64_t bytes() const { return uint64_t{va_end} - va_start; }
  uint32_t cache_mode() const { return (flags & iface::kCacheMask) >> iface::kCacheShift; }
  bool shared() const { return (flags & iface::kShared) != 0; }
  bool zero_fill() const { return (flags & iface::kZero) != 0; }
  bool protected_mode() const { return (flags & iface::kProtected) != 0; }
  bool contains(uint32_t va, uint32_t length) const { return va >= va_start && va_end - va >= length && va < va_end; }
  // The MCU VM mapping flags (8.3 step 2): read-only without WR, no-exec without EX, uncached for every cache mode but CACHED.
  uint64_t map_flags() const {
    return ((flags & iface::kWrite) ? 0 : kMapReadOnly) | ((flags & iface::kExecute) ? 0 : kMapNoExec) | (cache_mode() == iface::kCacheCached ? 0 : kMapUncached);
  }
};

struct FirmwareConfig {
  uint32_t address = 0, min = 0, max = 0;
  bool update = false;         // the entry's UPDATE bit: changes take effect after GLB FWCFG_UPDATE
  StringView name;
};

struct FirmwareTraceBuffer {
  uint32_t type = 0, size_address = 0, insert_address = 0, extract_address = 0, data_address = 0, enable_address = 0, enable_bit_count = 0;
  bool update = false;
  StringView name;
  uint32_t enable_words() const { return static_cast<uint32_t>((uint64_t{enable_bit_count} + 31) / 32); }
};

struct FirmwareImage {
  static constexpr uint32_t kMaxSections = 32, kMaxConfigs = 16, kMaxTraceBuffers = 16;

  uint8_t minor = 0, major = 0;
  uint32_t version_hash = 0, size = 0;
  FirmwareSection sections[kMaxSections];      // the non-empty sections, in file order (PROT ones included; the loader skips them)
  uint32_t section_count = 0, empty_sections = 0;
  FirmwareConfig configs[kMaxConfigs];
  uint32_t config_count = 0;
  FirmwareTraceBuffer traces[kMaxTraceBuffers];
  uint32_t trace_count = 0;
  bool has_timeline = false;
  uint32_t timeline_data_start = 0, timeline_data_size = 0;
  ConstByteView timeline_data;
  StringView timeline_name;
  StringView build_info;                       // "git_sha: ..." without the NUL; empty when absent or malformed (ignored, 8.2)
  bool has_func_call_list = false;
  uint32_t func_call_list_start = 0, func_call_list_end = 0;
  Optional<uint32_t> page_fault_count_address;
  bool has_core_dump = false;
  uint32_t core_dump_version = 0, core_dump_address = 0;
  uint32_t skipped_entries = 0;                // optional unknown entries, FUTF_TEST, type 5
  uint32_t ignored_entries = 0;                // informational entries whose body is malformed (unit decision: ignored like build info)

  ArrayView<const FirmwareSection> section_list() const { return ArrayView<const FirmwareSection>(sections, section_count); }
  const FirmwareSection* section_at(uint32_t va_start) const;
  // The section whose VA range holds [va, va + length).
  const FirmwareSection* section_containing(uint32_t va, uint32_t length) const;
  const FirmwareSection* shared_section() const { return section_at(kSharedSectionVa); }
  const FirmwareConfig* config(StringView name) const;
  const FirmwareTraceBuffer* trace_buffer(StringView name) const;
  // The value the image starts with at `va` (a CONFIG variable, 8.2): from the section's file data, 0 past it with ZERO; empty when no section
  // holds it or its initial bytes are not defined by the image.
  Optional<uint32_t> initial_word(uint32_t va) const;
};

// Parses `file` into `out` (cleared first). The views in `out` point into `file`, which must outlive it.
[[nodiscard]] FirmwareError parse_firmware(ConstByteView file, FirmwareImage* out);

}  // namespace hardware::mali_csf
