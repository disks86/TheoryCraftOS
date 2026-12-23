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

// The Gen11 register programming that is applied at initialisation, after every reset of the affected domain and on resume
// (docs/Hardware/Intel/Gen11IceLake.md sections 16, 10.7 and 9.4):
//
//  - the GT workaround list (16.1) and the render engine list (16.2), written by MMIO (masked registers with their enable bits, the
//    others read-modify-written) and verified by reading back (`(read ^ expected) & mask == 0`), steered reads for multicast registers;
//  - the context workaround list (16.3): one MI_LOAD_REGISTER_IMM between two "invalidate" PIPE_CONTROLs, emitted into the first request
//    of every render context, and verified against the register values of a saved context;
//  - the FORCE_TO_NONPRIV whitelist of every engine (10.7), unused slots on the engine's NOPID register;
//  - the MOCS control table of every present engine and the L3 control table (9.4).
//
// The writes go through intel_mem's uncore (each access takes its forcewake domain; a caller holding every domain for the whole sequence,
// as 6.5 asks, makes that cheap) and the verifying reads through its steering (IntelMemMcr), which picks a present instance.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
class IntelMemMcr;
}

namespace hardware::intel_icl {

// One row of a workaround list: clear `clear`, set `set`.
struct IclWorkaround {
  uint32_t offset;
  uint32_t clear;
  uint32_t set;
  uint8_t flags;
  const char* id;
};
inline constexpr uint8_t kWaMasked = 1u << 0;        // bits 31:16 enable bits 15:0; written as (mask << 16) | value, never read first
inline constexpr uint8_t kWaMulticast = 1u << 1;     // one copy per slice/subslice or L3 bank: the verifying read is steered
inline constexpr uint8_t kWaNoVerify = 1u << 2;      // a write-only register (CACHE_MODE_SS)
inline constexpr uint8_t kWaEhlJslOnly = 1u << 3;    // Elkhart and Jasper Lake only
inline constexpr uint8_t kWa1607087056 = 1u << 4;    // Ice Lake always, Elkhart/Jasper Lake A0 only
inline constexpr uint8_t kWaSteering = 1u << 5;      // the default steering: `set` is computed from the topology

ArrayView<const IclWorkaround> gt_workarounds();
ArrayView<const IclWorkaround> render_workarounds();
ArrayView<const IclWorkaround> context_workarounds();
// Whether a row applies to the device.
bool workaround_applies(const IclWorkaround& row, const IclDevice& device);

// The FORCE_TO_NONPRIV slot encoding (10.7).
enum class WhitelistAccess : uint8_t { ReadWrite = 0, ReadOnly = 1, WriteOnly = 2 };
inline constexpr uint32_t kWhitelistSlots = 12;
inline constexpr uint32_t kWhitelistSlotBase = 0x4D0;
inline constexpr uint32_t kNopid = 0x94;
inline constexpr uint32_t kWhitelistDeny = 1u << 30;
struct WhitelistEntry {
  uint32_t offset;            // absolute MMIO offset (engine base included)
  WhitelistAccess access;
  uint8_t registers;          // 1, 4, 16 or 64
};
// The slot value; false for an offset that does not fit bits 25:2, is not dword aligned, or a register count the encoding lacks.
[[nodiscard]] bool whitelist_slot(const WhitelistEntry& entry, uint32_t* value);
// The entries of one engine (10.7), into `out` (at most kWhitelistSlots); the count.
uint32_t engine_whitelist(IclEngine engine, WhitelistEntry (&out)[kWhitelistSlots]);

// MOCS (9.4).
inline constexpr uint32_t kMocsEntries = 64;
inline constexpr uint32_t kL3ccRegisters = 32;
inline constexpr uint32_t kL3ccBase = 0xB020;
struct MocsEntry {
  uint32_t control;
  uint16_t l3cc;
};
// The table value of an index (every index not listed: index 1's values). Indices 62 and 63 are the hardware's.
MocsEntry mocs_entry(uint32_t index);
// The base of an engine's control table.
uint32_t mocs_table_base(IclEngine engine);
// The L3 register pair i: entry 2i in bits 15:0, entry 2i + 1 in bits 31:16.
uint32_t l3cc_register_value(uint32_t register_index);
// User space's choices (9.4, 11.5): the 7-bit command field is index << 1.
inline constexpr uint32_t kMocsExternal = 1u << 1;   // shared and scan-out buffers: follow the page table
inline constexpr uint32_t kMocsInternal = 2u << 1;   // driver-owned buffers: fully cached
inline constexpr uint32_t kMocsUncached = 3u << 1;

// What a verification found.
struct WaMismatch {
  uint32_t offset;
  uint32_t expected;
  uint32_t mask;
  uint32_t read;
};
struct WaReport {
  static constexpr uint32_t kKept = 8;
  uint32_t checked = 0;
  uint32_t mismatches = 0;
  WaMismatch first[kKept] = {};
  void add(const WaMismatch& m) {
    if (mismatches < kKept) first[mismatches] = m;
    ++mismatches;
  }
};

class IntelIclWorkarounds {
 public:
  IntelIclWorkarounds(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr& mcr, const IclDevice& device, const IclTopology& topology);
  IntelIclWorkarounds(const IntelIclWorkarounds&) = delete;
  IntelIclWorkarounds& operator=(const IntelIclWorkarounds&) = delete;

