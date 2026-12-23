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

// The ATOM bytecode encoding (docs/Hardware/AMD/AtomBios.md 8.5.2-8.5.4): operand types, alignments, the opcode map. Shared by the
// interpreter, which executes it, and the image scanner (AmdAtomScan), which only decodes it.
#pragma once
#include <stdint.h>

namespace hardware::amd_atom::bytecode {

// Operand types (8.5.2, bits 2:0 of the attribute byte).
enum : uint32_t { kReg = 0, kPs = 1, kWs = 2, kFb = 3, kId = 4, kImm = 5, kPll = 6, kMc = 7 };
inline constexpr uint32_t kOperandTypes = 8;
// Alignments (bits 5:3): 0 [31:0], 1 [15:0], 2 [23:8], 3 [31:16], 4 [7:0], 5 [15:8], 6 [23:16], 7 [31:24].
inline constexpr uint32_t kAlignMask[8] = {0xFFFFFFFFu, 0x0000FFFFu, 0x00FFFF00u, 0xFFFF0000u, 0x000000FFu, 0x0000FF00u, 0x00FF0000u, 0xFF000000u};
inline constexpr uint32_t kAlignShift[8] = {0, 0, 8, 16, 0, 8, 16, 24};
inline constexpr uint8_t kAlignBytes[8] = {4, 2, 2, 2, 1, 1, 1, 1};   // immediate size and PCI-port access width by source alignment
// dst_align = kDstAlign[source alignment][selector] (8.5.2).
inline constexpr uint8_t kDstAlign[8][4] = {{0, 0, 0, 0}, {1, 2, 3, 0}, {1, 2, 3, 0}, {1, 2, 3, 0},
                                            {4, 5, 6, 7}, {4, 5, 6, 7}, {4, 5, 6, 7}, {4, 5, 6, 7}};
// SHIFT_LEFT, SHIFT_RIGHT and CLEAR: the selector that makes the destination slot equal the source-alignment slot.
inline constexpr uint8_t kDefaultSelector[8] = {0, 0, 1, 2, 0, 1, 2, 3};
// The destination type of each opcode of a group of six (REG, PS, WS, FB, PLL, MC).
inline constexpr uint8_t kGroupDestination[6] = {kReg, kPs, kWs, kFb, kPll, kMc};
// The bytes an operand of `type` takes in the instruction stream (8.5.2): REG and ID a u16 index, IMM its alignment's width, the rest a u8.
constexpr uint32_t operand_bytes(uint32_t type, uint32_t align) {
  return type == kImm ? kAlignBytes[align & 7] : ((type == kReg || type == kId) ? 2 : 1);
}
inline constexpr uint8_t kCaseMagic = 0x63;
inline constexpr uint16_t kCaseEnd = 0x5A5A;
inline constexpr uint8_t kOpRepeat = 83, kOpBeep = 99, kOpSaveReg = 100, kOpRestoreReg = 101, kOpCtbDs = 122;
inline constexpr uint8_t kOpSetPciPort = 56, kOpSetSysioPort = 57;

enum class Op : uint8_t {
  Invalid, Move, And, Or, ShiftLeft, ShiftRight, Mul, Div, Add, Sub, SetAtiPort, SetPciPort, SetSysioPort, SetRegBlock, SetFbBase, Compare,
  Switch, Jump, JumpEqual, JumpBelow, JumpAbove, JumpBelowOrEqual, JumpAboveOrEqual, JumpNotEqual, Test, DelayMs, DelayUs, CallTable,
  Undefined, Clear, Nop, Eot, Mask, PostCard, SetDataBlock, Xor, Shl, Shr, Debug, CtbDs, Mul32, Div32,
};
struct OpInfo {
  Op op;
  uint8_t destination;   // operand type of the destination for the grouped opcodes
};

// The opcode map of 8.5.4, built at compile time.
struct OpTable {
  OpInfo entry[256];
  constexpr OpTable() : entry() {
    for (OpInfo& e : entry) e = {Op::Invalid, 0};
    group(1, Op::Move);
    group(7, Op::And);
    group(13, Op::Or);
    group(19, Op::ShiftLeft);
    group(25, Op::ShiftRight);
    group(31, Op::Mul);
    group(37, Op::Div);
    group(43, Op::Add);
    group(49, Op::Sub);
    entry[55] = {Op::SetAtiPort, 0};
    entry[56] = {Op::SetPciPort, 0};
    entry[57] = {Op::SetSysioPort, 0};
    entry[58] = {Op::SetRegBlock, 0};
    entry[59] = {Op::SetFbBase, 0};
    group(60, Op::Compare);
    entry[66] = {Op::Switch, 0};
    entry[67] = {Op::Jump, 0};
    entry[68] = {Op::JumpEqual, 0};
    entry[69] = {Op::JumpBelow, 0};
    entry[70] = {Op::JumpAbove, 0};
    entry[71] = {Op::JumpBelowOrEqual, 0};
    entry[72] = {Op::JumpAboveOrEqual, 0};
    entry[73] = {Op::JumpNotEqual, 0};
    group(74, Op::Test);
    entry[80] = {Op::DelayMs, 0};
    entry[81] = {Op::DelayUs, 0};
    entry[82] = {Op::CallTable, 0};
    entry[83] = {Op::Undefined, 0};   // REPEAT
    group(84, Op::Clear);
    entry[90] = {Op::Nop, 0};
    entry[91] = {Op::Eot, 0};
    group(92, Op::Mask);
    entry[98] = {Op::PostCard, 0};
    entry[99] = {Op::Undefined, 0};   // BEEP
    entry[100] = {Op::Undefined, 0};  // SAVE_REG
    entry[101] = {Op::Undefined, 0};  // RESTORE_REG
    entry[102] = {Op::SetDataBlock, 0};
    group(103, Op::Xor);
    group(109, Op::Shl);
    group(115, Op::Shr);
    entry[121] = {Op::Debug, 0};
    entry[122] = {Op::CtbDs, 0};
    entry[123] = {Op::Mul32, kPs};
    entry[124] = {Op::Mul32, kWs};
    entry[125] = {Op::Div32, kPs};
    entry[126] = {Op::Div32, kWs};
  }
  constexpr void group(uint32_t first, Op op) {
    for (uint32_t i = 0; i < 6; ++i) entry[first + i] = {op, kGroupDestination[i]};
  }
};
inline constexpr OpTable kOps;
static_assert(kOps.entry[0].op == Op::Invalid && kOps.entry[127].op == Op::Invalid && kOps.entry[126].op == Op::Div32);
static_assert(kOps.entry[6].op == Op::Move && kOps.entry[6].destination == kMc && kOps.entry[5].destination == kPll);
static_assert(kOps.entry[kOpRepeat].op == Op::Undefined && kOps.entry[kOpCtbDs].op == Op::CtbDs && kOps.entry[kOpSetPciPort].op == Op::SetPciPort &&
              kOps.entry[kOpSetSysioPort].op == Op::SetSysioPort);

}  // namespace hardware::amd_atom::bytecode
