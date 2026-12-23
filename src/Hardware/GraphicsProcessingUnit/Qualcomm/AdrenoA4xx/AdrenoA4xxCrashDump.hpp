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

// The A4xx crash dump (docs/Hardware/Qualcomm/AdrenoA4xx.md 15, AdrenoA4xx.VendorKernel.md "Debug bus", "Crash-dump register lists"): what the GPU
// state looked like when it hung, read before recovery resets it.
//
//   CrashDump dump(allocator);
//   if (!dump.capture(registers, chip, shader_window)) ...   // out of memory: what was read so far is kept, complete() is false
//   Optional<uint32_t> status = dump.register_value(reg::kRbbmStatus);
//   ArrayView<const uint32_t> bus = dump.section(DumpKind::DebugBus, 0x01);   // the CP block, two dwords per entry
//
// The order of capture(), each part read before anything that changes it:
//   1. CP_SCRATCH_REG0..7.
//   2. The register ranges of section 15 for the part (A405 or A420/A430/A418), then the PPD ranges on A430 patch 1; on A430 also the SP/TPL1
//      ranges. Ranges past the end of the register window are left out (and counted).
//   3. The indexed reads: CP_STATE_DEBUG (0x14 or 0x34 entries from 0) and CP_ME_CNTL/CP_ME_STATUS (44 from 64), an index write before every read.
//   4. VPC memory (4 banks x 2048 through VPC_DEBUG_RAM_SEL = bank | address << 4), CP MEQ (64), ROQ (512), MERCIU (64 entries of DATA, DATA2), each
//      from address 0.
//   5. The debug bus: SP clock gating off on A430 patch 1 and A418, top-level gating off on every part, DEBBUS_CTLM = 0xF << 24, then 0x100 entries
//      of every block the part has (A405: the instance-0 SP, TPL1, RB, MARB, no CCU), two dwords each; the VBIF block through the VBIF test bus.
//   6. Shader memory: 0x4000 dwords of each SP/TP bank (one on A405, four otherwise) selected by HLSQ_SPTP_RDSEL, when a window is given.
//   7. On parts other than A430: the CP and HLSQ block resets, the HLSQ_TIMEOUT_THRESHOLD update, then the SP/TPL1 ranges.
// The dump leaves the GPU unusable: recovery resets it afterwards.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxCrashDumpTables.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a4xx {

enum class DumpKind : uint8_t {
  Scratch,        // id 0: CP_SCRATCH_REG0..7
  Registers,      // id: the first dword offset of the range
  CpStateDebug,   // id: the first index
  CpMeStatus,     // id: the first index (64)
  VpcMemory,      // id: the bank
  CpMeq,
  CpRoq,
  CpMerciu,       // two dwords (DATA, DATA2) per entry
  DebugBus,       // id: the block ID; two dwords per entry
  VbifTestBus,    // id 3: 2 x 16 arbiter dwords, 5 x 4 AXI-side XIN dwords, 5 x 5 core-side XIN dwords
  ShaderMemory,   // id: the SP/TP bank
};
const char* dump_kind_name(DumpKind kind);

struct DumpSection {
  DumpKind kind = DumpKind::Registers;
  uint32_t id = 0;
  uint32_t offset = 0;   // into data()
  uint32_t count = 0;    // dwords
};

// --- The constants of section 15 and the companion ---
inline constexpr uint32_t kDumpMeStatusFirst = 64, kDumpMeStatusEntries = 44;
inline constexpr uint32_t kDumpVpcBanks = 4, kDumpVpcEntries = 2048;
inline constexpr uint32_t kDumpMeqEntries = 64, kDumpRoqEntries = 512, kDumpMerciuEntries = 64;
inline constexpr uint32_t kDebugBusEntries = 0x100;
inline constexpr uint32_t kDebugBusEnable = 0xFu << 24;                        // RBBM_CFG_DEBBUS_CTLM
inline constexpr uint32_t kDebugBusIndexFirst = 0x3020000, kDebugBusIndexSecond = 0x1000000;   // RBBM_CFG_DEBBUS_IDX, before each TRACE_BUF4 read
inline constexpr uint32_t kVbifArbiters = 2, kVbifArbiterDwords = 16, kVbifTestXinClients = 5, kVbifXinAxiDwords = 4, kVbifXinCoreDwords = 5;
inline constexpr uint32_t kVbifTestBusDwords = kVbifArbiters * kVbifArbiterDwords + kVbifTestXinClients * (kVbifXinAxiDwords + kVbifXinCoreDwords);
static_assert(kVbifTestBusDwords == 77);
inline constexpr uint64_t kShaderMemoryOffset = 0x20000, kShaderMemoryBytes = 0x10000;   // in the register block (A430, A418) or its own resource
inline constexpr uint32_t kShaderBankDwords = 0x4000;
inline constexpr uint32_t kBlockResetCp = 1u << 20, kBlockResetHlsq = 1u << 25;       // RBBM_BLOCK_SW_RESET_CMD
inline constexpr uint32_t kHlsqSpTimeoutMask = 0x1Fu << 24, kHlsqSpTimeout = 26u << 24;   // HLSQ_TIMEOUT_THRESHOLD bits 28:24

class CrashDump {
 public:
  explicit CrashDump(allocators::IAllocator& allocator) : sections_(allocator), data_(allocator) {}

  // Reads everything listed above. `shader_memory`: the 64 KiB shader-memory window, or null when the node has none (it is then left out). False
  // when memory ran out (what was read is kept, complete() is false); a capture replaces the previous one.
  [[nodiscard]] bool capture(driver::IRegisterSpace& registers, const ChipInfo& chip, driver::IRegisterSpace* shader_memory);

  bool complete() const { return complete_; }
  bool empty() const { return sections_.count() == 0; }
  uint32_t skipped_ranges() const { return skipped_ranges_; }   // register ranges past the end of the window
  ArrayView<const DumpSection> sections() const { return sections_.view(); }
  ArrayView<const uint32_t> data() const { return data_.view(); }
  // The dwords of one section (empty when there is none).
  ArrayView<const uint32_t> section(DumpKind kind, uint32_t id) const;
  // A register as the dump read it (the last read when it was read twice), or empty.
  [[nodiscard]] Optional<uint32_t> register_value(uint32_t dword) const;

 private:
  // A new section of `count` dwords, zeroed; empty when memory ran out.
  [[nodiscard]] ArrayView<uint32_t> add(DumpKind kind, uint32_t id, uint32_t count);
  [[nodiscard]] bool read_ranges(driver::IRegisterSpace& registers, ArrayView<const dump::DumpRange> ranges);
  [[nodiscard]] bool read_indexed(driver::IRegisterSpace& registers, DumpKind kind, uint32_t index_register, uint32_t data_register, uint32_t first,
                                  uint32_t count);
  [[nodiscard]] bool read_debug_bus(driver::IRegisterSpace& registers, const ChipInfo& chip);
  [[nodiscard]] bool read_vbif_test_bus(driver::IRegisterSpace& registers);

  List<DumpSection> sections_;
  List<uint32_t> data_;
  uint32_t skipped_ranges_ = 0;
  bool complete_ = false;
};

}  // namespace hardware::adreno_a4xx
