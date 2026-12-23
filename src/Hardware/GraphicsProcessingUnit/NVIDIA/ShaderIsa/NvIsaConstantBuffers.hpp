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

// The constant-buffer conventions of the drivers that feed NVIDIA shaders (docs/Hardware/Nvidia/ShaderIsa.md 11.5): where a compiler finds the
// values the driver puts in constant memory. The unit's back ends follow NVK's root descriptor table (buffer 0, or the eight 256-byte root
// buffers from index 24 on Turing graphics); the Gallium layouts are given for the family units that program a Gallium-style driver area.
// Every offset is in bytes. Functions with an index check it against the size of the array and give false beyond it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"

namespace hardware::nv_isa {

inline constexpr uint32_t kMaxConstantBufferBytes = 64 * 1024;
inline constexpr uint32_t kConstantBufferIndexBitsFermi = 4;    // 16 buffers on Fermi
inline constexpr uint32_t kConstantBufferIndexBitsKepler = 5;   // 32 from Kepler
inline constexpr uint32_t constant_buffer_count(const Generation& generation) {
  return generation.encoder == Encoder::Sm20 && generation.sm < 30 ? 1u << kConstantBufferIndexBitsFermi : 1u << kConstantBufferIndexBitsKepler;
}

// --- NVK root descriptor table (constant buffer 0, 0x800 bytes) -----------------------------------------------------------------------------
namespace nvk_root {
inline constexpr uint32_t kBuffer = 0;
inline constexpr uint32_t kBytes = 0x800;
inline constexpr uint32_t kBaseVertex = 0x000, kBaseInstance = 0x004;           // draw
inline constexpr uint32_t kBaseWorkgroup = 0x000, kGroupCount = 0x00c;          // compute: x, y, z each
inline constexpr uint32_t kMeshGroupCount = 0x008;                              // mesh/task: x, y, z
inline constexpr uint32_t kDrawIndex = 0x014, kViewIndex = 0x018;
inline constexpr uint32_t kSampleLocations = 0x01c;   // 8 bytes: one per sample, x in bits 3:0, y in 7:4 (1/16 pixel)
inline constexpr uint32_t kSampleMasks = 0x024;       // 16 bytes: a 16-bit pass mask per sample
inline constexpr uint32_t kDescriptorSets = 0x038, kDescriptorSetCount = 32, kDescriptorSetStride = 16;   // {u64 base, u32 size, u32 0}
inline constexpr uint32_t kSetDynamicBufferStart = 0x238;   // one byte per set
inline constexpr uint32_t kPrintfBuffer = 0x258;            // 64-bit address
inline constexpr uint32_t kDynamicBuffers = 0x300, kDynamicBufferCount = 64, kDynamicBufferWords = 4;   // component-major
inline constexpr uint32_t kPushConstants = 0x700, kPushConstantBytes = 256;
inline constexpr uint32_t kPrintfBufferBytes = 0x40000;

[[nodiscard]] inline constexpr bool descriptor_set(uint32_t set, uint32_t* offset) {
  if (set >= kDescriptorSetCount) [[unlikely]] return false;
  *offset = kDescriptorSets + set * kDescriptorSetStride;
  return true;
}
[[nodiscard]] inline constexpr bool set_dynamic_buffer_start(uint32_t set, uint32_t* offset) {
  if (set >= kDescriptorSetCount) [[unlikely]] return false;
  *offset = kSetDynamicBufferStart + set;
  return true;
}
// Word `word` (0-3) of dynamic buffer `buffer`: stored component-major, so all buffers' word 0 come first.
[[nodiscard]] inline constexpr bool dynamic_buffer_word(uint32_t buffer, uint32_t word, uint32_t* offset) {
  if (buffer >= kDynamicBufferCount || word >= kDynamicBufferWords) [[unlikely]] return false;
  *offset = kDynamicBuffers + (word * kDynamicBufferCount + buffer) * 4;
  return true;
}
[[nodiscard]] inline constexpr bool push_constant(uint32_t byte, uint32_t* offset) {
  if (byte >= kPushConstantBytes) [[unlikely]] return false;
  *offset = kPushConstants + byte;
  return true;
}

// Turing and later graphics shaders see the root table as eight 256-byte buffers from index 24.
inline constexpr uint32_t kTuringRootBuffer = 24, kTuringRootBuffers = 8, kTuringRootBufferBytes = 256;
struct ConstantLocation {
  uint32_t buffer = 0;
  uint32_t offset = 0;
};
// Where a root-table offset is read from by a program of `generation` (graphics or not).
[[nodiscard]] inline constexpr bool locate(const Generation& generation, bool graphics, uint32_t root_offset, ConstantLocation* out) {
  if (root_offset >= kBytes) [[unlikely]] return false;
  if (graphics && generation.sm >= 75) {
    out->buffer = kTuringRootBuffer + root_offset / kTuringRootBufferBytes;
    out->offset = root_offset % kTuringRootBufferBytes;
  } else {
    out->buffer = kBuffer;
    out->offset = root_offset;
  }
  return true;
}
}  // namespace nvk_root

// --- Gallium nvc0 driver buffer (codegen) -----------------------------------------------------------------------------------------------------
namespace gallium_nvc0 {
inline constexpr uint32_t kDriverSlot = 15, kDriverSlotComputeKepler = 7;   // compute shaders on GK104 (0xe4) and later
inline constexpr uint32_t kTextureHandles = 0x020, kTextureHandleCount = 40;   // Kepler and later
inline constexpr uint32_t kSampleOffsets = 0x0c0;
inline constexpr uint32_t kGridInfo = 0x100, kFramebufferFetchHandle = 0x100;
inline constexpr uint32_t kUserClipPlanes = 0x120, kComputeUboInfo = 0x120, kComputeUboStride = 16;
inline constexpr uint32_t kSamplePositions = 0x1a0, kDrawParameters = 0x1a0;
inline constexpr uint32_t kBufferInfo = 0x2a0, kBufferInfoStride = 16, kBufferCount = (0x4a0 - 0x2a0) / 16;
inline constexpr uint32_t kSurfaceInfo = 0x4a0, kSurfaceInfoStride = 64, kSurfaceCount = (0x6a0 - 0x4a0) / 64;
inline constexpr uint32_t kPerformanceMonitor = 0x6a0;
inline constexpr uint32_t kBindlessImageInfo = 0x6b0, kBindlessImageStride = 64;
inline constexpr uint32_t kStages = 6, kStageBytes = 1u << 16;
inline constexpr uint32_t kVertexRunout = 12u << 16;

inline constexpr uint32_t driver_slot(const Generation& generation, bool compute) {
  return compute && generation.chipset >= 0xe4 ? kDriverSlotComputeKepler : kDriverSlot;
}
[[nodiscard]] inline constexpr bool texture_handle(const Generation& generation, uint32_t index, uint32_t* offset) {
  if (generation.chipset < 0xe4 || index >= kTextureHandleCount) [[unlikely]] return false;   // Fermi binds textures by slot
  *offset = kTextureHandles + index * 4;
  return true;
}
[[nodiscard]] inline constexpr bool buffer_info(uint32_t index, uint32_t* offset) {
  if (index >= kBufferCount) [[unlikely]] return false;
  *offset = kBufferInfo + index * kBufferInfoStride;
  return true;
}
[[nodiscard]] inline constexpr bool surface_info(uint32_t index, uint32_t* offset) {
  if (index >= kSurfaceCount) [[unlikely]] return false;
  *offset = kSurfaceInfo + index * kSurfaceInfoStride;
  return true;
}
// The bindless image table runs to the end of the stage's 64 KiB auxiliary area.
[[nodiscard]] inline constexpr bool bindless_image_info(const Generation& generation, uint32_t index, uint32_t* offset) {
  if (generation.chipset < 0xe4 || index >= (kStageBytes - kBindlessImageInfo) / kBindlessImageStride) [[unlikely]] return false;
  *offset = kBindlessImageInfo + index * kBindlessImageStride;
  return true;
}
// Offsets in the driver's constant area: user buffers at s << 16, auxiliary data at (6 + s) << 16.
[[nodiscard]] inline constexpr bool user_constants(uint32_t stage, uint32_t* offset) {
  if (stage >= kStages) [[unlikely]] return false;
  *offset = stage << 16;
  return true;
}
[[nodiscard]] inline constexpr bool auxiliary_constants(uint32_t stage, uint32_t* offset) {
  if (stage >= kStages) [[unlikely]] return false;
  *offset = (kStages + stage) << 16;
  return true;
}
}  // namespace gallium_nvc0

// --- Gallium nv50 (codegen): auxiliary buffer seen as c15[] --------------------------------------------------------------------------------
namespace gallium_nv50 {
inline constexpr uint32_t kSlotVertex = 123, kSlotGeometry = 124, kSlotFragment = 125, kSlotCompute = 126, kSlotAuxiliary = 127;
inline constexpr uint32_t kProgramBuffer = 15, kAuxiliaryBytes = 64 * 1024;
inline constexpr uint32_t kUserClipPlanes = 0x000, kMultisampleTextures = 0x080, kMultisampleInfo = 0x280, kSamplePositions = 0x380;
inline constexpr uint32_t kAlphaReference = 0x3c0, kBufferInfo = 0x3c4, kBufferInfoStride = 48, kBufferCount = (0x6c4 - 0x3c4) / 48;
inline constexpr uint32_t kMemoryBarrierScratch = 0x6c4;
inline constexpr uint32_t kComputeBarrierArea = kAuxiliaryBytes - 0x800;
inline constexpr uint32_t kVertexRunout = kAuxiliaryBytes - 16;
[[nodiscard]] inline constexpr bool buffer_info(uint32_t index, uint32_t* offset) {
  if (index >= kBufferCount) [[unlikely]] return false;
  *offset = kBufferInfo + index * kBufferInfoStride;
  return true;
}
}  // namespace gallium_nv50

}  // namespace hardware::nv_isa
