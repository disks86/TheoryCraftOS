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

// The CP crash dumper (docs/Hardware/Qualcomm/AdrenoGmu.md sections 9.4 and 10.14): a 1 MiB GPU buffer holding a register-dump script at offset
// 0 and the dumped data from offset 8 KiB. The CP runs the script without host register access, so it still works when host reads would be
// dropped (after a hang, for a snapshot).
//
// Script entries are 16 bytes, two little-endian 64-bit words: write register (value, reg << 44 | 1 << 21 | 1), read registers (GPU address to
// store to, reg << 44 | dword count), end (0, 0). The builder places each read's data one after the other in the data area and returns its
// offset there, so the caller finds the values after run().
//
// Not locked: the snapshot path of the GMU instance owns the dumper (one run at a time, GX powered).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_gmu {

class AdrenoGmuCrashDumper {
 public:
  static constexpr uint32_t kBufferBytes = 1024 * 1024;
  static constexpr uint32_t kScriptBytes = 8 * 1024;          // the script area; data follows it
  static constexpr uint32_t kDataBytes = kBufferBytes - kScriptBytes;
  static constexpr uint32_t kEntryBytes = 16;
  static constexpr uint32_t kMaxEntries = kScriptBytes / kEntryBytes;   // the end entry included
  static constexpr uint64_t kWriteFlag = uint64_t{1} << 21;
  static constexpr uint32_t kMaxRegister = (1u << 20) - 1;   // bits 63:44
  static constexpr uint32_t kMaxCount = (1u << 21) - 1;      // below the write flag
  static constexpr uint32_t kStatusDone = 1u << 1;           // CP_CRASH_DUMP_STATUS
  static constexpr uint64_t kPollUs = 100, kTimeoutUs = 10'000;

  enum class Status : uint8_t {
    Ok,
    NoMemory,        // the buffer could not be allocated
    NotAllocated,
    BadRegister,     // a register above bit 19 (it does not fit bits 63:44)
    BadCount,        // a read of 0 dwords or of more than the count field holds
    ScriptFull,      // no room for this entry and the end entry
    DataFull,        // the data area cannot take this read
    NotEnded,        // run() before end_script(), or a builder call after it
    NotInitialized,  // the GPU has not been initialized since power-up
    SmmuStalled,     // the SMMU is stalled on a fault (RBBM_STATUS3 bit 24, or the caller's own knowledge on A8xx)
    PowerOff,        // SPTPRAC (A6xx numbering) or GX (A7xx, A8xx) is off
    Timeout,         // CP_CRASH_DUMP_STATUS bit 1 did not come within 10 ms
  };

  // 1 MiB of ordinary GPU memory (writable: the CP stores the dumped data).
  [[nodiscard]] Status allocate(IAdrenoGmuGpuMemory& memory);
  void release(IAdrenoGmuGpuMemory& memory);
  bool allocated() const { return buffer_.gpu_address != 0; }
  uint64_t gpu_address() const { return buffer_.gpu_address; }

  // Starts a new script (the old one and its data are forgotten).
  void begin_script();
  // The entries. A failed call adds nothing; the script stays usable.
  [[nodiscard]] Status add_write(uint32_t reg, uint32_t value);
  // Reads `dwords` registers from `reg` on into the data area; `*data_offset` gets their byte offset in it (for data()).
  [[nodiscard]] Status add_read(uint32_t reg, uint32_t dwords, uint32_t* data_offset);
  // The end entry; the script is cleaned to memory.
  [[nodiscard]] Status end_script();
  uint32_t entries() const { return entries_; }
  uint32_t data_used() const { return data_used_; }

  struct RunInput {
    bool gpu_initialized = false;   // hardware init ran since the last power-up
    bool after_hang = false;        // halt the SQE first (CP_SQE_CNTL = 3)
    bool smmu_stalled = false;      // the caller's SMMU fault state (the only check on A8xx, whose RBBM_STATUS3 the document does not give)
  };
  // Section 10.14 "Run". Refusals touch no register. On Ok the data area holds what the script read (invalidated for the CPU). On a timeout
  // CP_CRASH_DUMP_CNTL is still written 0 and the data is not valid.
  [[nodiscard]] Status run(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, driver::ITimeSource& time, const RunInput& input);
  uint32_t last_status() const { return last_status_; }   // CP_CRASH_DUMP_STATUS at the end of the last run

  // `out.size()` dwords of the data area from byte `data_offset` (as add_read returned it). False when that is outside what the script reads or
  // the last run did not succeed.
  [[nodiscard]] bool data(uint32_t data_offset, ArrayView<uint32_t> out) const;

 private:
  [[nodiscard]] Status put(uint64_t word0, uint64_t word1);
  GpuBuffer buffer_{};
  uint32_t entries_ = 0, data_used_ = 0, last_status_ = 0;
  bool ended_ = false, valid_ = false;
};

}  // namespace hardware::adreno_gmu
