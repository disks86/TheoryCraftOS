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

// The generated class-method and descriptor headers (generate_tables.py) against rows read by hand from the companions
// MaxwellPascal.Methods3D.md, MaxwellPascal.MethodsOther.md and MaxwellPascal.Descriptors.md: method offsets and arrays, fields and
// values, the classes given as differences (removed, added and changed methods), the channel's push-buffer formats, the QMD, TIC and TSC
// fields with their Pascal differences, and the Field helpers.
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMethods.hpp"

namespace m = hardware::nv_maxwell::methods;
namespace d = hardware::nv_maxwell::descriptors;

namespace {

template <class F>
constexpr bool field_is(F f, uint32_t lo, uint32_t hi) {
  return f.lo == lo && f.hi == hi;
}

void classes() {
  // Counts the companions state.
  CHECK(m::maxwell_b::kClass == 0xb197 && m::maxwell_b::kMethodCount == 599);
  CHECK(m::maxwell_a::kClass == 0xb097 && m::maxwell_a::kMethodCount == 571);
  CHECK(m::pascal_a::kClass == 0xc097 && m::pascal_a::kMethodCount == 607);
  CHECK(m::pascal_b::kClass == 0xc197 && m::pascal_b::kMethodCount == 619);
  CHECK(m::maxwell_compute_a::kClass == 0xb0c0 && m::maxwell_compute_a::kMethodCount == 173);
  CHECK(m::maxwell_compute_b::kMethodCount == 181 && m::pascal_compute_a::kMethodCount == 190 && m::pascal_compute_b::kMethodCount == 193);
  CHECK(m::maxwell_dma_copy_a::kClass == 0xb0b5 && m::maxwell_dma_copy_a::kMethodCount == 35);
  CHECK(m::pascal_dma_copy_a::kMethodCount == 35 && m::pascal_dma_copy_b::kMethodCount == 39);
  CHECK(m::maxwell_channel_gpfifo_a::kClass == 0xb06f && m::pascal_channel_gpfifo_a::kClass == 0xc06f);
}

void methods_3d() {
  // MAXWELL_B rows.
  static_assert(m::maxwell_b::NO_OPERATION::kOffset == 0x0100);
  static_assert(m::maxwell_b::NOTIFY::kOffset == 0x010c && m::maxwell_b::NOTIFY::TYPE_WRITE_THEN_AWAKEN == 1);
  static_assert(m::maxwell_b::SET_MME_SHADOW_RAM_CONTROL::MODE_METHOD_REPLAY == 3);
  static_assert(field_is(m::maxwell_b::SET_MME_SHADOW_RAM_CONTROL::MODE, 0, 1));
  static_assert(m::maxwell_b::SET_GLOBAL_RENDER_ENABLE_C::MODE_RENDER_IF_NOT_EQUAL == 4);
  static_assert(m::maxwell_b::CALL_MME_MACRO::offset(0) == 0x3800 && m::maxwell_b::CALL_MME_MACRO::offset(3) == 0x3818);
  static_assert(m::maxwell_b::CALL_MME_DATA::offset(1) == 0x380c);
  static_assert(m::maxwell_b::SET_MME_SHADOW_SCRATCH::offset(5) == 0x3414);
  static_assert(m::maxwell_b::SET_ZT_FORMAT::kOffset == 0x0fe8 && m::maxwell_b::SET_ZT_FORMAT::V_Z24S8 == 0x14);
  // MAXWELL_A: SET_HYBRID_ANTI_ALIAS_CONTROL as MAXWELL_A defines it.
  static_assert(field_is(m::maxwell_a::SET_HYBRID_ANTI_ALIAS_CONTROL::CENTROID, 4, 4));
  static_assert(m::maxwell_a::SET_HYBRID_ANTI_ALIAS_CONTROL::CENTROID_PER_PASS == 1);
  static_assert(m::maxwell_a::SET_ZT_FORMAT::V_ZF32_X16V8S8 == 0x1f);
  // PASCAL_A additions and changes.
  static_assert(m::pascal_a::SET_SCREEN_STATE_MASK::kOffset == 0x1204 && field_is(m::pascal_a::SET_SCREEN_STATE_MASK::MASK, 0, 3));
  static_assert(m::pascal_a::SET_BACK_END_COPY_E::kOffset == 0x1274);
  static_assert(field_is(m::pascal_a::SET_DST_ORIGIN_BYTES_X::V, 0, 20));
  static_assert(field_is(m::pascal_a::SET_ALPHA_CIRCULAR_BUFFER_SIZE::CACHE_LINES_PER_SM, 0, 21));
  static_assert(field_is(m::pascal_a::SET_CIRCULAR_BUFFER_SIZE::CACHE_LINES_PER_SM, 0, 21));
  // PASCAL_B: added on top of PASCAL_A, and changed again.
  static_assert(m::pascal_b::SET_GS_MODE::kOffset == 0x0208 && m::pascal_b::SET_GS_MODE::TYPE_FAST_GS == 1);
  static_assert(m::pascal_b::SET_POSITION_W_SCALED_OFFSET_SCALE_B::offset(2) == 0x0424);
  static_assert(field_is(m::pascal_b::SET_MULTI_VIEW::RENDER_TARGET_INDEX_OFFSET, 4, 14));
  static_assert(field_is(m::pascal_b::SET_ALPHA_CIRCULAR_BUFFER_SIZE::CACHE_LINES_PER_SM, 0, 13));
  static_assert(field_is(m::pascal_b::SET_CIRCULAR_BUFFER_SIZE::CACHE_LINES_PER_SM, 0, 19));
  static_assert(m::pascal_b::SET_SCREEN_STATE_MASK::kOffset == 0x1204);   // inherited from PASCAL_A
  static_assert(m::pascal_b::BEGIN::OP_TRIANGLES == 4 && m::pascal_b::BEGIN::kOffset == 0x1618);
}

void channel() {
  static_assert(m::maxwell_channel_gpfifo_a::SET_OBJECT::kOffset == 0 && m::maxwell_channel_gpfifo_a::SET_OBJECT::ENGINE_SW == 0x1f);
  static_assert(field_is(m::maxwell_channel_gpfifo_a::SET_OBJECT::NVCLASS, 0, 15));
  namespace f = m::maxwell_channel_gpfifo_a::format;
  static_assert(field_is(f::DMA_INCR_OPCODE, 29, 31) && f::DMA_INCR_OPCODE_VALUE == 1);
  static_assert(f::DMA_NONINCR_OPCODE_VALUE == 3 && f::DMA_ONEINCR_OPCODE_VALUE == 5 && f::DMA_IMMD_OPCODE_VALUE == 4);
  static_assert(field_is(f::DMA_IMMD_DATA, 16, 28) && field_is(f::GP_ENTRY1_LENGTH, 10, 30) && f::GP_ENTRY1_SYNC_WAIT == 1);
  // An incrementing method header for 3 words of method 0x1618 on subchannel 1, built with the fields.
  constexpr uint32_t header = f::DMA_INCR_OPCODE.put(f::DMA_INCR_OPCODE_VALUE) | f::DMA_INCR_COUNT.put(3) |
                              f::DMA_INCR_SUBCHANNEL.put(1) | f::DMA_INCR_ADDRESS.put(0x1618 >> 2);
  static_assert(header == 0x20032586);
  // PASCAL_CHANNEL_GPFIFO_A (checked by hand in the companion): MEM_OP_A/B and SYNCPOINT added, MEM_OP_C/D changed.
  static_assert(m::pascal_channel_gpfifo_a::MEM_OP_B::kOffset == 0x002c);
  static_assert(field_is(m::pascal_channel_gpfifo_a::MEM_OP_A::TLB_INVALIDATE_CANCEL_TARGET_GPC_ID, 6, 10));
  static_assert(m::pascal_channel_gpfifo_a::SYNCPOINTB::OPERATION_INCR == 1);
  static_assert(field_is(m::pascal_channel_gpfifo_a::MEM_OP_D::OPERATION, 27, 31));
  static_assert(m::pascal_channel_gpfifo_a::MEM_OP_D::OPERATION_MMU_TLB_INVALIDATE_TARGETED == 0xa);
  static_assert(m::pascal_channel_gpfifo_a::MEM_OP_C::TLB_INVALIDATE_REPLAY_START_ACK_ALL == 2);
  static_assert(field_is(m::pascal_channel_gpfifo_a::format::DMA_INCR_OPCODE, 29, 31));
}

void descriptors() {
  static_assert(d::qmd_v1_7::kDwords == 64 && d::tsc::kDwords == 8 && d::texhead_bl::kDwords == 8);
  static_assert(d::qmd_v1_7::OUTER_PUT.first == 0 && d::qmd_v1_7::OUTER_PUT.last == 30);
  static_assert(d::qmd_v1_7::OUTER_GET.first == 32 && d::qmd_v1_7::OUTER_GET.last == 62 && d::qmd_v1_7::OUTER_GET.dword() == 1);
  static_assert(d::qmd_v1_7::INNER_STICKY_OVERFLOW.first == 127 && d::qmd_v1_7::INNER_STICKY_OVERFLOW.lo() == 31);
  static_assert(d::texhead_bl::COMPONENTS_SIZES_R32_G32_B32_A32 == 1 && d::texhead_bl::COMPONENTS_SIZES_R16_G16 == 0xc);
  static_assert(d::texhead_bl::MULTI_SAMPLE_COUNT.first == 232 && d::texhead_bl::MULTI_SAMPLE_COUNT_MODE_2X2_CENTER == 0xd);
  static_assert(d::texhead_bl::RESERVED7Y.first == 248 && d::texhead_bl::RESERVED7Y.last == 255);
  // Pascal TEXHEAD_BL: 17-bit width, the 48-bit address field.
  static_assert(d::texhead_bl::WIDTH_MINUS_ONE.last == 143 && d::texhead_bl_pascal::WIDTH_MINUS_ONE.last == 144);
  static_assert(d::texhead_bl_pascal::ADDRESS_BITS48TO32.first == 64 && d::texhead_bl_pascal::ADDRESS_BITS48TO32.last == 80);
  static_assert(d::texhead_bl::ADDRESS_BITS47TO32.first == 64);
  static_assert(d::texhead_bl_pascal::MULTI_SAMPLE_COUNT_MODE_4X2_VC_24 == 0xb);
  // TSC.
  static_assert(d::tsc::ADDRESS_U.first == 0 && d::tsc::ADDRESS_U.last == 2 && d::tsc::ADDRESS_U_MIRROR_ONCE_CLAMP_OGL == 7);
  static_assert(d::tsc::MAX_ANISOTROPY.first == 20 && d::tsc::MAX_ANISOTROPY_ANISO_16_TO_1 == 7);
  static_assert(d::tsc::MAG_FILTER.first == 32 && d::tsc::MAG_FILTER.lo() == 0 && d::tsc::MAG_FILTER_MAG_LINEAR == 2);
  static_assert(d::tsc::MIP_LOD_BIAS.first == 44 && d::tsc::MIP_LOD_BIAS.last == 56);
  static_assert(d::tsc::BORDER_COLOR_A.first == 224 && d::tsc::BORDER_COLOR_A.mask() == 0xffffffffu);
  static_assert(d::tsc_pascal::REDUCTION_FILTER.first == 42 && d::tsc_pascal::REDUCTION_FILTER_RED_MAXIMUM == 2);
  static_assert(d::tsc_pascal::MAG_FILTER.first == 32);
  // Field helpers at run time, including out-of-range values.
  volatile uint32_t wide = 0x1234567;
  CHECK(d::tsc::MIP_LOD_BIAS.put(wide) == ((0x1234567u & 0x1fffu) << 12));
  CHECK(d::tsc::MIP_LOD_BIAS.get(0xffffffffu) == 0x1fffu);
  CHECK(m::maxwell_b::SET_ZT_FORMAT::V.put(wide) == 0x7u);
  CHECK(m::maxwell_b::SET_ZT_FORMAT::V.get(0xffffffe3u) == 0x3u);
  CHECK(d::qmd_v1_7::OUTER_GET.put(0xffffffffu) == 0x7fffffffu);
}

}  // namespace

int main() {
  classes();
  methods_3d();
  channel();
  descriptors();
  return nvmaxtest::report("NvMaxwellMethodsTest");
}
