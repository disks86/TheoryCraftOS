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

// Memory objects (MOBs) and object tables (OTables) of a guest-backed SVGA device (Svga.md 9.3, 9.4): the page tables that describe guest pages to the
// device, the OTable layout, and the commands that define and drop them.
//
// A page table is built over the page frame numbers (PPNs: bus address / 4096) of the data pages, in order. `Wide` tables (PT64, 512 eight-byte entries
// per page) are what 64-bit guests use; narrow ones (PT, 1024 four-byte entries) need every PPN below 2^32. Depth 0: one data page, no table. Depth 1:
// one table page. Depth 2: table pages under one root page (at most 512 * 512 or 1024 * 1024 data pages). The table pages are written into memory the
// caller allocated (mob_table_pages() of them, page aligned) and whose PPNs it gives; the root is the last one.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

inline constexpr uint64_t kMobPageBytes = 4096;

enum class MobStatus : uint8_t {
  Ok,
  Empty,             // no data pages
  TooLarge,          // more pages than a depth-2 table covers (or than the depth limit given allows)
  PpnTooLarge,       // a narrow table and a PPN at or above 2^32
  TableSpaceWrong,   // the table memory or its PPN list is not the size mob_table_pages() asked for
};
const char* mob_status_name(MobStatus status);

struct MobTable {
  uint32_t pt_depth = 0;    // SVGA3D_MOBFMT_*
  uint64_t base = 0;        // the root PPN (the data page itself at depth 0)
  uint64_t size_bytes = 0;  // data pages * 4096
};

// Page-table pages a MOB of `data_pages` needs (Svga.md 9.3 step 4): 0 for one page.
uint64_t mob_table_pages(uint64_t data_pages, bool wide);
// The depth (0, 1 or 2) a MOB of `data_pages` needs, or 3 when no table covers it.
uint32_t mob_depth(uint64_t data_pages, bool wide);

// Builds the table for `data_ppns` into `table_memory` (mob_table_pages() * 4096 bytes) whose pages have PPNs `table_ppns`. `max_depth` limits the
// depth (OTables: 1 without SVGA_CAP2_OTABLE_PTDEPTH_2).
[[nodiscard]] MobStatus build_mob_table(ArrayView<const uint64_t> data_ppns, ByteView table_memory, ArrayView<const uint64_t> table_ppns, bool wide,
                                        uint32_t max_depth, MobTable& out);

// The same with the table pages consecutive from `table_first_ppn` (one allocation): table_memory.size() / 4096 of them.
[[nodiscard]] MobStatus build_mob_table_contiguous_table(ArrayView<const uint64_t> data_ppns, ByteView table_memory, uint64_t table_first_ppn, bool wide,
                                                         uint32_t max_depth, MobTable& out);
// The same over `data_pages` consecutive data pages from `first_data_ppn` (one allocation).
[[nodiscard]] MobStatus build_mob_table_range(uint64_t first_data_ppn, uint64_t data_pages, ByteView table_memory, uint64_t table_first_ppn, bool wide,
                                              uint32_t max_depth, MobTable& out);

// The commands (Svga.md 9.3, 9.4), written whole or not at all.
bool write_define_mob64(VmwSvgaCommandWriter& writer, uint32_t mob_id, const MobTable& table);
bool write_destroy_mob(VmwSvgaCommandWriter& writer, uint32_t mob_id);
bool write_set_otable_base64(VmwSvgaCommandWriter& writer, uint32_t type, const MobTable& table, uint32_t valid_bytes);
// Take-down: SET_OTABLE_BASE {type, 0, 0, 0, SVGA3D_MOBFMT_INVALID}.
bool write_clear_otable(VmwSvgaCommandWriter& writer, uint32_t type);
bool write_grow_otable(VmwSvgaCommandWriter& writer, uint32_t type, const MobTable& table, uint32_t valid_bytes);

// The OTables of 9.4 as one buffer: each table rounded up to a page, back to back.
struct OTableEntry {
  uint32_t type = 0;
  uint32_t entry_bytes = 0;
  uint32_t entries = 0;
  uint64_t offset = 0;        // byte offset in the buffer
  uint64_t size_bytes = 0;    // rounded up to a page
};
struct OTablePlan {
  static constexpr uint32_t kMaxTables = 6;
  OTableEntry tables[kMaxTables];
  uint32_t count = 0;
  uint64_t total_bytes = 0;
};
// The tables a device gets: the five always present, plus DXCONTEXT with shader model 4.0 or later.
OTablePlan plan_otables(const VmwSvgaDeviceInfo& info);
// The depth limit for OTables: 2 with SVGA_CAP2_OTABLE_PTDEPTH_2, else 1.
uint32_t otable_max_depth(const VmwSvgaDeviceInfo& info);

}  // namespace hardware::vmw_svga
