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

// The PGRAPH register lists that GM200 and later take from firmware files instead of built-in tables (docs/Hardware/Nvidia/MaxwellPascal.md
// sections 7.9 step 4, 7.10 golden context steps 4.1, 4.6 and 4.8, and the file formats of 8.1): nvidia/<chip>/gr/sw_nonctx.bin,
// sw_ctx.bin, sw_bundle_init.bin and sw_method_init.bin. Each file is a header-less little-endian array of fixed-size records (8 bytes,
// sw_ctx 12); every record becomes one NvMaxwellGrListEntry (count 1), the entry type of the generated GM107 lists, so the PGRAPH init and
// the golden-context build send either kind through the same ports (NvMaxwellGrPorts) and the same register-list writer.
//
//   NvMaxwellGrFirmwareLists lists(allocator);
//   s = nvmaxwell_load_gr_lists(chip, firmware, lists);                   // GM200+; Unsupported on GM107/GM108 (built-in lists)
//   s = nvmaxwell_gr_write_list(bar0, lists.nonctx.view());               // 7.9 step 4
//   s = nvmaxwell_gr_send_bundles(bar0, time, gr_engine, lists.bundles.view());
//
// Parsing is pure; the lists are owned by the caller's allocator. Not synchronized (the PGRAPH bring-up runs once, under the device lock).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrLists.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_maxwell {

enum class NvMaxwellGrListFile : uint8_t { SwNonctx, SwCtx, SwBundleInit, SwMethodInit };

inline constexpr uint32_t kGrListBar0Bytes = 16u << 20;     // section 4: BAR0 is 16 MiB; a register address must lie inside it
inline constexpr uint32_t kGrListMaxMethodIndex = 0xfff;    // 11.1: bits 27:16 of 0x404488 hold the method index
inline constexpr uint32_t kGrListMaxEntries = 1u << 20;     // a sanity bound (linux-firmware lists hold a few thousand records)

// The record size of a file: 12 for sw_ctx {addr, index, data}, 8 for the others.
constexpr uint32_t nvmaxwell_gr_list_record_bytes(NvMaxwellGrListFile file) { return file == NvMaxwellGrListFile::SwCtx ? 12u : 8u; }
// "gr/sw_nonctx.bin", ...
const char* nvmaxwell_gr_list_file_name(NvMaxwellGrListFile file);

// The firmware path nvidia/<chip>/gr/<file>.bin (<chip> in lower case, 8.1). Unsupported on GM107/GM108: they use the built-in lists of
// the GrInit companion and need no NVIDIA firmware.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_list_path(const NvMaxwellChip& chip, NvMaxwellGrListFile file, FixedString<64>* out);

struct NvMaxwellGrListParse {
  uint32_t records = 0;
  uint32_t nonzero_index = 0;   // sw_ctx records whose (unused, 8.1) index field is not 0; the index is ignored
  uint32_t classes = 0;         // sw_method_init: class groups (runs of consecutive records of one class)
};

// Parses one file into `out` (replaced). BadFirmware, with `out` emptied, for an empty file, a size that is not a multiple of the record
// size, more than kGrListMaxEntries records, a register or bundle address that is not 4-byte aligned (sw_nonctx, sw_ctx) or a register
// address outside BAR0; sw_method_init: a class of 0 or a method index above 0xfff. Bundle addresses (sw_bundle_init) are bundle numbers,
// not registers, and are taken as they are. OutOfMemory when the list cannot grow (`out` emptied).
[[nodiscard]] NvMaxwellStatus nvmaxwell_parse_gr_list(NvMaxwellGrListFile file, ConstByteView bytes, List<NvMaxwellGrListEntry>& out,
                                                      NvMaxwellGrListParse* info = nullptr);

struct NvMaxwellGrFirmwareLists {
  explicit NvMaxwellGrFirmwareLists(allocators::IAllocator& allocator)
      : nonctx(allocator), ctx(allocator), bundles(allocator), methods(allocator) {}
  List<NvMaxwellGrListEntry> nonctx;    // 7.9 step 4: PGRAPH registers
  List<NvMaxwellGrListEntry> ctx;       // 7.10 step 4.1: context registers
  List<NvMaxwellGrListEntry> bundles;   // 7.10 step 4.6: the bundle port
  List<NvMaxwellGrListEntry> methods;   // 7.10 step 4.8: the method-default port (klass set)
  uint32_t method_classes = 0;
  uint32_t ctx_nonzero_index = 0;
};

// Reads and parses the four files. NoFirmware when `source` is null or lacks a file; BadFirmware as nvmaxwell_parse_gr_list; Unsupported
// on GM107/GM108. On failure every list is emptied. `allocator` holds the file while it is parsed.
[[nodiscard]] NvMaxwellStatus nvmaxwell_load_gr_lists(const NvMaxwellChip& chip, driver::IFirmwareSource* source, allocators::IAllocator& allocator,
                                                      NvMaxwellGrFirmwareLists& out);

// A register list (7.9 step 4, 7.10 step 4.1): each entry writes `value` to `count` registers from `address` with stride `stride`. Every
// entry is checked before anything is written: BadArgument for a count of 0, an unaligned address or stride, or a register past BAR0.
// The rules nvmaxwell_gr_write_list checks, on their own (so a caller can check a list before a sequence starts writing).
[[nodiscard]] bool nvmaxwell_gr_list_valid(ArrayView<const NvMaxwellGrListEntry> list);
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_write_list(driver::IRegisterSpace& bar0, ArrayView<const NvMaxwellGrListEntry> list);

}  // namespace hardware::nv_maxwell
