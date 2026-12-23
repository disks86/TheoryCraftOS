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

// The register lists of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md that are applied after every full reset and on resume:
//   section 7 step 6  clock gating and platform chicken bits,
//   section 7 step 7  GT hardware setup (eDRAM IDI hash, the Haswell predicate register, bit-6 swizzling) and the GT workarounds,
//   section 16        the GT, render-engine and context workarounds.
// Each list is a fixed array of operations in the document's order; apply() programs one list through IIntelGen7Mmio, verify() reads it
// back (after a reset, to see what was lost), and the context list is emitted as the single MI_LOAD_REGISTER_IMM of section 7 step 11.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

enum class OpKind : uint8_t {
  Write,    // register = value
  Modify,   // register = (register & ~clear) | value  (read-modify-write)
  Masked,   // masked register: bits 31:16 of the write select which of bits 15:0 change; clear = those mask bits, value = their new values
};

struct RegisterOp {
  uint32_t offset;
  OpKind kind;
  uint32_t clear;   // Modify: bits to clear; Masked: the mask (bits 15:0)
  uint32_t value;   // Write: the value; Modify: bits to set; Masked: the new value of the masked bits

  // The dword a masked operation writes (also what MI_LOAD_REGISTER_IMM loads for it).
  constexpr uint32_t masked_dword() const { return (clear << 16) | (value & clear); }
};

constexpr RegisterOp write_op(uint32_t offset, uint32_t value) { return {offset, OpKind::Write, 0, value}; }
constexpr RegisterOp set_op(uint32_t offset, uint32_t bits) { return {offset, OpKind::Modify, 0, bits}; }
constexpr RegisterOp clear_op(uint32_t offset, uint32_t bits) { return {offset, OpKind::Modify, bits, 0}; }
constexpr RegisterOp field_op(uint32_t offset, uint32_t mask, uint32_t value) { return {offset, OpKind::Modify, mask, value}; }
constexpr RegisterOp masked_enable(uint32_t offset, uint32_t bits) { return {offset, OpKind::Masked, bits, bits}; }
constexpr RegisterOp masked_disable(uint32_t offset, uint32_t bits) { return {offset, OpKind::Masked, bits, 0}; }
constexpr RegisterOp masked_field(uint32_t offset, uint32_t mask, uint32_t value) { return {offset, OpKind::Masked, mask, value}; }

// A list of at most kCapacity operations (no allocation: these are built on the reset path).
class RegisterOpList {
 public:
  static constexpr uint32_t kCapacity = 24;
  // Appends; a full list fails (and is a bug in the list builders, which the tests catch).
  [[nodiscard]] bool add(const RegisterOp& op) {
    if (count_ >= kCapacity) [[unlikely]] return false;
    ops_[count_++] = op;
    return true;
  }
  // A view of a list that lives on: not of a temporary (the view would dangle).
  ArrayView<const RegisterOp> view() const& { return ArrayView<const RegisterOp>(ops_, count_); }
  ArrayView<const RegisterOp> view() const&& = delete;
  uint32_t size() const { return count_; }

 private:
  RegisterOp ops_[kCapacity] = {};
  uint32_t count_ = 0;
};

// What section 7 step 7 needs from outside the GT.
struct GtSetupOptions {
  bool bit6_swizzle = false;   // the memory controller swizzles address bit 6 (the display document says how to tell)
};

// Section 7 step 6 for the chip.
RegisterOpList clock_gating_ops(const Gen7Variant& variant);
// Section 7 step 7: the eDRAM IDI hash (Haswell with eDRAM), HSW_MI_PREDICATE_RESULT_2 (Haswell), the GT workarounds of section 16,
// then the swizzle registers when `options.bit6_swizzle`.
RegisterOpList gt_setup_ops(const Gen7Variant& variant, const GtSetupOptions& options);
// Section 16, "engine" rows (render engine registers), after the engines are started (section 7 step 9).
RegisterOpList engine_workaround_ops(const Gen7Variant& variant);
// Section 16, "context" rows: masked registers saved in the context image.
RegisterOpList context_workaround_ops(const Gen7Variant& variant);

// Programs a list in order. Stops at the first failure: Dead if a register read for a read-modify-write returned all-ones (the device
// does not answer; nothing in these lists legitimately reads all-ones), NoWake if an access failed (forcewake or the GT FIFO).
[[nodiscard]] intel_mem::MemStatus apply(IIntelGen7Mmio& mmio, ArrayView<const RegisterOp> ops);
// Reads every register of a list back and counts the operations whose effect is not there (Write: the whole value; Modify: the set and
// cleared bits; Masked: the masked bits in 15:0). `*first_mismatch` (if not null) gets the offset of the first one.
[[nodiscard]] intel_mem::MemStatus verify(IIntelGen7Mmio& mmio, ArrayView<const RegisterOp> ops, uint32_t* mismatches,
                                          uint32_t* first_mismatch = nullptr);

[[nodiscard]] inline intel_mem::MemStatus apply(IIntelGen7Mmio& mmio, const RegisterOpList& ops) { return apply(mmio, ops.view()); }
[[nodiscard]] inline intel_mem::MemStatus verify(IIntelGen7Mmio& mmio, const RegisterOpList& ops, uint32_t* mismatches,
                                                 uint32_t* first_mismatch = nullptr) {
  return verify(mmio, ops.view(), mismatches, first_mismatch);
}

// The context workarounds as one MI_LOAD_REGISTER_IMM (section 7 step 11). Every context row is a masked register, so the loaded dword
// is the masked write.
[[nodiscard]] intel_mem::MemStatus emit_context_workarounds(intel_mem::IntelMemCommandWriter& writer, const Gen7Variant& variant);

// Section 7 step 6, Ivy Bridge: MCH_SSKPD bits 5:0 should read 12; anything else means the firmware programmed display latencies the
// watermark code must not trust. `*trusted` is false then. Unsupported on the other chips.
inline constexpr uint32_t kSskpdExpectedWm0 = 12;
[[nodiscard]] intel_mem::MemStatus check_sskpd(IIntelGen7Mmio& mmio, const Gen7Variant& variant, bool* trusted, uint32_t* wm0 = nullptr);

}  // namespace hardware::intel_gen7
