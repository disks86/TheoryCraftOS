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

// L3 parity errors on Ivy Bridge and Haswell (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 14, "L3 parity error handling"):
// the interrupt bits, the procedure the deferred work runs on a parity interrupt (DOP clock gating off, GEN7_L3CDERRST1 decoded and
// cleared per slice, clock gating restored), the remap table of 32 dwords per slice with its format and the "add the reported row"
// policy, the loading of the tables after a reset (the context-switch loads are IntelGen7Commands::switch_context, fed from
// IntelGen7L3Remap::pending), and Haswell's parity injection. Bay Trail has no L3 parity reporting: every call answers Unsupported.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

inline constexpr uint32_t kL3MaxSlices = 2;
inline constexpr uint32_t kL3LogDwords = 32;          // GEN7_L3LOG(slice, 0..31): banks 0 to 3 x sub-banks 0 to 7
inline constexpr uint32_t kL3RemapTableBytes = 128;
inline constexpr uint32_t kGtParitySlice0 = 1u << 5, kGtParitySlice1 = 1u << 11;   // GTIIR / GTIMR / GTIER / render RING_IMR
inline constexpr uint32_t kGtImr = 0x44014;

// The parity bits of the chip (bit 5; bit 11 too on Haswell GT3; none on Bay Trail).
uint32_t l3_parity_gt_bits(const Gen7Variant& variant);
uint32_t l3_parity_slices(const Gen7Variant& variant);

// One GEN7_L3CDERRST1 report.
struct L3ParityError {
  uint8_t slice = 0;
  bool valid = false;    // bit 13: the register holds an error
  uint16_t row = 0;      // bits 24:14
  uint8_t bank = 0;      // bits 12:11
  uint8_t subbank = 0;   // bits 10:8
  uint32_t raw = 0;
};
L3ParityError decode_l3cderrst1(uint32_t slice, uint32_t value);

struct L3ParityReport {
  L3ParityError errors[kL3MaxSlices];
  uint32_t count = 0;
};

// The procedure for the parity bits set in `gt_iir` (deferred work, forcewake held; the caller serializes GTIMR with the interrupt
// code's own updates). Steps 1 to 5 of section 14. Unsupported on Bay Trail; Ok with an empty report when `gt_iir` has no parity bit
// of this chip; Dead when a register reads all-ones (the procedure stops there).
[[nodiscard]] intel_mem::MemStatus handle_l3_parity(driver::IRegisterSpace& gt, const Gen7Variant& variant, uint32_t gt_iir,
                                                    L3ParityReport* report);

// The remap table of one slice (the IGT format of section 14): dword bank x 8 + sub-bank; bits 31:21 second row, 16 its valid bit,
// 15:5 first row, 0 its valid bit, the rest reserved.
inline constexpr uint32_t kRemapFirstValid = 1u << 0, kRemapSecondValid = 1u << 16;
inline constexpr uint32_t kRemapFirstShift = 5, kRemapSecondShift = 21, kRemapRowMask = 0x7ff;
inline constexpr uint32_t kRemapReserved = (0xfu << 1) | (0xfu << 17);
inline constexpr uint32_t kL3MaxBank = 3, kL3MaxSubbank = 7, kL3MaxRow = 2047;

// Adds a row to the dword of its bank and sub-bank: Ok (also when it is already there, nothing changes), NoSpace (both rows of the
// dword are taken: a third row cannot be remapped), BadArgument (bank above 3, sub-bank above 7, row above 2047).
[[nodiscard]] intel_mem::MemStatus l3_remap_add_row(ArrayView<uint32_t> log, uint32_t bank, uint32_t subbank, uint32_t row);
// Checks a table against the format: 32 dwords, reserved bits 0, no row entered twice in one dword. BadArgument otherwise.
[[nodiscard]] intel_mem::MemStatus l3_remap_check(ArrayView<const uint32_t> log);
// Reads a table as the administrator supplies it (128 bytes, little-endian dwords) and checks it.
[[nodiscard]] intel_mem::MemStatus l3_remap_parse(ConstByteView bytes, uint32_t (&log)[kL3LogDwords]);

// Writes a slice's table to GEN7_L3LOG by MMIO (after a reset, before any context runs).
[[nodiscard]] intel_mem::MemStatus write_l3_remap(driver::IRegisterSpace& gt, const Gen7Variant& variant, const L3RemapSlice& remap);

// Haswell's parity injection through HSW_SCRATCH1 (bit 0 enable, bit 1 slice, bits 3:2 bank, 6:4 sub-bank, 17:7 row, 28 hang);
// bit 27 (L3 data atomics disable) keeps its value. Unsupported on Ivy Bridge and Bay Trail; BadArgument for bank 3 (cannot be
// injected) or a field out of range, or a slice the chip does not have.
[[nodiscard]] intel_mem::MemStatus inject_l3_parity(driver::IRegisterSpace& gt, const Gen7Variant& variant, uint32_t slice, uint32_t bank,
                                                    uint32_t subbank, uint32_t row, bool hang);

// The remap tables of a GT and what each context has loaded: every change takes a new generation number; a context remembers the
// generation it last loaded and gets the slices changed since then on its next switch. Thread-safe (one mutex: never held while the
// caller writes commands or registers).
class IntelGen7L3Remap {
 public:
  explicit IntelGen7L3Remap(const Gen7Variant& variant) : slices_(l3_parity_slices(variant)) {}

  // Replaces a slice's table (checked first). Unsupported on Bay Trail, BadArgument for a slice the chip lacks or a bad table.
  [[nodiscard]] intel_mem::MemStatus set_table(uint32_t slice, ArrayView<const uint32_t> log);
  // The policy of section 14: adds a reported row to its slice's table. NoSpace when its bank and sub-bank already have two rows;
  // BadArgument for a report that is not valid.
  [[nodiscard]] intel_mem::MemStatus add_error(const L3ParityError& error);
  // The slices changed after generation `loaded` (0: never loaded: every slice with an entry), copied out; `*now` is the generation
  // to remember once they are loaded. Returns the number of slices written to `out`.
  uint32_t pending(uint64_t loaded, L3RemapSlice (&out)[kL3MaxSlices], uint64_t* now) const;
  // Every slice that has an entry, written by MMIO (after a reset).
  [[nodiscard]] intel_mem::MemStatus restore(driver::IRegisterSpace& gt, const Gen7Variant& variant) const;
  // A copy of one slice's table (false for a slice the chip lacks).
  [[nodiscard]] bool table(uint32_t slice, uint32_t (&log)[kL3LogDwords]) const;
  uint64_t generation() const;

 private:
  uint32_t slices_;
  mutable kernel::Mutex mutex_;
  uint32_t log_[kL3MaxSlices][kL3LogDwords] = {};
  uint64_t changed_[kL3MaxSlices] = {};
  uint64_t generation_ = 0;
};

}  // namespace hardware::intel_gen7
