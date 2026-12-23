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

// Laying firmware out in memory (docs/Hardware/AMD/FirmwarePspSmu.md sections 8.6.1 and 8.7):
//   - FirmwareBufferLayout: the one buffer every image that the bootloader does not load is copied into, each image 4 KiB aligned, and with
//     SMU loading MEC1's jump table right after the MEC code at ALIGN(code size, page);
//   - the CP jump-table buffer the GFX 9/10 RLC keeps (CE, PFP, ME, MEC, MEC2 jump tables, concatenated);
//   - the RLC backdoor autoload TOC of GC 10 to 12: parse (v1 16-byte, v2 8-byte entries), the buffer size, the copy of each image to its
//     entry's offset, and the TOC patches (GC 11 load mask, GC 12 dword).
// Everything here is pure computation on views: the TOC file is untrusted input, so every offset and size is checked before use.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

inline constexpr uint32_t kFwPageBytes = 4096;

enum class LayoutError : uint8_t {
  None,
  Overflow,         // offsets or sizes past 4 GiB, or past the buffer
  TooMany,          // more images than the layout holds
  Truncated,        // the TOC ends inside an entry
  BadId,            // an image for an id the TOC has no entry for, or an id out of range
  TooLarge,         // the image is larger than its TOC entry or leaves the buffer
  BufferTooSmall,   // the buffer is smaller than the layout needs
};
const char* layout_error_name(LayoutError error);

// --- 8.6.1 firmware buffer

class FirmwareBufferLayout {
 public:
  static constexpr uint32_t kMaxImages = 64;
  struct Placement {
    uint32_t offset = 0, bytes = 0;
  };
  // Places an image of `bytes`: the next 4 KiB boundary. `out` receives its placement.
  [[nodiscard]] LayoutError add(uint32_t bytes, Placement* out);
  // MEC with SMU loading: the code at the next 4 KiB boundary and the jump table at code offset + ALIGN(code bytes, 4 KiB).
  [[nodiscard]] LayoutError add_mec(uint32_t code_bytes, uint32_t jump_table_bytes, Placement* code, Placement* jump_table);
  // The buffer size: the end of the last image, rounded up to 4 KiB.
  uint32_t total_bytes() const { return end_; }
  uint32_t count() const { return count_; }

 private:
  uint32_t end_ = 0, count_ = 0;
};

// --- 8.7 CP jump-table buffer (GFX 9/10 RLC)

// The jump tables of CE, PFP, ME, MEC and MEC2 (each the jt_size dwords at jt_offset of its file: GfxV1::jump_table), concatenated in that
// order into `out`. `written` receives the bytes used. A missing table (empty view) contributes nothing.
[[nodiscard]] LayoutError build_cp_jump_tables(const ConstByteView (&tables)[5], ByteView out, uint64_t* written);
uint64_t cp_jump_tables_bytes(const ConstByteView (&tables)[5]);

// --- 8.7 RLC backdoor autoload TOC

enum class AutoloadGc : uint8_t { Gc10, Gc11, Gc12 };

inline constexpr uint32_t kAutoloadMaxEntries = 64;
inline constexpr uint32_t kAutoloadMaxIds = 0x4D;   // the largest id count (GC 12, SOC24_FIRMWARE_ID_MAX)
inline constexpr uint64_t kAutoloadGc12MinBytes = 23ull << 20;
inline constexpr uint32_t kAutoloadGc12TocMagic = (165u << 24) | 1;

struct AutoloadEntry {
  bool present = false;
  uint32_t offset = 0;   // bytes in the autoload buffer
  uint32_t bytes = 0;
};

struct AutoloadToc {
  AutoloadGc gc = AutoloadGc::Gc10;
  AutoloadEntry entries[kAutoloadMaxIds];
  uint32_t id_count = 0;   // the chip's firmware-ID count (the MAX value of its enum)
  uint32_t entry_count = 0;
  uint32_t last_id = 0;    // the id with the highest offset + size

  // The minimum autoload buffer size for images of `image_bytes` in total: the larger of that sum and the end of the last entry, at least
  // 23 MiB on GC 12, rounded up to the buffer alignment.
  uint64_t buffer_bytes(uint64_t image_bytes) const;
  // The alignment of the autoload buffer: 4 KiB on GC 10, 64 KiB on GC 11 and 12.
  uint32_t buffer_alignment() const;
};

// Parses `toc` (the RLC TOC image) for `gc`: entries until an id of 0, an id at or above the chip's id count (checked on GC 12 too), the end of
// the file, or kAutoloadMaxEntries. GC 10 rounds the offsets of the CP images (CE, PFP, ME, MEC, MES) up to a page.
[[nodiscard]] LayoutError parse_autoload_toc(ConstByteView toc, AutoloadGc gc, AutoloadToc* out);
// Copies `image` (id `id`) into `buffer` at the entry's offset. The image must fit in its entry.
[[nodiscard]] LayoutError autoload_copy(const AutoloadToc& toc, uint32_t id, ConstByteView image, ByteView buffer);
// The TOC copy in the buffer, patched: GC 11 writes the 64-bit mask (bit 0 and the bit of every id in `loaded_ids`) into its last 8 bytes;
// GC 12 sets the dword two before the end to kAutoloadGc12TocMagic; GC 10 has no patch.
[[nodiscard]] LayoutError autoload_patch_toc(AutoloadGc gc, ByteView toc_copy, uint64_t loaded_ids);

}  // namespace hardware::amd_fw
