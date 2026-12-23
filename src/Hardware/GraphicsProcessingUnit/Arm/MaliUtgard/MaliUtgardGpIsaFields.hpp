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

// The GP (vertex shader) instruction of Mali Utgard: the 39 fields of the 128-bit instruction and every GP enumeration of
// docs/Hardware/Arm/MaliUtgard.ShaderIsa.md. Generated from that document by generate_shader_isa.py beside this file; do not edit.
// Bits count from bit 0 of the first little-endian 32-bit word; fields are packed in order without padding.
#pragma once
#include <stdint.h>

namespace hardware::mali_utgard::gp_isa {

enum class Field : uint8_t {
  Mul0Src0,   // bits 0-4, src
  Mul0Src1,   // bits 5-9, src
  Mul1Src0,   // bits 10-14, src
  Mul1Src1,   // bits 15-19, src
  Mul0Neg,   // bits 20-20, bool
  Mul1Neg,   // bits 21-21, bool
  Acc0Src0,   // bits 22-26, src
  Acc0Src1,   // bits 27-31, src
  Acc1Src0,   // bits 32-36, src
  Acc1Src1,   // bits 37-41, src
  Acc0Src0Neg,   // bits 42-42, bool
  Acc0Src1Neg,   // bits 43-43, bool
  Acc1Src0Neg,   // bits 44-44, bool
  Acc1Src1Neg,   // bits 45-45, bool
  LoadAddr,   // bits 46-54, unsigned
  LoadOffset,   // bits 55-57, load_off
  Register0Addr,   // bits 58-61, unsigned
  Register0Attribute,   // bits 62-62, bool
  Register1Addr,   // bits 63-66, unsigned
  Store0Temporary,   // bits 67-67, bool
  Store1Temporary,   // bits 68-68, bool
  Branch,   // bits 69-69, bool
  BranchTargetLo,   // bits 70-70, bool
  Store0SrcX,   // bits 71-73, store_src
  Store0SrcY,   // bits 74-76, store_src
  Store1SrcZ,   // bits 77-79, store_src
  Store1SrcW,   // bits 80-82, store_src
  AccOp,   // bits 83-85, acc_op
  ComplexOp,   // bits 86-89, complex_op
  Store0Addr,   // bits 90-93, unsigned
  Store0Varying,   // bits 94-94, bool
  Store1Addr,   // bits 95-98, unsigned
  Store1Varying,   // bits 99-99, bool
  MulOp,   // bits 100-102, mul_op
  PassOp,   // bits 103-105, pass_op
  ComplexSrc,   // bits 106-110, src
  PassSrc,   // bits 111-115, src
  Unknown1,   // bits 116-119, unsigned
  BranchTarget,   // bits 120-127, unsigned
};
inline constexpr uint32_t kFieldCount = 39;

struct FieldLayout {
  uint8_t bit;
  uint8_t width;
};
// Indexed by Field.
inline constexpr FieldLayout kLayout[kFieldCount] = {
    {0, 5},   // mul0_src0
    {5, 5},   // mul0_src1
    {10, 5},   // mul1_src0
    {15, 5},   // mul1_src1
    {20, 1},   // mul0_neg
    {21, 1},   // mul1_neg
    {22, 5},   // acc0_src0
    {27, 5},   // acc0_src1
    {32, 5},   // acc1_src0
    {37, 5},   // acc1_src1
    {42, 1},   // acc0_src0_neg
    {43, 1},   // acc0_src1_neg
    {44, 1},   // acc1_src0_neg
    {45, 1},   // acc1_src1_neg
    {46, 9},   // load_addr
    {55, 3},   // load_offset
    {58, 4},   // register0_addr
    {62, 1},   // register0_attribute
    {63, 4},   // register1_addr
    {67, 1},   // store0_temporary
    {68, 1},   // store1_temporary
    {69, 1},   // branch
    {70, 1},   // branch_target_lo
    {71, 3},   // store0_src_x
    {74, 3},   // store0_src_y
    {77, 3},   // store1_src_z
    {80, 3},   // store1_src_w
    {83, 3},   // acc_op
    {86, 4},   // complex_op
    {90, 4},   // store0_addr
    {94, 1},   // store0_varying
    {95, 4},   // store1_addr
    {99, 1},   // store1_varying
    {100, 3},   // mul_op
    {103, 3},   // pass_op
    {106, 5},   // complex_src
    {111, 5},   // pass_src
    {116, 4},   // unknown_1
    {120, 8},   // branch_target
};

// src
namespace src {
inline constexpr uint32_t kAttribX = 0x0;
inline constexpr uint32_t kAttribY = 0x1;
inline constexpr uint32_t kAttribZ = 0x2;
inline constexpr uint32_t kAttribW = 0x3;
inline constexpr uint32_t kRegisterX = 0x4;
inline constexpr uint32_t kRegisterY = 0x5;
inline constexpr uint32_t kRegisterZ = 0x6;
inline constexpr uint32_t kRegisterW = 0x7;
inline constexpr uint32_t kUnknown0 = 0x8;
inline constexpr uint32_t kUnknown1 = 0x9;
inline constexpr uint32_t kUnknown2 = 0xa;
inline constexpr uint32_t kUnknown3 = 0xb;
inline constexpr uint32_t kLoadX = 0xc;
inline constexpr uint32_t kLoadY = 0xd;
inline constexpr uint32_t kLoadZ = 0xe;
inline constexpr uint32_t kLoadW = 0xf;
inline constexpr uint32_t kP1Acc0 = 0x10;
inline constexpr uint32_t kP1Acc1 = 0x11;
inline constexpr uint32_t kP1Mul0 = 0x12;
inline constexpr uint32_t kP1Mul1 = 0x13;
inline constexpr uint32_t kP1Pass = 0x14;
inline constexpr uint32_t kUnused = 0x15;
inline constexpr uint32_t kIdent = 0x16;
inline constexpr uint32_t kP1Complex = 0x16;
inline constexpr uint32_t kP2Pass = 0x17;
inline constexpr uint32_t kP2Acc0 = 0x18;
inline constexpr uint32_t kP2Acc1 = 0x19;
inline constexpr uint32_t kP2Mul0 = 0x1a;
inline constexpr uint32_t kP2Mul1 = 0x1b;
inline constexpr uint32_t kP1AttribX = 0x1c;
inline constexpr uint32_t kP1AttribY = 0x1d;
inline constexpr uint32_t kP1AttribZ = 0x1e;
inline constexpr uint32_t kP1AttribW = 0x1f;
}  // namespace src

// load_off
namespace load_off {
inline constexpr uint32_t kLdAddr0 = 0x1;
inline constexpr uint32_t kLdAddr1 = 0x2;
inline constexpr uint32_t kLdAddr2 = 0x3;
inline constexpr uint32_t kNone = 0x7;
}  // namespace load_off

// store_src
namespace store_src {
inline constexpr uint32_t kAcc0 = 0x0;
inline constexpr uint32_t kAcc1 = 0x1;
inline constexpr uint32_t kMul0 = 0x2;
inline constexpr uint32_t kMul1 = 0x3;
inline constexpr uint32_t kPass = 0x4;
inline constexpr uint32_t kUnknown = 0x5;
inline constexpr uint32_t kComplex = 0x6;
inline constexpr uint32_t kNone = 0x7;
}  // namespace store_src

// acc_op
namespace acc_op {
inline constexpr uint32_t kAdd = 0x0;
inline constexpr uint32_t kFloor = 0x1;
inline constexpr uint32_t kSign = 0x2;
inline constexpr uint32_t kGe = 0x4;
inline constexpr uint32_t kLt = 0x5;
inline constexpr uint32_t kMin = 0x6;
inline constexpr uint32_t kMax = 0x7;
}  // namespace acc_op

// complex_op
namespace complex_op {
inline constexpr uint32_t kNop = 0x0;
inline constexpr uint32_t kExp2 = 0x2;
inline constexpr uint32_t kLog2 = 0x3;
inline constexpr uint32_t kRsqrt = 0x4;
inline constexpr uint32_t kRcp = 0x5;
inline constexpr uint32_t kPass = 0x9;
inline constexpr uint32_t kTempStoreAddr = 0xc;
inline constexpr uint32_t kTempLoadAddr0 = 0xd;
inline constexpr uint32_t kTempLoadAddr1 = 0xe;
inline constexpr uint32_t kTempLoadAddr2 = 0xf;
}  // namespace complex_op

// mul_op
namespace mul_op {
inline constexpr uint32_t kMul = 0x0;
inline constexpr uint32_t kComplex1 = 0x1;
inline constexpr uint32_t kComplex2 = 0x3;
inline constexpr uint32_t kSelect = 0x4;
}  // namespace mul_op

// pass_op
namespace pass_op {
inline constexpr uint32_t kPass = 0x2;
inline constexpr uint32_t kPreexp2 = 0x4;
inline constexpr uint32_t kPostlog2 = 0x5;
inline constexpr uint32_t kClamp = 0x6;
}  // namespace pass_op

}  // namespace hardware::mali_utgard::gp_isa
