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

// The generated method and QMD constants (NvKeplerMethods.hpp) against rows read by hand from NVE0Kepler.Methods3D.md,
// NVE0Kepler.MethodsOther.md and NVC0Fermi.MethodsOther.md: plain methods, arrays of one and two indices, single-bit fields, named
// values, the B classes' added and changed methods, and QMD fields and arrays. Most checks are static_asserts, so a generation that
// goes wrong does not even build.
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerMethods.hpp"

using namespace hardware::nv_kepler;
namespace m = hardware::nv_kepler::mthd;

namespace {

// 3D (KEPLER_A / KEPLER_B).
static_assert(m::a097::kClass == 0xa097 && m::a197::kClass == 0xa197);
static_assert(m::a097::kSetObject == 0x0000 && m::a097::kSetObject_ClassId.lo == 0 && m::a097::kSetObject_ClassId.bits == 16);
static_assert(m::a097::kSetObject_EngineId.lo == 16 && m::a097::kSetObject_EngineId.bits == 5);
static_assert(m::a097::kSetGlobalRenderEnableC == 0x0138 && m::a097::kSetGlobalRenderEnableC_Mode_RenderIfNotEqual == 4);
static_assert(m::a097::kSetMmeShadowRamControl_Mode_MethodReplay == 3);
static_assert(m::a097::kSetVabVertex3f(2) == 0x0228);
static_assert(m::a097::kSetStreamOutLayoutSelect(0, 0) == 0x2800 && m::a097::kSetStreamOutLayoutSelect(3, 31) == 0x29fc);
static_assert(m::a097::kSetStreamOutLayoutSelect_AttributeNumber03.lo == 24 && m::a097::kSetStreamOutLayoutSelect_AttributeNumber03.bits == 8);
static_assert(m::a097::kCallMmeData(1) == 0x380c);
static_assert(m::a097::kAssignZcullSubregions_Algorithm_Static == 0);   // a mixed-case value name keeps its spelling
// Added in KEPLER_B, and the base methods carried over.
static_assert(m::a197::kSetGlobalLoadViaTexture == 0x02c4 && m::a197::kSetSmQuadrantSelectionControl == 0x0ddc);
static_assert(m::a197::kSetGlobalLoadViaTexture_HeaderIndex.lo == 4 && m::a197::kSetGlobalLoadViaTexture_HeaderIndex.bits == 20);
static_assert(m::a197::kSetGlobalRenderEnableC == m::a097::kSetGlobalRenderEnableC);

// GPFIFO: the B class's changed SEMAPHORED (5-bit operation, REDUCTION) and added WFI.
static_assert(m::a06f::kSemaphored == 0x001c && m::a06f::kSemaphored_Operation.bits == 4 && m::a16f::kSemaphored_Operation.bits == 5);
static_assert(m::a16f::kSemaphored_Operation_Reduction == 0x10 && m::a16f::kSemaphored_Reduction.lo == 27);
static_assert(m::a16f::kSemaphored_Format_Unsigned == 1 && m::a16f::kWfi == 0x0078);
static_assert(m::a06f::kSemaphored_ReleaseSize_4byte == 1 && m::a06f::kSetObject_Engine_Sw == 0x1f);
static_assert(m::a06f::kMemOpB_Operation_L2FlushDirty == 0x10 && m::a06f::kMemOpB_Operation.lo == 27);

// Compute, inline-to-memory, copy and 2D.
static_assert(m::a0c0::kClass == 0xa0c0 && m::a1c0::kSendPcasA == m::a0c0::kSendPcasA && m::a1c0::kSetValidSpanOverflowAreaC == 0x0208);
static_assert(m::a0c0::kCheckQmdVersion == 0x0290 && m::a0c0::kCheckQmdVersion_OldestSupported.lo == 16);
static_assert(m::a040::kSetNotifyA_AddressUpper.bits == 8 && m::a140::kSetNotifyA_AddressUpper.bits == 25);
static_assert(m::a140::kOffsetOutUpper_Value.bits == 25 && m::a140::kLaunchDma == m::a040::kLaunchDma);
static_assert(m::a0b5::kLaunchDma == 0x0300 && m::a0b5::kLaunchDma_SemaphoreReduction.lo == 14);
static_assert(m::a0b5::kLaunchDma_SemaphoreReduction_Fmul == 0xd && m::a0b5::kLaunchDma_DstMemoryLayout_Pitch == 1);
static_assert(m::a0b5::kSetRemapComponents_NumDstComponents.lo == 24 && m::a0b5::kSetSrcBlockSize_GobHeight_GobHeightFermi8 == 1);
static_assert(m::c902d::kClass == 0x902d && m::c902d::kSetNotifyA_AddressUpper.bits == 25);

// QMD 00_06.
static_assert(qmd0006a::kProgramOffset.lo == 256 && qmd0006a::kProgramOffset.hi == 287);
static_assert(qmd0006a::kCtaRasterWidth.lo == 384 && qmd0006a::kCtaThreadDimension2.hi == 639);
static_assert(qmd0006a::kQmdVersion.lo == 576 && qmd0006a::kQmdMajorVersion.hi == 583);
static_assert(qmd0006a::kConstantBufferValid(3).lo == 643 && qmd0006a::kConstantBufferValid(3).hi == 643);
static_assert(qmd0006a::kConstantBufferAddrLower(1).lo == 992 && qmd0006a::kConstantBufferAddrLower(1).hi == 1023);
static_assert(qmd0006a::kConstantBufferSize(7).hi == 991 + 7 * 64);
static_assert(qmd0006a::kL1Configuration_DirectlyAddressableMemorySize48kb == 3 && qmd0006a::kCwdMembarType_L1Membar == 3);
static_assert(qmd0006b::kSassVersion.lo == 1528 && qmd0006b::kSassVersion.hi == 1535);

void fields() {
  // place/take round trip, and a value wider than the field is cut to it.
  constexpr NvKeplerField mode = m::a097::kSetMmeShadowRamControl_Mode;
  CHECK(mode.mask() == 0x3);
  CHECK(mode.place(m::a097::kSetMmeShadowRamControl_Mode_MethodReplay) == 3 && mode.place(7) == 3);
  constexpr NvKeplerField engine = m::a097::kSetObject_EngineId;
  CHECK(engine.mask() == 0x001f0000 && engine.place(0x1f) == 0x001f0000 && engine.take(0x001fa097) == 0x1f);
  constexpr NvKeplerField whole = m::a097::kNoOperation_V;
  CHECK(whole.mask() == 0xffffffffu && whole.place(0x12345678) == 0x12345678 && whole.take(0xdeadbeef) == 0xdeadbeef);
  const uint32_t launch = m::a0b5::kLaunchDma_DataTransferType.place(m::a0b5::kLaunchDma_DataTransferType_NonPipelined) |
                          m::a0b5::kLaunchDma_SrcMemoryLayout.place(m::a0b5::kLaunchDma_SrcMemoryLayout_Pitch) |
                          m::a0b5::kLaunchDma_DstMemoryLayout.place(m::a0b5::kLaunchDma_DstMemoryLayout_Pitch);
  CHECK(launch == 0x182);
}

}  // namespace

int main() {
  fields();
  return nvktest::report("NvKeplerMethodsTest");
}
