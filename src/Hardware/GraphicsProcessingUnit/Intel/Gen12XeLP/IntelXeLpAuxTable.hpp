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

// The aux table of docs/Hardware/Intel/Gen12XeLP.md section 9.4: the three-level translation from a compressed main surface's graphics
// address to its CCS, which the driver builds in pinned graphics memory and every engine walks.
//
//  - Encoding (9.4 "Geometry"): L3 entries (bits 47:15 the L2 table), L2 entries (bits 47:13 the L1 table), L1 entries (bits 47:8 the
//    CCS of one 64 KiB main page, tile mode in 53:52, bits-per-pixel code in 56:54, chroma in 57, format code in 63:58), the format codes
//    (generated from the document) and the bits-per-pixel codes.
//  - Maintenance (9.4 steps 1 to 5): the L3 table when the address space is made, L2 and L1 tables on demand carved out of 1 MiB blocks
//    of pinned memory with fixed graphics addresses, mapping in 64 KiB steps with a reference count per L1 entry, identical content
//    shared and different content refused, unmapping that clears only bit 0, release of a whole range at once, and the generation number
//    that tells contexts when their aux TLB holds stale translations.
//
// Thread-safe: one mutex around every operation. Tables are never freed while the table lives (9.4 step 4).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::intel_xelp {

// ---------------------------------------------------------------- encoding
enum class AuxTiling : uint8_t { Ys = 0, Y = 1 };   // CCS exists only on Y and Ys tiled surfaces (9.7)
enum class AuxYuv : uint8_t { Packed422, Planar420_8, Planar10, Planar12, Planar16 };

struct XeLpAuxFormat {
  uint8_t format_code = 0;   // bits 63:58
  uint8_t bpp_code = 0;      // bits 56:54
  AuxTiling tiling = AuxTiling::Y;
};

// The bits-per-pixel code of a non-YUV format by bits per block (16, 8, 32, 64, 128). False for any other size.
[[nodiscard]] bool aux_bpp_code(uint32_t bits_per_block, uint8_t* code);
uint8_t aux_bpp_code(AuxYuv kind);
// The format code of a surface format as the document names it (the generated table of 9.4). False: the format cannot be mapped, so it
// cannot be compressed.
[[nodiscard]] bool aux_format_code(StringView format, uint8_t* code);
// The L1 entry format of a surface: its format code, and the bits-per-pixel code from `bits_per_block` (ignored for the YUV formats, whose
// code comes from their layout: YcrcbNormal, YcrcbSwapY and Planar420_8 3, Planar420_10 1, Planar420_12 2, Planar420_16 0).
[[nodiscard]] bool aux_surface_format(StringView format, uint32_t bits_per_block, AuxTiling tiling, XeLpAuxFormat* out);

inline constexpr uint64_t kAuxL3Mask = 0x0000FFFFFFFF8000ull;   // bits 47:15
inline constexpr uint64_t kAuxL2Mask = 0x0000FFFFFFFFE000ull;   // bits 47:13
inline constexpr uint64_t kAuxL1Mask = 0x0000FFFFFFFFFF00ull;   // bits 47:8
inline constexpr uint64_t kAuxValid = 1;
constexpr uint64_t aux_l3_entry(uint64_t l2_table) { return (l2_table & kAuxL3Mask) | kAuxValid; }
constexpr uint64_t aux_l2_entry(uint64_t l1_table) { return (l1_table & kAuxL2Mask) | kAuxValid; }
constexpr uint64_t aux_l1_entry(uint64_t ccs, const XeLpAuxFormat& f, bool chroma) {
  return (ccs & kAuxL1Mask) | (uint64_t{static_cast<uint8_t>(f.tiling) & 3u} << 52) | (uint64_t{f.bpp_code & 7u} << 54) |
         (uint64_t{chroma ? 1u : 0u} << 57) | (uint64_t{f.format_code & 0x3Fu} << 58) | kAuxValid;
}
// Indices of a main-surface address at each level.
constexpr uint32_t aux_l3_index(uint64_t main) { return static_cast<uint32_t>((main >> 36) & 0xFFF); }
constexpr uint32_t aux_l2_index(uint64_t main) { return static_cast<uint32_t>((main >> 24) & 0xFFF); }
constexpr uint32_t aux_l1_index(uint64_t main) { return static_cast<uint32_t>((main >> 16) & 0xFF); }

// ---------------------------------------------------------------- placement (9.4 "Placement rules")
// The layout of a buffer that may hold a compressed surface: the buffer 64 KiB aligned, the main surface at 0, then the HiZ or MCS surface
// (if `extra_bytes`) at `extra_alignment`, the CCS at a 4 KiB boundary (main size / 256), then the 64-byte clear-colour block (4 KiB
// aligned when it is shared through a modifier).
struct XeLpCompressedLayout {
  uint64_t extra_offset = 0;
  uint64_t ccs_offset = 0, ccs_bytes = 0;
  uint64_t clear_color_offset = 0;
  uint64_t total_bytes = 0;
};
inline constexpr uint64_t kCompressedBufferAlignment = 64 * 1024, kCcsAlignment = 4096, kClearColorBytes = 64;
// BadArgument: a main size that is not a whole number of 64 KiB pages, an alignment that is not a power of two, or a size that overflows.
[[nodiscard]] intel_mem::MemStatus compressed_layout(uint64_t main_bytes, uint64_t extra_bytes, uint64_t extra_alignment, bool clear_color,
                                                     bool clear_color_shared, XeLpCompressedLayout* out);

