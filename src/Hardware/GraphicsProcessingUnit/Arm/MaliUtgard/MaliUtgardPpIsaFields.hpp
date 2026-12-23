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

// The PP (fragment shader) instruction of Mali Utgard: the field order and encoded sizes, the control word and every form of every field, and
// every PP enumeration of docs/Hardware/Arm/MaliUtgard.ShaderIsa.md. Generated from that document by generate_shader_isa.py beside this file; do
// not edit. Bits of a field count from its first bit; the forms of one slot (VaryingImm and VaryingReg, ...) are views of the same bits.
#pragma once
#include <stdint.h>

namespace hardware::mali_utgard::pp_isa {

// The fields in packing order: bit n of the control word's `fields`.
enum class Slot : uint8_t {
  Varying = 0,   // 34 bits
  Sampler = 1,   // 62 bits
  Uniform = 2,   // 41 bits
  Vec4Mul = 3,   // 43 bits
  FloatMul = 4,   // 30 bits
  Vec4Acc = 5,   // 44 bits
  FloatAcc = 6,   // 31 bits
  Combine = 7,   // 30 bits
  TempWrite = 8,   // 41 bits
  Branch = 9,   // 73 bits
  Vec4Const0 = 10,   // 64 bits
  Vec4Const1 = 11,   // 64 bits
};
inline constexpr uint32_t kSlotCount = 12;
// Encoded size in bits, indexed by Slot.
inline constexpr uint8_t kSlotBits[kSlotCount] = {34, 62, 41, 43, 30, 44, 31, 30, 41, 73, 64, 64};
inline constexpr uint32_t kAllSlotBits = 557;

struct FieldLayout {
  uint8_t bit;
  uint8_t width;
  bool is_signed;
};
// The control word is not a slot: forms of it report kControl.
inline constexpr uint32_t kControl = 0xFF;

// ctrl: 32 bits, the control word
struct Ctrl {
  static constexpr uint32_t kSlot = kControl;
  static constexpr uint32_t kBits = 32;
  enum class Field : uint8_t {
    Count,   // bits 0-4, unsigned
    Stop,   // bits 5-5, bool
    Sync,   // bits 6-6, bool
    Fields,   // bits 7-18, unsigned
    NextCount,   // bits 19-24, unsigned
    Prefetch,   // bits 25-25, bool
    Unknown,   // bits 26-31, unsigned
  };
  static constexpr uint32_t kFieldCount = 7;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 5, false},   // count
      {5, 1, false},   // stop
      {6, 1, false},   // sync
      {7, 12, false},   // fields
      {19, 6, false},   // next_count
      {25, 1, false},   // prefetch
      {26, 6, false},   // unknown
  };
};
constexpr FieldLayout layout_of(Ctrl::Field f) { return Ctrl::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(Ctrl::Field) { return Ctrl::kSlot; }

// varying_imm: 34 bits, slot varying
struct VaryingImm {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::Varying);
  static constexpr uint32_t kBits = 34;
  enum class Field : uint8_t {
    Perspective,   // bits 0-1, unsigned
    SourceType,   // bits 2-3, unsigned
    Unknown0,   // bits 4-4, unsigned
    Alignment,   // bits 5-6, unsigned
    Unknown1,   // bits 7-9, unsigned
    OffsetVector,   // bits 10-13, unsigned
    Unknown2,   // bits 14-15, unsigned
    OffsetScalar,   // bits 16-17, unsigned
    Index,   // bits 18-23, unsigned
    Dest,   // bits 24-27, vec4_reg
    Mask,   // bits 28-31, unsigned
    Unknown3,   // bits 32-33, unsigned
  };
  static constexpr uint32_t kFieldCount = 12;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 2, false},   // perspective
      {2, 2, false},   // source_type
      {4, 1, false},   // unknown_0
      {5, 2, false},   // alignment
      {7, 3, false},   // unknown_1
      {10, 4, false},   // offset_vector
      {14, 2, false},   // unknown_2
      {16, 2, false},   // offset_scalar
      {18, 6, false},   // index
      {24, 4, false},   // dest
      {28, 4, false},   // mask
      {32, 2, false},   // unknown_3
  };
};
constexpr FieldLayout layout_of(VaryingImm::Field f) { return VaryingImm::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(VaryingImm::Field) { return VaryingImm::kSlot; }

// varying_reg: 34 bits, slot varying
struct VaryingReg {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::Varying);
  static constexpr uint32_t kBits = 34;
  enum class Field : uint8_t {
    Perspective,   // bits 0-1, unsigned
    SourceType,   // bits 2-3, unsigned
    Unknown0,   // bits 4-5, unsigned
    Normalize,   // bits 6-6, bool
    Unknown1,   // bits 7-9, unsigned
    Source,   // bits 10-13, vec4_reg
    Negate,   // bits 14-14, bool
    Absolute,   // bits 15-15, bool
    Swizzle,   // bits 16-23, unsigned
    Dest,   // bits 24-27, vec4_reg
    Mask,   // bits 28-31, unsigned
    Unknown2,   // bits 32-33, unsigned
  };
  static constexpr uint32_t kFieldCount = 12;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 2, false},   // perspective
      {2, 2, false},   // source_type
      {4, 2, false},   // unknown_0
      {6, 1, false},   // normalize
      {7, 3, false},   // unknown_1
      {10, 4, false},   // source
      {14, 1, false},   // negate
      {15, 1, false},   // absolute
      {16, 8, false},   // swizzle
      {24, 4, false},   // dest
      {28, 4, false},   // mask
      {32, 2, false},   // unknown_2
  };
};
constexpr FieldLayout layout_of(VaryingReg::Field f) { return VaryingReg::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(VaryingReg::Field) { return VaryingReg::kSlot; }

// sampler: 62 bits, slot sampler
struct Sampler {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::Sampler);
  static constexpr uint32_t kBits = 62;
  enum class Field : uint8_t {
    LodBias,   // bits 0-5, unsigned
    IndexOffset,   // bits 6-11, unsigned
    Unknown0,   // bits 12-16, unsigned
    ExplicitLod,   // bits 17-17, bool
    LodBiasEn,   // bits 18-18, bool
    Unknown1,   // bits 19-23, unsigned
    Type,   // bits 24-28, sampler_type
    OffsetEn,   // bits 29-29, bool
    Index,   // bits 30-41, unsigned
    Unknown2,   // bits 42-61, unsigned
  };
  static constexpr uint32_t kFieldCount = 10;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 6, false},   // lod_bias
      {6, 6, false},   // index_offset
      {12, 5, false},   // unknown_0
      {17, 1, false},   // explicit_lod
      {18, 1, false},   // lod_bias_en
      {19, 5, false},   // unknown_1
      {24, 5, false},   // type
      {29, 1, false},   // offset_en
      {30, 12, false},   // index
      {42, 20, false},   // unknown_2
  };
};
constexpr FieldLayout layout_of(Sampler::Field f) { return Sampler::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(Sampler::Field) { return Sampler::kSlot; }

// uniform: 41 bits, slot uniform
struct Uniform {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::Uniform);
  static constexpr uint32_t kBits = 41;
  enum class Field : uint8_t {
    Source,   // bits 0-1, uniform_src
    Unknown0,   // bits 2-9, unsigned
    Alignment,   // bits 10-11, unsigned
    Unknown1,   // bits 12-17, unsigned
    OffsetReg,   // bits 18-23, unsigned
    OffsetEn,   // bits 24-24, bool
    Index,   // bits 25-40, unsigned
  };
  static constexpr uint32_t kFieldCount = 7;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 2, false},   // source
      {2, 8, false},   // unknown_0
      {10, 2, false},   // alignment
      {12, 6, false},   // unknown_1
      {18, 6, false},   // offset_reg
      {24, 1, false},   // offset_en
      {25, 16, false},   // index
  };
};
constexpr FieldLayout layout_of(Uniform::Field f) { return Uniform::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(Uniform::Field) { return Uniform::kSlot; }

// vec4_mul: 43 bits, slot vec4_mul
struct Vec4Mul {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::Vec4Mul);
  static constexpr uint32_t kBits = 43;
  enum class Field : uint8_t {
    Arg0Source,   // bits 0-3, vec4_reg
    Arg0Swizzle,   // bits 4-11, unsigned
    Arg0Absolute,   // bits 12-12, bool
    Arg0Negate,   // bits 13-13, bool
    Arg1Source,   // bits 14-17, vec4_reg
    Arg1Swizzle,   // bits 18-25, unsigned
    Arg1Absolute,   // bits 26-26, bool
    Arg1Negate,   // bits 27-27, bool
    Dest,   // bits 28-31, unsigned
    Mask,   // bits 32-35, unsigned
    DestModifier,   // bits 36-37, outmod
    Op,   // bits 38-42, vec4_mul_op
  };
  static constexpr uint32_t kFieldCount = 12;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 4, false},   // arg0_source
      {4, 8, false},   // arg0_swizzle
      {12, 1, false},   // arg0_absolute
      {13, 1, false},   // arg0_negate
      {14, 4, false},   // arg1_source
      {18, 8, false},   // arg1_swizzle
      {26, 1, false},   // arg1_absolute
      {27, 1, false},   // arg1_negate
      {28, 4, false},   // dest
      {32, 4, false},   // mask
      {36, 2, false},   // dest_modifier
      {38, 5, false},   // op
  };
};
constexpr FieldLayout layout_of(Vec4Mul::Field f) { return Vec4Mul::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(Vec4Mul::Field) { return Vec4Mul::kSlot; }

// vec4_acc: 44 bits, slot vec4_acc
struct Vec4Acc {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::Vec4Acc);
  static constexpr uint32_t kBits = 44;
  enum class Field : uint8_t {
    Arg0Source,   // bits 0-3, vec4_reg
    Arg0Swizzle,   // bits 4-11, unsigned
    Arg0Absolute,   // bits 12-12, bool
    Arg0Negate,   // bits 13-13, bool
    Arg1Source,   // bits 14-17, vec4_reg
    Arg1Swizzle,   // bits 18-25, unsigned
    Arg1Absolute,   // bits 26-26, bool
    Arg1Negate,   // bits 27-27, bool
    Dest,   // bits 28-31, unsigned
    Mask,   // bits 32-35, unsigned
    DestModifier,   // bits 36-37, outmod
    Op,   // bits 38-42, vec4_acc_op
    MulIn,   // bits 43-43, bool
  };
  static constexpr uint32_t kFieldCount = 13;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 4, false},   // arg0_source
      {4, 8, false},   // arg0_swizzle
      {12, 1, false},   // arg0_absolute
      {13, 1, false},   // arg0_negate
      {14, 4, false},   // arg1_source
      {18, 8, false},   // arg1_swizzle
      {26, 1, false},   // arg1_absolute
      {27, 1, false},   // arg1_negate
      {28, 4, false},   // dest
      {32, 4, false},   // mask
      {36, 2, false},   // dest_modifier
      {38, 5, false},   // op
      {43, 1, false},   // mul_in
  };
};
constexpr FieldLayout layout_of(Vec4Acc::Field f) { return Vec4Acc::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(Vec4Acc::Field) { return Vec4Acc::kSlot; }

// float_mul: 30 bits, slot float_mul
struct FloatMul {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::FloatMul);
  static constexpr uint32_t kBits = 30;
  enum class Field : uint8_t {
    Arg0Source,   // bits 0-5, unsigned
    Arg0Absolute,   // bits 6-6, bool
    Arg0Negate,   // bits 7-7, bool
    Arg1Source,   // bits 8-13, unsigned
    Arg1Absolute,   // bits 14-14, bool
    Arg1Negate,   // bits 15-15, bool
    Dest,   // bits 16-21, unsigned
    OutputEn,   // bits 22-22, bool
    DestModifier,   // bits 23-24, outmod
    Op,   // bits 25-29, float_mul_op
  };
  static constexpr uint32_t kFieldCount = 10;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 6, false},   // arg0_source
      {6, 1, false},   // arg0_absolute
      {7, 1, false},   // arg0_negate
      {8, 6, false},   // arg1_source
      {14, 1, false},   // arg1_absolute
      {15, 1, false},   // arg1_negate
      {16, 6, false},   // dest
      {22, 1, false},   // output_en
      {23, 2, false},   // dest_modifier
      {25, 5, false},   // op
  };
};
constexpr FieldLayout layout_of(FloatMul::Field f) { return FloatMul::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(FloatMul::Field) { return FloatMul::kSlot; }

// float_acc: 31 bits, slot float_acc
struct FloatAcc {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::FloatAcc);
  static constexpr uint32_t kBits = 31;
  enum class Field : uint8_t {
    Arg0Source,   // bits 0-5, unsigned
    Arg0Absolute,   // bits 6-6, bool
    Arg0Negate,   // bits 7-7, bool
    Arg1Source,   // bits 8-13, unsigned
    Arg1Absolute,   // bits 14-14, bool
    Arg1Negate,   // bits 15-15, bool
    Dest,   // bits 16-21, unsigned
    OutputEn,   // bits 22-22, bool
    DestModifier,   // bits 23-24, outmod
    Op,   // bits 25-29, float_acc_op
    MulIn,   // bits 30-30, bool
  };
  static constexpr uint32_t kFieldCount = 11;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 6, false},   // arg0_source
      {6, 1, false},   // arg0_absolute
      {7, 1, false},   // arg0_negate
      {8, 6, false},   // arg1_source
      {14, 1, false},   // arg1_absolute
      {15, 1, false},   // arg1_negate
      {16, 6, false},   // dest
      {22, 1, false},   // output_en
      {23, 2, false},   // dest_modifier
      {25, 5, false},   // op
      {30, 1, false},   // mul_in
  };
};
constexpr FieldLayout layout_of(FloatAcc::Field f) { return FloatAcc::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(FloatAcc::Field) { return FloatAcc::kSlot; }

// temp_write: 41 bits, slot temp_write
struct TempWrite {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::TempWrite);
  static constexpr uint32_t kBits = 41;
  enum class Field : uint8_t {
    Dest,   // bits 0-1, unsigned
    Unknown0,   // bits 2-3, unsigned
    Source,   // bits 4-9, unsigned
    Alignment,   // bits 10-11, unsigned
    Unknown1,   // bits 12-17, unsigned
    OffsetReg,   // bits 18-23, unsigned
    OffsetEn,   // bits 24-24, bool
    Index,   // bits 25-40, unsigned
  };
  static constexpr uint32_t kFieldCount = 8;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 2, false},   // dest
      {2, 2, false},   // unknown_0
      {4, 6, false},   // source
      {10, 2, false},   // alignment
      {12, 6, false},   // unknown_1
      {18, 6, false},   // offset_reg
      {24, 1, false},   // offset_en
      {25, 16, false},   // index
  };
};
constexpr FieldLayout layout_of(TempWrite::Field f) { return TempWrite::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(TempWrite::Field) { return TempWrite::kSlot; }

// fb_read: 41 bits, slot temp_write
struct FbRead {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::TempWrite);
  static constexpr uint32_t kBits = 41;
  enum class Field : uint8_t {
    Source,   // bits 0-0, bool
    Unknown0,   // bits 1-5, unsigned
    Dest,   // bits 6-9, unsigned
    Unknown1,   // bits 10-40, unsigned
  };
  static constexpr uint32_t kFieldCount = 4;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 1, false},   // source
      {1, 5, false},   // unknown_0
      {6, 4, false},   // dest
      {10, 31, false},   // unknown_1
  };
};
constexpr FieldLayout layout_of(FbRead::Field f) { return FbRead::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(FbRead::Field) { return FbRead::kSlot; }

// combine_scalar: 30 bits, slot combine
struct CombineScalar {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::Combine);
  static constexpr uint32_t kBits = 30;
  enum class Field : uint8_t {
    DestVec,   // bits 0-0, bool
    SrcVec,   // bits 1-1, bool
    Op,   // bits 2-5, combine_scalar_op
    Arg1Absolute,   // bits 6-6, bool
    Arg1Negate,   // bits 7-7, bool
    Arg1Src,   // bits 8-13, unsigned
    Arg0Absolute,   // bits 14-14, bool
    Arg0Negate,   // bits 15-15, bool
    Arg0Src,   // bits 16-21, unsigned
    DestModifier,   // bits 22-23, outmod
    Dest,   // bits 24-29, unsigned
  };
  static constexpr uint32_t kFieldCount = 11;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 1, false},   // dest_vec
      {1, 1, false},   // src_vec
      {2, 4, false},   // op
      {6, 1, false},   // arg1_absolute
      {7, 1, false},   // arg1_negate
      {8, 6, false},   // arg1_src
      {14, 1, false},   // arg0_absolute
      {15, 1, false},   // arg0_negate
      {16, 6, false},   // arg0_src
      {22, 2, false},   // dest_modifier
      {24, 6, false},   // dest
  };
};
constexpr FieldLayout layout_of(CombineScalar::Field f) { return CombineScalar::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(CombineScalar::Field) { return CombineScalar::kSlot; }

// combine_vector: 30 bits, slot combine
struct CombineVector {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::Combine);
  static constexpr uint32_t kBits = 30;
  enum class Field : uint8_t {
    DestVec,   // bits 0-0, bool
    SrcVec,   // bits 1-1, bool
    Arg1Swizzle,   // bits 2-9, unsigned
    Arg1Source,   // bits 10-13, unsigned
    Padding0,   // bits 14-21, unsigned
    Mask,   // bits 22-25, unsigned
    Dest,   // bits 26-29, unsigned
  };
  static constexpr uint32_t kFieldCount = 7;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 1, false},   // dest_vec
      {1, 1, false},   // src_vec
      {2, 8, false},   // arg1_swizzle
      {10, 4, false},   // arg1_source
      {14, 8, false},   // padding_0
      {22, 4, false},   // mask
      {26, 4, false},   // dest
  };
};
constexpr FieldLayout layout_of(CombineVector::Field f) { return CombineVector::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(CombineVector::Field) { return CombineVector::kSlot; }

// branch: 73 bits, slot branch
struct Branch {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::Branch);
  static constexpr uint32_t kBits = 73;
  enum class Field : uint8_t {
    Unknown0,   // bits 0-3, unsigned
    Arg1Source,   // bits 4-9, unsigned
    Arg0Source,   // bits 10-15, unsigned
    CondGt,   // bits 16-16, bool
    CondEq,   // bits 17-17, bool
    CondLt,   // bits 18-18, bool
    Unknown1,   // bits 19-40, unsigned
    Target,   // bits 41-67, signed
    NextCount,   // bits 68-72, unsigned
  };
  static constexpr uint32_t kFieldCount = 9;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 4, false},   // unknown_0
      {4, 6, false},   // arg1_source
      {10, 6, false},   // arg0_source
      {16, 1, false},   // cond_gt
      {17, 1, false},   // cond_eq
      {18, 1, false},   // cond_lt
      {19, 22, false},   // unknown_1
      {41, 27, true},   // target
      {68, 5, false},   // next_count
  };
};
constexpr FieldLayout layout_of(Branch::Field f) { return Branch::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(Branch::Field) { return Branch::kSlot; }

// discard: 73 bits, slot branch
struct Discard {
  static constexpr uint32_t kSlot = static_cast<uint32_t>(Slot::Branch);
  static constexpr uint32_t kBits = 73;
  enum class Field : uint8_t {
    Word0,   // bits 0-31, unsigned
    Word1,   // bits 32-63, unsigned
    Word2,   // bits 64-72, unsigned
  };
  static constexpr uint32_t kFieldCount = 3;
  static constexpr FieldLayout kLayout[kFieldCount] = {
      {0, 32, false},   // word0
      {32, 32, false},   // word1
      {64, 9, false},   // word2
  };
};
constexpr FieldLayout layout_of(Discard::Field f) { return Discard::kLayout[static_cast<uint32_t>(f)]; }
constexpr uint32_t slot_of(Discard::Field) { return Discard::kSlot; }

// The branch field of a discard (ShaderIsa.md "Discard encoding").
inline constexpr uint32_t kDiscardWord0 = 0x007f0003, kDiscardWord1 = 0x00000000, kDiscardWord2 = 0x0;

// field_shift
namespace field_shift {
inline constexpr uint32_t kVarying = 0x0;
inline constexpr uint32_t kSampler = 0x1;
inline constexpr uint32_t kUniform = 0x2;
inline constexpr uint32_t kVec4Mul = 0x3;
inline constexpr uint32_t kFloatMul = 0x4;
inline constexpr uint32_t kVec4Acc = 0x5;
inline constexpr uint32_t kFloatAcc = 0x6;
inline constexpr uint32_t kCombine = 0x7;
inline constexpr uint32_t kTempWrite = 0x8;
inline constexpr uint32_t kBranch = 0x9;
inline constexpr uint32_t kVec4Const0 = 0xa;
inline constexpr uint32_t kVec4Const1 = 0xb;
inline constexpr uint32_t kCount = 0xc;
}  // namespace field_shift

// vec4_reg
namespace vec4_reg {
inline constexpr uint32_t kFragColor = 0x0;
inline constexpr uint32_t kConstant0 = 0xc;
inline constexpr uint32_t kConstant1 = 0xd;
inline constexpr uint32_t kTexture = 0xe;
inline constexpr uint32_t kUniform = 0xf;
inline constexpr uint32_t kDiscard = 0xf;
}  // namespace vec4_reg

// sampler_type
namespace sampler_type {
inline constexpr uint32_t kGeneric = 0x0;
inline constexpr uint32_t kCube = 0x1f;
}  // namespace sampler_type

// uniform_src
namespace uniform_src {
inline constexpr uint32_t kUniform = 0x0;
inline constexpr uint32_t kTemporary = 0x3;
}  // namespace uniform_src

// vec4_mul_op
namespace vec4_mul_op {
inline constexpr uint32_t kNot = 0x8;
inline constexpr uint32_t kAnd = 0x9;
inline constexpr uint32_t kOr = 0xa;
inline constexpr uint32_t kXor = 0xb;
inline constexpr uint32_t kNe = 0xc;
inline constexpr uint32_t kGt = 0xd;
inline constexpr uint32_t kGe = 0xe;
inline constexpr uint32_t kEq = 0xf;
inline constexpr uint32_t kMin = 0x10;
inline constexpr uint32_t kMax = 0x11;
inline constexpr uint32_t kMov = 0x1f;
}  // namespace vec4_mul_op

// outmod
namespace outmod {
inline constexpr uint32_t kNone = 0x0;
inline constexpr uint32_t kClampFraction = 0x1;
inline constexpr uint32_t kClampPositive = 0x2;
inline constexpr uint32_t kRound = 0x3;
}  // namespace outmod

// vec4_acc_op
namespace vec4_acc_op {
inline constexpr uint32_t kAdd = 0x0;
inline constexpr uint32_t kFract = 0x4;
inline constexpr uint32_t kNe = 0x8;
inline constexpr uint32_t kGt = 0x9;
inline constexpr uint32_t kGe = 0xa;
inline constexpr uint32_t kEq = 0xb;
inline constexpr uint32_t kFloor = 0xc;
inline constexpr uint32_t kCeil = 0xd;
inline constexpr uint32_t kMin = 0xe;
inline constexpr uint32_t kMax = 0xf;
inline constexpr uint32_t kSum3 = 0x10;
inline constexpr uint32_t kSum4 = 0x11;
inline constexpr uint32_t kDFdx = 0x14;
inline constexpr uint32_t kDFdy = 0x15;
inline constexpr uint32_t kSel = 0x17;
inline constexpr uint32_t kMov = 0x1f;
}  // namespace vec4_acc_op

// float_mul_op
namespace float_mul_op {
inline constexpr uint32_t kNot = 0x8;
inline constexpr uint32_t kAnd = 0x9;
inline constexpr uint32_t kOr = 0xa;
inline constexpr uint32_t kXor = 0xb;
inline constexpr uint32_t kNe = 0xc;
inline constexpr uint32_t kGt = 0xd;
inline constexpr uint32_t kGe = 0xe;
inline constexpr uint32_t kEq = 0xf;
inline constexpr uint32_t kMin = 0x10;
inline constexpr uint32_t kMax = 0x11;
inline constexpr uint32_t kMov = 0x1f;
}  // namespace float_mul_op

// float_acc_op
namespace float_acc_op {
inline constexpr uint32_t kAdd = 0x0;
inline constexpr uint32_t kFract = 0x4;
inline constexpr uint32_t kNe = 0x8;
inline constexpr uint32_t kGt = 0x9;
inline constexpr uint32_t kGe = 0xa;
inline constexpr uint32_t kEq = 0xb;
inline constexpr uint32_t kFloor = 0xc;
inline constexpr uint32_t kCeil = 0xd;
inline constexpr uint32_t kMin = 0xe;
inline constexpr uint32_t kMax = 0xf;
inline constexpr uint32_t kDFdx = 0x14;
inline constexpr uint32_t kDFdy = 0x15;
inline constexpr uint32_t kSel = 0x17;
inline constexpr uint32_t kMov = 0x1f;
}  // namespace float_acc_op

// combine_scalar_op
namespace combine_scalar_op {
inline constexpr uint32_t kRcp = 0x0;
inline constexpr uint32_t kMov = 0x1;
inline constexpr uint32_t kSqrt = 0x2;
inline constexpr uint32_t kRsqrt = 0x3;
inline constexpr uint32_t kExp2 = 0x4;
inline constexpr uint32_t kLog2 = 0x5;
inline constexpr uint32_t kSin = 0x6;
inline constexpr uint32_t kCos = 0x7;
inline constexpr uint32_t kAtan = 0x8;
inline constexpr uint32_t kAtan2 = 0x9;
}  // namespace combine_scalar_op

}  // namespace hardware::mali_utgard::pp_isa
