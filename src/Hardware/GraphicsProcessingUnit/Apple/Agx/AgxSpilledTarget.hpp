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

// Spilled render targets (Agx.md 11.3 step 2, 11.4, 11.9): a target that does not fit the tilebuffer lives in memory, and the programs
// that would touch its tilebuffer bytes read and write its image directly instead.
//
// The spilled-target heap. The fragment convention's u0 (64-bit) holds the address of a descriptor heap with, for every render target i,
// a Texture descriptor (for reads and for the image size) at byte 48i and a PBE descriptor (for writes) at byte 48i + 24
// (agx_spilled_target_descriptors builds the pair). The programs address them bindlessly: the heap operand names u0 and the texture
// operand holds the byte offset in a 32-bit register (Mesa's layout: descriptor 2i and 2i + 1 of 24 bytes, its handles are byte offsets).
//
// What a program does per spilled target (AgxSpillEmitter):
// - reads the image's width and height from the texture descriptor in memory (a device load of its first 8 bytes; Width is bits 28..41
//   and Height bits 42..55, both minus one) and skips the pixel when it lies outside the image (the tiles cover a rounded-up area; Mesa
//   makes the same check, without it the writes past the edge fault);
// - one sample: writes (imgw) at the pixel through the PBE, a 2D image;
// - 2 or 4 samples: imgw cannot address samples, so the PBE describes the level as a linear 2D image 16384 samples wide (a "buffer
//   image") and the program computes the sample's index the way the image layout places it (AgxImage: GPU-tiled or twiddled tiles in
//   raster order, Morton order inside a tile, all samples of a pixel together), from the PBE's software words (11.4, "sw"): the
//   MSAA-aligned width, log2 of the tile width and height. index = ((y & ~(th - 1)) x aligned width + (x & ~(tw - 1)) x th +
//   interleave(x & (tw - 1), y & (th - 1))) x samples + sample, written at (index mod 16384, index / 16384);
// - reads go through the texture descriptor (smpi, dim 2D or 2D MS with the sample index as the third coordinate, sampler state
//   `txf_sampler` holding agx_txf_sampler()), followed by a wait.
// Samples are written only where covered (a mask the caller gives in kAgxSpillCoverage), each in its own pass.
//
// Registers: r64..r89 (32-bit units), above every register the fragment epilog and the tile programs use otherwise; r0l is the nesting
// counter and is set to 0 by begin() (every thread is active where the emitter starts).
//
// Facts taken from Mesa where Agx.md is silent (listed in the status file): the heap layout above, the bounds check, the buffer-image
// addressing of multisampled image writes (Mesa's libagx_texel_address), intl putting its first source in the even bits, the
// texture operand of a bindless access holding a byte offset, image writes without a coherency hint (incoherent).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"

namespace hardware::agx {

inline constexpr uint32_t kAgxSpillHeapUniform = 0;            // u0..u3: the heap address (64-bit)
inline constexpr uint32_t kAgxSpillEntryBytes = 2 * kAgxDescriptorBytes;
constexpr uint32_t agx_spill_texture_offset(uint32_t target) { return kAgxSpillEntryBytes * target; }
constexpr uint32_t agx_spill_pbe_offset(uint32_t target) { return kAgxSpillEntryBytes * target + kAgxDescriptorBytes; }

inline constexpr uint32_t kAgxSpillFirstRegister = 64;
inline constexpr uint32_t kAgxSpillLastRegister = 89;
inline constexpr uint32_t kAgxSpillCoverage = 67;              // 32-bit: bit s = sample s is covered (the caller fills it)

// The heap entry of one spilled target: its Texture descriptor and its PBE (48 bytes into `out`). The view must be one level and one
// layer of a 2D (or 2D multisampled) image that is not compressed (Mesa decompresses spilled targets first: imgw does not update the
// compression metadata). Multisampled images must be GPU-tiled or twiddled (a linear image has one sample).
[[nodiscard]] Status agx_spilled_target_descriptors(const AgxImageDesc& desc, const AgxImagePlan& plan, uint64_t address,
                                                    const AgxView& view, ByteView out);

class AgxSpillEmitter {
 public:
  AgxSpillEmitter(AgxProgramWriter& writer, uint32_t samples) : w_(writer), samples_(samples) {}

  // r0l = 0, the pixel's x and y in r64 and r65 (32-bit), the coverage register cleared.
  void begin();
  // Reads target i's image size (and, multisampled, its sample layout), and opens the "inside the image" condition.
  void begin_target(uint32_t target);
  // Opens the "sample s is covered" condition (when `check_coverage`), for sample s (0 for one sample).
  void begin_sample(uint32_t sample, bool check_coverage);
  // Loads sample s of target i into r(dest).. (the channels in `mask`, 32-bit) and waits.
  void load(uint32_t target, uint32_t sample, uint32_t dest, uint32_t mask, uint32_t txf_sampler);
  // Writes the four 32-bit values from r(source).. to sample s of target i.
  void store(uint32_t target, uint32_t sample, uint32_t source);
  void end_sample(bool check_coverage);
  void end_target();

 private:
  template <uint64_t N>
  void emit(AgxOp op, const AgxOperand (&operands)[N]);
  template <uint64_t N, uint64_t M>
  void emit(AgxOp op, const AgxOperand (&operands)[N], const AgxFieldValue (&fields)[M]);
  template <uint64_t M>
  void fields_only(AgxOp op, const AgxFieldValue (&fields)[M]);
  void ldimm(uint32_t reg, uint32_t value);
  void descriptor_address(uint32_t offset);
  void load_words(uint32_t dest);

  AgxProgramWriter& w_;
  uint32_t samples_;
};

}  // namespace hardware::agx
