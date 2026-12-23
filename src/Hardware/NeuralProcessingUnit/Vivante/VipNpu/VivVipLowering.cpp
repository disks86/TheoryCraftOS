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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipLowering.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

namespace hardware::viv_vip {

namespace sf = emulation::softfloat;

const char* lowering_error_name(LoweringError error) {
  switch (error) {
    case LoweringError::None: return "none";
    case LoweringError::BadDescription: return "operation description not valid";
    case LoweringError::Stride: return "stride other than 1 or 2, or unequal strides";
    case LoweringError::NonSquareKernel: return "kernel not square";
    case LoweringError::KernelSize: return "kernel larger than NN_KERNEL_X_SIZE";
    case LoweringError::Padding: return "padding does not fit the input offset";
    case LoweringError::ImageSize: return "size beyond its descriptor field";
    case LoweringError::FullyConnectedInputs: return "fully connected layer with 1280 or more inputs";
    case LoweringError::Scale: return "requantisation scale out of range";
    case LoweringError::OutOfMemory: return "out of memory";
  }
  return "?";
}

namespace {

constexpr uint32_t kMaxImageXY = (1u << 13) - 1;   // in/out_image_x_size and _y_size
constexpr uint32_t kMaxImageZ = (1u << 14) - 1;    // out_image_z_size
constexpr uint32_t kMaxKernelZ = (1u << 20) - 1;   // kernel_z_size (14 + 6 bits)
constexpr uint32_t kMaxKernelExtent = 15;
constexpr uint32_t kFullyConnectedInputLimit = 1280;
constexpr uint32_t kFullyConnectedFactorLimit = 15;

constexpr uint32_t ceil_div(uint32_t a, uint32_t b) { return a / b + (a % b != 0); }

// The operation seen as a dense convolution: weight (oc, z, kh, kw) of a standard convolution, or of a depthwise one (and an average
// pool) expanded with the weight zero point off the diagonal (11.4 step 3).
struct DenseWeights {
  const NpuConvolution* c = nullptr;
  bool per_channel = false;        // depthwise or average pool
  bool average_pool = false;
  uint8_t zero_point = 0;

  uint8_t at(uint32_t oc, uint32_t z, uint32_t kh, uint32_t kw) const {
    const NpuConvolution& v = *c;
    if (!per_channel) return v.weights[((static_cast<uint64_t>(oc) * v.kernel_height + kh) * v.kernel_width + kw) * v.input_channels + z];
    if (z != oc) return zero_point;
    if (average_pool) return quantized::kAveragePoolWeight;
    return v.weights[(static_cast<uint64_t>(kh) * v.kernel_width + kw) * v.input_channels + oc];
  }
};

bool offset_fits(int32_t offset, uint32_t bits) {
  if (bits == 0 || bits > 8) return offset == 0;
  const int32_t low = -(1 << (bits - 1));
  const int32_t high = (1 << (bits - 1)) - 1;
  return offset >= low && offset <= high;
}

LoweringError finish_quantisation(const VivVipChip& chip, VivVipNnJob* job) {
  const uint32_t scale = combined_scale_bits(job->input_scale_bits, job->weight_scale_bits, job->output_scale_bits);
  if (requantisation(scale, chip.nn_version, chip.float_post_mult, &job->requant) != RequantError::None) [[unlikely]]
    return LoweringError::Scale;
  return LoweringError::None;
}

LoweringError check_sizes(const VivVipNnJob& job) {
  const bool xy_ok = job.in_x <= kMaxImageXY && job.in_y <= kMaxImageXY && job.out_x <= kMaxImageXY && job.out_y <= kMaxImageXY;
  const bool z_ok = job.out_z <= kMaxImageZ && job.in_z <= kMaxKernelZ;
  const bool source_ok = !job.reshuffle || (job.source_x <= 0xFFFF && job.source_y <= 0xFFFF && job.source_z <= 0xFFFF);
  if (!xy_ok || !z_ok || !source_ok) [[unlikely]] return LoweringError::ImageSize;
  return LoweringError::None;
}

bool reset_job(VivVipNnJob* job) {
  job->weights.clear();
  job->biases.clear();
  VivVipNnJob& j = *job;
  j.in_x = j.in_y = j.in_z = j.out_x = j.out_y = j.out_z = j.result_x = j.result_y = j.kernel_xy = j.kernel_y = 0;
  j.in_x_offset = j.in_y_offset = 0;
  j.stride = 1;
  j.first_pixel_pooling = j.depthwise = j.pointwise = j.fully_connected = j.reshuffle = false;
  j.source_x = j.source_y = j.source_z = j.reshuffle_pad_x = j.reshuffle_pad_y = 0;
  j.requant = VivVipRequant{};
  return true;
}

// a rounded half away from zero, saturated to int32 (a binary64).
int64_t round_away(uint64_t a) {
  sf::Env env;
  return static_cast<int32_t>(static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F64, a, sf::Rounding::TieAway, 32, false, 0, env)));
}

