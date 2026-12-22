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

#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnLayout.hpp"

namespace hardware::rknn {

namespace {
constexpr uint64_t kMost = uint64_t{1} << 32;
uint32_t align_up(uint32_t value, uint32_t to) { return (value + to - 1) / to * to; }

// The hardware's view of a weight shape.
struct PaddedWeights {
  uint32_t input_channels;    // IC'
  uint32_t output_channels;   // OC'
  uint32_t group;             // input channels per group: 32, or 64 for depthwise
};
PaddedWeights padded(const WeightShape& shape) {
  const uint32_t ic = align_up(shape.input_channels < 16 ? 16 : shape.input_channels, 16);
  return PaddedWeights{ic, shape.depthwise ? 1 : align_up(shape.output_channels, 2), shape.depthwise ? 64u : 32u};
}
bool shape_ok(const WeightShape& shape) {
  return shape.output_channels != 0 && shape.kernel_height != 0 && shape.kernel_width != 0 && shape.input_channels != 0 && shape.output_channels <= 65536 &&
         shape.input_channels <= 65536 && shape.kernel_height <= 255 && shape.kernel_width <= 255 && (!shape.depthwise || shape.output_channels == shape.input_channels);
}
uint64_t source_bytes(const WeightShape& shape) {
  return uint64_t{shape.kernel_height} * shape.kernel_width * shape.input_channels * (shape.depthwise ? 1 : shape.output_channels);
}

// Walks the stream of 11.6 in order. `put(byte)` is called for every position that is written; positions that are skipped are not reported.
template <class Put>
void walk_weights(ConstByteView weights, const WeightShape& shape, uint8_t weight_zero_point, Put&& put) {
  const PaddedWeights hw = padded(shape);
  const uint32_t real_oc = shape.depthwise ? 1 : shape.output_channels;
  const uint32_t oc_groups = (hw.output_channels + 31) / 32, oc_in_group = hw.output_channels < 32 ? hw.output_channels : 32;
  const uint32_t ic_groups = (hw.input_channels + hw.group - 1) / hw.group, ic_in_group = hw.input_channels < hw.group ? hw.input_channels : hw.group;
  const uint32_t aligned_oc = align_up(real_oc, 2);
  const bool pad_upper_half = shape.input_channels % 32 > 16;
  const uint8_t zero = static_cast<uint8_t>(weight_zero_point - 0x80);
  const uint64_t kernel_step = uint64_t{shape.kernel_height} * shape.kernel_width * shape.input_channels;
  for (uint32_t oc1 = 0; oc1 < oc_groups; ++oc1) {
    for (uint32_t ic1 = 0; ic1 < ic_groups; ++ic1) {
      for (uint32_t ky = 0; ky < shape.kernel_height; ++ky) {
        for (uint32_t kx = 0; kx < shape.kernel_width; ++kx) {
          const uint64_t tap = (uint64_t{ky} * shape.kernel_width + kx) * shape.input_channels;
          for (uint32_t oc2 = 0; oc2 < oc_in_group; ++oc2) {
            const uint32_t oc = oc1 * 32 + oc2;
            if (real_oc > 2 && oc >= aligned_oc) continue;
            for (uint32_t ic2 = 0; ic2 < ic_in_group; ++ic2) {
              const uint32_t ic = ic1 * hw.group + ic2;
              if (oc >= real_oc) {
                put(uint8_t{0});
              } else if (ic >= shape.input_channels) {
                if (ic2 < 16 || pad_upper_half) put(zero);
              } else {
                put(static_cast<uint8_t>(weights[oc * kernel_step + tap + ic] - 0x80));
              }
            }
          }
        }
      }
    }
  }
}
}  // namespace

uint64_t feature_bytes(uint32_t height, uint32_t width, uint32_t channels) {
  const uint64_t plane = uint64_t{height} * width;
  const uint64_t surfaces = (uint64_t{channels} + kFeatureAtom - 1) / kFeatureAtom;
  if (plane == 0 || channels == 0 || plane > kMost / kFeatureAtom || surfaces > kMost / (plane * kFeatureAtom)) return 0;
  return plane * kFeatureAtom * surfaces;
}

uint64_t feature_buffer_bytes(uint32_t height, uint32_t width, uint32_t channels) { return feature_bytes(height, width, channels) * 2; }

bool pack_feature(ConstByteView nhwc, uint32_t height, uint32_t width, uint32_t channels, uint8_t zero_point, ByteView out) {
  const uint64_t bytes = feature_bytes(height, width, channels), plane = uint64_t{height} * width;
  if (bytes == 0 || nhwc.size() < plane * channels || out.size() < bytes) [[unlikely]] return false;
  const uint8_t padding = static_cast<uint8_t>(zero_point - 0x80);
  const uint32_t surfaces = (channels + kFeatureAtom - 1) / kFeatureAtom;
  for (uint32_t surface = 0; surface < surfaces; ++surface) {
    const uint32_t first = surface * kFeatureAtom;
    const uint32_t real = channels - first < kFeatureAtom ? channels - first : kFeatureAtom;
    const ByteView target = out.subview(uint64_t{surface} * plane * kFeatureAtom, plane * kFeatureAtom);
    for (uint64_t pixel = 0; pixel < plane; ++pixel) {
      const ConstByteView from = nhwc.subview(pixel * channels + first, real);
      const ByteView to = target.subview(pixel * kFeatureAtom, kFeatureAtom);
      for (uint32_t c = 0; c < real; ++c) to[c] = static_cast<uint8_t>(from[c] - 0x80);
      to.subview(real).fill(padding);
    }
  }
  return true;
}

bool unpack_feature(ConstByteView hardware, uint32_t height, uint32_t width, uint32_t channels, ByteView nhwc) {
  const uint64_t bytes = feature_bytes(height, width, channels), plane = uint64_t{height} * width;
  if (bytes == 0 || hardware.size() < bytes || nhwc.size() < plane * channels) [[unlikely]] return false;
  const uint32_t surfaces = (channels + kFeatureAtom - 1) / kFeatureAtom;
  for (uint32_t surface = 0; surface < surfaces; ++surface) {
    const uint32_t first = surface * kFeatureAtom;
    const uint32_t real = channels - first < kFeatureAtom ? channels - first : kFeatureAtom;
    const ConstByteView source = hardware.subview(uint64_t{surface} * plane * kFeatureAtom, plane * kFeatureAtom);
    for (uint64_t pixel = 0; pixel < plane; ++pixel) {
      const ConstByteView from = source.subview(pixel * kFeatureAtom, real);
      const ByteView to = nhwc.subview(pixel * channels + first, real);
      for (uint32_t c = 0; c < real; ++c) to[c] = static_cast<uint8_t>(from[c] + 0x80);
    }
  }
  return true;
}

uint64_t raw_input_bytes(uint32_t height, uint32_t width, bool widened) {
  return height == 0 || width == 0 ? 0 : uint64_t{height} * raw_row_bytes(width, widened);
}

bool pack_raw_input(ConstByteView pixels, uint32_t height, uint32_t width, uint8_t zero_point, bool widened, ByteView out) {
  const uint64_t bytes = raw_input_bytes(height, width, widened);
  if (bytes == 0 || pixels.size() < uint64_t{height} * width || out.size() < bytes) [[unlikely]] return false;
  const uint32_t row_bytes = raw_row_bytes(width, widened);
  for (uint32_t row = 0; row < height; ++row) {
    const ByteView to = out.subview(uint64_t{row} * row_bytes, row_bytes);
    to.first(width).copy_from(pixels.subview(uint64_t{row} * width, width));
    to.subview(width).fill(zero_point);
  }
  return true;
}

uint64_t weight_buffer_bytes(const WeightShape& shape) {
  if (!shape_ok(shape)) return 0;
  const PaddedWeights hw = padded(shape);
  const uint64_t bytes = uint64_t{shape.kernel_height} * shape.kernel_width * hw.output_channels * align_up(hw.input_channels, 32) * 2;
  return bytes >= kMost ? 0 : bytes;
}

uint64_t weight_stream_bytes(const WeightShape& shape) {
  if (!shape_ok(shape)) return 0;
  // Counted with the same rules as the walk, per (output channel in range, input channel position), times the kernel positions.
  const PaddedWeights hw = padded(shape);
  const uint32_t real_oc = shape.depthwise ? 1 : shape.output_channels;
  const uint32_t oc_groups = (hw.output_channels + 31) / 32, oc_in_group = hw.output_channels < 32 ? hw.output_channels : 32;
  const uint32_t ic_groups = (hw.input_channels + hw.group - 1) / hw.group, ic_in_group = hw.input_channels < hw.group ? hw.input_channels : hw.group;
  const uint32_t aligned_oc = align_up(real_oc, 2);
  uint64_t per_tap = 0;
  for (uint32_t oc1 = 0; oc1 < oc_groups; ++oc1) {
    for (uint32_t oc2 = 0; oc2 < oc_in_group; ++oc2) {
      const uint32_t oc = oc1 * 32 + oc2;
      if (real_oc > 2 && oc >= aligned_oc) continue;
      for (uint32_t ic1 = 0; ic1 < ic_groups; ++ic1) {
        for (uint32_t ic2 = 0; ic2 < ic_in_group; ++ic2) {
          const uint32_t ic = ic1 * hw.group + ic2;
          per_tap += oc >= real_oc || ic < shape.input_channels || ic2 < 16 || shape.input_channels % 32 > 16;
        }
      }
    }
  }
  return per_tap * shape.kernel_height * shape.kernel_width;
}

bool pack_weights(ConstByteView weights, const WeightShape& shape, uint8_t weight_zero_point, ByteView out, uint64_t* written) {
  *written = 0;
  if (!shape_ok(shape) || weights.size() < source_bytes(shape)) [[unlikely]] return false;
  const uint64_t stream = weight_stream_bytes(shape);
  if (out.size() < stream) [[unlikely]] return false;
  uint64_t at = 0;
  walk_weights(weights, shape, weight_zero_point, [&](uint8_t byte) { out[at++] = byte; });
  *written = at;
  return true;
}

bool fill_average_pool_weights(uint32_t kernel_height, uint32_t kernel_width, uint32_t channels, ByteView out) {
  const uint64_t bytes = uint64_t{kernel_height} * kernel_width * channels;
  if (bytes == 0 || out.size() < bytes) [[unlikely]] return false;
  out.first(bytes).fill(0x90);
  return true;
}

int64_t bias_correction(ConstByteView weights, const WeightShape& shape, uint8_t weight_zero_point, uint8_t input_zero_point, uint32_t channel) {
  const uint64_t taps = uint64_t{shape.kernel_height} * shape.kernel_width;
  int64_t sum = 0;
  if (shape.depthwise) {
    for (uint64_t tap = 0; tap < taps; ++tap) sum += int32_t{weights[tap * shape.input_channels + channel]} - weight_zero_point;
  } else {
    const ConstByteView kernel = weights.subview(channel * taps * shape.input_channels, taps * shape.input_channels);
    for (const uint8_t weight : kernel) sum += int32_t{weight} - weight_zero_point;
  }
  return sum * (int32_t{input_zero_point} - 0x80);
}

bool pack_bias_table(ArrayView<const int32_t> bias, ConstByteView weights, const WeightShape& shape, uint8_t weight_zero_point, uint8_t input_zero_point,
                     uint32_t truncate_bits, ByteView out) {
  if (!shape_ok(shape) || truncate_bits > 31 || weights.size() < source_bytes(shape) || (!bias.empty() && bias.size() < shape.output_channels) ||
      out.size() / 4 < shape.output_channels) [[unlikely]] {
    return false;
  }
  const int64_t divisor = int64_t{1} << truncate_bits;
  for (uint32_t channel = 0; channel < shape.output_channels; ++channel) {
    const int64_t value = ((bias.empty() ? 0 : int64_t{bias[channel]}) - bias_correction(weights, shape, weight_zero_point, input_zero_point, channel)) / divisor;
    if (value > INT32_MAX || value < INT32_MIN) [[unlikely]] return false;
    const ByteView entry = out.subview(uint64_t{channel} * 4, 4);
    const uint32_t bits = static_cast<uint32_t>(static_cast<int32_t>(value));
    for (uint32_t i = 0; i < 4; ++i) entry[i] = static_cast<uint8_t>(bits >> (8 * i));
  }
  out.subview(uint64_t{shape.output_channels} * 4).fill(0);
  return true;
}

}  // namespace hardware::rknn
