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

// The hang dump of the A2xx (docs/Hardware/Qualcomm/AdrenoA2xx.md 6, 15 and the dump ranges of the Registers companion), taken in KGSL's order:
//
//   1. the per-chip register ranges (A200/A201, A220, A225 lists)
//   2. CP_STATE_DEBUG_INDEX/DATA, indices 0-0x13 (KGSL's count 0x14)
//   3. the ME status window: CP_ME_CNTL = index, read CP_ME_STATUS, indices 64-107 (44 entries)
//   4. with RBBM_PM_OVERRIDE2 = 0xff (the debug bus needs the clocks; the old value is put back at the end): the RBBM debug bus SX selectors
//      0x1b00 + i (27), on A20x the PA_SU pair (27 indices), the CP selector 0x1628 (32 reads), the MH debug pair (64 indices); on A22x also the RB
//      pair and its second bank at RB_DEBUG_DATA + 0x1000 (8 each), the PC pair (8), the GRAS pair (4; 0x0c80/0x0c81, the PA_SU offsets), the MIU
//      selectors 0x1600 + i (16)
//   5. the SQ debug registers 0x0d05, 0x0dae-0x0dc1 and SQ_DEBUG_MISC_0/1 (every chip; values only, the document gives no field layout), and on
//      A22x, with the RB second bank, their second copy at + 0x1000
//   6. only when the GPU is hung: the instruction store, register 0x5000 + i for every dword (3 per instruction)
//
// Every value is read through the register window; nothing is read beyond its length (such entries are skipped and the snapshot marked
// incomplete). All of these reads are safe only with the GPU idle or hung (15): the caller makes sure of it. The SQ thread state behind
// SQ_DEBUG_TB_STATUS_SEL has no selector layout in the document (Open gaps): only the registers' current values are read.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a2xx {

enum class SnapshotSection : uint8_t {
  Registers, CpStateDebug, MeStatus, SxDebug, PaSuDebug, CpDebug, MhDebug, RbDebug, RbDebugBank2, PcDebug, GrasDebug, MiuDebug, InstructionStore,
  SqDebug, SqDebugBank2,
};
inline constexpr uint32_t kSnapshotSections = 15;
const char* snapshot_section_name(SnapshotSection section);

// One value: for Registers the dword offset, for the indexed and debug-bus sections the index or selector written, for the instruction store the
// dword number.
struct SnapshotValue {
  uint32_t index;
  uint32_t value;
};
struct SnapshotPart {
  SnapshotSection section;
  uint32_t first;    // into values()
  uint32_t count;
};

// --- Counts and selectors (15; KGSL's snapshot) ---
inline constexpr uint32_t kCpStateDebugCount = 0x14;
inline constexpr uint32_t kMeStatusFirst = 64, kMeStatusCount = 44;
inline constexpr uint32_t kDebugBusPmOverride2 = 0xFF;
inline constexpr uint32_t kSxDebugSelector = 0x1B00, kSxDebugCount = 0x1B;
inline constexpr uint32_t kPaSuDebugCount = 0x1B;
inline constexpr uint32_t kCpDebugSelector = 0x1628, kCpDebugCount = 0x20;
inline constexpr uint32_t kMhDebugCount = 0x40;
inline constexpr uint32_t kRbDebugCount = 8, kPcDebugCount = 8, kGrasDebugCount = 4;
inline constexpr uint32_t kRbDebugBank2Offset = 0x1000;
inline constexpr uint32_t kMiuDebugSelector = 0x1600, kMiuDebugCount = 0x10;
inline constexpr uint32_t kInstructionStoreWindow = 0x5000;
// The SQ debug registers (15): SQ_DEBUG_MISC 0x0d05, SQ_DEBUG_INPUT_FSM .. SQ_DEBUG_PIX_TB_STATE_MEM 0x0dae-0x0dc1, SQ_DEBUG_MISC_0/1
// 0x2309/0x230a, read as plain registers; their second copy at + 0x1000 (0x1d05, 0x1dae-0x1dc1) is read with the RB second bank.
inline constexpr uint32_t kSqDebugMisc = 0x0D05, kSqDebugFirst = 0x0DAE, kSqDebugLast = 0x0DC1, kSqDebugMisc0 = 0x2309, kSqDebugMisc1 = 0x230A;
inline constexpr uint32_t kSqDebugBank2Offset = 0x1000;
inline constexpr uint32_t kSqDebugCount = 1 + (kSqDebugLast - kSqDebugFirst + 1) + 2, kSqDebugBank2Count = 1 + (kSqDebugLast - kSqDebugFirst + 1);

class AdrenoA2xxSnapshot {
 public:
  explicit AdrenoA2xxSnapshot(allocators::IAllocator& allocator) : values_(allocator), parts_(allocator) {}
  void clear();
  ArrayView<const SnapshotValue> values() const { return values_.view(); }
  ArrayView<const SnapshotPart> parts() const { return parts_.view(); }
  // The values of one section (empty if it was not taken).
  ArrayView<const SnapshotValue> section(SnapshotSection which) const;
  // A register of the Registers section, if it was read.
  [[nodiscard]] bool register_value(uint32_t offset, uint32_t* value) const;
  bool complete() const { return complete_; }   // false: memory ran out, or the window was too short for some reads
  bool taken() const { return taken_; }
  // Copies another snapshot; false if memory ran out (this one is then cleared).
  [[nodiscard]] bool copy_from(const AdrenoA2xxSnapshot& other);

  // Takes the dump (see the top of this file). `hung`: also the instruction store. False only when no memory at all could be had.
  [[nodiscard]] bool capture(driver::IRegisterSpace& registers, const ChipInfo& chip, bool hung);

 private:
  void begin(SnapshotSection section);
  void add(uint32_t index, uint32_t value);
  void end();
  bool readable(driver::IRegisterSpace& registers, uint32_t dword) const;

  List<SnapshotValue> values_;
  List<SnapshotPart> parts_;
  SnapshotPart open_{};
  bool complete_ = true;
  bool taken_ = false;
};

}  // namespace hardware::adreno_a2xx
