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

// The MPEG-2 macroblock kernels of the VLD-mode media pipeline (docs/Hardware/Intel/Gen4Gen5.Media.md 3.1 and 3.2, checklist G12d),
// assembled with the ExecutionUnitIsa unit's builder for the group's EU generation. The VFE parses a slice and spawns one root thread per
// macroblock with the payload of 3.1; the kernel the VLD_STATE remap table selects then
//
//   1. dequantises every coded block (ISO/IEC 13818-2 7.4.2: the intra DC times 8 >> intra_dc_precision, every other coefficient
//      (2 QF + k) x W x quantiser_scale / 32 truncated toward zero with k = 0 for intra and sign(QF) otherwise, saturation to
//      [-2048, 2047], and mismatch control on F[7][7] unless R1.2 bit 12 disables it),
//   2. runs the separable 8x8 inverse DCT in single precision (even/odd butterflies per pass, the result rounded to nearest with halves
//      up and saturated to [-256, 255]),
//   3. forms the prediction (7.6): frame or field prediction in frame pictures, field or 16x8 prediction in field pictures, forward,
//      backward or both (averaged with rounding up), half-sample interpolation by (A + B + C + D + 2) >> 2 with the unused neighbours
//      repeated, chroma vectors halved toward zero; reference fields chosen by motion_vertical_field_select, and in the second field
//      of a P field picture a reference field of the opposite parity read from the current frame,
//   4. adds the residual in the frame or field DCT order of the macroblock, saturates to [0, 255] and writes the Y, Cb and Cr blocks
//      with media block writes (ExecutionUnitIsa.Media.md 1), in field pictures to the rows of the picture's parity,
//   5. ends with the thread spawner's "dereference URB entry" message (the VFE root thread's end, ExecutionUnitIsa.md 11.10.2).
//
// Thread payload, with the kernel's constants (constant read length kMpeg2ConstantRegisters, offset 0) delivered from r1 so that the
// payload of 3.1 moves up by that amount: r0 the header, r1 and r2 the intra quantiser matrix (64 bytes, raster order), r3 and r4 the
// non-intra matrix, r5 bytes 0..31 the quantiser scale of each quantiser_scale_code for the picture's q_scale_type (7.4.2.2, table
// 7-6; entry 0 unused), r6 the macroblock parameters (3.1's R1), from r7 the coefficients: 4 registers per coded block in the order
// Y0, Y1, Y2, Y3, Cb, Cr, blocks that are not coded taking no registers, 64 16-bit words in raster order (the VFE's inverse scan).
//
// Binding table (each plane a 2D R8 surface of the whole frame; the kernels select fields with the media block field-access bits, so
// no field surface states are needed): 0..2 the destination's Y, Cb and Cr; 3..5 the forward reference; 6..8 the backward reference.
// For P pictures the driver binds the forward reference at 6..8 as well: the VFE turns dual prime into bidirectional field prediction
// whose second vector pair refers to the forward reference frame (3.1).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4FfKernels.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen4 {

using intel_mem::MemStatus;

enum class Mpeg2Picture : uint8_t { Frame, Field };
enum class Mpeg2Prediction : uint8_t { Intra, Forward, Backward, Bidirectional };
// Frame pictures: FramePrediction (one 16x16 vector per direction) or FieldPrediction (a vector per field and direction, R1.4..R1.7).
// Field pictures: FieldPrediction (one 16x16 vector per direction from a reference field) or Prediction16x8 (upper and lower halves).
enum class Mpeg2Motion : uint8_t { FramePrediction, FieldPrediction, Prediction16x8 };

struct Mpeg2KernelKey {
  Mpeg2Picture picture = Mpeg2Picture::Frame;
  Mpeg2Prediction prediction = Mpeg2Prediction::Intra;
  Mpeg2Motion motion = Mpeg2Motion::FramePrediction;   // ignored for Intra
  bool field_dct = false;                               // frame pictures only
  constexpr bool operator==(const Mpeg2KernelKey&) const = default;
};

// The VFE's kernel selectors (3.1 table): 16 for frame pictures (8..15 with field DCT), 8 for field pictures. Dual prime (selector 3)
// is delivered as bidirectional field prediction.
inline constexpr uint32_t kMpeg2FrameSelectors = 16, kMpeg2FieldSelectors = 8;
// The kernel for a selector; false for a selector the picture type does not have.
[[nodiscard]] bool mpeg2_selector_key(Mpeg2Picture picture, uint32_t selector, Mpeg2KernelKey* out);
// Whether a key names a kernel that exists (16x8 only in field pictures, field DCT only in frame pictures, FramePrediction only in
// frame pictures).
[[nodiscard]] bool mpeg2_key_valid(const Mpeg2KernelKey& key);

inline constexpr uint32_t kMpeg2ConstantRegisters = 5;         // the interface descriptor's constant read length
inline constexpr uint32_t kMpeg2ConstantBytes = kMpeg2ConstantRegisters * 32;
inline constexpr uint32_t kMpeg2KernelRegisters = 128;
inline constexpr uint8_t kMpeg2DestinationY = 0, kMpeg2ForwardY = 3, kMpeg2BackwardY = 6;   // + 1 Cb, + 2 Cr
inline constexpr uint32_t kMpeg2BindingEntries = 9;

// The constant buffer of a picture: the two matrices in raster order (ISO/IEC 13818-2 transmits them in the zigzag scan; the caller
// converts) and q_scale_type. BadArgument for a buffer other than kMpeg2ConstantBytes or a matrix entry of 0 (7.3.1 forbids it).
[[nodiscard]] MemStatus build_mpeg2_constants(const uint8_t (&intra_matrix)[64], const uint8_t (&non_intra_matrix)[64], bool q_scale_type,
                                              ArrayView<uint8_t> out);
// The quantiser scale of 7.4.2.2 (table 7-6) for a quantiser_scale_code of 1..31; 0 for anything else.
uint32_t mpeg2_quantiser_scale(bool q_scale_type, uint32_t code);

// BadArgument for a key that is not valid; Unsupported for the 965G, which has no VLD mode (Media 1, quirk 49).
[[nodiscard]] KernelStatus build_mpeg2_kernel(allocators::IAllocator& allocator, Group group, const Mpeg2KernelKey& key, IntelGen4FfKernel& out);

}  // namespace hardware::intel_gen4
