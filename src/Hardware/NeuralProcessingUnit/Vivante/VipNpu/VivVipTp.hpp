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

// The TP operations of VipNpu.md 11.7: one TP descriptor per TP core used, each from the defaults of 11.7 and the per-operation table.
//
//   - Transpose (NHWC to planar) and detranspose (planar to NHWC), one core: what turns the interface's tensors into the NN core's
//     planar images and back.
//   - Reshuffle (space-to-depth for stride 2), split over the TP cores along one dimension.
//   - Pad, split over Z.
//   - Lookup-table operations (ReLU, absolute value, logistic), split over Z, with the output scaling of 11.8.
//
// Tensors are 8-bit. Names follow TensorFlow Lite: an image is [H, W, C]; planar means [C][H][W] (W fastest), the NN core's layout
// (VivVipLowering.hpp: in_image_x_size = W).
//
// Where this unit departs from Mesa's formulas (each in the status file):
//   - Non-square images. The document's detranspose puts H on the TP X axis and W on Y, and its reshuffle Y split advances the output
//     by Y' rows where the output loops step X' per row; both agree with Mesa only for square images (11.7, Open gaps). This unit puts
//     the fastest-moving axis on X in every operation (detranspose X = W, Y = H) and advances the Y split by X' per output row, the
//     values the loop model of 11.7 (and the engine model of the tests) gives for any shape. For square images every descriptor is
//     Mesa's.
//   - Core counts are capped at the extent being split, so that no core gets an empty share (Mesa would write a zero-size descriptor).
//   - A pad along Z on a single core sets both overfetch fields on that core (the document gives them for more than one core only).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChips.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDescriptor.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipLut.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipStream.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::viv_vip {

// The most TP cores of any chip in the database is 6 (VipNpu.Chips.md table 1); the plans hold 8.
inline constexpr uint32_t kMaxTpCores = 8;
// galcore places the descriptors of one operation 128 bytes apart in one buffer (Descriptors 2).
inline constexpr uint32_t kTpDescriptorBytes = kTpDescriptorWords * 4;
// The tile of the lookup-table operations (11.7).
inline constexpr uint32_t kLutTileX = 64, kLutTileY = 16;
// The overfetch fields are 2 bits: at most 3 planes of Z padding on each side.
inline constexpr uint32_t kMaxZOverfetch = 3;

enum class TpError : uint8_t {
  None,
  NoTpCores,       // the chip has no TP engine (C20, C21) or a core count above kMaxTpCores
  BadDescription,  // a zero extent, zero points out of range, a reshuffle whose output does not cover its window
  ImageSize,       // an extent, stride, window or loop above its descriptor field
  Padding,         // a Z padding above kMaxZOverfetch
  Scale,           // an output scale the TP multiplier and shift cannot hold (11.8)
  Address,         // a buffer whose end passes the 32-bit GPU address space
};
const char* tp_error_name(TpError error);

// The descriptors of one TP operation, one per core, in core order.
struct VivVipTpPlan {
  uint32_t cores = 0;
  bool marks_unk03950 = false;   // pad and the lookup-table operations write GL_UNK03950 = 8 before the non-last descriptors (10.4)
  VivVipTpDescriptor descriptors[kMaxTpCores];
};

// Transpose an NHWC image at `input` into the planar image at `output` (11.7, one core). Zero points: the input's on both sides.
[[nodiscard]] TpError plan_transpose(uint32_t height, uint32_t width, uint32_t channels, uint8_t zero_point, uint32_t input,
                                     uint32_t output, VivVipTpPlan* plan);
// Detranspose a planar image at `input` into the NHWC image at `output` (11.7, one core).
[[nodiscard]] TpError plan_detranspose(uint32_t height, uint32_t width, uint32_t channels, uint8_t zero_point, uint32_t input,
                                       uint32_t output, VivVipTpPlan* plan);

// The space-to-depth reshuffle of a planar image [C][Y][X] (X = W, Y = H): output plane 4c + px + 2py, element (oy, ox) =
// input (c, 2 oy + py - pad_y, 2 ox + px - pad_x), positions outside the image reading the zero point. out_x / out_y are X' and Y'.
struct VivVipReshuffle {
  uint32_t x = 0, y = 0, channels = 0;
  uint32_t pad_x = 0, pad_y = 0;
  uint32_t out_x = 0, out_y = 0;
};
// Mesa's X' and pad for a stride-2 kernel of `kernel` over `extent` (11.7): X' = ceil(X / 2), plus kernel / 2 with "same" padding;
// pad = (kernel - 2 + extent mod 2) / 2 with "same" padding, else 0.
void reshuffle_extent(uint32_t extent, uint32_t kernel, bool same_padding, uint32_t* out_extent, uint32_t* pad);
// The number of TP cores Mesa splits a reshuffle over (11.7), before the cap at the split extent.
uint32_t reshuffle_core_count(const VivVipReshuffle& shape, uint32_t tp_cores);
// Which dimension it splits: 0 X, 1 Y, 2 C (11.7: the largest output extent among X', Y' and C when C >= X', else X).
uint32_t reshuffle_split_dimension(const VivVipReshuffle& shape);
[[nodiscard]] TpError plan_reshuffle(const VivVipReshuffle& shape, uint8_t zero_point, uint32_t tp_cores, uint32_t input, uint32_t output,
                                     VivVipTpPlan* plan);

enum class TpLayout : uint8_t { Planar, Nhwc };
// Padding per TensorFlow Lite axis, before and after.
struct VivVipPadding {
  uint32_t top = 0, bottom = 0, left = 0, right = 0, front = 0, back = 0;   // H, W, C
};
// Pad an image of `layout` (11.7): planar X = W, Y = H, Z = C; NHWC X = C, Y = W, Z = H. The output has the same layout and the padded
// extents; the padding reads in_image_border_const = 0 with the zero points set (the document's reading: the output zero point).
[[nodiscard]] TpError plan_pad(TpLayout layout, uint32_t height, uint32_t width, uint32_t channels, const VivVipPadding& padding,
                               uint8_t input_zero_point, uint8_t output_zero_point, uint32_t tp_cores, uint32_t input, uint32_t output,
                               VivVipTpPlan* plan);

// A ReLU, absolute value or logistic of an NHWC image (11.7: X = C, Y = W, Z = H) through the lookup table at `table` (built with
// build_lut(); lut_words() long). Scales are binary32 bit patterns.
[[nodiscard]] TpError plan_lut(LutKind kind, uint32_t height, uint32_t width, uint32_t channels, NpuQuantization input,
                               NpuQuantization output, uint32_t tp_cores, uint32_t table, uint32_t input_address, uint32_t output_address,
                               VivVipTpPlan* plan);
// The words of the table plan_lut() reads for `kind` on `chip` (1040 for the logistic table with TP_BFLOAT16, else 1024).
uint32_t lut_words(LutKind kind, const VivVipChip& chip);

// The descriptors of a plan, 128 bytes apart: `out` holds at least plan.cores x kTpDescriptorWords words.
[[nodiscard]] DescriptorResult pack_tp_plan(const VivVipTpPlan& plan, ArrayView<uint32_t> out);
// The job starts of a plan whose packed descriptors are at `descriptors` (10.4: one start per core, bit 0 on all but the last).
void append_tp_plan(viv_gc::VivGcCommandWriter& writer, const VivVipTpPlan& plan, uint32_t descriptors, const JobOptions& options);

}  // namespace hardware::viv_vip