uint8_t clamp_byte(int64_t v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

}  // namespace

VivVipKernelSet VivVipNnJob::kernel_set() const {
  VivVipKernelSet k;
  k.weights = weights.view();
  k.biases = biases.view();
  k.output_channels = out_z;
  k.input_channels = in_z;
  k.kernel_xy = kernel_xy;
  k.kernel_y = kernel_y;
  k.weight_zero_point = weight_zero_point;
  k.input_zero_point = input_zero_point;
  k.depthwise = depthwise;
  k.pointwise = pointwise;
  k.input_x_size = in_x;
  k.output_plane = result_x * result_y;
  return k;
}

LoweringError lower_convolution(const NpuConvolution& c, const VivVipChip& chip, const VivVipLoweringOptions& options, VivVipNnJob* job) {
  if (!quantized::convolution_valid(c)) [[unlikely]] return LoweringError::BadDescription;
  if (c.stride_x != c.stride_y || (c.stride_x != 1 && c.stride_x != 2)) [[unlikely]] return LoweringError::Stride;
  if (c.kernel_height != c.kernel_width) [[unlikely]] return LoweringError::NonSquareKernel;
  const uint32_t kernel_limit = chip.kernel_max && chip.kernel_max < kMaxKernelExtent ? chip.kernel_max : kMaxKernelExtent;
  const uint32_t k = c.kernel_height;
  if (k > kernel_limit) [[unlikely]] return LoweringError::KernelSize;
  reset_job(job);

  const bool per_channel = c.kind != NpuConvolutionKind::Standard;
  const bool average_pool = c.kind == NpuConvolutionKind::AveragePool;
  const bool v8 = chip.nn_version == 8;
  const uint32_t channels = c.input_channels, oc_count = c.output_channels;
  const bool strided = c.stride_x == 2;
  DenseWeights dense{&c, per_channel, average_pool,
                     average_pool ? quantized::kAveragePoolWeightZeroPoint : c.weights_quantization.zero_point};

  job->stride = c.stride_x;
  job->input_zero_point = c.input.zero_point;
  job->input_scale_bits = c.input.scale_bits;
  job->weight_zero_point = dense.zero_point;
  job->weight_scale_bits = average_pool ? quantized::average_pool_weight_scale_bits(c.kernel_width, c.kernel_height)
                                        : c.weights_quantization.scale_bits;
  job->output_zero_point = c.output.zero_point;
  job->output_scale_bits = c.output.scale_bits;
  job->out_z = oc_count;
  job->result_x = c.output_width;
  job->result_y = c.output_height;

  // Stride 2: space-to-depth when asked, and on v7 for a strided depthwise convolution 3 to 7 rows high (11.4 step 5); otherwise
  // first-pixel pooling.
  const bool reshuffle = strided && (options.space_to_depth || (!v8 && per_channel && c.input_height >= 3 && c.input_height <= 7));
  // v8 keeps a depthwise convolution native unless it is reshuffled or its channels cannot be selected (11.6).
  const bool native_depthwise = v8 && per_channel && !reshuffle && (oc_count == 1 || oc_count >= chip.nn_cores);

  if (reshuffle) {
    // 11.4 step 5 and 11.7: the reshuffled image holds 4 channels per input channel (x parity + 2 x y parity) of ceil(K / 2) more
    // pixels than the output; the job is a stride-1 convolution over it with no offset.
    const uint32_t k2 = ceil_div(k, 2);
    job->reshuffle = true;
    job->source_x = c.input_width;
    job->source_y = c.input_height;
    job->source_z = channels;
    job->reshuffle_pad_x = c.pad_left;
    job->reshuffle_pad_y = c.pad_top;
    job->in_x = c.output_width + k2 - 1;
    job->in_y = c.output_height + k2 - 1;
    job->in_z = 4 * channels;
    job->kernel_xy = job->kernel_y = k2;
    job->out_x = c.output_width;
    job->out_y = c.output_height;
    if (const LoweringError e = check_sizes(*job); e != LoweringError::None) [[unlikely]] return e;
    const uint64_t total = static_cast<uint64_t>(oc_count) * job->in_z * k2 * k2;
    const bool filled = job->weights.append_filled(total, [&](ByteView out) {
      uint64_t at = 0;
      for (uint32_t oc = 0; oc < oc_count; ++oc)
        for (uint32_t z = 0; z < 4 * channels; ++z) {
          const uint32_t source = z / 4, px = z & 1, py = (z >> 1) & 1;
          for (uint32_t a = 0; a < k2; ++a)
            for (uint32_t b = 0; b < k2; ++b) {
              const uint32_t kh = 2 * a + py, kw = 2 * b + px;
              out[at++] = kh < k && kw < k ? dense.at(oc, source, kh, kw) : dense.zero_point;
            }
        }
      return true;
    });
    if (!filled) [[unlikely]] return LoweringError::OutOfMemory;
  } else {
    job->in_x = c.input_width;
    job->in_y = c.input_height;
    job->in_x_offset = -static_cast<int32_t>(c.pad_left);
    job->in_y_offset = -static_cast<int32_t>(c.pad_top);
    if (!offset_fits(job->in_x_offset, chip.offset_bits) || !offset_fits(job->in_y_offset, chip.offset_bits)) [[unlikely]]
      return LoweringError::Padding;
    job->first_pixel_pooling = strided;
    job->out_x = strided ? 2 * c.output_width : c.output_width;
    job->out_y = strided ? 2 * c.output_height : c.output_height;
    const bool one_channel_pointwise = !per_channel && k == 1 && channels == 1;
    if (native_depthwise) {
      // 11.4 step 4: depthwise = 1, kernel_z_size = C, weights reordered from [KH x KW][C] to [C][KH x KW].
      job->depthwise = true;
      job->in_z = channels;
      job->kernel_xy = job->kernel_y = k;
      if (const LoweringError e = check_sizes(*job); e != LoweringError::None) [[unlikely]] return e;
      const bool filled = job->weights.append_filled(static_cast<uint64_t>(oc_count) * k * k, [&](ByteView out) {
        uint64_t at = 0;
        for (uint32_t oc = 0; oc < oc_count; ++oc)
          for (uint32_t a = 0; a < k; ++a)
            for (uint32_t b = 0; b < k; ++b) out[at++] = dense.at(oc, oc, a, b);
        return true;
      });
      if (!filled) [[unlikely]] return LoweringError::OutOfMemory;
    } else if (one_channel_pointwise) {
      // 11.4 step 2: a 2x2 kernel, the real weight first and the zero point in the other three.
      job->in_z = 1;
      job->kernel_xy = job->kernel_y = 2;
      if (const LoweringError e = check_sizes(*job); e != LoweringError::None) [[unlikely]] return e;
      const bool filled = job->weights.append_filled(4ull * oc_count, [&](ByteView out) {
        for (uint32_t oc = 0; oc < oc_count; ++oc) {
          out[4ull * oc] = dense.at(oc, 0, 0, 0);
          out[4ull * oc + 1] = out[4ull * oc + 2] = out[4ull * oc + 3] = dense.zero_point;
        }
        return true;
      });
      if (!filled) [[unlikely]] return LoweringError::OutOfMemory;
    } else {
      // A depthwise convolution of one channel at stride 1 is already a convolution of one input channel; otherwise expanded (11.4
      // step 3; on v8 only when the channel selection cannot take it).
      const bool single = per_channel && oc_count == 1;
      job->in_z = single ? 1 : channels;
      job->kernel_xy = job->kernel_y = k;
      job->depthwise = per_channel && !v8;   // only the v7 sequential order reads it (one input channel)
      job->pointwise = !per_channel && k == 1;
      if (const LoweringError e = check_sizes(*job); e != LoweringError::None) [[unlikely]] return e;
      const uint32_t z_count = job->in_z;
      const bool filled = job->weights.append_filled(static_cast<uint64_t>(oc_count) * z_count * k * k, [&](ByteView out) {
        uint64_t at = 0;
        for (uint32_t oc = 0; oc < oc_count; ++oc)
          for (uint32_t z = 0; z < z_count; ++z)
            for (uint32_t a = 0; a < k; ++a)
              for (uint32_t b = 0; b < k; ++b) out[at++] = dense.at(oc, single ? oc : z, a, b);
        return true;
      });
      if (!filled) [[unlikely]] return LoweringError::OutOfMemory;
    }
  }
  if (!job->biases.resize(oc_count)) [[unlikely]] return LoweringError::OutOfMemory;
  for (uint32_t oc = 0; oc < oc_count; ++oc) job->biases[oc] = c.bias.empty() ? 0 : c.bias[oc];
  return finish_quantisation(chip, job);
}