  // 16.1 and the GTT workarounds' companions; NoWake / Dead when a register cannot be reached (the rows before it were written).
  [[nodiscard]] intel_mem::MemStatus apply_gt();
  // 16.2 for the render engine (nothing for the others), then the whitelist slots of `engine` and its MOCS table. Unsupported for an
  // engine the topology does not have.
  [[nodiscard]] intel_mem::MemStatus apply_engine(IclEngine engine);
  // 7.4 step 8 alone: 16.2 (render) and the whitelist slots, without the MOCS table (step 1, written before the engine is started).
  [[nodiscard]] intel_mem::MemStatus apply_engine_lists(IclEngine engine);
  // The L3 control table (7.1 step 11).
  [[nodiscard]] intel_mem::MemStatus program_l3cc();
  [[nodiscard]] intel_mem::MemStatus program_whitelist(IclEngine engine);
  [[nodiscard]] intel_mem::MemStatus program_mocs(IclEngine engine);

  // Read-back of what the calls above wrote. Ok with report->mismatches == 0 when everything holds; Invalid when something differs.
  [[nodiscard]] intel_mem::MemStatus verify_gt(WaReport* report);
  [[nodiscard]] intel_mem::MemStatus verify_engine(IclEngine engine, WaReport* report);
  [[nodiscard]] intel_mem::MemStatus verify_l3cc(WaReport* report);

  // 16.3: invalidate PIPE_CONTROL, MI_LOAD_REGISTER_IMM of every applicable row, MI_NOOP, invalidate again. `scratch` is the PPHWSP byte
  // offset of the post-sync scratch dword (0xD0). NoSpace when the writer is full (nothing written).
  [[nodiscard]] intel_mem::MemStatus emit_context_workarounds(intel_mem::IntelMemCommandWriter& writer) const;
  static uint32_t context_workaround_dwords(const IclDevice& device);
  // Checks a saved context's register values: `read(offset, &value)` returns the register's value in the image.
  template <class Read>
  [[nodiscard]] intel_mem::MemStatus verify_context(Read&& read, WaReport* report) const {
    for (const IclWorkaround& row : context_workarounds()) {
      if (!workaround_applies(row, device_) || (row.flags & kWaNoVerify)) continue;
      uint32_t value = 0;
      if (!read(row.offset, &value)) [[unlikely]] return intel_mem::MemStatus::BadArgument;
      check(row, value, report);
    }
    return report->mismatches ? intel_mem::MemStatus::Invalid : intel_mem::MemStatus::Ok;
  }

  uint32_t expected_set(const IclWorkaround& row) const;
  static uint32_t verify_mask(const IclWorkaround& row);

 private:
  intel_mem::MemStatus apply(const IclWorkaround& row);
  intel_mem::MemStatus verify(const IclWorkaround& row, WaReport* report);
  intel_mem::MemStatus write(uint32_t offset, uint32_t value);
  intel_mem::MemStatus read(uint32_t offset, uint32_t* value);
  void check(const IclWorkaround& row, uint32_t value, WaReport* report) const;
  intel_mem::MemStatus check_plain(uint32_t offset, uint32_t expected, WaReport* report);

  intel_mem::IntelMemUncore& uncore_;
  intel_mem::IntelMemMcr& mcr_;
  IclDevice device_;
  IclTopology topology_;
};

// The two render-engine flushes around user batches (10.6), shared by the context workaround block and request construction:
// "invalidate" before a batch that may read changed buffers, "flush" after rendering; both with a post-sync write of 0 to the PPHWSP
// scratch dword (store-data-index addressing).
inline constexpr uint32_t kPphwspScratch = 0x34 * 4;
uint32_t render_invalidate_flags();
uint32_t render_flush_flags();
[[nodiscard]] intel_mem::MemStatus emit_render_invalidate(intel_mem::IntelMemCommandWriter& writer);
[[nodiscard]] intel_mem::MemStatus emit_render_flush(intel_mem::IntelMemCommandWriter& writer);

}  // namespace hardware::intel_icl
