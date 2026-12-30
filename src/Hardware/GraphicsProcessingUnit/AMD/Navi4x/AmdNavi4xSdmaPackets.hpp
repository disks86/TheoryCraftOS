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

// The SDMA 7.0 packets whose form differs from the SDMA 6 layout that amd_core's writer emits (docs/Hardware/AMD/Navi4x.md 9.2, 10.6,
// 13.3): the 8-dword linear copy with the CPV bit and the GFX12 compression-control dword, the constant fill with the "compress" bit,
// the page-table-entry generator (PTEPDE GEN) and the cache request (GCR_REQ). Each encoder fills exactly its packet's dwords and
// refuses (writing nothing) what the packet cannot express. The packets go on a ring through AmdNavi4xSdmaRing::submit_words.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi4x::sdma7 {

// 10.6 opcodes (header bits 7:0) and sub-opcodes (15:8).
inline constexpr uint32_t kOpCopy = 1, kOpWrite = 2, kOpConstFill = 11, kOpPtePde = 12, kOpGcrReq = 17;
inline constexpr uint32_t kSubCopyLinear = 0, kSubWriteLinear = 0, kSubPtePdeGen = 0;

// Header bits of the linear copy and the constant fill (10.6).
inline constexpr uint32_t kCopyTmz = 1u << 18, kCopyCpv = 1u << 19;
inline constexpr uint32_t kFillCompress = 1u << 16;
inline constexpr uint32_t kFillSizeDword = 2u << 30;   // fill size code 2: a 32-bit fill value (see the status file)

inline constexpr uint32_t kCopyDwords = 8, kFillDwords = 5, kPteGenDwords = 10, kGcrDwords = 5;
// Write literal data: four dwords of header and destination, then the data. The document does not give the width of the count field;
// a packet carries at most 1024 dwords (one page table of 512 entries), far below any count width of the SDMA 5-7 layouts.
inline constexpr uint32_t kWriteHeaderDwords = 4, kMaxWriteDwords = 1024;
inline constexpr uint64_t kMaxCopyBytes = 1ull << 30, kMaxFillBytes = 1ull << 30;   // 10.6: 2^30 bytes per packet
// PTEPDE GEN: the width of the entry count is not in the document; runs are cut at 2^19 entries, the width of the PTEPDE COPY count
// (Navi4x.Structures.md section 3), so a packet never depends on a wider field (status file, open gaps).
inline constexpr uint32_t kMaxPteGenEntries = 1u << 19;
inline constexpr uint64_t kVaLimit = 1ull << 48;   // GCR addresses: bits 47:7

// 10.6 compression-control dword of a linear copy (the eighth dword; 0 for a plain copy).
inline constexpr uint32_t kReadModeDecompressed = 2, kWriteModeCompressed = 1, kWriteModeUncompressed = 2;
struct CopyCompression {
  uint32_t data_format = 0;            // bits 5:0
  uint32_t number_type = 0;            // bits 11:9
  uint32_t max_compressed_block = 0;   // bits 25:24
  bool write_compression_disabled = false;   // 13.3: write mode 2 instead of 1
};
// 13.3: the control dword of a DCC buffer move: read decompressed, write compressed (or with compression disabled), format, number
// type and maximum compressed block from the buffer metadata, maximum uncompressed block size (bit 26) = 1. Empty when a field does
// not fit its bits.
[[nodiscard]] Optional<uint32_t> dcc_copy_control(const CopyCompression& c);

// GCR control bits (10.6, SDMA form).
inline constexpr uint32_t kGcrGliInvalidate = 1u << 0, kGcrGlmInvalidate = 1u << 5, kGcrGlkInvalidate = 1u << 7,
                          kGcrGlvInvalidate = 1u << 8, kGcrGl1Invalidate = 1u << 9, kGcrGl2Invalidate = 1u << 14,
                          kGcrGl2Writeback = 1u << 15;
inline constexpr uint32_t kGcrControlBits = 19;
// 10.6: the kernel's full cache flush on an SDMA ring (base and limit 0).
inline constexpr uint32_t kGcrFullFlush = kGcrGl2Invalidate | kGcrGl2Writeback | kGcrGlmInvalidate | kGcrGl1Invalidate |
                                          kGcrGlvInvalidate | kGcrGlkInvalidate | kGcrGliInvalidate;

// Linear copy of `bytes` (1..2^30) from `source` to `destination` with the CPV bit set (the kernel always sets it), TMZ when asked,
// and `compression` as the eighth dword. `out` must hold kCopyDwords.
[[nodiscard]] bool encode_copy(ArrayView<uint32_t> out, uint64_t source, uint64_t destination, uint64_t bytes, uint32_t compression = 0,
                               bool tmz = false);
// Write literal data (10.6, opcode 2 sub-opcode 0): `data` (1..kMaxWriteDwords dwords) at `destination` (4-byte aligned). `out` must
// hold kWriteHeaderDwords + data.size().
[[nodiscard]] bool encode_write(ArrayView<uint32_t> out, uint64_t destination, ArrayView<const uint32_t> data);
// Constant fill of `bytes` (a multiple of 4, 4..2^30) at `destination` (4-byte aligned) with the 32-bit `value`, "compress" set.
[[nodiscard]] bool encode_fill(ArrayView<uint32_t> out, uint64_t destination, uint32_t value, uint64_t bytes);
// PTEPDE GEN: `count` (1..kMaxPteGenEntries) 64-bit entries at `destination` (8-byte aligned), the first `first_value` | `flags`, each
// next one `increment` further.
[[nodiscard]] bool encode_pte_gen(ArrayView<uint32_t> out, uint64_t destination, uint64_t flags, uint64_t first_value, uint32_t increment,
                                  uint32_t count);
// GCR_REQ over [base, limit] (128-byte aligned, below 2^48) of `vmid` (0..15) with `control` (19 bits).
[[nodiscard]] bool encode_gcr(ArrayView<uint32_t> out, uint64_t base, uint64_t limit, uint32_t control, uint32_t vmid);

// A whole move or clear cut into packets of at most 2^30 bytes (13.3): the dwords it takes, and the packets written into `out` (which
// must be exactly that long). 0 dwords for 0 bytes.
constexpr uint64_t copy_run_dwords(uint64_t bytes) {
  return (bytes / kMaxCopyBytes + uint64_t{bytes % kMaxCopyBytes != 0}) * kCopyDwords;   // no overflow: at most 2^34 packets
}
constexpr uint64_t fill_run_dwords(uint64_t bytes) {
  return (bytes / kMaxFillBytes + uint64_t{bytes % kMaxFillBytes != 0}) * kFillDwords;
}
[[nodiscard]] bool encode_copy_run(ArrayView<uint32_t> out, uint64_t source, uint64_t destination, uint64_t bytes, uint32_t compression = 0,
                                   bool tmz = false);
[[nodiscard]] bool encode_fill_run(ArrayView<uint32_t> out, uint64_t destination, uint32_t value, uint64_t bytes);

}  // namespace hardware::amd_navi4x::sdma7