VivVipTilingInput tiling_input(const VivVipNnJob& job, const VivVipChip& chip) {
  VivVipTilingInput in;
  in.nn_version = chip.nn_version;
  in.nn_cores = chip.nn_cores;
  in.input_buffer_depth = chip.input_buffer_depth;
  in.accum_buffer_depth = chip.accum_buffer_depth;
  in.output_x = job.out_x;
  in.output_y = job.out_y;
  in.output_channels = job.out_z;
  in.kernel_xy = job.kernel_xy;
  in.kernel_y = job.kernel_y;
  in.stride = job.stride;
  return in;
}

void fill_nn_descriptor(const VivVipNnJob& job, const VivVipChip& chip, const VivVipTiling& tiling, const VivVipSramPlan& sram,
                        uint32_t input_address, uint32_t output_address, uint32_t kernel_address, VivVipNnDescriptor* d) {
  *d = VivVipNnDescriptor{};
  const bool v8 = chip.nn_version == 8;
  d->no_z_offset = v8;
  d->kernel_xy_size = job.kernel_xy;
  d->kernel_y_size = job.kernel_y;
  d->kernel_z_size = job.in_z;
  d->kernels_per_core = tiling.kernels_per_core;
  d->pooling = job.first_pixel_pooling ? Pooling::FirstPixel : Pooling::None;
  d->pooling_xy_size = job.first_pixel_pooling ? 0 : 1;
  d->layer_flush = true;
  d->in_x_size = d->in_x_stride = job.in_x;
  d->in_y_size = d->in_y_stride = job.in_y;
  d->offset_bits = chip.offset_bits >= 3 && chip.offset_bits <= 5 ? chip.offset_bits : 4;
  d->in_x_offset = job.in_x_offset;
  d->in_y_offset = job.in_y_offset;
  d->in_address = input_address;
  d->border_const = job.input_zero_point;
  d->post_multiplier = job.requant.multiplier;
  d->post_shift = job.requant.shift;
  d->rounding_mode = 1;
  d->coef_zero_point = job.weight_zero_point;
  d->out_zero_point = job.output_zero_point;
  d->out_x_size = d->out_x_stride = job.out_x;
  d->out_y_size = d->out_y_stride = job.out_y;
  d->out_z_size = job.out_z;
  d->tile_x = tiling.tile_x;
  d->tile_y = tiling.tile_y;
  d->out_address = output_address;
  d->kernel_address = kernel_address;
  d->depthwise = v8 && job.depthwise;
  apply_sram_plan(sram, d);
}

