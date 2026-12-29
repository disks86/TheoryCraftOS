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

// The A8xx crash dumper (docs/Hardware/Qualcomm/AdrenoA8xx.md section 15, "GPU state capture", "Crash dumper"): the CP runs a script of 16-byte
// entries from GPU memory and copies registers to memory, without host register accesses.
//
//   Entry            qword 0                          qword 1
//   register write   value                            register << 44 | bit 21 | 1
//   register read    destination GPU address          register << 44 | dword count
//   end              address of the sentinel          CP_CRASH_DUMP_STATUS << 44 | 1, then two zero qwords
//
// A run: the sentinel preset to 0xaaaaaaaa, CP_CRASH_DUMP_SCRIPT_BASE = the script, CP_CRASH_DUMP_CNTL = 1, the sentinel polled for up to 500 ms,
// CP_CRASH_DUMP_STATUS read, CP_CRASH_DUMP_CNTL = 0 (which clears the status). Bit 1 of the status means the script finished; without it the
// dumper timed out and is not used again for this capture (`usable()` turns false until begin_capture()).
//
// The buffer: the script area (16 KiB, 1024 entries), the sentinel (16 bytes), the data area (64 KiB). The builder places each read's data one
// after the other in the data area and returns its dword index there.
//
// This differs from AdrenoGmu's A6xx/A7xx dumper (AdrenoGmuCrashDumper), which polls the status register and has a plain zero end entry: the A8xx
// end entry stores the status in memory, and the run waits on that.
//
// Not locked: the state capture owns it (one run at a time, GX on, the caller holding the aperture lock with the global view selected).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxGpuMemory.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a8xx {

class AdrenoA8xxCrashDumper {
 public:
  static constexpr uint32_t kEntryBytes = 16;
  static constexpr uint32_t kScriptBytes = 16 * 1024;
  static constexpr uint32_t kSentinelOffset = kScriptBytes;
  static constexpr uint32_t kDataOffset = kScriptBytes + 64;
  static constexpr uint32_t kDataBytes = 64 * 1024;
  static constexpr uint32_t kDataDwords = kDataBytes / 4;
  static constexpr uint32_t kBufferBytes = kDataOffset + kDataBytes;
  // Entries: the script, then the end entry and its zero entry.
  static constexpr uint32_t kMaxEntries = kScriptBytes / kEntryBytes;
  static constexpr uint64_t kWriteFlag = uint64_t{1} << 21;
  static constexpr uint32_t kMaxRegister = (1u << 20) - 1;   // bits 63:44
  static constexpr uint32_t kMaxCount = (1u << 21) - 1;      // below the write flag
  static constexpr uint32_t kSentinelPreset = 0xaaaaaaaau;
  static constexpr uint32_t kStatusDone = 1u << 1;
  static constexpr uint64_t kTimeoutUs = 500'000, kPollUs = 100;

  enum class Status : uint8_t {
    Ok,
    NoMemory,      // the buffer could not be allocated
    NotAllocated,
    BadRegister,   // a register that does not fit bits 63:44 (or a read running past it)
    BadCount,      // a read of 0 dwords or more than the count field holds
    ScriptFull,    // no room for this entry and the two end entries
    DataFull,      // the data area cannot take this read
    NotUsable,     // an earlier run of this capture timed out
    Timeout,       // the sentinel did not change within 500 ms
    Incomplete,    // the sentinel changed but CP_CRASH_DUMP_STATUS bit 1 was clear: the dumper timed out
  };
  static const char* status_name(Status status);

  AdrenoA8xxCrashDumper() = default;
  AdrenoA8xxCrashDumper(const AdrenoA8xxCrashDumper&) = delete;
  AdrenoA8xxCrashDumper& operator=(const AdrenoA8xxCrashDumper&) = delete;

  // Ordinary writable GPU memory (the CP stores the data there).
  [[nodiscard]] Status allocate(AdrenoA8xxGpuMemory& memory);
  void release(AdrenoA8xxGpuMemory& memory);
  bool allocated() const { return buffer_.gpu_address != 0; }
  uint64_t gpu_address() const { return buffer_.gpu_address; }
  uint64_t sentinel_address() const { return buffer_.gpu_address + kSentinelOffset; }

  // A capture starts with a usable dumper (a timeout of the last capture is forgotten).
  void begin_capture() { usable_ = allocated(); }
  bool usable() const { return usable_; }

  // A new script (the old one and its data are forgotten).
  void begin_script();
  [[nodiscard]] Status add_write(uint32_t reg, uint32_t value);
  // `*data_index` gets the dword index of the first value in the data area.
  [[nodiscard]] Status add_read(uint32_t reg, uint32_t dwords, uint32_t* data_index);
  uint32_t entries() const { return entries_; }
  uint32_t data_dwords() const { return data_dwords_; }
  // Room for one more read of `dwords` (and the end entries).
  bool fits(uint32_t entries, uint32_t dwords) const {
    return entries <= kMaxEntries - 2 - entries_ && dwords <= kDataDwords - data_dwords_;
  }

  // Ends the script and runs it. `gpu`: the GPU block with the global view selected. On Ok the data area holds what the script read.
  [[nodiscard]] Status run(driver::IRegisterSpace& gpu, driver::ITimeSource& time);
  uint32_t last_status() const { return last_status_; }   // CP_CRASH_DUMP_STATUS of the last run
  uint32_t runs() const { return runs_; }

  // Dword `index` of the data area after a successful run.
  [[nodiscard]] bool data(uint32_t index, uint32_t* out) const;

 private:
  [[nodiscard]] Status put(uint64_t word0, uint64_t word1);
  uint32_t sentinel() const;
  adreno_gmu::GpuBuffer buffer_{};
  uint32_t entries_ = 0, data_dwords_ = 0, last_status_ = 0, runs_ = 0;
  bool usable_ = false, valid_ = false;
};

}  // namespace hardware::adreno_a8xx
