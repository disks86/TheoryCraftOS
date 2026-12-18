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

// The slice of the virgl command protocol (virglrenderer's virgl_protocol.h /
// virgl_hw.h, which in turn follow Gallium's state model) that VirglDevice uses.
#pragma once
#include <stdint.h>
#include "Graphics/GraphicsTypes.hpp"

namespace graphics::virgl {

enum Command : uint32_t {
  kCreateObject = 1,
  kBindObject,
  kDestroyObject,
  kSetViewportState,
  kSetFramebufferState,
  kSetVertexBuffers,
  kClear,
  kDrawVbo,
  kResourceInlineWrite,
  kSetSamplerViews,
  kSetIndexBuffer,
  kSetConstantBuffer,
  kSetStencilRef,
  kSetBlendColor,
  kSetScissorState,
  kBlit = 16,
  kSetStreamoutTargets = 25,
  kSetUniformBuffer = 27,   // shader type, index, offset, length, resource (0: none) - a uniform buffer of a stage; index 0 is SET_CONSTANT_BUFFER's
  kBindSamplerStates = 18,
  kBeginQuery = 19,
  kEndQuery = 20,
  kGetQueryResult = 21,
  kBindShader = 31,
  kSetShaderBuffers = 34,
  kSetShaderImages = 35,
  kMemoryBarrier = 36,
  kLaunchGrid = 37,
};

enum ObjectType : uint32_t {
  kObjectBlend = 1,
  kObjectRasterizer,
  kObjectDsa,
  kObjectShader,
  kObjectVertexElements,
  kObjectSamplerView,
  kObjectSamplerState,
  kObjectSurface,
  kObjectQuery,
  kObjectStreamoutTarget,
};

constexpr uint32_t header(uint32_t command, uint32_t object, uint32_t length_dwords) {
  return command | (object << 8) | (length_dwords << 16);
}

// Formats (VIRGL_FORMAT_*).
constexpr uint32_t kFormatB8G8R8A8Unorm = 1;
constexpr uint32_t kFormatZ32Float = 18;
constexpr uint32_t kFormatX32S8X24Uint = 138;   // (the stencil plane of a Z32_FLOAT_S8X24_UINT image, read as a texture: VIRGL_FORMAT_X32_S8X24_UINT)
constexpr uint32_t kFormatZ32FloatS8X24Uint = 126;   // (a depth image with a stencil plane; 19, the number the name Z24_UNORM_S8_UINT suggests, makes virglrenderer lose the context)
constexpr uint32_t kFormatR8Unorm = 64;
constexpr uint32_t kFormatR32Float = 28;
constexpr uint32_t kFormatR32G32Float = 29;
constexpr uint32_t kFormatR32G32B32Float = 30;
constexpr uint32_t kFormatR32G32B32A32Float = 31;
constexpr uint32_t kFormatR16G16B16A16Float = 94;
constexpr uint32_t kFormatR16G16B16A16Unorm = 51;   // (VIRGL_FORMAT_*, the numbering of Gallium's pipe_format)
constexpr uint32_t kFormatB8G8R8A8Srgb = 100;
constexpr uint32_t kFormatR32G32B32A32Uint = 196;
constexpr uint32_t kFormatR32G32B32A32Sint = 200;
constexpr uint32_t kFormatR16G16B16A16Uint = 188;
constexpr uint32_t kFormatR16G16B16A16Sint = 192;
constexpr uint32_t kFormatR8G8B8A8Uint = 180;
constexpr uint32_t kFormatR16G16B16A16Snorm = 59;
constexpr uint32_t kFormatR10G10B10A2Unorm = 8;
constexpr uint32_t kFormatR8G8B8A8Unorm = 67;
constexpr uint32_t kFormatR32Uint = 193, kFormatR32Sint = 197;   // (kFormatR32Float is 28)
constexpr uint32_t kImageAccessReadWrite = 3;   // (PIPE_IMAGE_ACCESS_READ | WRITE: SET_SHADER_IMAGES)
// The S3TC formats (virglrenderer's virgl_hw.h): BC1 is DXT1 with its one-bit alpha, BC2 DXT3, BC3 DXT5.
constexpr uint32_t kFormatDxt1Rgba = 106;
constexpr uint32_t kFormatDxt3Rgba = 107;
constexpr uint32_t kFormatDxt5Rgba = 108;
constexpr uint32_t kFormatDxt1Srgba = 110;
constexpr uint32_t kFormatDxt3Srgba = 111;
constexpr uint32_t kFormatDxt5Srgba = 112;
// The host's format of each graphics::Format numbered from 64 (virglrenderer's virgl_hw.h: Gallium's pipe_format numbers, whose memory layouts are Direct3D's; 0: none).
constexpr uint32_t extra_format(Format f) {
  switch (f) {
    case Format::R8Unorm: return 64;
    case Format::R8G8Unorm: return 65;
    case Format::A8Unorm: return 10;
    case Format::B5G6R5Unorm: return 7;
    case Format::B5G5R5A1Unorm: return 5;
    case Format::B4G4R4A4Unorm: return 6;
    case Format::R8Snorm: return 74;
    case Format::R8Uint: return 177;
    case Format::R8Sint: return 181;
    case Format::R8G8Snorm: return 75;
    case Format::R8G8Uint: return 178;
    case Format::R8G8Sint: return 182;
    case Format::R8G8B8A8Snorm: return 77;
    case Format::R8G8B8A8Sint: return 184;
    case Format::R16Unorm: return 48;
    case Format::R16Snorm: return 56;
    case Format::R16Uint: return 185;
    case Format::R16Sint: return 189;
    case Format::R16Float: return 91;
    case Format::R16G16Unorm: return 49;
    case Format::R16G16Snorm: return 57;
    case Format::R16G16Uint: return 186;
    case Format::R16G16Sint: return 190;
    case Format::R16G16Float: return 92;
    case Format::R32G32Uint: return 194;
    case Format::R32G32Sint: return 198;
    case Format::R32G32Float: return 29;
    case Format::R32G32B32Uint: return 195;
    case Format::R32G32B32Sint: return 199;
    case Format::R32G32B32Float: return 30;
    case Format::R11G11B10Float: return 124;
    case Format::R9G9B9E5Float: return 125;
    case Format::R10G10B10A2Uint: return 253;
    case Format::Bc4Unorm: return 113;   // (RGTC1)
    case Format::Bc4Snorm: return 114;
    case Format::Bc5Unorm: return 115;   // (RGTC2)
    case Format::Bc5Snorm: return 116;
    case Format::Bc6hSfloat: return 257;   // (BPTC_RGB_FLOAT)
    case Format::Bc6hUfloat: return 258;   // (BPTC_RGB_UFLOAT)
    case Format::Bc7Unorm: return 255;   // (BPTC_RGBA_UNORM)
    case Format::Bc7Srgb: return 256;    // (BPTC_SRGBA)
    default: return 0;
  }
}

// Resource bind flags (VIRGL_BIND_*).
constexpr uint32_t kBindDepthStencil = 1u << 0;
constexpr uint32_t kBindRenderTarget = 1u << 1;
constexpr uint32_t kBindSamplerView = 1u << 3;
constexpr uint32_t kBindVertexBuffer = 1u << 4;
constexpr uint32_t kBindIndexBuffer = 1u << 5;
constexpr uint32_t kBindConstantBuffer = 1u << 6;   // a uniform buffer (SET_UNIFORM_BUFFER)
constexpr uint32_t kBindCustom = 1u << 17;   // a buffer kept in the host's system memory: where query results are written (read back with a transfer)
constexpr uint32_t kBindScanout = 1u << 18;

// Gallium enums.
constexpr uint32_t kQueryOcclusionCounter = 0;   // PIPE_QUERY_OCCLUSION_COUNTER
constexpr uint32_t kQueryOcclusionPredicate = 1;   // PIPE_QUERY_OCCLUSION_PREDICATE
constexpr uint32_t kQueryTimestamp = 2, kQueryPrimitivesGenerated = 5, kQueryPrimitivesEmitted = 6;   // (PIPE_QUERY_*; the generated and emitted ones take the output stream as the index in the upper half)
constexpr uint32_t kQueryPipelineStatistics = 10;  // PIPE_QUERY_PIPELINE_STATISTICS (the enum of virglrenderer's p_defines.h: occlusion counter 0, predicate 1, timestamp 2, disjoint 3, time elapsed 4, primitives generated 5, emitted 6, SO statistics 7, SO overflow 8, GPU finished 9, pipeline statistics 10): the statistic is the query index, in the upper half of the word (PIPE_STAT_QUERY_*: IA_VERTICES 0, IA_PRIMITIVES 1, VS_INVOCATIONS 2, PS_INVOCATIONS 7)
constexpr uint32_t kQueryStateDone = 1;         // virgl_host_query_state::query_state once the host wrote the result (state, size, 64-bit result: 16 bytes)
constexpr uint32_t kTargetBuffer = 0;
constexpr uint32_t kTargetTexture2d = 2, kTargetTexture3d = 3, kTargetTextureCube = 4, kTargetTexture2dArray = 7, kTargetTextureCubeArray = 8;   // (PIPE_TEXTURE_*; a sampler view's target is bits 24-31 of its format word, 0 the resource's own)
constexpr uint32_t kShaderTessControl = 3, kShaderTessEval = 4;   // (PIPE_SHADER_TESS_CTRL, TESS_EVAL)
constexpr uint32_t kPrimPatches = 14;   // (PIPE_PRIM_PATCHES; the draw command then has two more words, the control points of a patch and the draw id)
constexpr uint32_t kShaderGeometry = 2;   // (PIPE_SHADER_GEOMETRY)
constexpr uint32_t kShaderCompute = 5;   // (PIPE_SHADER_COMPUTE)
constexpr uint32_t kBindStreamOutput = 1u << 11;   // a buffer the stream output of a geometry shader is written to
constexpr uint32_t kBindShaderBuffer = 1u << 14;   // a buffer compute shaders read and write
constexpr uint32_t kShaderVertex = 0;
constexpr uint32_t kShaderFragment = 1;
constexpr uint32_t kPrimPoints = 0, kPrimLines = 1, kPrimTriangles = 4, kPrimLinesAdjacency = 10, kPrimTrianglesAdjacency = 12;
constexpr uint32_t kFuncLess = 1, kFuncLequal = 3, kFuncAlways = 7;
constexpr uint32_t kBlendAdd = 0;   // (PIPE_BLEND_ADD, SUBTRACT, REVERSE_SUBTRACT, MIN, MAX: 0 .. 4, as BlendOp)
constexpr uint32_t kBlendFactors[] = {0x11, 1, 2, 0x12, 3, 0x13, 5, 0x15, 4, 0x14, 6, 7, 0x17, 8, 0x18, 9, 0x19, 0x0A, 0x1A};   // by BlendFactor: ZERO ONE SRC_COLOR INV_SRC_COLOR SRC_ALPHA INV_SRC_ALPHA DST_COLOR INV_DST_COLOR DST_ALPHA INV_DST_ALPHA SRC_ALPHA_SATURATE CONST_COLOR INV_CONST_COLOR CONST_ALPHA INV_CONST_ALPHA SRC1_COLOR INV_SRC1_COLOR SRC1_ALPHA INV_SRC1_ALPHA
// PIPE_LOGICOP_* by graphics::LogicOp (Direct3D's order: CLEAR SET COPY COPY_INVERTED NOOP INVERT AND NAND OR NOR XOR EQUIV AND_REVERSE AND_INVERTED OR_REVERSE OR_INVERTED)
constexpr uint32_t kLogicOps[] = {0, 15, 12, 3, 10, 5, 8, 7, 14, 1, 6, 9, 4, 2, 13, 11};
constexpr uint32_t kPolygonFill = 0, kPolygonLine = 1, kPolygonPoint = 2;   // (PIPE_POLYGON_MODE_FILL, _LINE, _POINT: FillMode's numbers)
constexpr uint32_t kStencilOps[] = {0, 1, 2, 3, 4, 7, 5, 6};   // by StencilOp (Keep Zero Replace IncrementClamp DecrementClamp Invert IncrementWrap DecrementWrap): PIPE_STENCIL_OP_*
constexpr uint32_t kBlendFactorOne = 1, kBlendFactorSrcAlpha = 3, kBlendFactorInvSrcAlpha = 0x13, kBlendFactorZero = 0x11;
constexpr uint32_t kClearDepth = 1u << 0, kClearStencil = 1u << 1, kClearColor0 = 1u << 2;
// Sampler state (the S0 dword of a sampler state object) and sampler view swizzle.
constexpr uint32_t kWrapRepeat = 0, kWrapClampToEdge = 2;
constexpr uint32_t kFilterNearest = 0, kFilterLinear = 1;
constexpr uint32_t kMipFilterNone = 2;
constexpr uint32_t kSwizzleRgba = 0 | (1u << 3) | (2u << 6) | (3u << 9);
// (PIPE_SWIZZLE_*: X 0, Y 1, Z 2, W 3, 0 4, 1 5) A depth view's: (depth, 0, 0, 1); a stencil view's (the stencil is the host's red): (0, stencil, 0, 1).
constexpr uint32_t kSwizzleDepth = 0 | (4u << 3) | (4u << 6) | (5u << 9);
constexpr uint32_t kSwizzleStencil = 4 | (0u << 3) | (4u << 6) | (5u << 9);
constexpr uint32_t kFaceNone = 0, kFaceFront = 1, kFaceBack = 2;

}  // namespace graphics::virgl
