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

// The workarounds of docs/Hardware/Intel/Gen12XeLP.md section 16 (with the access rules of 6.2 and 6.3):
//
//  - GT workarounds (16.1): MMIO, after the default steering of 6.3 (the first entry of the list, done by the wave 1 IntelMemMcr), applied by
//    read-modify-write under forcewake after every reset and resume, and verified by reading back.
//  - Engine workarounds (16.2): the same, per engine.
//  - Context workarounds (16.3): commands in the request that records an engine's default context image (10.2), so the values become
//    context state. Masked and plain writes go into one MI_LOAD_REGISTER_IMM; a read-modify-write of a non-masked register is done on the
//    command streamer with MI_LOAD_REGISTER_REG and MI_MATH (see emit_context_workarounds).
//  - The register whitelist (16.4): the 12 FORCE_TO_NONPRIV slots of every engine.
//
// A workaround is (register, bits to clear, bits to set, bits to verify). "Masked" registers take bits 31:16 as write enables (5).
// Steered registers (6.3) are written to every replica and read from the default-steered one, through IntelMemMcr.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
class IntelMemMcr;
}

namespace hardware::intel_xelp {

enum class WaKind : uint8_t {
  Masked,            // write (clear | set) << 16 | set; no read
  ReadModifyWrite,   // read, clear, set, write
  Write,             // write `set` as the whole value (16.3 FF_MODE2)
};

struct XeLpWorkaround {
  uint32_t offset = 0;      // in BAR 0 (engine registers with their engine's base)
  uint32_t clear = 0;
  uint32_t set = 0;
  uint32_t verify = 0;      // bits compared after applying; 0: not verified (Wa_14015795083, FF_MODE2)
  WaKind kind = WaKind::Masked;
  bool steered = false;     // replicated per DSS or L3 bank (6.3)
  const char* name = "";    // the workaround ID, or what the entry is for

  // The value a masked or plain entry writes.
  uint32_t write_value() const { return kind == WaKind::Masked ? (((clear | set) & 0xFFFFu) << 16) | (set & 0xFFFFu) : set; }
};

// A list of up to kCapacity entries. Entries of the same register and kind are merged (as one write), which is how the document's rows
// that name one register twice (ROW_CHICKEN2, SAMPLER_MODE, HIZ_CHICKEN, COMMON_SLICE_CHICKEN3) are applied.
class XeLpWorkaroundList {
 public:
  static constexpr uint32_t kCapacity = 24;
  // False if the list is full or the entry contradicts a merged one (a bit both set and cleared); nothing is changed then.
  [[nodiscard]] bool add(const XeLpWorkaround& entry);
  ArrayView<const XeLpWorkaround> view() const { return ArrayView<const XeLpWorkaround>(entries_, count_); }
  uint32_t count() const { return count_; }
  // The entry of a register, or null.
  const XeLpWorkaround* find(uint32_t offset) const;

 private:
  XeLpWorkaround entries_[kCapacity] = {};
  uint32_t count_ = 0;
};

// The lists of a part. `topology` decides which video boxes Wa_14011060649 touches.
[[nodiscard]] bool gt_workarounds(const XeLpIdentity& identity, const XeLpTopology& topology, XeLpWorkaroundList* out);
// `base` is the engine's MMIO base, `uncached` the MOCS index of 9.5 (3, or 1 on DG1).
[[nodiscard]] bool engine_workarounds(const XeLpIdentity& identity, intel_mem::EngineClass engine, uint32_t base, uint8_t uncached,
                                      XeLpWorkaroundList* out);
[[nodiscard]] bool context_workarounds(const XeLpIdentity& identity, intel_mem::EngineClass engine, uint32_t base, uint8_t uncached,
                                       XeLpWorkaroundList* out);

// Applies every entry in order. A steered entry needs `mcr` (BadArgument without it). NoWake if a well could not be woken; `*failed`, if
// given, gets the index of the entry that failed.
[[nodiscard]] intel_mem::MemStatus apply_workarounds(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr* mcr, const XeLpWorkaroundList& list,
                                                     uint32_t* failed = nullptr);
// Reads every verified entry back: Invalid at the first whose verified bits differ, Dead if it read all-ones.
[[nodiscard]] intel_mem::MemStatus verify_workarounds(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr* mcr, const XeLpWorkaroundList& list,
                                                      uint32_t* failed = nullptr);

// 6.3 then 16.1: the default steering (IntelMemMcr::start), then the GT list applied and verified.
[[nodiscard]] intel_mem::MemStatus apply_gt_workarounds(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr& mcr, const XeLpIdentity& identity,
                                                        const XeLpTopology& topology);

// 16.3 as commands: one MI_LOAD_REGISTER_IMM of the masked and plain entries (absolute offsets, posted), then for every read-modify-write
// entry: GPR0 high, GPR1 and GPR2 loaded (GPR1 = ~clear, GPR2 = set), MI_LOAD_REGISTER_REG register -> GPR0, MI_MATH (R0 = (R0 & R1) |
// R2), MI_LOAD_REGISTER_REG GPR0 -> register; at the end GPR0 to GPR2 are cleared again so the recorded image holds zeros there. `base`
// is the engine executing the commands (its CS_GPR registers). NoSpace if the writer is too small (nothing useful was written).
[[nodiscard]] intel_mem::MemStatus emit_context_workarounds(intel_mem::IntelMemCommandWriter& writer, const intel_mem::IntelMemCommands& commands,
                                                            const XeLpWorkaroundList& list, uint32_t base);
// Dwords emit_context_workarounds needs for `list`.
uint32_t context_workaround_dwords(const XeLpWorkaroundList& list);

// 16.4: the FORCE_TO_NONPRIV values of an engine.
struct XeLpWhitelist {
  static constexpr uint32_t kSlots = 12;
  static constexpr uint32_t kReadWrite = 0u << 28, kReadOnly = 1u << 28, kWriteOnly = 2u << 28, kDeny = 1u << 30;
  static constexpr uint32_t kRange1 = 0, kRange4 = 1, kRange16 = 2, kRange64 = 3;
  uint32_t slot[kSlots] = {};
  uint32_t used = 0;   // slots holding a register (the rest hold NOPID)
};
XeLpWhitelist whitelist(intel_mem::EngineClass engine, uint32_t base);
// Writes the 12 slots in order and reads each back (Invalid if one differs).
[[nodiscard]] intel_mem::MemStatus write_whitelist(intel_mem::IntelMemUncore& uncore, uint32_t base, const XeLpWhitelist& list);

}  // namespace hardware::intel_xelp
