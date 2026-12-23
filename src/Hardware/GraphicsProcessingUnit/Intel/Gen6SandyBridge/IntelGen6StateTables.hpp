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

// Every enumeration, indirect state structure and genxml-described register of docs/Hardware/Intel/Gen6SandyBridge.State.md. Generated
// by generate_tables.py beside this file; do not edit.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6CommandTables.hpp"

namespace hardware::intel_gen6::state {

using cmd::Field;
using cmd::WideField;

// 3D_Color_Buffer_Blend_Factor
namespace x3d_color_buffer_blend_factor {
  inline constexpr uint32_t kOne = 1;
  inline constexpr uint32_t kSrcColor = 2;
  inline constexpr uint32_t kSrcAlpha = 3;
  inline constexpr uint32_t kDstAlpha = 4;
  inline constexpr uint32_t kDstColor = 5;
  inline constexpr uint32_t kSrcAlphaSaturate = 6;
  inline constexpr uint32_t kConstColor = 7;
  inline constexpr uint32_t kConstAlpha = 8;
  inline constexpr uint32_t kSrc1Color = 9;
  inline constexpr uint32_t kSrc1Alpha = 10;
  inline constexpr uint32_t kZero = 17;
  inline constexpr uint32_t kInvSrcColor = 18;
  inline constexpr uint32_t kInvSrcAlpha = 19;
  inline constexpr uint32_t kInvDstAlpha = 20;
  inline constexpr uint32_t kInvDstColor = 21;
  inline constexpr uint32_t kInvConstColor = 23;
  inline constexpr uint32_t kInvConstAlpha = 24;
  inline constexpr uint32_t kInvSrc1Color = 25;
  inline constexpr uint32_t kInvSrc1Alpha = 26;
}
// 3D_Color_Buffer_Blend_Function
namespace x3d_color_buffer_blend_function {
  inline constexpr uint32_t kAdd = 0;
  inline constexpr uint32_t kSubtract = 1;
  inline constexpr uint32_t kReverseSubtract = 2;
  inline constexpr uint32_t kMin = 3;
  inline constexpr uint32_t kMax = 4;
}
// 3D_Compare_Function
namespace x3d_compare_function {
  inline constexpr uint32_t kAlways = 0;
  inline constexpr uint32_t kNever = 1;
  inline constexpr uint32_t kLess = 2;
  inline constexpr uint32_t kEqual = 3;
  inline constexpr uint32_t kLequal = 4;
  inline constexpr uint32_t kGreater = 5;
  inline constexpr uint32_t kNotequal = 6;
  inline constexpr uint32_t kGequal = 7;
}
// 3D_Logic_Op_Function
namespace x3d_logic_op_function {
  inline constexpr uint32_t kClear = 0;
  inline constexpr uint32_t kNor = 1;
  inline constexpr uint32_t kAndInverted = 2;
  inline constexpr uint32_t kCopyInverted = 3;
  inline constexpr uint32_t kAndReverse = 4;
  inline constexpr uint32_t kInvert = 5;
  inline constexpr uint32_t kXor = 6;
  inline constexpr uint32_t kNand = 7;
  inline constexpr uint32_t kAnd = 8;
  inline constexpr uint32_t kEquiv = 9;
  inline constexpr uint32_t kNoop = 10;
  inline constexpr uint32_t kOrInverted = 11;
  inline constexpr uint32_t kCopy = 12;
  inline constexpr uint32_t kOrReverse = 13;
  inline constexpr uint32_t kOr = 14;
  inline constexpr uint32_t kSet = 15;
}
// 3D_Prim_Topo_Type
namespace x3d_prim_topo_type {
  inline constexpr uint32_t kPointlist = 1;
  inline constexpr uint32_t kLinelist = 2;
  inline constexpr uint32_t kLinestrip = 3;
  inline constexpr uint32_t kTrilist = 4;
  inline constexpr uint32_t kTristrip = 5;
  inline constexpr uint32_t kTrifan = 6;
  inline constexpr uint32_t kQuadlist = 7;
  inline constexpr uint32_t kQuadstrip = 8;
  inline constexpr uint32_t kLinelistAdj = 9;
  inline constexpr uint32_t kLinestripAdj = 10;
  inline constexpr uint32_t kTrilistAdj = 11;
  inline constexpr uint32_t kTristripAdj = 12;
  inline constexpr uint32_t kTristripReverse = 13;
  inline constexpr uint32_t kPolygon = 14;
  inline constexpr uint32_t kRectlist = 15;
  inline constexpr uint32_t kLineloop = 16;
  inline constexpr uint32_t kPointlistBf = 17;
  inline constexpr uint32_t kLinestripCont = 18;
  inline constexpr uint32_t kLinestripBf = 19;
  inline constexpr uint32_t kLinestripContBf = 20;
  inline constexpr uint32_t kTrifanNostipple = 22;
}
// 3D_Stencil_Operation
namespace x3d_stencil_operation {
  inline constexpr uint32_t kKeep = 0;
  inline constexpr uint32_t kZero = 1;
  inline constexpr uint32_t kReplace = 2;
  inline constexpr uint32_t kIncrsat = 3;
  inline constexpr uint32_t kDecrsat = 4;
  inline constexpr uint32_t kIncr = 5;
  inline constexpr uint32_t kDecr = 6;
  inline constexpr uint32_t kInvert = 7;
}
// 3D_Vertex_Component_Control
namespace x3d_vertex_component_control {
  inline constexpr uint32_t kNostore = 0;
  inline constexpr uint32_t kStoreSrc = 1;
  inline constexpr uint32_t kStore0 = 2;
  inline constexpr uint32_t kStore1Fp = 3;
  inline constexpr uint32_t kStore1Int = 4;
  inline constexpr uint32_t kStoreVid = 5;
  inline constexpr uint32_t kStoreIid = 6;
  inline constexpr uint32_t kStorePid = 7;
}
// Texture Coordinate Mode
namespace texture_coordinate_mode {
  inline constexpr uint32_t kWrap = 0;
  inline constexpr uint32_t kMirror = 1;
  inline constexpr uint32_t kClamp = 2;
  inline constexpr uint32_t kCube = 3;
  inline constexpr uint32_t kClampBorder = 4;
  inline constexpr uint32_t kMirrorOnce = 5;
}

// 3DSTATE_CONSTANT_BODY: 4 dwords
namespace x3dstate_constant_body {
  inline constexpr uint32_t kDwords = 4;   // 0: variable
  inline constexpr Field kConstantBuffer0ReadLength{0, 0, 5};   // uint
  inline constexpr Field kPointerToConstantBuffer0{0, 5, 27};   // offset
  inline constexpr Field kConstantBuffer1ReadLength{1, 0, 5};   // uint
  inline constexpr Field kPointerToConstantBuffer1{1, 5, 27};   // address
  inline constexpr Field kConstantBuffer2ReadLength{2, 0, 5};   // uint
  inline constexpr Field kPointerToConstantBuffer2{2, 5, 27};   // address
  inline constexpr Field kConstantBuffer3ReadLength{3, 0, 5};   // uint
  inline constexpr Field kPointerToConstantBuffer3{3, 5, 27};   // address
}  // namespace x3dstate_constant_body
// BINDING_TABLE_STATE: 1 dwords
namespace binding_table_state {
  inline constexpr uint32_t kDwords = 1;   // 0: variable
  inline constexpr Field kSurfaceStatePointer{0, 5, 27};   // offset
}  // namespace binding_table_state
// BLEND_STATE: variable length
namespace blend_state {
  inline constexpr uint32_t kDwords = 0;   // 0: variable
  inline constexpr uint32_t kGroupStart = 0, kGroupEntryBits = 64, kGroupCount = 0;
  inline constexpr WideField kEntry{0, 0, 64};   // BLEND_STATE_ENTRY, per group entry
}  // namespace blend_state
// BLEND_STATE_ENTRY: 2 dwords
namespace blend_state_entry {
  inline constexpr uint32_t kDwords = 2;   // 0: variable
  inline constexpr Field kDestinationBlendFactor{0, 0, 5};   // 3D_Color_Buffer_Blend_Factor
  inline constexpr Field kSourceBlendFactor{0, 5, 5};   // 3D_Color_Buffer_Blend_Factor
  inline constexpr Field kColorBlendFunction{0, 11, 3};   // 3D_Color_Buffer_Blend_Function
  inline constexpr Field kDestinationAlphaBlendFactor{0, 15, 5};   // 3D_Color_Buffer_Blend_Factor
  inline constexpr Field kSourceAlphaBlendFactor{0, 20, 5};   // 3D_Color_Buffer_Blend_Factor
  inline constexpr Field kAlphaBlendFunction{0, 26, 3};   // 3D_Color_Buffer_Blend_Function
  inline constexpr Field kIndependentAlphaBlendEnable{0, 30, 1};   // bool
  inline constexpr Field kColorBufferBlendEnable{0, 31, 1};   // bool
  inline constexpr Field kPostBlendColorClampEnable{1, 0, 1};   // bool
  inline constexpr Field kPreBlendColorClampEnable{1, 1, 1};   // bool
  inline constexpr Field kColorClampRange{1, 2, 2};   // uint
  inline constexpr uint32_t kColorClampRange_ColorclampUnorm = 0;
  inline constexpr uint32_t kColorClampRange_ColorclampSnorm = 1;
  inline constexpr uint32_t kColorClampRange_ColorclampRtformat = 2;
  inline constexpr Field kYDitherOffset{1, 8, 2};   // uint
  inline constexpr Field kXDitherOffset{1, 10, 2};   // uint
  inline constexpr Field kColorDitherEnable{1, 12, 1};   // bool
  inline constexpr Field kAlphaTestFunction{1, 13, 3};   // 3D_Compare_Function
  inline constexpr Field kAlphaTestEnable{1, 16, 1};   // bool
  inline constexpr Field kLogicOpFunction{1, 18, 4};   // 3D_Logic_Op_Function
  inline constexpr Field kLogicOpEnable{1, 22, 1};   // bool
  inline constexpr Field kWriteDisableBlue{1, 24, 1};   // bool
  inline constexpr Field kWriteDisableGreen{1, 25, 1};   // bool
  inline constexpr Field kWriteDisableRed{1, 26, 1};   // bool
  inline constexpr Field kWriteDisableAlpha{1, 27, 1};   // bool
  inline constexpr Field kAlphatocoverageDitherEnable{1, 29, 1};   // bool
  inline constexpr Field kAlphatooneEnable{1, 30, 1};   // bool
  inline constexpr Field kAlphatocoverageEnable{1, 31, 1};   // bool
}  // namespace blend_state_entry
// CC_VIEWPORT: 2 dwords
namespace cc_viewport {
  inline constexpr uint32_t kDwords = 2;   // 0: variable
  inline constexpr Field kMinimumDepth{0, 0, 32};   // float
  inline constexpr Field kMaximumDepth{1, 0, 32};   // float
}  // namespace cc_viewport
// CLIP_VIEWPORT: 4 dwords
namespace clip_viewport {
  inline constexpr uint32_t kDwords = 4;   // 0: variable
  inline constexpr Field kXminClipGuardband{0, 0, 32};   // float
  inline constexpr Field kXmaxClipGuardband{1, 0, 32};   // float
  inline constexpr Field kYminClipGuardband{2, 0, 32};   // float
  inline constexpr Field kYmaxClipGuardband{3, 0, 32};   // float
}  // namespace clip_viewport
// COLOR_CALC_STATE: 6 dwords
namespace color_calc_state {
  inline constexpr uint32_t kDwords = 6;   // 0: variable
  inline constexpr Field kAlphaTestFormat{0, 0, 1};   // uint
  inline constexpr uint32_t kAlphaTestFormat_AlphatestUnorm8 = 0;
  inline constexpr uint32_t kAlphaTestFormat_AlphatestFloat32 = 1;
  inline constexpr Field kRoundDisableFunctionDisable{0, 15, 1};   // bool
  inline constexpr Field kBackfaceStencilReferenceValue{0, 16, 8};   // uint
  inline constexpr Field kStencilReferenceValue{0, 24, 8};   // uint
  inline constexpr Field kAlphaReferenceValueAsUnorm8{1, 0, 32};   // uint
  inline constexpr Field kAlphaReferenceValueAsFloat32{1, 0, 32};   // float
  inline constexpr Field kBlendConstantColorRed{2, 0, 32};   // float
  inline constexpr Field kBlendConstantColorGreen{3, 0, 32};   // float
  inline constexpr Field kBlendConstantColorBlue{4, 0, 32};   // float
  inline constexpr Field kBlendConstantColorAlpha{5, 0, 32};   // float
}  // namespace color_calc_state
// DEPTH_STENCIL_STATE: 3 dwords
namespace depth_stencil_state {
  inline constexpr uint32_t kDwords = 3;   // 0: variable
  inline constexpr Field kBackfaceStencilPassDepthPassOp{0, 3, 3};   // 3D_Stencil_Operation
  inline constexpr Field kBackfaceStencilPassDepthFailOp{0, 6, 3};   // 3D_Stencil_Operation
  inline constexpr Field kBackfaceStencilFailOp{0, 9, 3};   // 3D_Stencil_Operation
  inline constexpr Field kBackfaceStencilTestFunction{0, 12, 3};   // 3D_Compare_Function
  inline constexpr Field kDoubleSidedStencilEnable{0, 15, 1};   // bool
  inline constexpr Field kStencilBufferWriteEnable{0, 18, 1};   // bool
  inline constexpr Field kStencilPassDepthPassOp{0, 19, 3};   // 3D_Stencil_Operation
  inline constexpr Field kStencilPassDepthFailOp{0, 22, 3};   // 3D_Stencil_Operation
  inline constexpr Field kStencilFailOp{0, 25, 3};   // 3D_Stencil_Operation
  inline constexpr Field kStencilTestFunction{0, 28, 3};   // 3D_Compare_Function
  inline constexpr Field kStencilTestEnable{0, 31, 1};   // bool
  inline constexpr Field kBackfaceStencilWriteMask{1, 0, 8};   // uint
  inline constexpr Field kBackfaceStencilTestMask{1, 8, 8};   // uint
  inline constexpr Field kStencilWriteMask{1, 16, 8};   // uint
  inline constexpr Field kStencilTestMask{1, 24, 8};   // uint
  inline constexpr Field kDepthBufferWriteEnable{2, 26, 1};   // bool
  inline constexpr Field kDepthTestFunction{2, 27, 3};   // 3D_Compare_Function
  inline constexpr Field kDepthTestEnable{2, 31, 1};   // bool
}  // namespace depth_stencil_state
// INTERFACE_DESCRIPTOR_DATA: 8 dwords
namespace interface_descriptor_data {
  inline constexpr uint32_t kDwords = 8;   // 0: variable
  inline constexpr Field kKernelStartPointer{0, 6, 26};   // offset
  inline constexpr Field kSoftwareExceptionEnable{1, 7, 1};   // bool
  inline constexpr Field kMaskStackExceptionEnable{1, 11, 1};   // bool
  inline constexpr Field kIllegalOpcodeExceptionEnable{1, 13, 1};   // bool
  inline constexpr Field kFloatingPointMode{1, 16, 1};   // uint
  inline constexpr uint32_t kFloatingPointMode_Ieee754 = 0;
  inline constexpr uint32_t kFloatingPointMode_Alternate = 1;
  inline constexpr Field kThreadPriority{1, 17, 1};   // uint
  inline constexpr uint32_t kThreadPriority_NormalPriority = 0;
  inline constexpr uint32_t kThreadPriority_HighPriority = 1;
  inline constexpr Field kSingleProgramFlow{1, 18, 1};   // bool
  inline constexpr Field kSamplerCount{2, 2, 3};   // uint
  inline constexpr uint32_t kSamplerCount_NoSamplersUsed = 0;
  inline constexpr uint32_t kSamplerCount_Between1And4SamplersUsed = 1;
  inline constexpr uint32_t kSamplerCount_Between5And8SamplersUsed = 2;
  inline constexpr uint32_t kSamplerCount_Between9And12SamplersUsed = 3;
  inline constexpr uint32_t kSamplerCount_Between13And16SamplersUsed = 4;
  inline constexpr Field kSamplerStatePointer{2, 5, 27};   // offset
  inline constexpr Field kBindingTableEntryCount{3, 0, 5};   // uint
  inline constexpr Field kBindingTablePointer{3, 5, 27};   // offset
  inline constexpr Field kConstantUrbEntryReadOffset{4, 0, 16};   // uint
  inline constexpr Field kConstantUrbEntryReadLength{4, 16, 16};   // uint
  inline constexpr Field kBarrierId{5, 0, 4};   // uint
  inline constexpr Field kBarrierReturnByte{5, 8, 8};   // uint
  inline constexpr Field kBarrierReturnGrfOffset{5, 24, 8};   // uint
}  // namespace interface_descriptor_data
// MEMORY_OBJECT_CONTROL_STATE: 1 dwords
namespace memory_object_control_state {
  inline constexpr uint32_t kDwords = 1;   // 0: variable
  inline constexpr Field kCacheabilityControl{0, 0, 2};   // uint
  inline constexpr Field kGraphicsDataTypeGfdt{0, 2, 1};   // uint
}  // namespace memory_object_control_state
// PALETTE_ENTRY: 1 dwords
namespace palette_entry {
  inline constexpr uint32_t kDwords = 1;   // 0: variable
  inline constexpr Field kBlue{0, 0, 8};   // uint
  inline constexpr Field kGreen{0, 8, 8};   // uint
  inline constexpr Field kRed{0, 16, 8};   // uint
  inline constexpr Field kAlpha{0, 24, 8};   // uint
}  // namespace palette_entry
// RENDER_SURFACE_STATE: 6 dwords
namespace render_surface_state {
  inline constexpr uint32_t kDwords = 6;   // 0: variable
  inline constexpr Field kCubeFaceEnablePositiveZ{0, 0, 1};   // bool
  inline constexpr Field kCubeFaceEnableNegativeZ{0, 1, 1};   // bool
  inline constexpr Field kCubeFaceEnablePositiveY{0, 2, 1};   // bool
  inline constexpr Field kCubeFaceEnableNegativeY{0, 3, 1};   // bool
  inline constexpr Field kCubeFaceEnablePositiveX{0, 4, 1};   // bool
  inline constexpr Field kCubeFaceEnableNegativeX{0, 5, 1};   // bool
  inline constexpr Field kMediaBoundaryPixelMode{0, 6, 2};   // uint
  inline constexpr uint32_t kMediaBoundaryPixelMode_NormalMode = 0;
  inline constexpr uint32_t kMediaBoundaryPixelMode_ProgressiveFrame = 2;
  inline constexpr uint32_t kMediaBoundaryPixelMode_InterlacedFrame = 3;
  inline constexpr Field kRenderCacheReadWriteMode{0, 8, 1};   // uint
  inline constexpr uint32_t kRenderCacheReadWriteMode_WriteOnly = 0;
  inline constexpr uint32_t kRenderCacheReadWriteMode_ReadWrite = 1;
  inline constexpr Field kCubeMapCornerMode{0, 9, 1};   // uint
  inline constexpr uint32_t kCubeMapCornerMode_CubeReplicate = 0;
  inline constexpr uint32_t kCubeMapCornerMode_CubeAverage = 1;
  inline constexpr Field kMipMapLayoutMode{0, 10, 1};   // uint
  inline constexpr uint32_t kMipMapLayoutMode_MiplayoutBelow = 0;
  inline constexpr uint32_t kMipMapLayoutMode_MiplayoutRight = 1;
  inline constexpr Field kVerticalLineStrideOffset{0, 11, 1};   // uint
  inline constexpr Field kVerticalLineStride{0, 12, 1};   // uint
  inline constexpr Field kSurfaceFormat{0, 18, 9};   // uint
  inline constexpr Field kDataReturnFormat{0, 27, 1};   // uint
  inline constexpr uint32_t kDataReturnFormat_DataReturnFloat32 = 0;
  inline constexpr Field kSurfaceType{0, 29, 3};   // uint
  inline constexpr uint32_t kSurfaceType_Surftype1d = 0;
  inline constexpr uint32_t kSurfaceType_Surftype2d = 1;
  inline constexpr uint32_t kSurfaceType_Surftype3d = 2;
  inline constexpr uint32_t kSurfaceType_SurftypeCube = 3;
  inline constexpr uint32_t kSurfaceType_SurftypeBuffer = 4;
  inline constexpr uint32_t kSurfaceType_SurftypeNull = 7;
  inline constexpr Field kSurfaceBaseAddress{1, 0, 32};   // address
  inline constexpr Field kRenderTargetRotation{2, 0, 2};   // uint
  inline constexpr uint32_t kRenderTargetRotation_Rtrotate0deg = 0;
  inline constexpr uint32_t kRenderTargetRotation_Rtrotate90deg = 1;
  inline constexpr uint32_t kRenderTargetRotation_Rtrotate270deg = 3;
  inline constexpr Field kMipCountLod{2, 2, 4};   // uint
  inline constexpr Field kWidth{2, 6, 13};   // uint
  inline constexpr Field kHeight{2, 19, 13};   // uint
  inline constexpr Field kTileWalk{3, 0, 1};   // uint
  inline constexpr uint32_t kTileWalk_TilewalkXmajor = 0;
  inline constexpr uint32_t kTileWalk_TilewalkYmajor = 1;
  inline constexpr Field kTiledSurface{3, 1, 1};   // bool
  inline constexpr Field kSurfacePitch{3, 3, 17};   // uint
  inline constexpr Field kDepth{3, 21, 11};   // uint
  inline constexpr Field kMultisamplePositionPaletteIndex{4, 0, 3};   // uint
  inline constexpr Field kNumberOfMultisamples{4, 4, 3};   // uint
  inline constexpr uint32_t kNumberOfMultisamples_Multisamplecount1 = 0;
  inline constexpr uint32_t kNumberOfMultisamples_Multisamplecount4 = 2;
  inline constexpr Field kRenderTargetViewExtent{4, 8, 9};   // uint
  inline constexpr Field kMinimumArrayElement{4, 17, 11};   // uint
  inline constexpr Field kSurfaceMinLod{4, 28, 4};   // uint
  inline constexpr Field kMocs{5, 16, 4};   // uint
  inline constexpr Field kYOffset{5, 20, 4};   // uint
  inline constexpr Field kSurfaceVerticalAlignment{5, 24, 1};   // uint
  inline constexpr uint32_t kSurfaceVerticalAlignment_Valign2 = 0;
  inline constexpr uint32_t kSurfaceVerticalAlignment_Valign4 = 1;
  inline constexpr Field kXOffset{5, 25, 7};   // uint
}  // namespace render_surface_state
// SAMPLER_BORDER_COLOR_STATE: 12 dwords
namespace sampler_border_color_state {
  inline constexpr uint32_t kDwords = 12;   // 0: variable
  inline constexpr Field kBorderColorUnormRed{0, 0, 8};   // uint
  inline constexpr Field kBorderColorUnormGreen{0, 8, 8};   // uint
  inline constexpr Field kBorderColorUnormBlue{0, 16, 8};   // uint
  inline constexpr Field kBorderColorUnormAlpha{0, 24, 8};   // uint
  inline constexpr Field kBorderColorFloatRed{1, 0, 32};   // float
  inline constexpr Field kBorderColorFloatGreen{2, 0, 32};   // float
  inline constexpr Field kBorderColorFloatBlue{3, 0, 32};   // float
  inline constexpr Field kBorderColorFloatAlpha{4, 0, 32};   // float
  inline constexpr Field kBorderColorFloat16Red{5, 0, 16};   // uint
  inline constexpr Field kBorderColorFloat16Green{5, 16, 16};   // uint
  inline constexpr Field kBorderColorFloat16Blue{6, 0, 16};   // uint
  inline constexpr Field kBorderColorFloat16Alpha{6, 16, 16};   // uint
  inline constexpr Field kBorderColorUnorm16Red{7, 0, 16};   // uint
  inline constexpr Field kBorderColorUnorm16Green{7, 16, 16};   // uint
  inline constexpr Field kBorderColorUnorm16Blue{8, 0, 16};   // uint
  inline constexpr Field kBorderColorUnorm16Alpha{8, 16, 16};   // uint
  inline constexpr Field kBorderColorSnorm16Red{9, 0, 16};   // int
  inline constexpr Field kBorderColorSnorm16Green{9, 16, 16};   // int
  inline constexpr Field kBorderColorSnorm16Blue{10, 0, 16};   // int
  inline constexpr Field kBorderColorSnorm16Alpha{10, 16, 16};   // int
  inline constexpr Field kBorderColorSnorm8Red{11, 0, 8};   // int
  inline constexpr Field kBorderColorSnorm8Green{11, 8, 8};   // int
  inline constexpr Field kBorderColorSnorm8Blue{11, 16, 8};   // int
  inline constexpr Field kBorderColorSnorm8Alpha{11, 24, 8};   // int
}  // namespace sampler_border_color_state
// SAMPLER_STATE: 4 dwords
namespace sampler_state {
  inline constexpr uint32_t kDwords = 4;   // 0: variable
  inline constexpr Field kShadowFunction{0, 0, 3};   // uint
  inline constexpr uint32_t kShadowFunction_Always = 0;
  inline constexpr uint32_t kShadowFunction_Never = 1;
  inline constexpr uint32_t kShadowFunction_Less = 2;
  inline constexpr uint32_t kShadowFunction_Equal = 3;
  inline constexpr uint32_t kShadowFunction_Lequal = 4;
  inline constexpr uint32_t kShadowFunction_Greater = 5;
  inline constexpr uint32_t kShadowFunction_Notequal = 6;
  inline constexpr uint32_t kShadowFunction_Gequal = 7;
  inline constexpr Field kTextureLodBias{0, 3, 11};   // s4.6
  inline constexpr Field kMinModeFilter{0, 14, 3};   // uint
  inline constexpr Field kMagModeFilter{0, 17, 3};   // uint
  inline constexpr uint32_t kMagModeFilter_Nearest = 0;
  inline constexpr uint32_t kMagModeFilter_Linear = 1;
  inline constexpr uint32_t kMagModeFilter_Anisotropic = 2;
  inline constexpr uint32_t kMagModeFilter_Mono = 6;
  inline constexpr Field kMipModeFilter{0, 20, 2};   // uint
  inline constexpr uint32_t kMipModeFilter_None = 0;
  inline constexpr uint32_t kMipModeFilter_Nearest = 1;
  inline constexpr uint32_t kMipModeFilter_Linear = 3;
  inline constexpr Field kBaseMipLevel{0, 22, 5};   // u4.1
  inline constexpr Field kMinAndMagStateNotEqual{0, 27, 1};   // uint
  inline constexpr uint32_t kMinAndMagStateNotEqual_MinMagEq = 0;
  inline constexpr uint32_t kMinAndMagStateNotEqual_MinMagNeq = 1;
  inline constexpr Field kLodPreclampEnable{0, 28, 1};   // uint
  inline constexpr uint32_t kLodPreclampEnable_Ogl = 1;
  inline constexpr Field kTextureBorderColorMode{0, 29, 1};   // uint
  inline constexpr uint32_t kTextureBorderColorMode_Dx10Ogl = 0;
  inline constexpr uint32_t kTextureBorderColorMode_Dx9 = 1;
  inline constexpr Field kSamplerDisable{0, 31, 1};   // bool
  inline constexpr Field kTczAddressControlMode{1, 0, 3};   // Texture Coordinate Mode
  inline constexpr Field kTcyAddressControlMode{1, 3, 3};   // Texture Coordinate Mode
  inline constexpr Field kTcxAddressControlMode{1, 6, 3};   // Texture Coordinate Mode
  inline constexpr Field kCubeSurfaceControlMode{1, 9, 1};   // uint
  inline constexpr uint32_t kCubeSurfaceControlMode_CubectrlmodeProgrammed = 0;
  inline constexpr uint32_t kCubeSurfaceControlMode_CubectrlmodeOverride = 1;
  inline constexpr Field kMaxLod{1, 12, 10};   // u4.6
  inline constexpr Field kMinLod{1, 22, 10};   // u4.6
  inline constexpr Field kBorderColorPointer{2, 5, 27};   // offset
  inline constexpr Field kNonNormalizedCoordinateEnable{3, 0, 1};   // bool
  inline constexpr Field kRAddressMinFilterRoundingEnable{3, 13, 1};   // bool
  inline constexpr Field kRAddressMagFilterRoundingEnable{3, 14, 1};   // bool
  inline constexpr Field kVAddressMinFilterRoundingEnable{3, 15, 1};   // bool
  inline constexpr Field kVAddressMagFilterRoundingEnable{3, 16, 1};   // bool
  inline constexpr Field kUAddressMinFilterRoundingEnable{3, 17, 1};   // bool
  inline constexpr Field kUAddressMagFilterRoundingEnable{3, 18, 1};   // bool
  inline constexpr Field kMaximumAnisotropy{3, 19, 3};   // uint
  inline constexpr uint32_t kMaximumAnisotropy_Ratio21 = 0;
  inline constexpr uint32_t kMaximumAnisotropy_Ratio41 = 1;
  inline constexpr uint32_t kMaximumAnisotropy_Ratio61 = 2;
  inline constexpr uint32_t kMaximumAnisotropy_Ratio81 = 3;
  inline constexpr uint32_t kMaximumAnisotropy_Ratio101 = 4;
  inline constexpr uint32_t kMaximumAnisotropy_Ratio121 = 5;
  inline constexpr uint32_t kMaximumAnisotropy_Ratio141 = 6;
  inline constexpr uint32_t kMaximumAnisotropy_Ratio161 = 7;
  inline constexpr Field kChromakeyMode{3, 22, 1};   // uint
  inline constexpr uint32_t kChromakeyMode_KeyfilterKillOnAnyMatch = 0;
  inline constexpr uint32_t kChromakeyMode_KeyfilterReplaceBlack = 1;
  inline constexpr Field kChromakeyIndex{3, 23, 2};   // uint
  inline constexpr Field kChromakeyEnable{3, 25, 1};   // bool
  inline constexpr Field kMonochromeFilterWidth{3, 26, 3};   // uint
  inline constexpr Field kMonochromeFilterHeightReserved{3, 29, 3};   // uint
}  // namespace sampler_state
// SCISSOR_RECT: 2 dwords
namespace scissor_rect {
  inline constexpr uint32_t kDwords = 2;   // 0: variable
  inline constexpr Field kScissorRectangleXMin{0, 0, 16};   // uint
  inline constexpr Field kScissorRectangleYMin{0, 16, 16};   // uint
  inline constexpr Field kScissorRectangleXMax{1, 0, 16};   // uint
  inline constexpr Field kScissorRectangleYMax{1, 16, 16};   // uint
}  // namespace scissor_rect
// SF_OUTPUT_ATTRIBUTE_DETAIL: 1 dwords
namespace sf_output_attribute_detail {
  inline constexpr uint32_t kDwords = 1;   // 0: variable
  inline constexpr Field kSourceAttribute{0, 0, 5};   // uint
  inline constexpr Field kSwizzleSelect{0, 6, 2};   // uint
  inline constexpr uint32_t kSwizzleSelect_Inputattr = 0;
  inline constexpr uint32_t kSwizzleSelect_InputattrFacing = 1;
  inline constexpr uint32_t kSwizzleSelect_InputattrW = 2;
  inline constexpr uint32_t kSwizzleSelect_InputattrFacingW = 3;
  inline constexpr Field kConstantSource{0, 9, 2};   // uint
  inline constexpr uint32_t kConstantSource_Const0000 = 0;
  inline constexpr uint32_t kConstantSource_Const0001Float = 1;
  inline constexpr uint32_t kConstantSource_Const1111Float = 2;
  inline constexpr uint32_t kConstantSource_PrimId = 3;
  inline constexpr Field kSwizzleControlMode{0, 11, 1};   // uint
  inline constexpr Field kComponentOverrideX{0, 12, 1};   // bool
  inline constexpr Field kComponentOverrideY{0, 13, 1};   // bool
  inline constexpr Field kComponentOverrideZ{0, 14, 1};   // bool
  inline constexpr Field kComponentOverrideW{0, 15, 1};   // bool
}  // namespace sf_output_attribute_detail
// SF_VIEWPORT: 8 dwords
namespace sf_viewport {
  inline constexpr uint32_t kDwords = 8;   // 0: variable
  inline constexpr Field kViewportMatrixElementM00{0, 0, 32};   // float
  inline constexpr Field kViewportMatrixElementM11{1, 0, 32};   // float
  inline constexpr Field kViewportMatrixElementM22{2, 0, 32};   // float
  inline constexpr uint32_t kViewportMatrixElementM22_ExcludesDword01 = 0;
  inline constexpr Field kViewportMatrixElementM30{3, 0, 32};   // float
  inline constexpr Field kViewportMatrixElementM31{4, 0, 32};   // float
  inline constexpr Field kViewportMatrixElementM32{5, 0, 32};   // float
}  // namespace sf_viewport
// VERTEX_BUFFER_STATE: 4 dwords
namespace vertex_buffer_state {
  inline constexpr uint32_t kDwords = 4;   // 0: variable
  inline constexpr Field kBufferPitch{0, 0, 12};   // uint
  inline constexpr Field kVertexFetchInvalidate{0, 12, 1};   // bool
  inline constexpr Field kNullVertexBuffer{0, 13, 1};   // bool
  inline constexpr Field kMocs{0, 16, 4};   // uint
  inline constexpr Field kBufferAccessType{0, 20, 1};   // uint
  inline constexpr uint32_t kBufferAccessType_Vertexdata = 0;
  inline constexpr uint32_t kBufferAccessType_Instancedata = 1;
  inline constexpr Field kVertexBufferIndex{0, 26, 6};   // uint
  inline constexpr Field kBufferStartingAddress{1, 0, 32};   // address
  inline constexpr Field kEndAddress{2, 0, 32};   // address
  inline constexpr Field kInstanceDataStepRate{3, 0, 32};   // uint
}  // namespace vertex_buffer_state
// VERTEX_ELEMENT_STATE: 2 dwords
namespace vertex_element_state {
  inline constexpr uint32_t kDwords = 2;   // 0: variable
  inline constexpr Field kSourceElementOffset{0, 0, 12};   // uint
  inline constexpr Field kEdgeFlagEnable{0, 15, 1};   // bool
  inline constexpr Field kSourceElementFormat{0, 16, 9};   // uint
  inline constexpr Field kValid{0, 25, 1};   // bool
  inline constexpr Field kVertexBufferIndex{0, 26, 6};   // uint
  inline constexpr Field kComponent3Control{1, 16, 3};   // 3D_Vertex_Component_Control
  inline constexpr Field kComponent2Control{1, 20, 3};   // 3D_Vertex_Component_Control
  inline constexpr Field kComponent1Control{1, 24, 3};   // 3D_Vertex_Component_Control
  inline constexpr Field kComponent0Control{1, 28, 3};   // 3D_Vertex_Component_Control
}  // namespace vertex_element_state

// ---- registers the description files model bit by bit
namespace reg_bcs_fault_reg {
  inline constexpr uint32_t kOffset = 0x4294;
  inline constexpr Field kValidBit{0, 0, 1};   // bool
  inline constexpr Field kFaultType{0, 1, 2};   // uint
  inline constexpr uint32_t kFaultType_PageFault = 0;
  inline constexpr uint32_t kFaultType_InvalidPdFault = 1;
  inline constexpr uint32_t kFaultType_UnloadedPdFault = 2;
  inline constexpr uint32_t kFaultType_InvalidAndUnloadedPdFault = 3;
  inline constexpr Field kSrcidOfFault{0, 3, 8};   // uint
  inline constexpr Field kGttsel{0, 11, 1};   // uint
  inline constexpr uint32_t kGttsel_Ppgtt = 0;
  inline constexpr uint32_t kGttsel_Ggtt = 1;
  inline constexpr Field kVirtualAddressOfFault{0, 12, 20};   // address
}  // namespace reg_bcs_fault_reg
namespace reg_bcs_instdone {
  inline constexpr uint32_t kOffset = 0x2206C;
  inline constexpr Field kRingEnable{0, 0, 1};   // bool
  inline constexpr Field kBlitterIdle{0, 1, 1};   // bool
  inline constexpr Field kGabIdle{0, 2, 1};   // bool
  inline constexpr Field kBcsDone{0, 3, 1};   // bool
}  // namespace reg_bcs_instdone
namespace reg_bcs_ring_buffer_ctl {
  inline constexpr uint32_t kOffset = 0x2203C;
  inline constexpr Field kRingBufferEnable{0, 0, 1};   // bool
  inline constexpr Field kAutomaticReportHeadPointer{0, 1, 2};   // uint
  inline constexpr uint32_t kAutomaticReportHeadPointer_MiAutoreportOff = 0;
  inline constexpr uint32_t kAutomaticReportHeadPointer_MiAutoreport64kb = 1;
  inline constexpr uint32_t kAutomaticReportHeadPointer_MiAutoreport4kb = 2;
  inline constexpr uint32_t kAutomaticReportHeadPointer_MiAutoreport128kb = 3;
  inline constexpr Field kDisableRegisterAccesses{0, 8, 1};   // bool
  inline constexpr Field kSemaphoreWait{0, 10, 1};   // bool
  inline constexpr Field kRbwait{0, 11, 1};   // bool
  inline constexpr Field kBufferLengthInPages1{0, 12, 9};   // uint
}  // namespace reg_bcs_ring_buffer_ctl
namespace reg_gfx_arb_error_rpt {
  inline constexpr uint32_t kOffset = 0x40A0;
  inline constexpr Field kTlbPageFaultError{0, 0, 1};   // bool
  inline constexpr Field kContextPageFaultError{0, 1, 1};   // bool
  inline constexpr Field kInvalidPageDirectoryEntryError{0, 2, 1};   // bool
  inline constexpr Field kHardwareStatusPageFaultError{0, 3, 1};   // bool
  inline constexpr Field kTlbPageVtdTranslationError{0, 4, 1};   // bool
  inline constexpr Field kContextPageVtdTranslationError{0, 5, 1};   // bool
  inline constexpr Field kPageDirectoryEntryVtdTranslationError{0, 6, 1};   // bool
  inline constexpr Field kHardwareStatusPageVtdTranslationError{0, 7, 1};   // bool
  inline constexpr Field kUnloadedPdError{0, 8, 1};   // bool
}  // namespace reg_gfx_arb_error_rpt
namespace reg_instdone_1 {
  inline constexpr uint32_t kOffset = 0x206C;
  inline constexpr Field kPrb0RingEnable{0, 0, 1};   // bool
  inline constexpr Field kAvsDone{0, 1, 1};   // bool
  inline constexpr Field kHizDone{0, 2, 1};   // bool
  inline constexpr Field kGwDone{0, 3, 1};   // bool
  inline constexpr Field kTsDone{0, 4, 1};   // bool
  inline constexpr Field kTdDone{0, 6, 1};   // bool
  inline constexpr Field kVfeDone{0, 7, 1};   // bool
  inline constexpr Field kIefDone{0, 8, 1};   // bool
  inline constexpr Field kVscDone{0, 9, 1};   // bool
  inline constexpr Field kIsc23Done{0, 10, 1};   // bool
  inline constexpr Field kIsc10Done{0, 11, 1};   // bool
  inline constexpr Field kIc0Done{0, 12, 1};   // bool
  inline constexpr Field kIc1Done{0, 13, 1};   // bool
  inline constexpr Field kIc2Done{0, 14, 1};   // bool
  inline constexpr Field kIc3Done{0, 15, 1};   // bool
  inline constexpr Field kEu00Done{0, 16, 1};   // bool
  inline constexpr Field kEu01Done{0, 17, 1};   // bool
  inline constexpr Field kEu02Done{0, 18, 1};   // bool
  inline constexpr Field kMa0Done{0, 19, 1};   // bool
  inline constexpr Field kEu10Done{0, 20, 1};   // bool
  inline constexpr Field kEu11Done{0, 21, 1};   // bool
  inline constexpr Field kEu12Done{0, 22, 1};   // bool
  inline constexpr Field kMa1Done{0, 23, 1};   // bool
  inline constexpr Field kEu20Done{0, 24, 1};   // bool
  inline constexpr Field kEu21Done{0, 25, 1};   // bool
  inline constexpr Field kEu22Done{0, 26, 1};   // bool
  inline constexpr Field kMa2Done{0, 27, 1};   // bool
  inline constexpr Field kEu30Done{0, 28, 1};   // bool
  inline constexpr Field kEu31Done{0, 29, 1};   // bool
  inline constexpr Field kEu32Done{0, 30, 1};   // bool
  inline constexpr Field kMa3Done{0, 31, 1};   // bool
}  // namespace reg_instdone_1
namespace reg_instdone_2 {
  inline constexpr uint32_t kOffset = 0x207C;
  inline constexpr Field kVfDone{0, 0, 1};   // bool
  inline constexpr Field kVs0Done{0, 1, 1};   // bool
  inline constexpr Field kGsDone{0, 2, 1};   // bool
  inline constexpr Field kClDone{0, 3, 1};   // bool
  inline constexpr Field kSfDone{0, 4, 1};   // bool
  inline constexpr Field kVmeDone{0, 5, 1};   // bool
  inline constexpr Field kPlDone{0, 6, 1};   // bool
  inline constexpr Field kSoDone{0, 7, 1};   // bool
  inline constexpr Field kSiDone{0, 8, 1};   // bool
  inline constexpr Field kDgDone{0, 9, 1};   // bool
  inline constexpr Field kFtDone{0, 10, 1};   // bool
  inline constexpr Field kDmDone{0, 11, 1};   // bool
  inline constexpr Field kScDone{0, 12, 1};   // bool
  inline constexpr Field kFlDone{0, 13, 1};   // bool
  inline constexpr Field kQcDone{0, 14, 1};   // bool
  inline constexpr Field kSvsmDone{0, 15, 1};   // bool
  inline constexpr Field kWmfeDone{0, 16, 1};   // bool
  inline constexpr Field kIzDone{0, 17, 1};   // bool
  inline constexpr Field kPsdDone{0, 18, 1};   // bool
  inline constexpr Field kDapDone{0, 19, 1};   // bool
  inline constexpr Field kRczDone{0, 20, 1};   // bool
  inline constexpr Field kVdiDone{0, 21, 1};   // bool
  inline constexpr Field kRcpbeDone{0, 22, 1};   // bool
  inline constexpr Field kRcpfeDone{0, 23, 1};   // bool
  inline constexpr Field kMtDone{0, 24, 1};   // bool
  inline constexpr Field kIscDone{0, 25, 1};   // bool
  inline constexpr Field kSvgDone{0, 26, 1};   // bool
  inline constexpr Field kRccDone{0, 27, 1};   // bool
  inline constexpr Field kSvrwDone{0, 28, 1};   // bool
  inline constexpr Field kWmbeDone{0, 29, 1};   // bool
  inline constexpr Field kCsDone{0, 30, 1};   // bool
  inline constexpr Field kGamDone{0, 31, 1};   // bool
}  // namespace reg_instdone_2
namespace reg_instpm {
  inline constexpr uint32_t kOffset = 0x20C0;
  inline constexpr Field kX3dStateInstructionDisable{0, 1, 1};   // bool
  inline constexpr Field kX3dRenderingInstructionDisable{0, 2, 1};   // bool
  inline constexpr Field kMediaInstructionDisable{0, 3, 1};   // bool
  inline constexpr Field kConstantBufferAddressOffsetDisable{0, 6, 1};   // bool
  inline constexpr Field kX3dStateInstructionDisableMask{0, 17, 1};   // bool
  inline constexpr Field kX3dRenderingInstructionDisableMask{0, 18, 1};   // bool
  inline constexpr Field kMediaInstructionDisableMask{0, 19, 1};   // bool
  inline constexpr Field kConstantBufferAddressOffsetDisableMask{0, 22, 1};   // bool
}  // namespace reg_instpm
namespace reg_rcs_fault_reg {
  inline constexpr uint32_t kOffset = 0x4094;
  inline constexpr Field kValidBit{0, 0, 1};   // bool
  inline constexpr Field kFaultType{0, 1, 2};   // uint
  inline constexpr uint32_t kFaultType_PageFault = 0;
  inline constexpr uint32_t kFaultType_InvalidPdFault = 1;
  inline constexpr uint32_t kFaultType_UnloadedPdFault = 2;
  inline constexpr uint32_t kFaultType_InvalidAndUnloadedPdFault = 3;
  inline constexpr Field kSrcidOfFault{0, 3, 8};   // uint
  inline constexpr Field kGttsel{0, 11, 1};   // uint
  inline constexpr uint32_t kGttsel_Ppgtt = 0;
  inline constexpr uint32_t kGttsel_Ggtt = 1;
  inline constexpr Field kVirtualAddressOfFault{0, 12, 20};   // address
}  // namespace reg_rcs_fault_reg
namespace reg_rcs_ring_buffer_ctl {
  inline constexpr uint32_t kOffset = 0x203C;
  inline constexpr Field kRingBufferEnable{0, 0, 1};   // bool
  inline constexpr Field kAutomaticReportHeadPointer{0, 1, 2};   // uint
  inline constexpr uint32_t kAutomaticReportHeadPointer_MiAutoreportOff = 0;
  inline constexpr uint32_t kAutomaticReportHeadPointer_MiAutoreport64kbmiAutoreport4kb = 1;
  inline constexpr uint32_t kAutomaticReportHeadPointer_MiAutoreport128kb = 3;
  inline constexpr Field kSemaphoreWait{0, 10, 1};   // bool
  inline constexpr Field kRbwait{0, 11, 1};   // bool
  inline constexpr Field kBufferLengthInPages1{0, 12, 9};   // uint
}  // namespace reg_rcs_ring_buffer_ctl
namespace reg_rpstat1 {
  inline constexpr uint32_t kOffset = 0xA01C;
  inline constexpr Field kPreviousGtFrequency{0, 0, 7};   // uint
  inline constexpr Field kCurrentGtFrequency{0, 7, 8};   // uint
}  // namespace reg_rpstat1
namespace reg_vcs_fault_reg {
  inline constexpr uint32_t kOffset = 0x4194;
  inline constexpr Field kValidBit{0, 0, 1};   // bool
  inline constexpr Field kFaultType{0, 1, 2};   // uint
  inline constexpr uint32_t kFaultType_PageFault = 0;
  inline constexpr uint32_t kFaultType_InvalidPdFault = 1;
  inline constexpr uint32_t kFaultType_UnloadedPdFault = 2;
  inline constexpr uint32_t kFaultType_InvalidAndUnloadedPdFault = 3;
  inline constexpr Field kSrcidOfFault{0, 3, 8};   // uint
  inline constexpr Field kGttsel{0, 11, 1};   // uint
  inline constexpr uint32_t kGttsel_Ppgtt = 0;
  inline constexpr uint32_t kGttsel_Ggtt = 1;
  inline constexpr Field kVirtualAddressOfFault{0, 12, 20};   // address
}  // namespace reg_vcs_fault_reg
namespace reg_vcs_instdone {
  inline constexpr uint32_t kOffset = 0x1206C;
  inline constexpr Field kRingEnable{0, 0, 1};   // bool
  inline constexpr Field kUsbDone{0, 1, 1};   // bool
  inline constexpr Field kQrcDone{0, 2, 1};   // bool
  inline constexpr Field kSecDone{0, 3, 1};   // bool
  inline constexpr Field kMpcDone{0, 4, 1};   // bool
  inline constexpr Field kVftDone{0, 5, 1};   // bool
  inline constexpr Field kBspDone{0, 6, 1};   // bool
  inline constexpr Field kVlfDone{0, 7, 1};   // bool
  inline constexpr Field kVopDone{0, 8, 1};   // bool
  inline constexpr Field kVmcDone{0, 9, 1};   // bool
  inline constexpr Field kVipDone{0, 10, 1};   // bool
  inline constexpr Field kVitDone{0, 11, 1};   // bool
  inline constexpr Field kVdsDone{0, 12, 1};   // bool
  inline constexpr Field kVmxDone{0, 13, 1};   // bool
  inline constexpr Field kVcpDone{0, 14, 1};   // bool
  inline constexpr Field kVcdDone{0, 15, 1};   // bool
  inline constexpr Field kVadDone{0, 16, 1};   // bool
  inline constexpr Field kVmdDone{0, 17, 1};   // bool
  inline constexpr Field kVisDone{0, 18, 1};   // bool
  inline constexpr Field kVacDone{0, 19, 1};   // bool
  inline constexpr Field kVamDone{0, 20, 1};   // bool
  inline constexpr Field kJpgDone{0, 21, 1};   // bool
  inline constexpr Field kVbpDone{0, 22, 1};   // bool
  inline constexpr Field kVhrDone{0, 23, 1};   // bool
  inline constexpr Field kVciDone{0, 24, 1};   // bool
  inline constexpr Field kVcrDone{0, 25, 1};   // bool
  inline constexpr Field kVinDone{0, 26, 1};   // bool
  inline constexpr Field kVprDone{0, 27, 1};   // bool
  inline constexpr Field kVtqDone{0, 28, 1};   // bool
  inline constexpr Field kVcsDone{0, 30, 1};   // bool
  inline constexpr Field kGacDone{0, 31, 1};   // bool
}  // namespace reg_vcs_instdone
namespace reg_vcs_ring_buffer_ctl {
  inline constexpr uint32_t kOffset = 0x1203C;
  inline constexpr Field kRingBufferEnable{0, 0, 1};   // bool
  inline constexpr Field kAutomaticReportHeadPointer{0, 1, 2};   // uint
  inline constexpr uint32_t kAutomaticReportHeadPointer_MiAutoreportOff = 0;
  inline constexpr uint32_t kAutomaticReportHeadPointer_MiAutoreport64kb = 1;
  inline constexpr uint32_t kAutomaticReportHeadPointer_MiAutoreport4kb = 2;
  inline constexpr uint32_t kAutomaticReportHeadPointer_MiAutoreport128kb = 3;
  inline constexpr Field kDisableRegisterAccesses{0, 8, 1};   // bool
  inline constexpr Field kSemaphoreWait{0, 10, 1};   // bool
  inline constexpr Field kRbwait{0, 11, 1};   // bool
  inline constexpr Field kBufferLengthInPages1{0, 12, 9};   // uint
}  // namespace reg_vcs_ring_buffer_ctl

// Alternative views of the same bits (the structure stores one of them):
//   COLOR_CALC_STATE.Alpha Reference Value As UNORM8 / Alpha Reference Value As FLOAT32

}  // namespace hardware::intel_gen6::state
