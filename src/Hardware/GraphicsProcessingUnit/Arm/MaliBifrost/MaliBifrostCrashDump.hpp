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

// The crash dump of a Bifrost GPU (docs/Hardware/Arm/MaliBifrost.md section 15 "Crash dumps"): the device coredump format Linux writes on a chain
// timeout (format version 1.0), so that the tools that read panfrost dumps read these too.
//
// A dump is a run of objects. Every object has a 2000-byte header: magic 0x464E4150 ("PANF"), type, file size, file offset (four u32), then a 1984-byte
// union: for REG the job chain address (u64), GPU_ID, the format's major and minor version (u32) and the number of buffers dumped (u64); for BO a valid
// flag (u32), the buffer's GPU address (u64) and two data words (u32). The headers come first, one after the other (REG, BOMAP, one BO per buffer,
// TRAILER), then the payloads in the same order; "file offset" is where an object's payload starts in the dump, "file size" its length.
//   REG     the (register offset, value) u32 pairs: GPU_ID, the feature registers, the present, ready, transition and active bitmaps, the status, fault
//           and interrupt registers, every register of each job slot of JS_PRESENT and of each address space of AS_PRESENT, the configuration registers
//   BOMAP   the bus address (u64) of every 4 KiB page of the dumped buffers, buffer after buffer
//   BO      a buffer's contents; data word 0 is the index of its first page in BOMAP, data word 1 its page count
//   TRAILER no payload
// The union layouts take the natural alignment of their fields (the GPU address of BO at union offset 8, the buffer count of REG at 24).
//
//   ByteBuffer registers(allocator);
//   if (!collect_crash_registers(window, properties, registers)) ...
//   CrashSource sources[] = {{buffer->gpu_va, buffer->view(), buffer->memory.bus()}};
//   ByteBuffer dump(allocator);
//   if (!build_crash_dump(registers.view(), job_chain, gpu_id, sources, crash_dump::kMaxBytes, dump)) ...
//   CrashDumpReader reader(dump.view());   // and back: every object bounds-checked
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostProperties.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRegisters.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::mali_bifrost {

namespace crash_dump {
inline constexpr uint32_t kMagic = 0x464E4150;   // "PANF"
inline constexpr uint32_t kTypeRegisters = 0, kTypeBoMap = 1, kTypeBo = 2, kTypeTrailer = 3;
inline constexpr uint32_t kHeaderBytes = 2000, kUnionOffset = 16, kUnionBytes = 1984;
inline constexpr uint32_t kVersionMajor = 1, kVersionMinor = 0;
inline constexpr uint32_t kPageBytes = 4096;
// The unit's limit on a dump (headers and payloads): buffers that do not fit are left out (the REG count says how many were dumped).
inline constexpr uint64_t kMaxBytes = 64ull << 20;
}  // namespace crash_dump

// One contiguous piece of GPU memory to dump: an ordinary buffer, or one backed chunk of a heap.
struct CrashSource {
  uint64_t gpu_va = 0;
  ConstByteView contents;
  uint64_t bus = 0;   // the bus address of the first byte (the pages follow it)
};

// Appends the REG payload: (offset, value) for every register named above, read from the window now. False: out of memory (`out` keeps what it had).
[[nodiscard]] bool collect_crash_registers(driver::IRegisterSpace& registers, const Properties& properties, ByteBuffer& out);

// Writes a whole dump into `out` (cleared first). Sources are taken in order while the dump stays within `max_bytes`; the REG header's count is the
// number taken. False: out of memory, or not even the headers and registers fit `max_bytes` (`out` is then empty).
[[nodiscard]] bool build_crash_dump(ConstByteView register_pairs, uint64_t job_chain, uint32_t gpu_id, ArrayView<const CrashSource> sources,
                                    uint64_t max_bytes, ByteBuffer& out);

// One object of a dump as the reader found it.
struct CrashObject {
  uint32_t type = 0;
  ConstByteView payload;
  ConstByteView header_union;   // the 1984 bytes after the four words
};
// The REG header's union.
struct CrashRegisterHeader {
  uint64_t job_chain = 0;
  uint32_t gpu_id = 0, major = 0, minor = 0;
  uint64_t buffers = 0;
};
// A BO header's union.
struct CrashBufferHeader {
  uint32_t valid = 0;
  uint64_t gpu_va = 0;
  uint32_t first_page = 0, pages = 0;
};

// Walks a dump from its first header: every header must carry the magic and a known type, and its payload must lie inside the dump. next() stops (false)
// at the TRAILER (finished() then true) or at the first broken header (failed() true).
class CrashDumpReader {
 public:
  explicit CrashDumpReader(ConstByteView dump) : dump_(dump) {}
  [[nodiscard]] bool next(CrashObject* out);
  bool finished() const { return finished_; }
  bool failed() const { return failed_; }

 private:
  ConstByteView dump_;
  uint64_t position_ = 0;
  bool finished_ = false;
  bool failed_ = false;
};
[[nodiscard]] bool read_register_header(const CrashObject& object, CrashRegisterHeader* out);
[[nodiscard]] bool read_buffer_header(const CrashObject& object, CrashBufferHeader* out);
// The value of `offset` in a REG payload (the first pair with that offset).
[[nodiscard]] bool crash_register(const CrashObject& object, uint32_t offset, uint32_t* value);

}  // namespace hardware::mali_bifrost
