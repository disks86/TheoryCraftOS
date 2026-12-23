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

// host1x command words (docs/Hardware/Nvidia/Tegra.md 10.1) and the host class methods (5.3). Pure functions: encoders mask every field to its
// width, so a value that does not fit is cut, never spills into the next field; callers check ranges first where it matters.
//
//   push(op::setclass(host_class::kLoadSyncptPayload32, host1x_class::kHost1x, 0b101), threshold);
//   push(id, op::nop());
#pragma once
#include <stdint.h>

namespace hardware::nv_tegra {

namespace opcode {
inline constexpr uint32_t kSetClass = 0x0, kIncr = 0x1, kNonIncr = 0x2, kMask = 0x3, kImm = 0x4, kRestart = 0x5, kGather = 0x6, kSetStreamId = 0x7,
                          kSetAppId = 0x8, kSetPayload = 0x9, kIncrWide = 0xA, kNonIncrWide = 0xB, kGatherWide = 0xC, kRestartWide = 0xD, kExtend = 0xE;
}

// Host class (0x01) method word offsets (5.3).
namespace host_method {
inline constexpr uint32_t kIncrSyncpt = 0x00, kWaitSyncpt = 0x08, kWaitSyncptBase = 0x09, kLoadSyncptBase = 0x0b, kIncrSyncptBase = 0x0c, kIndOff2 = 0x2c,
                          kIndOff = 0x2d, kIndData = 0x2e, kLoadSyncptPayload32 = 0x4e, kWaitSyncpt32 = 0x50;
}

// INCR_SYNCPT conditions (5.3). Condition 4 has no name in any header; the HW06+ submit path uses it as "the engine is idle".
namespace syncpt_cond {
inline constexpr uint32_t kImmediate = 0, kOpDone = 1, kReadDone = 2, kRegWriteSafe = 3, kEngineIdle = 4;
}

namespace op {

constexpr uint32_t opcode_of(uint32_t word) { return word >> 28; }

constexpr uint32_t setclass(uint32_t offset, uint32_t class_id, uint32_t mask) {
  return (opcode::kSetClass << 28) | ((offset & 0xFFF) << 16) | ((class_id & 0x3FF) << 6) | (mask & 0x3F);
}
constexpr uint32_t incr(uint32_t offset, uint32_t count) { return (opcode::kIncr << 28) | ((offset & 0xFFF) << 16) | (count & 0xFFFF); }
constexpr uint32_t nonincr(uint32_t offset, uint32_t count) { return (opcode::kNonIncr << 28) | ((offset & 0xFFF) << 16) | (count & 0xFFFF); }
constexpr uint32_t mask(uint32_t offset, uint32_t bits) { return (opcode::kMask << 28) | ((offset & 0xFFF) << 16) | (bits & 0xFFFF); }
constexpr uint32_t imm(uint32_t offset, uint32_t value) { return (opcode::kImm << 28) | ((offset & 0xFFF) << 16) | (value & 0xFFFF); }
// RESTART carries the push-buffer address >> 4.
constexpr uint32_t restart(uint32_t address) { return (opcode::kRestart << 28) | ((address >> 4) & 0x0FFFFFFF); }
constexpr uint32_t gather(uint32_t words, uint32_t offset = 0, bool insert = false, bool increment = false) {
  return (opcode::kGather << 28) | ((offset & 0xFFF) << 16) | (uint32_t{insert} << 15) | (uint32_t{increment} << 14) | (words & 0x3FFF);
}
constexpr uint32_t setstreamid(uint32_t value) { return (opcode::kSetStreamId << 28) | (value & 0x3FFFFF); }
constexpr uint32_t setappid(uint32_t value) { return (opcode::kSetAppId << 28) | (value & 0xFF); }
constexpr uint32_t setpayload(uint32_t value) { return (opcode::kSetPayload << 28) | (value & 0xFFFF); }
constexpr uint32_t incr_wide(uint32_t offset) { return (opcode::kIncrWide << 28) | (offset & 0x3FFFFF); }
constexpr uint32_t nonincr_wide(uint32_t offset) { return (opcode::kNonIncrWide << 28) | (offset & 0x3FFFFF); }
constexpr uint32_t gather_wide(uint32_t words) { return (opcode::kGatherWide << 28) | (words & 0x3FFF); }
// RESTART_W: the target in words from the start of the push buffer; the next word is 0.
constexpr uint32_t restart_wide(uint32_t word_offset) { return (opcode::kRestartWide << 28) | (word_offset & 0x0FFFFFFF); }
constexpr uint32_t acquire_mlock(uint32_t mlock) { return (opcode::kExtend << 28) | (0u << 24) | (mlock & 0xFF); }
constexpr uint32_t release_mlock(uint32_t mlock) { return (opcode::kExtend << 28) | (1u << 24) | (mlock & 0xFF); }
// NOP: NONINCR of zero words to offset 0.
constexpr uint32_t nop() { return nonincr(0, 0); }

// --- host class method data
// INCR_SYNCPT data: the condition at bit 8 (HW01-05) or 10 (HW06+), the index in the bits below it.
constexpr uint32_t incr_syncpt(uint32_t index, uint32_t condition, uint32_t cond_shift, uint32_t index_mask) {
  return ((condition & 0xFF) << cond_shift) | (index & index_mask);
}
// WAIT_SYNCPT data: index 31:24, 24-bit threshold.
constexpr uint32_t wait_syncpt(uint32_t index, uint32_t threshold) { return ((index & 0xFF) << 24) | (threshold & 0xFFFFFF); }
constexpr uint32_t load_syncpt_base(uint32_t base, uint32_t value) { return ((base & 0xFF) << 24) | (value & 0xFFFFFF); }
constexpr uint32_t incr_syncpt_base(uint32_t base, uint32_t offset) { return ((base & 0xFF) << 24) | (offset & 0xFFFFFF); }
constexpr uint32_t wait_syncpt_base(uint32_t index, uint32_t base, uint32_t offset) {
  return ((index & 0xFF) << 24) | ((base & 0xFF) << 16) | (offset & 0xFFFF);
}

// --- field readers, for validators and the device model
constexpr uint32_t offset_of(uint32_t word) { return (word >> 16) & 0xFFF; }
constexpr uint32_t setclass_class(uint32_t word) { return (word >> 6) & 0x3FF; }
constexpr uint32_t setclass_mask(uint32_t word) { return word & 0x3F; }
constexpr uint32_t count_of(uint32_t word) { return word & 0xFFFF; }        // INCR, NONINCR; also MASK's mask and IMM's data
constexpr uint32_t gather_words(uint32_t word) { return word & 0x3FFF; }    // GATHER, GATHER_W
constexpr bool gather_insert(uint32_t word) { return (word >> 15) & 1; }
constexpr bool gather_increment(uint32_t word) { return (word >> 14) & 1; }
constexpr uint32_t wide_offset(uint32_t word) { return word & 0x3FFFFF; }   // INCR_W, NONINCR_W, SETSTRMID
constexpr uint32_t extend_subop(uint32_t word) { return (word >> 24) & 0xF; }
constexpr uint32_t extend_value(uint32_t word) { return word & 0xFF; }

// The word the timeout recovery writes over the slots of a cancelled job on chips without wide gathers: an INCR of 0 words to offset 0xbad (10.3).
inline constexpr uint32_t kCancelledSlotWord = 0x1bad0000;
static_assert(kCancelledSlotWord == incr(0xbad, 0));
// The pair that fills the push buffer up to its end before a wide command (10.2).
inline constexpr uint32_t kPadRestart = 0x50000000, kPadData = 0xdead0000;
static_assert(kPadRestart == restart(0));
static_assert(nop() == 0x20000000);

}  // namespace op

}  // namespace hardware::nv_tegra