void fully_connected_shape(uint32_t inputs, uint32_t limit, uint32_t* x, uint32_t* y, uint32_t* z) {
  uint32_t fx = 1;
  for (uint32_t d = limit; d >= 1; --d) {
    if (inputs % d == 0) {
      fx = d;
      break;
    }
  }
  const uint32_t rest = inputs / fx;
  uint32_t fy = 1;
  for (uint32_t d = limit; d >= 1; --d) {
    if (rest % d == 0) {
      fy = d;
      break;
    }
  }
  *x = fx;
  *y = fy;
  *z = rest / fy;
}

LoweringError lower_fully_connected(uint32_t inputs, uint32_t outputs, ArrayView<const uint8_t> weights, ArrayView<const int32_t> bias,
                                    NpuQuantization input, NpuQuantization weight, NpuQuantization output, const VivVipChip& chip,
                                    VivVipNnJob* job) {
  if (inputs == 0 || outputs == 0 || outputs > kMaxImageZ) [[unlikely]] return LoweringError::BadDescription;
  if (inputs >= kFullyConnectedInputLimit) [[unlikely]] return LoweringError::FullyConnectedInputs;
  if (weights.size() != static_cast<uint64_t>(inputs) * outputs || (!bias.empty() && bias.size() != outputs)) [[unlikely]]
    return LoweringError::BadDescription;
  reset_job(job);
  uint32_t x = 0, y = 0, z = 0;
  const uint32_t kernel_limit = chip.kernel_max && chip.kernel_max < kFullyConnectedFactorLimit ? chip.kernel_max : kFullyConnectedFactorLimit;
  fully_connected_shape(inputs, kernel_limit, &x, &y, &z);
  if (z > kMaxKernelZ) [[unlikely]] return LoweringError::ImageSize;
  job->fully_connected = true;
  job->in_y = x;   // rows: a, kernel_xy_size
  job->in_x = y;   // columns: b, kernel_y_size
  job->in_z = z;
  job->kernel_xy = x;
  job->kernel_y = y;
  job->out_x = job->out_y = job->result_x = job->result_y = 1;
  job->out_z = outputs;
  job->input_zero_point = input.zero_point;
  job->input_scale_bits = input.scale_bits;
  job->weight_zero_point = weight.zero_point;
  job->weight_scale_bits = weight.scale_bits;
  job->output_zero_point = output.zero_point;
  job->output_scale_bits = output.scale_bits;
  if (!job->weights.append(weights)) [[unlikely]] return LoweringError::OutOfMemory;
  if (!job->biases.resize(outputs)) [[unlikely]] return LoweringError::OutOfMemory;
  for (uint32_t oc = 0; oc < outputs; ++oc) job->biases[oc] = bias.empty() ? 0 : bias[oc];
  return finish_quantisation(chip, job);
}

