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

// State capture after a hang or a fault (docs/Hardware/Qualcomm/AdrenoA5xx.md 6, 15 "State capture (crash dumper)"):
//
//   CrashScriptWriter   the crash-dump script: 16-byte entries of two 64-bit words (register write, register read, end)
//   build_aperture_script()  the script that copies the 15 HLSQ/SP/TP aperture blocks into the data area
//   run_crash_script()  CP_CRASH_SCRIPT_BASE, CP_CRASH_DUMP_CNTL = 1, the poll of bit 2 every 100 us for 10 ms
//   AdrenoA5xxCrashDumper  the 1 MiB buffer (script at the start, data from +256 KiB) and the whole capture: clock gating off, the AHB ranges and
//                       (A530/A540) the GPMU registers read by the CPU, the script unless the GPU is stalled on an SMMU fault, gating back on
//
// The capture runs with the GPU powered and nothing else using its registers (recovery holds the device).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDumpTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxMemory.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a5xx {

namespace crash {
inline constexpr uint64_t kBufferBytes = 1024 * 1024;   // Linux/Mesa
inline constexpr uint64_t kDataOffset = 256 * 1024;     // script at the start, data after it
inline constexpr uint32_t kEntryBytes = 16;
inline constexpr uint32_t kRegisterShift = 44;
inline constexpr uint64_t kWriteFlags = (uint64_t{1} << 21) | 1;
inline constexpr uint32_t kMaxRegister = 0xFFFFF;          // 20 bits above bit 44
inline constexpr uint32_t kMaxReadCount = (1u << 21) - 1;  // below the write flag of bit 21
inline constexpr uint32_t kCntlRun = 1, kCntlDone = 1u << 2;
inline constexpr uint64_t kPollUs = 100, kTimeoutUs = 10'000;
inline constexpr uint32_t kStatus3SmmuStall = 1u << 24;    // RBBM_STATUS3
}  // namespace crash

// Writes script entries into `script` (non-owning). Every call is bounds checked; a failed call writes nothing.
class CrashScriptWriter {
 public:
  explicit CrashScriptWriter(ByteView script) : script_(script) {}
  // Register write: word 0 the value, word 1 (reg << 44) | (1 << 21) | 1.
  [[nodiscard]] bool write_register(uint32_t reg, uint32_t value);
  // Register read: word 0 the destination, word 1 (reg << 44) | count. `count` 1 to 2^21 - 1, `destination` dword aligned.
  [[nodiscard]] bool read_registers(uint32_t reg, uint32_t count, uint64_t destination);
  // End: two zero words.
  [[nodiscard]] bool end();
  uint32_t entries() const { return static_cast<uint32_t>(position_ / crash::kEntryBytes); }
  uint64_t bytes() const { return position_; }

 private:
  [[nodiscard]] bool put(uint64_t word0, uint64_t word1);
  ByteView script_;
  uint64_t position_ = 0;
};

// Where block i of kApertureBlocks lands in the data area (byte offsets from its start).
struct ApertureLayout {
  uint64_t offset[kApertureBlockCount] = {};
  uint64_t data_bytes = 0;
};
// The aperture script: per block HLSQ_DBG_READ_SEL = type << 8, then a read of `count` dwords from HLSQ_DBG_AHB_READ_APERTURE into
// `data_address` + offset; then the end entry. False when `script` is too small (it needs (2 * 15 + 1) * 16 bytes).
[[nodiscard]] bool build_aperture_script(ByteView script, uint64_t data_address, ApertureLayout* layout);

enum class DumpStatus : uint8_t {
  Ok,
  SmmuStalled,   // RBBM_STATUS3 bit 24: the script is not run (the CP would fetch through the stalled SMMU)
  Timeout,       // CP_CRASH_DUMP_CNTL bit 2 did not come within 10 ms
  NotPrepared,   // no script buffer
  TooSmall,      // the caller's buffer for the AHB values is shorter than ahb_dump_dwords()
};
const char* dump_status_name(DumpStatus status);

// The script run itself (no clock-gating change): refused while the GPU is stalled on an SMMU fault.
[[nodiscard]] DumpStatus run_crash_script(driver::IRegisterSpace& gpu, driver::ITimeSource& time, uint64_t script_address);

// Dwords the CPU reads directly: the AHB ranges, plus the GPMU registers on A530/A540.
inline uint32_t ahb_dump_dwords(const ChipInfo& chip) { return kAhbDumpDwords + (chip.has_gpmu() ? kGpmuDumpDwords : 0); }
// Reads the AHB ranges in table order, then (A530/A540) the GPMU ranges, into `out`. Returns the count, 0 when `out` is too short.
[[nodiscard]] uint32_t read_ahb_ranges(driver::IRegisterSpace& gpu, const ChipInfo& chip, ArrayView<uint32_t> out);
// The register of value `index` of read_ahb_ranges() (for printing a dump); kNoRegister past the end.
inline constexpr uint32_t kNoDumpRegister = 0xFFFFFFFF;
uint32_t ahb_dump_register(const ChipInfo& chip, uint32_t index);

class AdrenoA5xxCrashDumper {
 public:
  AdrenoA5xxCrashDumper() = default;
  // Allocates and maps the 1 MiB buffer (read-write, privileged: the CP writes the data) and writes the aperture script. False on failure, nothing
  // kept.
  [[nodiscard]] bool prepare(allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map);
  bool prepared() const { return buffer_.ready(); }
  [[nodiscard]] bool release(IAdrenoA5xxGpuMap& map) { return buffer_.release(map); }

  struct Capture {
    uint32_t ahb_dwords = 0;                     // values written to the caller's buffer
    DumpStatus script = DumpStatus::NotPrepared; // the aperture script's run
  };
  // The whole capture: clock gating off (every register of the table written 0), the AHB (and GPMU) values into `ahb_out`, the aperture script
  // unless the SMMU is stalled, clock gating on again. The result says what was captured; `ahb_out` too short gives TooSmall and touches nothing.
  [[nodiscard]] Capture capture(driver::IRegisterSpace& gpu, const ChipInfo& chip, driver::ITimeSource& time, ArrayView<uint32_t> ahb_out);
  // The dwords of aperture block `index` from the last successful script run (empty otherwise).
  ConstByteView aperture_block(uint32_t index) const;
  uint64_t script_address() const { return buffer_.gpu_address(); }

 private:
  AdrenoA5xxGpuBuffer buffer_;
  ApertureLayout layout_;
  bool data_valid_ = false;
};

}  // namespace hardware::adreno_a5xx
