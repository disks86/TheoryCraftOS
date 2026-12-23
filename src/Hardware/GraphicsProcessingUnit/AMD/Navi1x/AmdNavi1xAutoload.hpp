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

// RLC backdoor autoload of Navi 1x (docs/Hardware/AMD/Navi1x.md 7.6, the path the reference driver takes only with fw_load_type=3), steps
// 1, 2 and 7, around the register steps 3 to 6 of rlc_backdoor_boot():
//
// 1. the table of contents (TOC) from the PSP secure-OS image (Navi1x.RlcAutoload.md section 1: the v1.1 header's TOC descriptor at byte 44,
//    offsets from the microcode array), its 256-byte header skipped, 16-byte entries until an identifier of 0 or 38 or more; the CP images
//    (identifiers 19-23) get the reference driver's rewritten offset field align(4 * offset, 4096) and so land at byte 4 * that;
// 2. the autoload buffer: its size, and its contents (the rewritten TOC copy, SDMA 0/1 code and jump tables, CP PFP/CE/ME, RLC_G, MEC
//    without its jump table), each image truncated to its TOC size and zero-filled up to it;
// 7. each CP engine's instruction cache pointed at its image (ME, CE, PFP, MEC).
//
// The images are untrusted input: every offset and size is checked before use, and nothing is written outside the buffer. Pure functions on
// views except autoload_point_engines().
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi1x {

// The identifiers of Navi1x.RlcAutoload.md section 3 that the driver fills.
namespace autoload_id {
inline constexpr uint8_t kRlcGUcode = 1, kRlcToc = 2, kSdma0Ucode = 15, kSdma0Jt = 16, kSdma1Ucode = 17, kSdma1Jt = 18;
inline constexpr uint8_t kCpCe = 19, kCpPfp = 20, kCpMe = 21, kCpMec = 22, kCpMes = 23, kRlcSppCamExt = 37;
inline constexpr uint8_t kCount = 38;   // identifiers 1 to 37; 0 and 38 or more end the list
}  // namespace autoload_id

inline constexpr uint32_t kSosHeaderBytes = 32;        // the common firmware header
inline constexpr uint32_t kSosTocDescriptor = 44;      // v1.1: TOC version, offset, size
inline constexpr uint32_t kTocHeaderBytes = 256;       // the uninterpreted header in front of the entries
inline constexpr uint32_t kTocEntryBytes = 16;
inline constexpr uint32_t kAutoloadAlignment = 4096;

struct TocEntry {
  bool present = false;
  uint32_t position = 0;        // byte offset of the entry inside the TOC region
  uint32_t offset_field = 0;    // dword 0 [24:0] as read
  uint32_t written_field = 0;   // the field in the TOC copy (rewritten for identifiers 19-23)
  uint32_t offset_bytes = 0;    // where the image lands in the autoload buffer (written_field * 4)
  uint32_t size_bytes = 0;      // dword 1 [31:14] * 4
  uint32_t flags = 0;           // dword 1 [13:0]
};

// Borrows the secure-OS image: `region` points into it, so the image must outlive the TOC (fill_autoload_buffer() copies from it).
struct RlcToc {
  ConstByteView region;         // the whole TOC region of the image (header included)
  uint32_t version = 0;         // the descriptor's TOC header version
  uint32_t entry_count = 0;
  TocEntry entries[autoload_id::kCount];
  const TocEntry& entry(uint8_t id) const { return entries[id < autoload_id::kCount ? id : 0]; }
};

enum class AutoloadStatus : uint8_t {
  kOk,
  kTruncated,        // the image ends inside its header or the TOC region ends inside an entry
  kBadHeader,        // size_bytes is not the file size, or a header version other than 1.1 or later 1.x
  kBadToc,           // the TOC descriptor leaves the file, or the region is not larger than its 256-byte header
  kDuplicate,        // an identifier listed twice
  kBadOffset,        // a rewritten CP offset that no longer fits the 25-bit field
  kOverflow,         // the buffer would pass 4 GiB
  kMissingEntry,     // an image was supplied for an identifier the TOC does not list, or RLC_G/RLC_TOC is missing
  kBufferTooSmall,   // an entry that is filled lies outside the buffer
  kBadImage,         // a MEC jump table larger than the MEC image, or an image not of whole dwords
  kCacheTimeout,     // step 7: INVALIDATE_CACHE_COMPLETE never set (50 ms)
};

// Step 1: reads the TOC from a PSP secure-OS image (`<chip>_sos.bin`).
[[nodiscard]] AutoloadStatus parse_rlc_toc(ConstByteView sos_image, RlcToc* out);
// Step 1 on a TOC region alone (header included), for tests and for a region obtained another way.
[[nodiscard]] AutoloadStatus parse_rlc_toc_region(ConstByteView region, uint32_t version, RlcToc* out);
// Step 2: the buffer size: the sum of all image sizes, or the end of RLC_SPP_CAM_EXT if that is larger, and at least the end of every
// entry fill_autoload_buffer() writes (the document's rule alone is too small for the Navi 14 TOC), rounded up to 4 KiB.
[[nodiscard]] AutoloadStatus autoload_buffer_bytes(const RlcToc& toc, uint32_t* bytes);

// The images of step 2: the code (microcode payload) of each, little-endian as in the files. Empty views are "not supplied".
struct AutoloadImages {
  ConstByteView rlc_g;                      // the RLC image's microcode
  ConstByteView sdma0, sdma0_jt, sdma1, sdma1_jt;
  ConstByteView pfp, ce, me;
  ConstByteView mec;                        // the MEC image's microcode, jump table included
  uint32_t mec_jt_dwords = 0;               // its jt_size: the last jt_size dwords are left out
};
// Step 2: writes the TOC copy (with the rewritten CP fields) and every supplied image into `buffer` (which the caller zeroed when it
// allocated it; each entry is zero-filled past its image here too). `buffer` must hold autoload_buffer_bytes(). Nothing is written when
// a check fails.
[[nodiscard]] AutoloadStatus fill_autoload_buffer(const RlcToc& toc, const AutoloadImages& images, ByteView buffer);

// Step 7: for ME, CE, PFP and MEC in turn: INVALIDATE_CACHE, wait (50 ms), IC_BASE_LO = address & 0xFFFFF000, IC_BASE_HI.
// `buffer_address` is the autoload buffer's GPU address (4 KiB aligned).
[[nodiscard]] AutoloadStatus autoload_point_engines(AmdNavi1xGc& gc, const RlcToc& toc, uint64_t buffer_address);

}  // namespace hardware::amd_navi1x
