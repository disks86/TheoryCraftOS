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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipCoefficients.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChips.hpp"

namespace hardware::viv_vip {

const char* coefficient_error_name(CoefficientError error) {
  switch (error) {
    case CoefficientError::None: return "none";
    case CoefficientError::BadShape: return "kernel shape or views do not agree";
    case CoefficientError::TooManyKernels: return "kernels per core do not fit 16 bits";
    case CoefficientError::BadSuperblocks: return "superblock count does not fit the kernels";
    case CoefficientError::BadCores: return "NN core count out of range";
    case CoefficientError::HeaderCores: return "NN v8 header describes at most 9 cores";
    case CoefficientError::BadZrlBits: return "run-length width above 8";
    case CoefficientError::TooLarge: return "coefficient buffer exceeds 32 bits";
    case CoefficientError::OutOfMemory: return "out of memory";
  }
  return "?";
}

namespace {

constexpr uint32_t kMaxCores = sizeof(VivVipCoefficientInfo{}.stream_bytes) / sizeof(uint32_t);
constexpr uint32_t kMaxKernelExtent = 15;          // kernel_xy_size and kernel_y_size are 4 bits
constexpr uint32_t kMaxKernelDepth = (1u << 20) - 1;   // kernel_z_size is 20 bits

constexpr uint32_t ceil_div(uint32_t a, uint32_t b) { return a / b + (a % b != 0); }
constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// A little-endian bit stream (11.5): values are appended from bit 0 of the first 32-bit word. With no buffer it only counts, for the z
// search. A failed append leaves `ok` false; the caller checks it once at the end.
class BitWriter {
 public:
  explicit BitWriter(ByteBuffer* out) : out_(out) {}

  void put(uint32_t value, uint32_t bits) {
    if (bits == 0) return;
    const uint64_t masked = bits == 32 ? value : (value & ((1u << bits) - 1u));
    accumulator_ |= masked << fill_;
    fill_ += bits;
    bits_ += bits;
    if (fill_ >= 32) {
      if (out_ && !out_->put32(static_cast<uint32_t>(accumulator_))) [[unlikely]] ok_ = false;
      accumulator_ >>= 32;
      fill_ -= 32;
    }
  }
  // Zero bits up to the next multiple of `bits` (32 or 512) counted from the writer's start.
  void pad_to(uint32_t bits) {
    while (bits_ % bits != 0) {
      const uint64_t gap = bits - bits_ % bits;
      const uint32_t room = 32 - fill_;
      put(0, gap < room ? static_cast<uint32_t>(gap) : room);
    }
  }
  uint64_t bits() const { return bits_; }
  bool ok() const { return ok_; }