LoweringError lower_addition(uint32_t height, uint32_t width, uint32_t channels, NpuQuantization a, NpuQuantization b, NpuQuantization output,
                             bool subtract, const VivVipChip& chip, VivVipNnJob* job) {
  if (!height || !width || !channels) [[unlikely]] return LoweringError::BadDescription;
  if (!quantized::scale_usable(a.scale_bits) || !quantized::scale_usable(b.scale_bits) || !quantized::scale_usable(output.scale_bits)) [[unlikely]]
    return LoweringError::Scale;
  reset_job(job);
  job->in_x = width;
  job->in_y = height;
  job->in_z = 2 * channels;
  job->out_x = job->result_x = width;
  job->out_y = job->result_y = height;
  job->out_z = channels;
  job->kernel_xy = job->kernel_y = 1;
  if (const LoweringError e = check_sizes(*job); e != LoweringError::None) [[unlikely]] return e;

  // Weights for the set {0, 1, m} with m = s2 / s1 (negative for a subtraction): ws = (max(1, m) - min(0, m)) / 255, wzp = round(-min(0, m)
  // / ws), w1 = wzp + round(1 / ws), w2 = wzp + round(m / ws). The core then computes s1 ws ((w1 - wzp)(a - z1) + (w2 - wzp)(b - z1)), and
  // the bias (w2 - wzp)(z1 - z2) turns b's zero point from z1 into z2.
  sf::Env env;
  constexpr uint64_t kOne = 0x3FF0000000000000ull, kZero = 0, k255 = 0x406FE00000000000ull;
  const uint64_t s1 = sf::convert(sf::Format::F32, sf::Format::F64, a.scale_bits, env);
  const uint64_t s2 = sf::convert(sf::Format::F32, sf::Format::F64, b.scale_bits, env);
  uint64_t m = sf::div(sf::Format::F64, s2, s1, env);
  if (subtract) m = sf::negate(sf::Format::F64, m);
  const uint64_t high = sf::maximum(sf::Format::F64, m, kOne, env);
  const uint64_t low = sf::minimum(sf::Format::F64, m, kZero, env);
  const uint32_t ws32 = static_cast<uint32_t>(sf::convert(sf::Format::F64, sf::Format::F32, sf::div(sf::Format::F64, sf::sub(sf::Format::F64, high, low, env), k255, env), env));
  if (!positive_normal(ws32)) [[unlikely]] return LoweringError::Scale;
  const uint64_t ws = sf::convert(sf::Format::F32, sf::Format::F64, ws32, env);
  const int64_t zero = round_away(sf::div(sf::Format::F64, sf::negate(sf::Format::F64, low), ws, env));
  const uint8_t wzp = clamp_byte(zero);
  const uint8_t w1 = clamp_byte(wzp + round_away(sf::div(sf::Format::F64, kOne, ws, env)));
  const uint8_t w2 = clamp_byte(wzp + round_away(sf::div(sf::Format::F64, m, ws, env)));

  job->input_zero_point = a.zero_point;
  job->input_scale_bits = a.scale_bits;
  job->weight_zero_point = wzp;
  job->weight_scale_bits = ws32;
  job->output_zero_point = output.zero_point;
  job->output_scale_bits = output.scale_bits;
  const uint32_t z_count = 2 * channels;
  const bool filled = job->weights.append_filled(static_cast<uint64_t>(channels) * z_count, [&](ByteView out) {
    uint64_t at = 0;
    for (uint32_t oc = 0; oc < channels; ++oc)
      for (uint32_t z = 0; z < z_count; ++z) out[at++] = z == oc ? w1 : z == oc + channels ? w2 : wzp;
    return true;
  });
  if (!filled) [[unlikely]] return LoweringError::OutOfMemory;
  if (!job->biases.resize(channels)) [[unlikely]] return LoweringError::OutOfMemory;
  const int32_t bias = (static_cast<int32_t>(w2) - wzp) * (static_cast<int32_t>(a.zero_point) - b.zero_point);
  for (uint32_t oc = 0; oc < channels; ++oc) job->biases[oc] = bias;
  return finish_quantisation(chip, job);
}

}  // namespace hardware::viv_vip
