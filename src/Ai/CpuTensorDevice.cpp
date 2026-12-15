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

#include "Ai/CpuTensorDevice.hpp"
#include "Math/FloatMath.hpp"
#include "Utility/AllocatedView.hpp"

namespace ai {

namespace {

// e^x to about 1e-6, for the activations and the softmax (fmath's is exact to 1e-9 and much slower).
inline float fast_exp(float x) {
  x = x < -87.0f ? -87.0f : x > 88.0f ? 88.0f : x;
  const float n = __builtin_floorf(x * 1.44269504f + 0.5f), r = x - n * 0.693359375f + n * 2.12194440e-4f;
  const float p = 1 + r * (1 + r * (0.5f + r * (0.166666667f + r * (4.1666666e-2f + r * (8.3333333e-3f + r * 1.3888889e-3f)))));
  return p * __builtin_bit_cast(float, static_cast<uint32_t>((static_cast<int32_t>(n) + 127) << 23));
}

// Half of 1 + erf(x / sqrt 2), by the fit 7.1.26 in Abramowitz and Stegun (exact to 1e-7).
inline float normal_share(float x) {
  const float u = (x < 0 ? -x : x) * 0.707106781f, t = 1 / (1 + 0.3275911f * u);
  const float tail = t * (0.254829592f + t * (-0.284496736f + t * (1.421413741f + t * (-1.453152027f + t * 1.061405429f)))) * fast_exp(-u * u) * 0.5f;
  return x < 0 ? tail : 1 - tail;
}

inline float activate(Activation activation, float x) {
  if (activation == Activation::Silu) return x / (1 + fast_exp(-x));
  if (activation == Activation::ExactGelu) return x * normal_share(x);
  // 0.5 x (1 + tanh(sqrt(2/pi) (x + 0.044715 x^3))), and (1 + tanh u) / 2 = 1 / (1 + e^-2u)
  const float u = 0.797884560803f * (x + 0.044715f * x * x * x);
  return x / (1 + fast_exp(-2 * u));
}

template <class T>
bool grow(allocators::IAllocator& allocator, ArrayView<T>* view, uint64_t count) {
  if (view->size() >= count) return true;
  release_view(allocator, *view);
  *view = allocate_view<T>(allocator, count, 64);
  return !view->empty();
}

constexpr uint32_t kRowsPerTask = 32;

}  // namespace

StringView device_kind_name(DeviceKind kind) {
  constexpr const char* kNames[] = {"TPU", "NPU", "GPU", "CPU"};
  return kNames[static_cast<uint32_t>(kind) & 3];
}

CpuTensorDevice::CpuTensorDevice(allocators::IAllocator& allocator, WorkerPool& pool, uint64_t memory) : allocator_(allocator), pool_(pool), buffers_(allocator), memory_(memory) {}

CpuTensorDevice::~CpuTensorDevice() {
  for (ByteView& b : buffers_.view()) release_view(allocator_, b);
  release_view(allocator_, quantized_);
  release_view(allocator_, scales_);
  release_view(allocator_, sums_);
  release_view(allocator_, scores_);
}

BufferId CpuTensorDevice::create_buffer(uint64_t bytes, bool) {
  if (bytes == 0 || bytes > memory_ - (used_ < memory_ ? used_ : memory_)) return 0;
  ByteView memory = allocate_view<uint8_t>(allocator_, bytes, 64);
  if (memory.empty()) [[unlikely]] return 0;
  uint32_t slot = 0;
  while (slot < buffers_.count() && !buffers_[slot].empty()) ++slot;
  if (slot == buffers_.count() && !buffers_.push_back(ByteView())) [[unlikely]] {
    release_view(allocator_, memory);
    return 0;
  }
  buffers_[slot] = memory;
  used_ += bytes;
  return slot + 1;
}

void CpuTensorDevice::destroy_buffer(BufferId buffer) {
  if (buffer == 0 || buffer > buffers_.count()) return;
  used_ -= buffers_[buffer - 1].size();
  release_view(allocator_, buffers_[buffer - 1]);
}

bool CpuTensorDevice::write(BufferId buffer, uint64_t offset, ConstByteView bytes) {
  ByteView part;
  return buffer && buffer <= buffers_.count() && buffers_[buffer - 1].try_subview(offset, bytes.size(), &part) && part.copy_from(bytes);
}

bool CpuTensorDevice::read(BufferId buffer, uint64_t offset, ByteView bytes) {
  ByteView part;
  return buffer && buffer <= buffers_.count() && buffers_[buffer - 1].try_subview(offset, bytes.size(), &part) && bytes.copy_from(part);
}

void CpuTensorDevice::multiply(const Weights& w, Floats x, Floats y, uint32_t count) {
  const uint64_t row_bytes = tensor_row_bytes(w.type, w.columns), columns = w.columns;
  const ArrayView<const uint8_t> weights = view<uint8_t>(w.buffer, w.offset, row_bytes * w.rows);
  const ArrayView<const float> in = floats(x, columns * count);
  const ArrayView<float> out = floats(y, uint64_t{w.rows} * count);
  if (failed_ || row_bytes == 0) [[unlikely]] {
    failed_ = true;
    return;
  }
  const VectorMath& math = pool_.math();
  const uint32_t tasks = (w.rows + kRowsPerTask - 1) / kRowsPerTask;
  if (is_float_type(w.type)) {
    pool_.run(tasks, [&](uint32_t task) {
      const uint32_t last = (task + 1) * kRowsPerTask < w.rows ? (task + 1) * kRowsPerTask : w.rows;
      for (uint32_t r = task * kRowsPerTask; r < last; ++r) {
        const ConstByteView row = weights.subview(r * row_bytes, row_bytes);
        for (uint32_t t = 0; t < count; ++t) {
          const ArrayView<const float> v = in.subview(t * columns, columns);
          float sum = 0;
          // (the tensors of a file are aligned to 32 bytes and their float rows are whole elements, so the casts hold)
          if (w.type == TensorType::F16) sum = math.dot_f16(row.cast<const uint16_t>().data(), v.data(), columns);
          else if (w.type == TensorType::F32) sum = math.dot_f32(row.cast<const float>().data(), v.data(), columns);
          else
            for (uint64_t i = 0; i < columns; ++i) sum += __builtin_bit_cast(float, static_cast<uint32_t>(row[i * 2] | row[i * 2 + 1] << 8) << 16) * v[i];
          out[uint64_t{t} * w.rows + r] = sum;
        }
      }
    });
    return;
  }
  // The inputs as integers, once for all rows.
  const uint64_t blocks = columns / 32 * count;
  if (!grow(allocator_, &quantized_, blocks * 32) || !grow(allocator_, &scales_, blocks) || !grow(allocator_, &sums_, blocks * 2)) [[unlikely]] {
    failed_ = true;
    return;
  }
  constexpr uint32_t kBlocksPerTask = 128;
  pool_.run(static_cast<uint32_t>((blocks + kBlocksPerTask - 1) / kBlocksPerTask), [&](uint32_t task) {
    const uint64_t first = uint64_t{task} * kBlocksPerTask, n = blocks - first < kBlocksPerTask ? blocks - first : kBlocksPerTask;
    const ArrayView<const float> from = in.subview(first * 32, n * 32);
    const ArrayView<int8_t> to = quantized_.subview(first * 32, n * 32);
    const ArrayView<float> sums = sums_.subview(first * 2, n * 2), scales = scales_.subview(first, n);
    for (uint64_t b = 0; b < n; ++b) scales[b] = math.quantize_32(from.data() + b * 32, to.data() + b * 32, sums.data() + b * 2);
  });
  const uint64_t unit_bytes = uint64_t{UnpackedWeights::kWeights} / tensor_type_info(w.type).block_weights * tensor_type_info(w.type).block_bytes;
  pool_.run(tasks, [&](uint32_t task) {
    const uint32_t last = (task + 1) * kRowsPerTask < w.rows ? (task + 1) * kRowsPerTask : w.rows;
    UnpackedWeights unpacked;
    for (uint32_t r = task * kRowsPerTask; r < last; ++r) {
      const ConstByteView row = weights.subview(r * row_bytes, row_bytes);
      for (uint32_t t = 0; t < count; ++t) out[uint64_t{t} * w.rows + r] = 0;
      for (uint64_t c = 0; c < columns; c += UnpackedWeights::kWeights) {
        const uint32_t n = math.unpack(w.type, row.subview(c / UnpackedWeights::kWeights * unit_bytes), &unpacked);
        for (uint32_t t = 0; t < count; ++t) {
          const uint64_t at = t * columns + c;
          const ArrayView<const int8_t> q = quantized_.subview(at, n);
          out[uint64_t{t} * w.rows + r] += math.dot_unpacked(unpacked, q.data(), scales_.subview(at / 32, n / 32).data(), sums_.subview(at / 16, n / 16).data(), n);
        }
      }
    }
  });
}

void CpuTensorDevice::normalize(Floats weight, Floats x, Floats y, uint32_t width, uint32_t count, float epsilon) {
  const ArrayView<const float> in = floats(x, uint64_t{width} * count), scale = weight.buffer ? floats(weight, width) : ArrayView<float>();
  const ArrayView<float> out = floats(y, uint64_t{width} * count);
  if (failed_) [[unlikely]] return;
  const VectorMath& math = pool_.math();
  constexpr uint32_t kPerTask = 8;
  pool_.run((count + kPerTask - 1) / kPerTask, [&](uint32_t task) {
    for (uint32_t t = task * kPerTask; t < count && t < (task + 1) * kPerTask; ++t) {
      const ArrayView<const float> from = in.subview(uint64_t{t} * width, width);
      const ArrayView<float> to = out.subview(uint64_t{t} * width, width);
      const float mean = math.dot_f32(from.data(), from.data(), width) / static_cast<float>(width);
      const float factor = 1.0f / static_cast<float>(fmath::sqrt(mean + epsilon));
      if (scale.empty())
        for (uint32_t i = 0; i < width; ++i) to[i] = from[i] * factor;
      else
        for (uint32_t i = 0; i < width; ++i) to[i] = from[i] * factor * scale[i];
    }
  });
}

void CpuTensorDevice::center(Floats x, Floats y, uint32_t width, uint32_t count) {
  const ArrayView<const float> in = floats(x, uint64_t{width} * count);
  const ArrayView<float> out = floats(y, uint64_t{width} * count);
  if (failed_) [[unlikely]] return;
  for (uint32_t t = 0; t < count; ++t) {
    const ArrayView<const float> from = in.subview(uint64_t{t} * width, width);
    const ArrayView<float> to = out.subview(uint64_t{t} * width, width);
    float sum = 0;
    for (const float f : from) sum += f;
    const float mean = sum / static_cast<float>(width);
    for (uint32_t i = 0; i < width; ++i) to[i] = from[i] - mean;
  }
}

void CpuTensorDevice::add(Floats a, float a_scale, Floats b, float b_scale, Floats y, uint32_t n) {
  const ArrayView<const float> left = floats(a, n), right = b.buffer ? floats(b, n) : ArrayView<float>();
  const ArrayView<float> out = floats(y, n);
  if (failed_) [[unlikely]] return;
  if (right.empty())
    for (uint32_t i = 0; i < n; ++i) out[i] = left[i] * a_scale;
  else
    for (uint32_t i = 0; i < n; ++i) out[i] = left[i] * a_scale + right[i] * b_scale;
}

void CpuTensorDevice::add_to_each(Floats bias, Floats x, uint32_t width, uint32_t count) {
  const ArrayView<const float> b = floats(bias, width);
  const ArrayView<float> v = floats(x, uint64_t{width} * count);
  if (failed_) [[unlikely]] return;
  for (uint32_t t = 0; t < count; ++t)
    for (uint32_t i = 0; i < width; ++i) v[uint64_t{t} * width + i] += b[i];
}

void CpuTensorDevice::gate(Activation activation, Floats gate, Floats up, Floats y, uint32_t n) {
  const ArrayView<const float> g = floats(gate, n), u = floats(up, n);
  const ArrayView<float> out = floats(y, n);
  if (failed_) [[unlikely]] return;
  constexpr uint32_t kPerTask = 4096;
  pool_.run((n + kPerTask - 1) / kPerTask, [&](uint32_t task) {
    for (uint32_t i = task * kPerTask; i < n && i < (task + 1) * kPerTask; ++i) out[i] = activate(activation, g[i]) * u[i];
  });
}

void CpuTensorDevice::rotate(Floats x, Floats turns, uint32_t heads, uint32_t width, uint32_t count, bool neighbours) {
  const uint32_t half = width / 2;
  const ArrayView<float> v = floats(x, uint64_t{heads} * width * count);
  const ArrayView<const float> turn = floats(turns, uint64_t{width} * count);
  if (failed_) [[unlikely]] return;
  const uint32_t step = neighbours ? 2 : 1, partner = neighbours ? 1 : half;
  pool_.run(count, [&](uint32_t t) {
    const ArrayView<const float> angle = turn.subview(uint64_t{t} * width, width);
    for (uint32_t h = 0; h < heads; ++h) {
      const ArrayView<float> head = v.subview((uint64_t{t} * heads + h) * width, width);
      for (uint32_t i = 0; i < half; ++i) {
        const float a = head[i * step], b = head[i * step + partner], c = angle[i * 2], s = angle[i * 2 + 1];
        head[i * step] = a * c - b * s;
        head[i * step + partner] = a * s + b * c;
      }
    }
  });
}

void CpuTensorDevice::store_keys(const AttentionLayout& a, Floats keys, Floats values, uint32_t past, uint32_t count) {
  const uint64_t width = uint64_t{a.kv_heads} * a.head_width, total = width * a.capacity;
  const ArrayView<const float> k = floats(keys, width * count), v = floats(values, width * count);
  const ArrayView<uint16_t> to_k = view<uint16_t>(a.keys, 0, total), to_v = view<uint16_t>(a.values, 0, total);
  if (failed_ || past > a.capacity || count > a.capacity - past) [[unlikely]] {
    failed_ = true;
    return;
  }
  const VectorMath& math = pool_.math();
  pool_.run(count, [&](uint32_t t) {
    for (uint32_t h = 0; h < a.kv_heads; ++h) {
      const uint64_t from = (uint64_t{t} * a.kv_heads + h) * a.head_width, to = (uint64_t{h} * a.capacity + past + t) * a.head_width;
      math.to_f16(k.subview(from, a.head_width).data(), to_k.subview(to, a.head_width).data(), a.head_width);
      math.to_f16(v.subview(from, a.head_width).data(), to_v.subview(to, a.head_width).data(), a.head_width);
    }
  });
}

void CpuTensorDevice::attend(const AttentionLayout& a, Floats queries, Floats y, uint32_t past, uint32_t count, uint32_t window, float scale, bool together) {
  const uint64_t width = uint64_t{a.heads} * a.head_width, total = uint64_t{a.kv_heads} * a.head_width * a.capacity;
  const ArrayView<const float> q = floats(queries, width * count);
  const ArrayView<float> out = floats(y, width * count);
  const ArrayView<const uint16_t> keys = view<uint16_t>(a.keys, 0, total), values = view<uint16_t>(a.values, 0, total);
  if (failed_ || past > a.capacity || count > a.capacity - past || !grow(allocator_, &scores_, uint64_t{count} * a.heads * (past + count))) [[unlikely]] {
    failed_ = true;
    return;
  }
  const VectorMath& math = pool_.math();
  const uint32_t share = a.heads / a.kv_heads;
  pool_.run(count * a.heads, [&](uint32_t task) {
    const uint32_t t = task / a.heads, h = task % a.heads, own = past + t + 1, begin = window && own > window ? own - window : 0, end = together ? past + count : own, n = end - begin;
    const ArrayView<const float> query = q.subview(uint64_t{task} * a.head_width, a.head_width);
    const ArrayView<float> result = out.subview(uint64_t{task} * a.head_width, a.head_width), score = scores_.subview(uint64_t{task} * (past + count), n);
    const uint64_t head = uint64_t{h / share} * a.capacity + begin;
    const ArrayView<const uint16_t> k = keys.subview(head * a.head_width, uint64_t{n} * a.head_width), v = values.subview(head * a.head_width, uint64_t{n} * a.head_width);
    float most = -3e38f;
    for (uint32_t i = 0; i < n; ++i) {
      score[i] = math.dot_f16(k.data() + uint64_t{i} * a.head_width, query.data(), a.head_width) * scale;
      most = score[i] > most ? score[i] : most;
    }
    float sum = 0;
    for (float& s : score) sum += s = fast_exp(s - most);
    result.fill(0);
    for (uint32_t i = 0; i < n; ++i) math.add_scaled_f16(result.data(), v.data() + uint64_t{i} * a.head_width, score[i] / sum, a.head_width);
  });
}

void CpuTensorDevice::gather(Floats x, Floats index, Floats y, uint32_t width, uint32_t count) {
  const ArrayView<const uint32_t> at = view<uint32_t>(index.buffer, index.offset, count);
  const ArrayView<float> out = floats(y, uint64_t{width} * count);
  for (uint32_t i = 0; i < count && !failed_; ++i) {
    const ArrayView<const float> row = floats(x.at(uint64_t{at[i]} * width), width);
    if (!failed_) (void)out.subview(uint64_t{i} * width, width).copy_from(row);
  }
}

void CpuTensorDevice::scatter_add(Floats x, Floats index, Floats scale, Floats y, uint32_t width, uint32_t count) {
  const ArrayView<const uint32_t> at = view<uint32_t>(index.buffer, index.offset, count);
  const ArrayView<const float> in = floats(x, uint64_t{width} * count), factor = floats(scale, count);
  for (uint32_t i = 0; i < count && !failed_; ++i) {
    const ArrayView<float> row = floats(y.at(uint64_t{at[i]} * width), width);
    for (uint32_t c = 0; c < width && !failed_; ++c) row[c] += in[uint64_t{i} * width + c] * factor[i];
  }
}

}  // namespace ai