 private:
  ByteBuffer* out_;
  uint64_t accumulator_ = 0;
  uint32_t fill_ = 0;
  uint64_t bits_ = 0;
  bool ok_ = true;
};

// The geometry checks both formats share.
CoefficientError check_common(const VivVipKernelSet& k, uint32_t nn_cores, uint64_t kernel_values) {
  if (nn_cores == 0 || nn_cores > kMaxCores) [[unlikely]] return CoefficientError::BadCores;
  if (k.output_channels == 0 || k.input_channels == 0 || k.kernel_xy == 0 || k.kernel_y == 0) [[unlikely]] return CoefficientError::BadShape;
  if (k.kernel_xy > kMaxKernelExtent || k.kernel_y > kMaxKernelExtent || k.input_channels > kMaxKernelDepth) [[unlikely]]
    return CoefficientError::BadShape;
  if (k.biases.size() != k.output_channels) [[unlikely]] return CoefficientError::BadShape;
  if (kernel_values > UINT32_MAX / k.output_channels) [[unlikely]] return CoefficientError::TooLarge;
  if (k.weights.size() != kernel_values * k.output_channels) [[unlikely]] return CoefficientError::BadShape;
  return CoefficientError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// NN v7 (11.5)

enum class V7Order : uint8_t { Core6, Interleaved, Sequential };

// The zero-run-length coder of 11.5: a zero-point byte is held back as a count; any other byte (or any byte once the count is at its
// largest) is written as the record (count, byte). flush() writes what is held back as (count - 1, zero point).
class V7Coder {
 public:
  V7Coder(BitWriter& writer, uint32_t zrl_bits, uint8_t zero_point)
      : writer_(writer), zrl_bits_(zrl_bits), max_run_((1u << zrl_bits) - 1u), zero_point_(zero_point) {}

  void byte(uint8_t value) {
    if (zrl_bits_ == 0) {
      writer_.put(value, 8);
      return;
    }
    if (count_ < max_run_ && value == zero_point_) {
      ++count_;
      return;
    }
    writer_.put(count_, zrl_bits_);
    writer_.put(value, 8);
    count_ = 0;
  }
  void flush() {
    if (count_ == 0) return;
    writer_.put(count_ - 1, zrl_bits_);
    writer_.put(zero_point_, 8);
    count_ = 0;
  }
  // A 32-bit field (bias, output offset) after the pending zero points.
  void field(uint32_t value) {
    flush();
    writer_.put(value, 32);
  }

 private:
  BitWriter& writer_;
  uint32_t zrl_bits_;
  uint32_t max_run_;
  uint8_t zero_point_;
  uint32_t count_ = 0;
};

struct V7Plan {
  const VivVipKernelSet* k = nullptr;
  uint32_t cores_used = 0;
  uint32_t kernels_per_core = 0;
  uint32_t superblocks = 0;
  V7Order order = V7Order::Sequential;
  bool split_b = false;   // sequential order: b split at 3
};

// Weight [oc][z][a][b]; channels past OC (the last core's padding) are zero-point kernels.
uint8_t v7_weight(const V7Plan& p, uint32_t oc, uint32_t z, uint32_t a, uint32_t b) {
  const VivVipKernelSet& k = *p.k;
  if (oc >= k.output_channels) return k.weight_zero_point;
  const uint64_t index = ((static_cast<uint64_t>(oc) * k.input_channels + z) * k.kernel_xy + a) * k.kernel_y + b;
  return k.weights[index];
}

// bias - Σ (w - wzp) x in_zp over the whole kernel, as 32-bit two's complement.
uint32_t v7_bias(const V7Plan& p, uint32_t oc) {
  const VivVipKernelSet& k = *p.k;
  if (oc >= k.output_channels) return 0;
  const uint64_t values = static_cast<uint64_t>(k.input_channels) * k.kernel_xy * k.kernel_y;
  const ConstByteView kernel = k.weights.subview(values * oc, values);
  int64_t sum = 0;
  for (const uint8_t w : kernel) sum += static_cast<int32_t>(w) - static_cast<int32_t>(k.weight_zero_point);
  return static_cast<uint32_t>(static_cast<int64_t>(k.biases[oc]) - sum * k.input_zero_point);
}

uint32_t v7_output_offset(const V7Plan& p, uint32_t oc) {
  if (p.k->addition) return static_cast<uint32_t>(p.k->addition_offset);
  return p.k->output_plane * oc;   // checked against overflow in plan_v7
}

// One input channel z of a kernel in the a-pair order of 11.5: for each pair of a values, b below the split for the first a then the
// second, then (split) b from the split upwards for the first a then the second. The bias follows the kernel's very first weight.
void v7_plane(const V7Plan& p, V7Coder& coder, uint32_t oc, uint32_t z, bool split) {
  const uint32_t k1 = p.k->kernel_xy, k2 = p.k->kernel_y;
  const uint32_t low = split && k2 > 3 ? 3 : k2;
  for (uint32_t a0 = 0; a0 < k1; a0 += 2) {
    const uint32_t a_end = a0 + 2 < k1 ? a0 + 2 : k1;
    for (uint32_t a = a0; a < a_end; ++a) {
      for (uint32_t b = 0; b < low; ++b) {
        coder.byte(v7_weight(p, oc, z, a, b));
        if ((z | a | b) == 0) coder.field(v7_bias(p, oc));
      }
    }
    if (low < k2) {
      for (uint32_t a = a0; a < a_end; ++a)
        for (uint32_t b = low; b < k2; ++b) coder.byte(v7_weight(p, oc, z, a, b));
    }
  }
}

// One core's stream (11.5), appended to `writer` (which starts at the stream's first bit).
void v7_core(const V7Plan& p, BitWriter& writer, uint32_t core, uint32_t zrl_bits) {
  const VivVipKernelSet& k = *p.k;
  V7Coder coder(writer, zrl_bits, k.weight_zero_point);
  writer.put(zrl_bits, 8);
  writer.put(p.kernels_per_core, 16);
  const uint32_t full = ceil_div(p.kernels_per_core, p.superblocks);
  for (uint32_t s = 0; s < p.superblocks; ++s) {
    const uint32_t in_superblock = s + 1 == p.superblocks ? p.kernels_per_core - full * (p.superblocks - 1) : full;
    const uint32_t base = s * full * p.cores_used + core * in_superblock;
    switch (p.order) {
      case V7Order::Core6: {
        const uint32_t stride = k.input_channels < 6 ? k.input_channels : 6;
        const uint32_t blocks = ceil_div(k.input_channels, stride);
        for (uint32_t block = 0; block < blocks; ++block) {
          for (uint32_t i = 0; i < in_superblock; ++i) {
            const uint32_t oc = base + i;
            for (uint32_t j = 0; j < stride; ++j) {
              const uint32_t z = block * stride + j;
              if (z >= k.input_channels) break;
              coder.byte(v7_weight(p, oc, z, 0, 0));
              if (z == 0) coder.field(v7_bias(p, oc));
            }
            if (block + 1 == blocks) coder.field(v7_output_offset(p, oc));
          }
        }
        break;
      }
      case V7Order::Interleaved:
        for (uint32_t z = 0; z < k.input_channels; ++z) {
          for (uint32_t i = 0; i < in_superblock; ++i) {
            const uint32_t oc = base + i;
            v7_plane(p, coder, oc, z, true);
            if (z + 1 == k.input_channels) coder.field(v7_output_offset(p, oc));
          }
          // Mesa's flush in the last superblock (11.5): harmless, kept for an identical stream.
          if (s + 1 == p.superblocks) coder.flush();
        }
        break;
      case V7Order::Sequential:
        for (uint32_t i = 0; i < in_superblock; ++i) {
          const uint32_t oc = base + i;
          v7_plane(p, coder, oc, 0, p.split_b);
          coder.field(v7_output_offset(p, oc));
        }
        break;
    }
  }
  coder.flush();
  writer.pad_to(32);
}

CoefficientError plan_v7(const VivVipKernelSet& k, uint32_t nn_cores, uint32_t superblocks, V7Plan* plan) {
  const uint64_t kernel_values = static_cast<uint64_t>(k.input_channels) * k.kernel_xy * k.kernel_y;
  if (const CoefficientError e = check_common(k, nn_cores, kernel_values); e != CoefficientError::None) [[unlikely]] return e;
  if (k.addition && (k.output_channels != 1 || k.input_channels != 1)) [[unlikely]] return CoefficientError::BadShape;
  plan->k = &k;
  plan->cores_used = k.output_channels < nn_cores ? k.output_channels : nn_cores;
  plan->kernels_per_core = ceil_div(k.output_channels, plan->cores_used);
  if (plan->kernels_per_core > 0xFFFF) [[unlikely]] return CoefficientError::TooManyKernels;
  if (superblocks == 0 || superblocks > plan->kernels_per_core) [[unlikely]] return CoefficientError::BadSuperblocks;
  plan->superblocks = superblocks;
  const uint64_t padded = static_cast<uint64_t>(plan->cores_used) * plan->kernels_per_core;
  if (!k.addition && static_cast<uint64_t>(k.output_plane) * padded > UINT32_MAX) [[unlikely]] return CoefficientError::TooLarge;
  const bool pointwise = k.pointwise && k.kernel_xy == 1 && k.kernel_y == 1;
  plan->order = pointwise && k.output_channels > 8 ? V7Order::Core6 : k.input_channels > 1 ? V7Order::Interleaved : V7Order::Sequential;
  plan->split_b = k.depthwise || k.input_x_size > 64;
  return CoefficientError::None;
}

// The sum of the core streams' sizes before their 64-byte rounding: what the z search minimises (the header is the same for every z).
uint64_t v7_stream_bytes(const V7Plan& p, uint32_t zrl_bits) {
  uint64_t total = 0;
  for (uint32_t core = 0; core < p.cores_used; ++core) {
    BitWriter counter(nullptr);
    v7_core(p, counter, core, zrl_bits);
    total += counter.bits() / 8;
  }
  return total;
}

CoefficientError write_v7(const V7Plan& p, uint32_t nn_cores, uint32_t zrl_bits, ByteBuffer& out, VivVipCoefficientInfo* info) {
  out.clear();
  const uint32_t header = static_cast<uint32_t>(align_up(4ull * nn_cores, kV7StreamAlignment));
  if (!out.put_zeros(header)) [[unlikely]] return CoefficientError::OutOfMemory;
  VivVipCoefficientInfo result;
  result.cores_used = p.cores_used;
  result.kernels_per_core = p.kernels_per_core;
  result.zrl_bits = zrl_bits;
  result.padded_channels = p.cores_used * p.kernels_per_core;
  uint64_t largest = 0;
  for (uint32_t core = 0; core < p.cores_used; ++core) {
    const uint64_t start = out.size();
    BitWriter writer(&out);
    v7_core(p, writer, core, zrl_bits);
    if (!writer.ok()) [[unlikely]] return CoefficientError::OutOfMemory;
    const uint64_t size = out.size() - start;
    const uint64_t aligned = align_up(size, kV7StreamAlignment);
    if (!out.put_zeros(aligned - size)) [[unlikely]] return CoefficientError::OutOfMemory;
    if (out.size() > UINT32_MAX) [[unlikely]] return CoefficientError::TooLarge;
    if (!out.patch32(4ull * core, static_cast<uint32_t>(aligned))) [[unlikely]] return CoefficientError::OutOfMemory;
    result.stream_bytes[core] = static_cast<uint32_t>(aligned);
    largest = aligned > largest ? aligned : largest;
  }
  const uint64_t cache = largest * p.cores_used;
  if (cache > UINT32_MAX) [[unlikely]] return CoefficientError::TooLarge;
  result.cache_bytes = static_cast<uint32_t>(cache);
  result.total_bytes = static_cast<uint32_t>(out.size());
  if (info) *info = result;
  return CoefficientError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// NN v8 (11.6)

// Part 0 of each symbol (the low bit of the payload goes to bit 2 for symbols 0 and 1), and which symbols carry the payload's low bit
// outside part 2.
constexpr uint8_t kPart0[8] = {0, 1, 7, 3, 6, 2, 2, 2};
constexpr uint8_t kPart1[8] = {0, 0, 0, 0, 0, 1, 2, 0};
constexpr bool kLsbOutside[8] = {true, true, false, false, false, true, false, false};

// The compare-exchange network of 11.6.
constexpr uint8_t kSortNetwork[19][2] = {{0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}, {0, 1}, {2, 3},
                                         {4, 5}, {6, 7}, {2, 4}, {3, 5}, {1, 4}, {3, 6}, {1, 2}, {3, 4}, {5, 6}};

// The pipelined pair order of 11.6: when pair k is complete, both part 0s; the part 1s of pair k - 1; the part 2s of pair k - 2.
class V8Pipe {
 public:
  V8Pipe(BitWriter& writer, uint32_t symbol_map) : writer_(writer), symbol_map_(symbol_map) {}

  void value(uint8_t v) {
    const VivVipV8Code code = v8_code(v, symbol_map_);
    ++values_;
    if (!half_) {
      first_ = code;
      half_ = true;
      return;
    }
    half_ = false;
    pair(first_, code);
  }
  // End of stream: one 0x00 when the count is odd, then two filler pairs whose part 0 is 4 (odd) or 0 (even).
  void finish() {
    const uint8_t filler_part0 = (values_ & 1) ? 4 : 0;
    if (values_ & 1) value(0);
    VivVipV8Code filler;
    filler.part0 = filler_part0;
    pair(filler, filler);
    pair(filler, filler);
  }

 private:
  void pair(const VivVipV8Code& a, const VivVipV8Code& b) {
    writer_.put(a.part0, 3);
    writer_.put(b.part0, 3);
    if (pairs_ >= 1) {
      if (previous_[0].has_part1) writer_.put(previous_[0].part1, 2);
      if (previous_[1].has_part1) writer_.put(previous_[1].part1, 2);
    }
    if (pairs_ >= 2) {
      writer_.put(older_[0].part2, older_[0].part2_bits);
      writer_.put(older_[1].part2, older_[1].part2_bits);
    }
    older_[0] = previous_[0];
    older_[1] = previous_[1];
    previous_[0] = a;
    previous_[1] = b;
    ++pairs_;
  }

  BitWriter& writer_;
  uint32_t symbol_map_;
  VivVipV8Code first_, previous_[2], older_[2];
  bool half_ = false;
  uint64_t values_ = 0;
  uint64_t pairs_ = 0;
};

struct V8Plan {
  const VivVipKernelSet* k = nullptr;
  uint32_t nn_cores = 0;
  uint32_t cores_used = 0;
  uint32_t superblocks = 0;
  uint32_t full = 0;          // kernels per core in a full superblock: ceil(OC / (NN cores x S))
  uint32_t remaining = 0;     // channels of the last superblock
  uint32_t kernel_values = 0; // n: Z x K1 x K2, or K1 x K2 for depthwise
  uint32_t block = 0;         // 9, or max(n, 9) for depthwise
};

uint32_t v8_kernels_in(const V8Plan& p, uint32_t superblock, uint32_t core) {
  return superblock + 1 == p.superblocks ? v8_core_kernels(p.remaining, p.cores_used, core) : p.full;
}

// First channel of core c in superblock s for an ordinary convolution: the cores take contiguous ranges in order (11.6).
uint32_t v8_first_channel(const V8Plan& p, uint32_t s, uint32_t core) {
  uint32_t start = s * p.full * p.cores_used;
  for (uint32_t c = 0; c < core; ++c) start += v8_kernels_in(p, s, c);
  return start;
}

// Output channel of kernel i of core c in superblock s (11.6, channel selection); `first` from v8_first_channel.
uint32_t v8_channel(const V8Plan& p, uint32_t s, uint32_t core, uint32_t first, uint32_t i) {
  const uint32_t oc_count = p.k->output_channels;
  if (!p.k->depthwise) return first + i;
  uint32_t oc = (p.cores_used - core - 1) + p.cores_used * p.full * s + i * p.nn_cores;
  const uint32_t rest = oc_count % p.nn_cores;
  if (oc_count > 1 && oc >= oc_count - rest) oc -= p.nn_cores - rest;
  return oc;
}

// Calls `emit(value)` for every value of core c's stream in order, before the end-of-stream code.
template <class Emit>
void v8_core_values(const V8Plan& p, uint32_t core, Emit&& emit) {
  const VivVipKernelSet& k = *p.k;
  const uint32_t count = v8_core_kernels(k.output_channels, p.cores_used, core);
  emit(static_cast<uint8_t>(count));
  emit(static_cast<uint8_t>(count >> 8));
  const uint32_t blocks = ceil_div(p.kernel_values, p.block);
  const uint32_t tail = k.depthwise && p.block % 9 ? 9 - p.block % 9 : 0;
  for (uint32_t s = 0; s < p.superblocks; ++s) {
    const uint32_t kernels = v8_kernels_in(p, s, core);
    const uint32_t first = v8_first_channel(p, s, core);
    for (uint32_t block = 0; block < blocks; ++block) {
      for (uint32_t i = 0; i < kernels; ++i) {
        const uint32_t oc = v8_channel(p, s, core, first, i);
        const ConstByteView kernel = k.weights.subview(static_cast<uint64_t>(oc) * p.kernel_values, p.kernel_values);
        for (uint32_t j = 0; j < p.block; ++j) {
          const uint32_t position = block * p.block + j;
          emit(position < p.kernel_values ? static_cast<uint8_t>(kernel[position] - k.weight_zero_point) : uint8_t{0});
        }
        for (uint32_t j = 0; j < tail; ++j) emit(uint8_t{0});
      }
    }
  }
}

CoefficientError plan_v8(const VivVipKernelSet& k, uint32_t nn_cores, uint32_t superblocks, V8Plan* plan) {
  const uint64_t kernel_values = k.depthwise ? static_cast<uint64_t>(k.kernel_xy) * k.kernel_y
                                             : static_cast<uint64_t>(k.input_channels) * k.kernel_xy * k.kernel_y;
  if (const CoefficientError e = check_common(k, nn_cores, kernel_values); e != CoefficientError::None) [[unlikely]] return e;
  if (nn_cores > kV8HeaderMaxCores) [[unlikely]] return CoefficientError::HeaderCores;
  plan->k = &k;
  plan->nn_cores = nn_cores;
  plan->cores_used = k.output_channels < nn_cores ? k.output_channels : nn_cores;
  const uint32_t per_core = ceil_div(k.output_channels, plan->cores_used);
  if (per_core > 0xFFFF) [[unlikely]] return CoefficientError::TooManyKernels;
  if (superblocks == 0 || superblocks > per_core) [[unlikely]] return CoefficientError::BadSuperblocks;
  // The depthwise selection subtracts NN cores - OC mod NN cores from the last channels, which leaves the range when fewer channels than
  // cores share more than one core (Mesa's formula; the document gives no other).
  if (k.depthwise && k.output_channels > 1 && k.output_channels < nn_cores) [[unlikely]] return CoefficientError::BadShape;
  plan->superblocks = superblocks;
  plan->full = ceil_div(k.output_channels, nn_cores * superblocks);
  const uint64_t before_last = static_cast<uint64_t>(plan->cores_used) * (superblocks - 1) * plan->full;
  if (before_last > k.output_channels) [[unlikely]] return CoefficientError::BadSuperblocks;
  plan->remaining = static_cast<uint32_t>(k.output_channels - before_last);
  plan->kernel_values = static_cast<uint32_t>(kernel_values);
  plan->block = k.depthwise && kernel_values > 9 ? static_cast<uint32_t>(kernel_values) : 9;
  // Every channel must be selected once and stay in range.
  uint64_t selected = 0;
  for (uint32_t s = 0; s < superblocks; ++s) {
    for (uint32_t c = 0; c < plan->cores_used; ++c) {
      const uint32_t kernels = v8_kernels_in(*plan, s, c);
      const uint32_t first = v8_first_channel(*plan, s, c);
      selected += kernels;
      for (uint32_t i = 0; i < kernels; ++i)
        if (v8_channel(*plan, s, c, first, i) >= k.output_channels) [[unlikely]] return CoefficientError::BadSuperblocks;
    }
  }
  if (selected != k.output_channels) [[unlikely]] return CoefficientError::BadSuperblocks;
  return CoefficientError::None;
}

// bias + Σ (w - wzp) x (128 - in_zp) over the kernel (11.6).
uint32_t v8_bias(const V8Plan& p, uint32_t oc) {
  const VivVipKernelSet& k = *p.k;
  const ConstByteView kernel = k.weights.subview(static_cast<uint64_t>(oc) * p.kernel_values, p.kernel_values);
  int64_t sum = 0;
  for (const uint8_t w : kernel) sum += static_cast<int32_t>(w) - static_cast<int32_t>(k.weight_zero_point);
  return static_cast<uint32_t>(static_cast<int64_t>(k.biases[oc]) + sum * (128 - static_cast<int32_t>(k.input_zero_point)));
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------

CoefficientError encode_coefficients_v7_with(const VivVipKernelSet& kernels, uint32_t nn_cores, uint32_t zrl_bits, uint32_t superblocks,
                                             ByteBuffer& out, VivVipCoefficientInfo* info) {
  if (zrl_bits > kMaxZrlBits) [[unlikely]] return CoefficientError::BadZrlBits;
  V7Plan plan;
  if (const CoefficientError e = plan_v7(kernels, nn_cores, superblocks, &plan); e != CoefficientError::None) [[unlikely]] return e;
  return write_v7(plan, nn_cores, zrl_bits, out, info);
}

CoefficientError encode_coefficients_v7(const VivVipKernelSet& kernels, uint32_t nn_cores, uint32_t max_zrl_bits, uint32_t superblocks,
                                        ByteBuffer& out, VivVipCoefficientInfo* info) {
  if (max_zrl_bits > kMaxZrlBits) [[unlikely]] return CoefficientError::BadZrlBits;
  V7Plan plan;
  if (const CoefficientError e = plan_v7(kernels, nn_cores, superblocks, &plan); e != CoefficientError::None) [[unlikely]] return e;
  // Additions and 1x1 kernels rarely have zero runs worth coding (Mesa: z = 0). Otherwise from the widest z down, keeping the smallest
  // (the narrower one on a tie) and stopping once the size grows.
  uint32_t best_bits = 0;
  const bool one_by_one = kernels.kernel_xy == 1 && kernels.kernel_y == 1 && kernels.pointwise;
  if (!kernels.addition && !one_by_one) {
    uint64_t best = UINT64_MAX;
    for (int32_t z = static_cast<int32_t>(max_zrl_bits); z >= 0; --z) {
      const uint64_t size = v7_stream_bytes(plan, static_cast<uint32_t>(z));
      if (size > best) break;
      best = size;
      best_bits = static_cast<uint32_t>(z);
    }
  }
  return write_v7(plan, nn_cores, best_bits, out, info);
}

uint32_t v8_bit_length(uint8_t value) {
  const uint32_t sign = value >> 7;
  const uint32_t magnitude = (sign ? ~value : value) & 0xFFu;
  return magnitude ? 32u - static_cast<uint32_t>(__builtin_clz(magnitude)) : 0u;
}

VivVipV8Code v8_code(uint8_t value, uint32_t symbol_map) {
  const uint32_t sign = value >> 7;
  const uint32_t magnitude = (sign ? ~value : value) & 0xFFu;
  const uint32_t length = v8_bit_length(value);
  // The payload: the magnitude without its top bit, then the sign; a single sign bit for a magnitude of 0.
  const uint32_t payload = length ? (((magnitude & ~(1u << (length - 1))) << 1) | sign) : sign;
  const uint32_t payload_bits = length ? length : 1;
  uint32_t symbol = 0;
  for (uint32_t s = 0; s < 8; ++s) symbol = ((symbol_map >> (4 * s)) & 0xF) == length ? s : symbol;
  const uint32_t lsb = payload & 1;
  VivVipV8Code code;
  code.part0 = static_cast<uint8_t>(kPart0[symbol] | (symbol < 2 ? lsb << 2 : 0));
  code.has_part1 = code.part0 == 2;
  code.part1 = static_cast<uint8_t>(kPart1[symbol] | (symbol == 5 ? lsb << 1 : 0));
  code.part2 = static_cast<uint8_t>(kLsbOutside[symbol] ? payload >> 1 : payload);
  code.part2_bits = static_cast<uint8_t>(kLsbOutside[symbol] ? payload_bits - 1 : payload_bits);
  return code;
}

uint32_t v8_symbol_map(const uint32_t (&histogram)[8]) {
  uint8_t length[8] = {0, 1, 2, 3, 4, 5, 6, 7};
  for (const auto& exchange : kSortNetwork) {
    uint8_t& a = length[exchange[0]];
    uint8_t& b = length[exchange[1]];
    if (histogram[a] < histogram[b]) {
      const uint8_t t = a;
      a = b;
      b = t;
    }
  }
  uint32_t map = 0;
  for (uint32_t i = 0; i < 8; ++i) map |= static_cast<uint32_t>(length[i]) << (4 * i);
  return map;
}

CoefficientError encode_coefficients_v8(const VivVipKernelSet& kernels, uint32_t nn_cores, uint32_t superblocks, ByteBuffer& out,
                                        VivVipCoefficientInfo* info) {
  V8Plan plan;
  if (const CoefficientError e = plan_v8(kernels, nn_cores, superblocks, &plan); e != CoefficientError::None) [[unlikely]] return e;
  // The symbol map from the bit lengths of every value the streams code (the end-of-stream 0x00 aside).
  uint32_t histogram[8] = {};
  for (uint32_t core = 0; core < plan.cores_used; ++core) v8_core_values(plan, core, [&](uint8_t v) { ++histogram[v8_bit_length(v)]; });
  const uint32_t symbol_map = v8_symbol_map(histogram);

  out.clear();
  if (!out.put_zeros(kV8HeaderBytes)) [[unlikely]] return CoefficientError::OutOfMemory;
  const bool header_ok = out.patch8(kV8HeaderVersion.word, static_cast<uint8_t>(kV8Version << kV8HeaderVersion.shift)) &&
                         out.patch32(kV8HeaderSymbolMapOffset, symbol_map);
  if (!header_ok) [[unlikely]] return CoefficientError::OutOfMemory;
  VivVipCoefficientInfo result;
  result.cores_used = plan.cores_used;
  result.kernels_per_core = ceil_div(kernels.output_channels, plan.cores_used);
  result.symbol_map = symbol_map;
  for (uint32_t core = 0; core < plan.cores_used; ++core) {
    BitWriter writer(&out);
    V8Pipe pipe(writer, symbol_map);
    v8_core_values(plan, core, [&](uint8_t v) { pipe.value(v); });
    pipe.finish();
    const uint64_t bits = writer.bits();
    writer.pad_to(kV8StreamAlignmentBits);
    if (!writer.ok()) [[unlikely]] return CoefficientError::OutOfMemory;
    if (bits > UINT32_MAX || out.size() > UINT32_MAX) [[unlikely]] return CoefficientError::TooLarge;
    if (!out.patch32(kV8HeaderStreamSizeOffset + 4ull * core, static_cast<uint32_t>(bits))) [[unlikely]] return CoefficientError::OutOfMemory;
    result.stream_bytes[core] = static_cast<uint32_t>(bits);
  }
  for (uint32_t oc = 0; oc < kernels.output_channels; ++oc) {
    if (!out.put32(v8_bias(plan, oc))) [[unlikely]] return CoefficientError::OutOfMemory;
  }
  if (out.size() > UINT32_MAX) [[unlikely]] return CoefficientError::TooLarge;
  result.total_bytes = static_cast<uint32_t>(out.size());
  result.cache_bytes = result.total_bytes;
  if (info) *info = result;
  return CoefficientError::None;
}

}  // namespace hardware::viv_vip
