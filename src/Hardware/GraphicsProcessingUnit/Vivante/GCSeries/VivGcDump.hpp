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

// The post-mortem dump of a hung GC core (GCSeries.md section 15, "Reset and hang recovery"): the register list the document gives and the
// file layout of the Linux devcoredump convention, so that existing tools read it.
//
// Layout: one 32-byte header per object, all headers first, then the objects' data in the same order:
//   le32 magic 0x414E5445 ("ETNA"), le32 type, le32 file_offset (of the data, from the start of the file), le32 file_size, le64 iova,
//   le32 data[2] (0 here).
// The last header is an END object whose file_offset is the end of the file and whose size is 0. Types: 0 registers (pairs {le32 reg,
// le32 value}), 1 MMU page table, 2 ring, 3 command buffer, 4 buffer map, 5 buffer contents, 6 end.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcHardware.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::viv_gc {

inline constexpr uint32_t kDumpMagic = 0x414E5445;   // "ETNA" read as a little-endian word
inline constexpr uint32_t kDumpHeaderBytes = 32;

enum class DumpType : uint32_t { Registers = 0, Mmu = 1, Ring = 2, CommandBuffer = 3, BufferMap = 4, Buffer = 5, End = 6 };

struct VivGcDumpObject {
  DumpType type = DumpType::Registers;
  uint64_t iova = 0;          // the GPU address of the object (0 for registers and the MMU table)
  ConstByteView data;
};

// The registers of the post-mortem list, in the document's order (HI, PM, MC, FE).
ArrayView<const uint32_t> dump_register_list();
inline constexpr uint32_t kDumpRegisterCount = 37;

// Reads the register list (the FE block twice, section 6; the PM block through the relocation of GC300) into `out` as {reg, value} pairs,
// 8 bytes each: `out` must hold kDumpRegisterCount * 8 bytes. False (nothing read) when it is shorter.
[[nodiscard]] bool read_dump_registers(VivGcHardware& hardware, ByteView out);

// Writes the headers and data of `objects` and the END object to `file` (appended). False when memory ran out or the file would pass
// 4 GiB (the offsets are 32 bits); `file` is then back at the size it had.
[[nodiscard]] bool write_devcoredump(ByteBuffer& file, ArrayView<const VivGcDumpObject> objects);

}  // namespace hardware::viv_gc
