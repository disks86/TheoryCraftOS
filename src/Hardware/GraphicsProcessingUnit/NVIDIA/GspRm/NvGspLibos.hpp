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

// The libos boot arguments (docs/Hardware/Nvidia/GspRm.md section 8.6): the argument page of LibosMemoryRegionInitArgument entries, the
// three log buffers (LOGINIT, LOGINTR, LOGRM) and the RM argument page (GSP_ARGUMENTS_CACHED, laid out per firmware version). All of it is
// DMA memory GSP reads by physical address, so it stays allocated and in place while GSP-RM runs; the argument page is kept until the driver
// unloads, because the sequencer's CORE_RESUME writes its address again on resume (8.10, 15.3).
//
// The log rings (8.6.1) cannot be decoded without the firmware's log-format file, which is not distributed; NvGspLogReader follows `put`,
// detects overwritten records and copies the raw words in order, for offline decoding.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_gsp {

// Where the shared queues are, as GSP_ARGUMENTS_CACHED names them (8.6, 10.1).
struct NvGspQueueGeometry {
  uint64_t shared_address = 0;   // the PTE array at the start of the shared memory
  uint32_t page_count = 0;       // pages of the shared memory, PTE pages included
  uint64_t command_offset = 0;   // byte offset of the command queue
  uint64_t status_offset = 0;    // byte offset of the message ("status") queue
};

enum class NvGspLog : uint8_t { Init, Interrupt, Rm };
inline constexpr uint32_t kGspLogCount = 3;
inline constexpr uint64_t kGspLogBytes = 64 * 1024;
inline constexpr uint64_t kGspRmArgumentsBytes = 4096;

// The id8 value of a region name: its ASCII bytes with the first character in the most significant used byte ("LOGRM" = 0x4c4f47524d).
[[nodiscard]] uint64_t nv_gsp_libos_id8(StringView name);

class NvGspLibos {
 public:
  explicit NvGspLibos(allocators::IAllocator& allocator) : allocator_(allocator) {}

  // Allocates the argument page, the logs and the RM argument page, writes the page lists of the logs and the four argument entries.
  // False when memory runs out; nothing stays allocated then.
  [[nodiscard]] bool allocate();
  void release();

  // The argument page: what goes to the GSP mailboxes (booter chips) or to GSP_RM_PARAMS.bootArgsOffset (FMC chips).
  uint64_t arguments_address() const { return arguments_.bus(); }
  uint64_t rm_arguments_address() const { return rm_arguments_.bus(); }
  ConstByteView arguments() const { return arguments_.view(); }
  ConstByteView rm_arguments() const { return rm_arguments_.view(); }
  // A log buffer as the CPU sees it (invalidated first, so what GSP wrote is visible).
  ConstByteView log(NvGspLog which) const;
  bool allocated() const { return arguments_.valid(); }

  // Fills GSP_ARGUMENTS_CACHED for a cold boot (`resume` false) or a resume (8.6 table, 15.3 step 1).
  void write_rm_arguments(NvGspVersion version, const NvGspQueueGeometry& queues, bool resume);

 private:
  allocators::IAllocator& allocator_;
  driver::DmaBuffer arguments_;
  driver::DmaBuffer logs_[kGspLogCount];
  driver::DmaBuffer rm_arguments_;
};

// Follows one log ring (8.6.1): word 0 is `put`, a running count of words written; words 1..N are the ring, N = size / 8 - 1.
class NvGspLogReader {
 public:
  // The words written since the last call, oldest first, appended to `out` as little-endian u64s; at most N (older ones were overwritten:
  // *overwritten is set). False when `out` cannot grow. A `put` that went backwards (GSP restarted its log) starts over from 0.
  [[nodiscard]] bool read_new(ConstByteView log, ByteBuffer& out, bool* overwritten);
  // `put` as GSP left it: non-zero proves GSP ran (18, item 6).
  static uint64_t put(ConstByteView log);
  uint64_t last_put() const { return last_put_; }

 private:
  uint64_t last_put_ = 0;
};

}  // namespace hardware::nv_gsp
