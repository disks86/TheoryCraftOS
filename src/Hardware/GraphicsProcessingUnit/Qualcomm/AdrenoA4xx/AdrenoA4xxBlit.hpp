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

// The internal programs of tiled rendering (docs/Hardware/Qualcomm/AdrenoA4xx.md 11 "Tiled rendering (GMEM)", per-bin steps 2 and 5;
// checklist U6): the restore (blit) programs that copy a system-memory surface into GMEM, and the solid program that the resolve draws with.
//
//   - AdrenoA4xxBlitPrograms builds the programs as parsed TGSI and compiles them through AdrenoA4xxShader: the blit VS (clip-space position
//     and the texture coordinate passed through), one blit FS per colour-buffer count (1-8, COLOR[i] = TEX(SAMP[i])), the depth FS
//     (Z32_FLOAT: depth = TEX(SAMP[0]).x), the depth-and-stencil FS (Z32_FLOAT_S8X24_UINT: the stencil plane as colour 0 from SAMP[0], the
//     depth from SAMP[1]), and the solid VS and FS. Their code goes into one buffer the device allocates (code_bytes, write_code, place).
//   - emit_restore_color / emit_restore_depth: what a restore emits after emit_restore_state (AdrenoA4xxBins): the vertex fetch of the blit
//     vertex buffers (the rectangle's positions and the bin's texture coordinates of emit_restore_coordinates), the program, the MRTs in GMEM
//     mode with sRGB off, a sampler (nearest, clamp-to-edge S and T, repeat R) and a texture descriptor per buffer in the FS_TEX block (a slot
//     without a surface gets the 0x0 descriptor with swizzle ONE), RB_RENDER_COMPONENTS, and the 2-vertex RECTLIST draw.
//   - emit_resolve_program: after emit_resolve_state, the solid program and its vertex fetch (the FS colour constant is loaded as zero; the
//     colour pipe is off in the resolve pass, so it is never written).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxBins.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxTexture.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a4xx {

// The rectangle's two vertices, clip-space (-1, 1, 0, 1) and (1, -1, 0, 1), as binary32: the buffer the device fills once.
inline constexpr uint32_t kRectPositionBytes = 32;
inline constexpr uint32_t kRectPositions[8] = {0xbf800000u, 0x3f800000u, 0, 0x3f800000u, 0x3f800000u, 0xbf800000u, 0, 0x3f800000u};
inline constexpr uint32_t kRestoreCoordinateBytes = 16;   // x0, y0, x1, y1 (emit_restore_coordinates)

class AdrenoA4xxBlitPrograms {
 public:
  enum Program : uint8_t {
    kSolidVs, kSolidFs, kBlitVs, kDepthFs, kDepthStencilFs, kBlitFs1, kBlitFs8 = kBlitFs1 + 7, kCount,
  };

  explicit AdrenoA4xxBlitPrograms(allocators::IAllocator& allocator);

  // Compiles every program for `chip`. Anything but None leaves the object not ready (message() says which program and why).
  [[nodiscard]] gpu::ShaderError compile(const ChipInfo& chip);
  bool ready() const { return ready_; }
  const char* message() const { return message_; }

  // The code of every program, back to back, each a whole number of 128-byte units: the size of the buffer, and the copy into it.
  uint32_t code_bytes() const;
  [[nodiscard]] bool write_code(ByteView buffer) const;
  // The GPU address of that buffer (128-byte aligned): sets each program's address. False for a bad address or one that would wrap.
  [[nodiscard]] bool place(uint32_t gpu_address);
  bool placed() const { return placed_; }

  const AdrenoA4xxShader& shader(Program p) const { return shaders_[p]; }
  uint32_t address(Program p) const { return addresses_[p]; }
  uint32_t offset(Program p) const { return offsets_[p]; }

 private:
  [[nodiscard]] gpu::ShaderError build(const ChipInfo& chip, Program p);

  allocators::IAllocator& allocator_;
  AdrenoA4xxShader shaders_[kCount];
  uint32_t offsets_[kCount] = {};
  uint32_t addresses_[kCount] = {};
  bool ready_ = false, placed_ = false;
  const char* message_ = "";
};

// The blit vertex buffers: the rectangle positions and the restore coordinates (both 4-byte aligned, non-zero).
struct BlitBuffers {
  uint32_t positions = 0;      // kRectPositions
  uint32_t coordinates = 0;    // the bin's texture coordinates
};

// The colour restore of the bound buffers of `mrt` (in GMEM mode, 1-8 targets) from `sources` (one per target; a view without a layout is
// a slot without a surface). Refused (nothing appended): programs not compiled or not placed, a count of 0 or above 8 or different from the
// targets', mrt not in GMEM mode, a zero or unaligned buffer address, a texture descriptor that cannot be formed.
void emit_restore_color(adreno_cs::StreamWriter& out, const AdrenoA4xxBlitPrograms& programs, const MrtState& mrt,
                        ArrayView<const TextureView> sources, const BlitBuffers& buffers);

// The depth restore of a 32-bit float depth buffer, after emit_restore_state: emit_restore_depth_state, the vertex fetch, the depth program,
// and for Z32_FLOAT_S8X24_UINT the stencil plane as colour target 0 (at layout.stencil_base, sampled from `stencil`, a view of the S8 plane)
// with the depth from sampler 1; then the samplers, textures and the draw. Other depth formats are restored with emit_restore_color as a
// colour write of the packed value. Refused: another depth format, a missing stencil view for Z32F_S8X24, the conditions of
// emit_restore_color.
void emit_restore_depth(adreno_cs::StreamWriter& out, const AdrenoA4xxBlitPrograms& programs, const BinLayout& layout, formats::ApiFormat format,
                        const TextureView& depth, const TextureView* stencil, const BlitBuffers& buffers);

// The resolve program, after emit_resolve_state: the vertex fetch of the rectangle positions, the solid program, and its colour constant.
void emit_resolve_program(adreno_cs::StreamWriter& out, const AdrenoA4xxBlitPrograms& programs, uint32_t positions);

// The restore sampler (nearest, clamp-to-edge S and T, repeat R) and the descriptor of a slot without a surface (0x0, swizzle ONE).
void restore_sampler(uint32_t (&out)[2]);
void empty_texture_descriptor(uint32_t (&out)[8]);

}  // namespace hardware::adreno_a4xx
