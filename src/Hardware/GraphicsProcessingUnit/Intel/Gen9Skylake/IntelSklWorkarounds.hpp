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

// The workaround lists of docs/Hardware/Intel/Gen9Skylake.md section 16, built for one device, applied by MMIO and verified by reading
// them back (6.2: "Workaround bits should be verified by reading them back after programming and again after every reset"):
//
//   16.1 GT workarounds          gt_workarounds()          MMIO at start, after every GT reset and on resume
//   16.2 context workarounds     context_workarounds()     not MMIO: emitted into the golden context (IntelSklContextBatches)
//   16.3 engine workarounds      engine_workarounds()      MMIO whenever the engine is (re)started
//   16.4 whitelist               whitelist()               the engine's FORCE_TO_NONPRIV slots, after every engine start
//   16.5 clock gating            clock_gating_workarounds() MMIO with the GT workarounds
//
// The three GTT entries of 16.1 (0x4DD4, 0x4080, 0x4024) belong to the GTT code (9.2) and are applied by IntelMemQuirks; they are not in
// these lists.
//
// Several entries for one register are merged into one (16.2: "several entries for one register are combined into one write").
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_skl {

enum class WaKind : uint8_t {
  ReadModifyWrite,   // read, clear `clear`, set `set`, write back
  Masked,            // a masked register: one write of ((clear | set) << 16) | set, no read
  Write,             // the whole register written with `set`
};

struct WaEntry {
  uint32_t reg = 0;
  WaKind kind = WaKind::ReadModifyWrite;
  uint32_t clear = 0;   // bits forced to 0 (also the field mask of a multi-bit value)
  uint32_t set = 0;     // bits forced to 1
  // The dword written for a masked or plain write.
  uint32_t masked_value() const { return ((clear | set) << 16) | set; }
  // The bits a read-back checks, and what they must read.
  uint32_t check_mask() const { return kind == WaKind::Write ? 0xFFFFFFFFu : (clear | set); }
  uint32_t expected() const { return set; }
};

// A fixed-capacity list (no allocation). An add that does not fit marks the list failed (ok() false); entries for a register already in
// the list are merged (same kind required, else the list fails too).
class IntelSklWaList {
 public:
  static constexpr uint32_t kCapacity = 32;
  void add(uint32_t reg, WaKind kind, uint32_t clear, uint32_t set);
  void rmw_set(uint32_t reg, uint32_t bits) { add(reg, WaKind::ReadModifyWrite, 0, bits); }
  void rmw_clear(uint32_t reg, uint32_t bits) { add(reg, WaKind::ReadModifyWrite, bits, 0); }
  void masked_set(uint32_t reg, uint32_t bits) { add(reg, WaKind::Masked, 0, bits); }
  void masked_clear(uint32_t reg, uint32_t bits) { add(reg, WaKind::Masked, bits, 0); }
  // A masked multi-bit field: the bits of `field_mask` become `value` (value within the mask).
  void masked_field(uint32_t reg, uint32_t field_mask, uint32_t value) { add(reg, WaKind::Masked, field_mask & ~value, value & field_mask); }
  void write(uint32_t reg, uint32_t value) { add(reg, WaKind::Write, 0, value); }

  bool ok() const { return ok_; }
  uint32_t size() const { return count_; }
  const WaEntry& operator[](uint32_t index) const { return entries_[index < count_ ? index : 0]; }
  const WaEntry* find(uint32_t reg) const;

 private:
  WaEntry entries_[kCapacity] = {};
  uint32_t count_ = 0;
  bool ok_ = true;
};

// Register offsets the lists use (section 16).
namespace wa {
inline constexpr uint32_t kMcrSelector = 0xFDC;
inline constexpr uint32_t kMcrSliceShift = 26, kMcrSubsliceShift = 24, kMcrMask = 0xFu << 24;
inline constexpr uint32_t kGamEcochk = 0x4090;
inline constexpr uint32_t kMmcdMiscCtrl = 0x4DDC;
inline constexpr uint32_t kUcgctl4 = 0x940C;
inline constexpr uint32_t kGamtEcoRegRwIa = 0x4AB0;
inline constexpr uint32_t kGamtChknBitReg = 0x4AB8;
inline constexpr uint32_t kMisccpctl = 0x9424;
inline constexpr uint32_t kFbcLlcReadCtrl = 0x9044;
inline constexpr uint32_t kUcgctl6 = 0x9430;
inline constexpr uint32_t kUcgctl1 = 0x9400;
inline constexpr uint32_t kCommonSliceChicken2 = 0x7014;
inline constexpr uint32_t kHalfSliceChicken7 = 0xE194;
inline constexpr uint32_t kRowChicken = 0xE4F0;
inline constexpr uint32_t kCacheMode1 = 0x7004;
inline constexpr uint32_t kHalfSliceChicken5 = 0xE188;
inline constexpr uint32_t kHdcChicken0 = 0x7300;
inline constexpr uint32_t kHalfSliceChicken3 = 0xE184;
inline constexpr uint32_t kHalfSliceChicken2 = 0xE180;
inline constexpr uint32_t kCsChicken1 = 0x2580;
inline constexpr uint32_t kWmChicken3 = 0x5588;
inline constexpr uint32_t kGtMode = 0x7008;
inline constexpr uint32_t kHalfSliceChicken1 = 0xE100;
inline constexpr uint32_t kFfSliceCsChicken1 = 0x20E0;
inline constexpr uint32_t kGarbcntl = 0xB004;
inline constexpr uint32_t kFfSliceCsChicken2 = 0x20E4;
inline constexpr uint32_t kCsfeChicken1 = 0x20D4;
inline constexpr uint32_t kScratch1 = 0xB11C;
inline constexpr uint32_t kL3sqcreg1 = 0xB100;
inline constexpr uint32_t kL3sqcreg4 = 0xB118;
inline constexpr uint32_t kScratchLncf1 = 0xB008;
inline constexpr uint32_t kSemaWaitPoll = 0x24C;     // engine relative
inline constexpr uint32_t kForceToNonPriv = 0x4D0;   // engine relative, + 4n
inline constexpr uint32_t kNopid = 0x94;             // engine relative
inline constexpr uint32_t kCtxPreempt = 0x2248;
inline constexpr uint32_t kHdcChicken1 = 0x7304;
inline constexpr uint32_t kSliceCommonEcoChicken1 = 0x731C;
inline constexpr uint32_t kPsInvocationCount = 0x2348;
inline constexpr uint32_t kCtxTimestamp = 0x3A8;     // engine relative
}  // namespace wa

// 16.1 (with the MCR selector from the topology) and 16.5.
void gt_workarounds(const IntelSklIdentity& identity, const IntelSklTopology& topology, IntelSklWaList& list);
void clock_gating_workarounds(const IntelSklIdentity& identity, IntelSklWaList& list);
// 16.3 for one engine (offsets already include the engine base).
void engine_workarounds(const IntelSklIdentity& identity, Engine engine, IntelSklWaList& list);
// 16.2: every entry masked; for the golden context's MI_LOAD_REGISTER_IMM.
void context_workarounds(const IntelSklIdentity& identity, const IntelSklTopology& topology, IntelSklWaList& list);

// 16.4: the twelve FORCE_TO_NONPRIV slot values of one engine; unused slots hold the engine's NOPID offset.
inline constexpr uint32_t kNonPrivSlots = 12;
inline constexpr uint32_t kNonPrivReadOnly = 1u << 28, kNonPrivWriteOnly = 2u << 28, kNonPrivDeny = 1u << 30;
inline constexpr uint32_t kNonPrivRange1 = 0, kNonPrivRange4 = 1, kNonPrivRange16 = 2, kNonPrivRange64 = 3;
struct IntelSklWhitelist {
  uint32_t slots[kNonPrivSlots] = {};
  uint32_t used = 0;   // slots holding a real entry
};
// False when the platform asks for more than twelve entries (never on Gen9) or a flag that the platform cannot take.
[[nodiscard]] bool whitelist(const IntelSklIdentity& identity, Engine engine, IntelSklWhitelist* out);

// Applies a list by MMIO (the uncore takes the wells each register needs). Dead when a read-modify-write reads all-ones; NoWake when a
// well cannot be woken. Stops at the first failure.
[[nodiscard]] intel_mem::MemStatus apply_workarounds(intel_mem::IntelMemUncore& uncore, const IntelSklWaList& list);
// Reads every entry back. Invalid with `*bad_reg` set to the first register whose checked bits differ (a wrong well, a context restore that
// overwrote it, or a bit that does not stick).
[[nodiscard]] intel_mem::MemStatus verify_workarounds(intel_mem::IntelMemUncore& uncore, const IntelSklWaList& list, uint32_t* bad_reg = nullptr);
// Writes the twelve slots of an engine and reads them back (Invalid on a mismatch).
[[nodiscard]] intel_mem::MemStatus apply_whitelist(intel_mem::IntelMemUncore& uncore, Engine engine, const IntelSklWhitelist& whitelist);

}  // namespace hardware::intel_skl
