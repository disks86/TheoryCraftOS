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

// The A2xx shader instruction set (ir2): every field of the seven instruction layouts, every CF, vector, scalar and fetch opcode and the fetch
// enumerations of docs/Hardware/Qualcomm/AdrenoA2xx.Isa.md. Generated from that file by generate_isa.py beside this header; do not edit.
//
// Field positions count bits of the whole instruction (48 bits for CF, 96 bits for ALU and fetch, dword 0 lowest).
#pragma once
#include <stdint.h>

namespace hardware::adreno_a2xx::isa {

struct IsaField {
  uint8_t low;
  uint8_t bits;
};
struct OpcodeName {
  uint8_t value;
  uint8_t sources;   // vector ops: operands read (0 for the others)
  const char* name;
};

namespace cf_exec {   // 48 bits
inline constexpr IsaField kAddress{0, 9};
inline constexpr IsaField kReserved0{9, 3};
inline constexpr IsaField kCount{12, 3};
inline constexpr IsaField kYield{15, 1};
inline constexpr IsaField kSerialize{16, 12};
inline constexpr IsaField kVc{28, 6};
inline constexpr IsaField kBoolAddr{34, 8};
inline constexpr IsaField kCondition{42, 1};
inline constexpr IsaField kAddressMode{43, 1};
inline constexpr IsaField kOpc{44, 4};
}  // namespace cf_exec
namespace cf_loop {   // 48 bits
inline constexpr IsaField kAddress{0, 10};
inline constexpr IsaField kReserved0{10, 6};
inline constexpr IsaField kLoopId{16, 5};
inline constexpr IsaField kReserved1{21, 22};
inline constexpr IsaField kAddressMode{43, 1};
inline constexpr IsaField kOpc{44, 4};
}  // namespace cf_loop
namespace cf_jmp_call {   // 48 bits
inline constexpr IsaField kAddress{0, 10};
inline constexpr IsaField kReserved0{10, 3};
inline constexpr IsaField kForceCall{13, 1};
inline constexpr IsaField kPredicatedJmp{14, 1};
inline constexpr IsaField kReserved1{15, 18};
inline constexpr IsaField kDirection{33, 1};
inline constexpr IsaField kBoolAddr{34, 8};
inline constexpr IsaField kCondition{42, 1};
inline constexpr IsaField kAddressMode{43, 1};
inline constexpr IsaField kOpc{44, 4};
}  // namespace cf_jmp_call
namespace cf_alloc {   // 48 bits
inline constexpr IsaField kSize{0, 4};
inline constexpr IsaField kReserved0{4, 36};
inline constexpr IsaField kNoSerial{40, 1};
inline constexpr IsaField kBufferSelect{41, 2};
inline constexpr IsaField kAllocMode{43, 1};
inline constexpr IsaField kOpc{44, 4};
}  // namespace cf_alloc
namespace alu {   // 96 bits
inline constexpr IsaField kVectorDest{0, 6};
inline constexpr IsaField kVectorDestRel{6, 1};
inline constexpr IsaField kLowPrecision16bFp{7, 1};
inline constexpr IsaField kScalarDest{8, 6};
inline constexpr IsaField kScalarDestRel{14, 1};
inline constexpr IsaField kExportData{15, 1};
inline constexpr IsaField kVectorWriteMask{16, 4};
inline constexpr IsaField kScalarWriteMask{20, 4};
inline constexpr IsaField kVectorClamp{24, 1};
inline constexpr IsaField kScalarClamp{25, 1};
inline constexpr IsaField kScalarOpc{26, 6};
inline constexpr IsaField kSrc3Swiz{32, 8};
inline constexpr IsaField kSrc2Swiz{40, 8};
inline constexpr IsaField kSrc1Swiz{48, 8};
inline constexpr IsaField kSrc3RegNegate{56, 1};
inline constexpr IsaField kSrc2RegNegate{57, 1};
inline constexpr IsaField kSrc1RegNegate{58, 1};
inline constexpr IsaField kPredSelect{59, 2};
inline constexpr IsaField kRelativeAddr{61, 1};
inline constexpr IsaField kConst1RelAbs{62, 1};
inline constexpr IsaField kConst0RelAbs{63, 1};
inline constexpr IsaField kSrc3Reg{64, 6};
inline constexpr IsaField kSrc3RegSelect{70, 1};
inline constexpr IsaField kSrc3RegAbs{71, 1};
inline constexpr IsaField kSrc2Reg{72, 6};
inline constexpr IsaField kSrc2RegSelect{78, 1};
inline constexpr IsaField kSrc2RegAbs{79, 1};
inline constexpr IsaField kSrc1Reg{80, 6};
inline constexpr IsaField kSrc1RegSelect{86, 1};
inline constexpr IsaField kSrc1RegAbs{87, 1};
inline constexpr IsaField kVectorOpc{88, 5};
inline constexpr IsaField kSrc3Sel{93, 1};
inline constexpr IsaField kSrc2Sel{94, 1};
inline constexpr IsaField kSrc1Sel{95, 1};
}  // namespace alu
namespace tex_fetch {   // 96 bits
inline constexpr IsaField kOpc{0, 5};
inline constexpr IsaField kSrcReg{5, 6};
inline constexpr IsaField kSrcRegAm{11, 1};
inline constexpr IsaField kDstReg{12, 6};
inline constexpr IsaField kDstRegAm{18, 1};
inline constexpr IsaField kFetchValidOnly{19, 1};
inline constexpr IsaField kConstIdx{20, 5};
inline constexpr IsaField kTxCoordDenorm{25, 1};
inline constexpr IsaField kSrcSwiz{26, 6};
inline constexpr IsaField kDstSwiz{32, 12};
inline constexpr IsaField kMagFilter{44, 2};
inline constexpr IsaField kMinFilter{46, 2};
inline constexpr IsaField kMipFilter{48, 2};
inline constexpr IsaField kAnisoFilter{50, 3};
inline constexpr IsaField kArbitraryFilter{53, 3};
inline constexpr IsaField kVolMagFilter{56, 2};
inline constexpr IsaField kVolMinFilter{58, 2};
inline constexpr IsaField kUseCompLod{60, 1};
inline constexpr IsaField kUseRegLod{61, 2};
inline constexpr IsaField kPredSelect{63, 1};
inline constexpr IsaField kUseRegGradients{64, 1};
inline constexpr IsaField kSampleLocation{65, 1};
inline constexpr IsaField kLodBias{66, 7};
inline constexpr IsaField kUnused{73, 5};
inline constexpr IsaField kDimension{78, 2};
inline constexpr IsaField kOffsetX{80, 5};
inline constexpr IsaField kOffsetY{85, 5};
inline constexpr IsaField kOffsetZ{90, 5};
inline constexpr IsaField kPredCondition{95, 1};
}  // namespace tex_fetch
namespace vtx_fetch {   // 96 bits
inline constexpr IsaField kOpc{0, 5};
inline constexpr IsaField kSrcReg{5, 6};
inline constexpr IsaField kSrcRegAm{11, 1};
inline constexpr IsaField kDstReg{12, 6};
inline constexpr IsaField kDstRegAm{18, 1};
inline constexpr IsaField kMustBeOne{19, 1};
inline constexpr IsaField kConstIndex{20, 5};
inline constexpr IsaField kConstIndexSel{25, 2};
inline constexpr IsaField kReserved0{27, 3};
inline constexpr IsaField kSrcSwiz{30, 2};
inline constexpr IsaField kDstSwiz{32, 12};
inline constexpr IsaField kFormatCompAll{44, 1};
inline constexpr IsaField kNumFormatAll{45, 1};
inline constexpr IsaField kSignedRfModeAll{46, 1};
inline constexpr IsaField kReserved1{47, 1};
inline constexpr IsaField kFormat{48, 6};
inline constexpr IsaField kReserved2{54, 2};
inline constexpr IsaField kExpAdjustAll{56, 6};
inline constexpr IsaField kReserved3{62, 1};
inline constexpr IsaField kPredSelect{63, 1};
inline constexpr IsaField kStride{64, 8};
inline constexpr IsaField kOffset{72, 22};
inline constexpr IsaField kReserved4{94, 1};
inline constexpr IsaField kPredCondition{95, 1};
}  // namespace vtx_fetch

// CF opcodes (4 bits)
inline constexpr uint8_t kCfNop = 0;
inline constexpr uint8_t kCfExec = 1;
inline constexpr uint8_t kCfExecEnd = 2;
inline constexpr uint8_t kCfCondExec = 3;
inline constexpr uint8_t kCfCondExecEnd = 4;
inline constexpr uint8_t kCfCondPredExec = 5;
inline constexpr uint8_t kCfCondPredExecEnd = 6;
inline constexpr uint8_t kCfLoopStart = 7;
inline constexpr uint8_t kCfLoopEnd = 8;
inline constexpr uint8_t kCfCondCall = 9;
inline constexpr uint8_t kCfReturn = 10;
inline constexpr uint8_t kCfCondJmp = 11;
inline constexpr uint8_t kCfAlloc = 12;
inline constexpr uint8_t kCfCondExecPredClean = 13;
inline constexpr uint8_t kCfCondExecPredCleanEnd = 14;
inline constexpr uint8_t kCfMarkVsFetchDone = 15;
inline constexpr OpcodeName kCfNames[] = {
    {0, 0, "NOP"},
    {1, 0, "EXEC"},
    {2, 0, "EXEC_END"},
    {3, 0, "COND_EXEC"},
    {4, 0, "COND_EXEC_END"},
    {5, 0, "COND_PRED_EXEC"},
    {6, 0, "COND_PRED_EXEC_END"},
    {7, 0, "LOOP_START"},
    {8, 0, "LOOP_END"},
    {9, 0, "COND_CALL"},
    {10, 0, "RETURN"},
    {11, 0, "COND_JMP"},
    {12, 0, "ALLOC"},
    {13, 0, "COND_EXEC_PRED_CLEAN"},
    {14, 0, "COND_EXEC_PRED_CLEAN_END"},
    {15, 0, "MARK_VS_FETCH_DONE"},
};
inline constexpr uint32_t kCfCount = 16;

// ALU vector opcodes (5 bits)
inline constexpr uint8_t kVecAddv = 0;
inline constexpr uint8_t kVecMulv = 1;
inline constexpr uint8_t kVecMaxv = 2;
inline constexpr uint8_t kVecMinv = 3;
inline constexpr uint8_t kVecSetev = 4;
inline constexpr uint8_t kVecSetgtv = 5;
inline constexpr uint8_t kVecSetgtev = 6;
inline constexpr uint8_t kVecSetnev = 7;
inline constexpr uint8_t kVecFracv = 8;
inline constexpr uint8_t kVecTruncv = 9;
inline constexpr uint8_t kVecFloorv = 10;
inline constexpr uint8_t kVecMuladdv = 11;
inline constexpr uint8_t kVecCndev = 12;
inline constexpr uint8_t kVecCndgtev = 13;
inline constexpr uint8_t kVecCndgtv = 14;
inline constexpr uint8_t kVecDot4v = 15;
inline constexpr uint8_t kVecDot3v = 16;
inline constexpr uint8_t kVecDot2addv = 17;
inline constexpr uint8_t kVecCubev = 18;
inline constexpr uint8_t kVecMax4v = 19;
inline constexpr uint8_t kVecPredSetePushv = 20;
inline constexpr uint8_t kVecPredSetnePushv = 21;
inline constexpr uint8_t kVecPredSetgtPushv = 22;
inline constexpr uint8_t kVecPredSetgtePushv = 23;
inline constexpr uint8_t kVecKillev = 24;
inline constexpr uint8_t kVecKillgtv = 25;
inline constexpr uint8_t kVecKillgtev = 26;
inline constexpr uint8_t kVecKillnev = 27;
inline constexpr uint8_t kVecDstv = 28;
inline constexpr uint8_t kVecMovav = 29;
inline constexpr uint8_t kVecVectorNone = 31;
inline constexpr OpcodeName kVecNames[] = {
    {0, 2, "ADDv"},
    {1, 2, "MULv"},
    {2, 2, "MAXv"},
    {3, 2, "MINv"},
    {4, 2, "SETEv"},
    {5, 2, "SETGTv"},
    {6, 2, "SETGTEv"},
    {7, 2, "SETNEv"},
    {8, 1, "FRACv"},
    {9, 1, "TRUNCv"},
    {10, 1, "FLOORv"},
    {11, 3, "MULADDv"},
    {12, 3, "CNDEv"},
    {13, 3, "CNDGTEv"},
    {14, 3, "CNDGTv"},
    {15, 2, "DOT4v"},
    {16, 2, "DOT3v"},
    {17, 3, "DOT2ADDv"},
    {18, 2, "CUBEv"},
    {19, 1, "MAX4v"},
    {20, 2, "PRED_SETE_PUSHv"},
    {21, 2, "PRED_SETNE_PUSHv"},
    {22, 2, "PRED_SETGT_PUSHv"},
    {23, 2, "PRED_SETGTE_PUSHv"},
    {24, 2, "KILLEv"},
    {25, 2, "KILLGTv"},
    {26, 2, "KILLGTEv"},
    {27, 2, "KILLNEv"},
    {28, 2, "DSTv"},
    {29, 1, "MOVAv"},
    {31, 0, "VECTOR_NONE"},
};
inline constexpr uint32_t kVecCount = 31;

// ALU scalar opcodes (6 bits)
inline constexpr uint8_t kScaAdds = 0;
inline constexpr uint8_t kScaAddPrevs = 1;
inline constexpr uint8_t kScaMuls = 2;
inline constexpr uint8_t kScaMulPrevs = 3;
inline constexpr uint8_t kScaMulPrev2s = 4;
inline constexpr uint8_t kScaMaxs = 5;
inline constexpr uint8_t kScaMins = 6;
inline constexpr uint8_t kScaSetes = 7;
inline constexpr uint8_t kScaSetgts = 8;
inline constexpr uint8_t kScaSetgtes = 9;
inline constexpr uint8_t kScaSetnes = 10;
inline constexpr uint8_t kScaFracs = 11;
inline constexpr uint8_t kScaTruncs = 12;
inline constexpr uint8_t kScaFloors = 13;
inline constexpr uint8_t kScaExpIeee = 14;
inline constexpr uint8_t kScaLogClamp = 15;
inline constexpr uint8_t kScaLogIeee = 16;
inline constexpr uint8_t kScaRecipClamp = 17;
inline constexpr uint8_t kScaRecipFf = 18;
inline constexpr uint8_t kScaRecipIeee = 19;
inline constexpr uint8_t kScaRecipsqClamp = 20;
inline constexpr uint8_t kScaRecipsqFf = 21;
inline constexpr uint8_t kScaRecipsqIeee = 22;
inline constexpr uint8_t kScaMovas = 23;
inline constexpr uint8_t kScaMovaFloors = 24;
inline constexpr uint8_t kScaSubs = 25;
inline constexpr uint8_t kScaSubPrevs = 26;
inline constexpr uint8_t kScaPredSetes = 27;
inline constexpr uint8_t kScaPredSetnes = 28;
inline constexpr uint8_t kScaPredSetgts = 29;
inline constexpr uint8_t kScaPredSetgtes = 30;
inline constexpr uint8_t kScaPredSetInvs = 31;
inline constexpr uint8_t kScaPredSetPops = 32;
inline constexpr uint8_t kScaPredSetClrs = 33;
inline constexpr uint8_t kScaPredSetRestores = 34;
inline constexpr uint8_t kScaKilles = 35;
inline constexpr uint8_t kScaKillgts = 36;
inline constexpr uint8_t kScaKillgtes = 37;
inline constexpr uint8_t kScaKillnes = 38;
inline constexpr uint8_t kScaKillones = 39;
inline constexpr uint8_t kScaSqrtIeee = 40;
inline constexpr uint8_t kScaMulConst0 = 42;
inline constexpr uint8_t kScaMulConst1 = 43;
inline constexpr uint8_t kScaAddConst0 = 44;
inline constexpr uint8_t kScaAddConst1 = 45;
inline constexpr uint8_t kScaSubConst0 = 46;
inline constexpr uint8_t kScaSubConst1 = 47;
inline constexpr uint8_t kScaSin = 48;
inline constexpr uint8_t kScaCos = 49;
inline constexpr uint8_t kScaRetainPrev = 50;
inline constexpr uint8_t kScaScalarNone = 63;
inline constexpr OpcodeName kScaNames[] = {
    {0, 0, "ADDs"},
    {1, 0, "ADD_PREVs"},
    {2, 0, "MULs"},
    {3, 0, "MUL_PREVs"},
    {4, 0, "MUL_PREV2s"},
    {5, 0, "MAXs"},
    {6, 0, "MINs"},
    {7, 0, "SETEs"},
    {8, 0, "SETGTs"},
    {9, 0, "SETGTEs"},
    {10, 0, "SETNEs"},
    {11, 0, "FRACs"},
    {12, 0, "TRUNCs"},
    {13, 0, "FLOORs"},
    {14, 0, "EXP_IEEE"},
    {15, 0, "LOG_CLAMP"},
    {16, 0, "LOG_IEEE"},
    {17, 0, "RECIP_CLAMP"},
    {18, 0, "RECIP_FF"},
    {19, 0, "RECIP_IEEE"},
    {20, 0, "RECIPSQ_CLAMP"},
    {21, 0, "RECIPSQ_FF"},
    {22, 0, "RECIPSQ_IEEE"},
    {23, 0, "MOVAs"},
    {24, 0, "MOVA_FLOORs"},
    {25, 0, "SUBs"},
    {26, 0, "SUB_PREVs"},
    {27, 0, "PRED_SETEs"},
    {28, 0, "PRED_SETNEs"},
    {29, 0, "PRED_SETGTs"},
    {30, 0, "PRED_SETGTEs"},
    {31, 0, "PRED_SET_INVs"},
    {32, 0, "PRED_SET_POPs"},
    {33, 0, "PRED_SET_CLRs"},
    {34, 0, "PRED_SET_RESTOREs"},
    {35, 0, "KILLEs"},
    {36, 0, "KILLGTs"},
    {37, 0, "KILLGTEs"},
    {38, 0, "KILLNEs"},
    {39, 0, "KILLONEs"},
    {40, 0, "SQRT_IEEE"},
    {42, 0, "MUL_CONST_0"},
    {43, 0, "MUL_CONST_1"},
    {44, 0, "ADD_CONST_0"},
    {45, 0, "ADD_CONST_1"},
    {46, 0, "SUB_CONST_0"},
    {47, 0, "SUB_CONST_1"},
    {48, 0, "SIN"},
    {49, 0, "COS"},
    {50, 0, "RETAIN_PREV"},
    {63, 0, "SCALAR_NONE"},
};
inline constexpr uint32_t kScaCount = 51;

// Fetch opcodes (5 bits)
inline constexpr uint8_t kFetchVtxFetch = 0;
inline constexpr uint8_t kFetchTexFetch = 1;
inline constexpr uint8_t kFetchTexGetBorderColorFrac = 16;
inline constexpr uint8_t kFetchTexGetCompTexLod = 17;
inline constexpr uint8_t kFetchTexGetGradients = 18;
inline constexpr uint8_t kFetchTexGetWeights = 19;
inline constexpr uint8_t kFetchTexSetTexLod = 24;
inline constexpr uint8_t kFetchTexSetGradientsH = 25;
inline constexpr uint8_t kFetchTexSetGradientsV = 26;
inline constexpr uint8_t kFetchTexReserved4 = 27;
inline constexpr OpcodeName kFetchNames[] = {
    {0, 0, "VTX_FETCH"},
    {1, 0, "TEX_FETCH"},
    {16, 0, "TEX_GET_BORDER_COLOR_FRAC"},
    {17, 0, "TEX_GET_COMP_TEX_LOD"},
    {18, 0, "TEX_GET_GRADIENTS"},
    {19, 0, "TEX_GET_WEIGHTS"},
    {24, 0, "TEX_SET_TEX_LOD"},
    {25, 0, "TEX_SET_GRADIENTS_H"},
    {26, 0, "TEX_SET_GRADIENTS_V"},
    {27, 0, "TEX_RESERVED_4"},
};
inline constexpr uint32_t kFetchCount = 10;

inline constexpr uint8_t kAddressModeRelativeAddr = 0;
inline constexpr uint8_t kAddressModeAbsoluteAddr = 1;
inline constexpr uint8_t kBufferSqNoAlloc = 0;
inline constexpr uint8_t kBufferSqPosition = 1;
inline constexpr uint8_t kBufferSqParameterPixel = 2;
inline constexpr uint8_t kBufferSqMemory = 3;

// Fetch filter
inline constexpr uint8_t kTexFilterPoint = 0;
inline constexpr uint8_t kTexFilterLinear = 1;
inline constexpr uint8_t kTexFilterBasemap = 2;
inline constexpr uint8_t kTexFilterUseFetchConst = 3;
inline constexpr uint8_t kTexFilterValues[] = {0, 1, 2, 3};
// Anisotropic filter
inline constexpr uint8_t kAnisoFilterDisabled = 0;
inline constexpr uint8_t kAnisoFilterMax11 = 1;
inline constexpr uint8_t kAnisoFilterMax21 = 2;
inline constexpr uint8_t kAnisoFilterMax41 = 3;
inline constexpr uint8_t kAnisoFilterMax81 = 4;
inline constexpr uint8_t kAnisoFilterMax161 = 5;
inline constexpr uint8_t kAnisoFilterUseFetchConst = 7;
inline constexpr uint8_t kAnisoFilterValues[] = {0, 1, 2, 3, 4, 5, 7};
// Arbitrary filter
inline constexpr uint8_t kArbitraryFilter2x4Sym = 0;
inline constexpr uint8_t kArbitraryFilter2x4Asym = 1;
inline constexpr uint8_t kArbitraryFilter4x2Sym = 2;
inline constexpr uint8_t kArbitraryFilter4x2Asym = 3;
inline constexpr uint8_t kArbitraryFilter4x4Sym = 4;
inline constexpr uint8_t kArbitraryFilter4x4Asym = 5;
inline constexpr uint8_t kArbitraryFilterUseFetchConst = 7;
inline constexpr uint8_t kArbitraryFilterValues[] = {0, 1, 2, 3, 4, 5, 7};
// Sample location
inline constexpr uint8_t kSampleCentroid = 0;
inline constexpr uint8_t kSampleCenter = 1;
inline constexpr uint8_t kSampleLocationValues[] = {0, 1};
// Dimension
inline constexpr uint8_t kDimension1d = 0;
inline constexpr uint8_t kDimension2d = 1;
inline constexpr uint8_t kDimension3d = 2;
inline constexpr uint8_t kDimensionCube = 3;
inline constexpr uint8_t kDimensionValues[] = {0, 1, 2, 3};

}  // namespace hardware::adreno_a2xx::isa