// ---------------------------------------------------------------- where the tables live
// The address space the table belongs to: it gives each block of pinned table memory a fixed graphics address there.
class IXeLpAuxMemory {
 public:
  // Maps `bytes` of device memory at bus address `bus` into the address space at an address aligned to `alignment`.
  [[nodiscard]] virtual intel_mem::MemStatus map_tables(uint64_t bus, uint64_t bytes, uint64_t alignment, uint64_t* gpu) = 0;
  virtual void unmap_tables(uint64_t gpu, uint64_t bytes) = 0;

 protected:
  ~IXeLpAuxMemory() = default;
};

// ---------------------------------------------------------------- the table
class XeLpAuxTable {
 public:
  static constexpr uint64_t kBlockBytes = 1024 * 1024;   // Mesa's carving unit (9.4 step 1)
  static constexpr uint64_t kBlockAlignment = 64 * 1024;
  static constexpr uint64_t kMainPage = 64 * 1024;       // one L1 entry
  static constexpr uint64_t kCcsPerPage = 256;           // CCS bytes per 64 KiB of main surface
  static constexpr uint64_t kL3Bytes = 32 * 1024, kL2Bytes = 32 * 1024, kL1Bytes = 8 * 1024;
  static constexpr uint32_t kL3Entries = 4096, kL2Entries = 4096, kL1Entries = 256;
  static constexpr uint64_t kSpace = uint64_t{1} << 48;

  XeLpAuxTable(allocators::IAllocator& allocator, IXeLpAuxMemory& memory);
  ~XeLpAuxTable();
  XeLpAuxTable(const XeLpAuxTable&) = delete;
  XeLpAuxTable& operator=(const XeLpAuxTable&) = delete;

  // Step 1: the first block and the zeroed L3 table. OutOfMemory, or the mapper's status.
  [[nodiscard]] intel_mem::MemStatus initialize();
  bool ready() const;
  // The L3 table's graphics address, 32 KiB aligned (what the base registers get, 9.4 "Giving the table to the hardware").
  uint64_t l3_address() const;

  // Step 2 and 3: `main`/`bytes` 64 KiB aligned, `ccs` 256-byte aligned, all below 2^48. Every missing table is made first and every entry
  // checked before one is written, so a failure leaves no step mapped: OutOfMemory (tables already made are kept), BadArgument for a
  // misaligned or out-of-range request or for a valid entry with other content (the surfaces need different aux data), NoSpace when an
  // entry's reference count is full. NotReady before initialize().
  [[nodiscard]] intel_mem::MemStatus map(uint64_t main, uint64_t bytes, uint64_t ccs, const XeLpAuxFormat& format, bool chroma);
  // Step 4: one reference less per entry; at zero only bit 0 is cleared. BadArgument (nothing changed) if any entry is not mapped.
  [[nodiscard]] intel_mem::MemStatus unmap(uint64_t main, uint64_t bytes);
  // Step 4, a whole virtual range released: every valid entry in it is invalidated at once and its count reset.
  [[nodiscard]] intel_mem::MemStatus release(uint64_t main, uint64_t bytes);

  // Step 5: changes only when a context's aux TLB may hold a stale translation.
  uint64_t generation() const;
  // The L1 entry of a main address as the tables hold it (empty: no L1 table there), and its reference count.
  Optional<uint64_t> entry(uint64_t main) const;
  uint32_t references(uint64_t main) const;
  uint32_t l2_tables() const;
  uint32_t l1_tables() const;
  uint32_t blocks() const;

 private:
  struct Block {
    driver::DmaBuffer memory;
    uint64_t gpu = 0;
    uint64_t used = 0;
  };
  struct Table {
    ArrayView<uint64_t> entries;
    uint64_t gpu = 0;
  };
  [[nodiscard]] intel_mem::MemStatus carve(uint64_t bytes, uint64_t alignment, Table* out);
  [[nodiscard]] intel_mem::MemStatus ensure_l1(uint64_t main, uint32_t* l1);
  // The L1 table index over `main`, or -1.
  int64_t find_l1(uint64_t main) const;
  static bool range_ok(uint64_t main, uint64_t bytes);
  void invalidate_entry(uint32_t l1, uint32_t index);

  allocators::IAllocator& allocator_;
  IXeLpAuxMemory& memory_;
  mutable kernel::Mutex mutex_;
  List<Block> blocks_;
  Table l3_;
  List<int32_t> l3_child_;     // per L3 entry: the L2 table, -1 none
  List<Table> l2_;
  List<int32_t> l2_child_;     // kL2Entries per L2 table: the L1 table, -1 none
  List<Table> l1_;
  List<uint16_t> l1_count_;    // kL1Entries per L1 table
  uint64_t generation_ = 0;
  bool ready_ = false;
};

}  // namespace hardware::intel_xelp
