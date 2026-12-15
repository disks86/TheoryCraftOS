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


// Every operation of the assistant's GPU device against the CPU device or plain arithmetic, on the development machine's GPU (tests/ai_run.sh --check). Not one
// of the tests that run by themselves: it needs a GPU with a Vulkan driver.
#include <math.h>
#include <random>
#include <vector>
#include "Ai/CpuTensorDevice.hpp"
#include "AiHostGpu.hpp"

namespace {
int failures = 0;
void compare(const char* what, const std::vector<float>& a, const std::vector<float>& b, double tolerance) {
  double worst = 0, size = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    const double d = fabs(double(a[i]) - b[i]);
    worst = d > worst || d != d ? d : worst;
    size = fabs(b[i]) > size ? fabs(b[i]) : size;
  }
  const bool ok = a.size() == b.size() && worst <= tolerance * (size + 1e-6);
  printf("%-28s %s  (largest %.4g, worst error %.3g)\n", what, ok ? "ok" : "WRONG", size, worst);
  failures += !ok;
}
template <class T>
ConstByteView raw(const std::vector<T>& v) { return ConstByteView(reinterpret_cast<const uint8_t*>(v.data()), v.size() * sizeof(T)); }
}  // namespace

int run_gpu_check(allocators::IAllocator& allocator, ai::WorkerPool& pool, ai::ITensorDevice& gpu) {
  using namespace ai;
  CpuTensorDevice cpu(allocator, pool, uint64_t{4} << 30);
  std::mt19937 random(7);
  std::normal_distribution<float> normal(0, 1);
  const auto numbers = [&](size_t n) {
    std::vector<float> v(n);
    for (float& f : v) f = normal(random);
    return v;
  };
  const auto put = [&](ITensorDevice& d, ConstByteView bytes, uint64_t before) {
    const BufferId b = d.create_buffer(bytes.size() + before, true);
    if (!b || !d.write(b, before, bytes)) printf("no buffer\n"), ++failures;
    return b;
  };
  const auto get = [&](ITensorDevice& d, BufferId b, uint64_t offset, size_t n) {
    std::vector<float> v(n);
    if (!d.read(b, offset, ByteView(reinterpret_cast<uint8_t*>(v.data()), n * 4))) printf("not read\n"), ++failures;
    return v;
  };

  // Weights of every type: random bytes, with scales of a sensible size.
  for (const TensorType type : {TensorType::F32, TensorType::F16, TensorType::BF16, TensorType::Q8_0, TensorType::Q4_0, TensorType::Q4_1, TensorType::Q5_0, TensorType::Q5_1, TensorType::Q2_K,
                                TensorType::Q3_K, TensorType::Q4_K, TensorType::Q5_K, TensorType::Q6_K, TensorType::IQ4_NL, TensorType::IQ4_XS,
                                TensorType::IQ1_S, TensorType::IQ1_M, TensorType::IQ2_XXS, TensorType::IQ2_XS, TensorType::IQ2_S, TensorType::IQ3_XXS, TensorType::IQ3_S}) {
    const uint32_t columns = 768, rows = 77, count = 7;
    const uint64_t row_bytes = tensor_row_bytes(type, columns), before = tensor_type_info(type).block_bytes % 4 || is_float_type(type) ? (is_float_type(type) ? 36 : 34) : 36;
    std::vector<uint8_t> bytes(row_bytes * rows);
    for (uint8_t& b : bytes) b = static_cast<uint8_t>(random());
    const auto half_at = [&](size_t at) {
      const uint16_t h = float_to_half(normal(random) * 0.01f);
      bytes[at] = static_cast<uint8_t>(h), bytes[at + 1] = static_cast<uint8_t>(h >> 8);
    };
    const uint32_t block = tensor_type_info(type).block_bytes;
    for (size_t at = 0; at < bytes.size(); at += block) {
      if (type == TensorType::F32) {
        const float f = normal(random);
        memcpy(&bytes[at], &f, 4);
      } else if (type == TensorType::BF16) {
        const float f = normal(random);
        memcpy(&bytes[at], reinterpret_cast<const uint8_t*>(&f) + 2, 2);
      } else if (type == TensorType::Q2_K) half_at(at + 80), half_at(at + 82);
      else if (type == TensorType::Q3_K) half_at(at + 108);
      else if (type == TensorType::Q6_K) half_at(at + 208);
      else if (type == TensorType::IQ1_M) {      // (its scale: the top four bits of four numbers)
        const uint16_t h = float_to_half(normal(random) * 0.01f);
        for (uint32_t i = 0; i < 4; ++i) bytes[at + 49 + i * 2] = static_cast<uint8_t>((bytes[at + 49 + i * 2] & 15) | (h >> (4 * i) & 15) << 4);
      } else if (type == TensorType::F16) {
        const uint16_t h = float_to_half(normal(random) * (at % 64 == 0 ? 1e-6f : 1.0f));
        memcpy(&bytes[at], &h, 2);
      } else half_at(at);
      if (type == TensorType::Q4_1 || type == TensorType::Q5_1 || type == TensorType::Q4_K || type == TensorType::Q5_K) half_at(at + 2);
    }
    const std::vector<float> x = numbers(columns * count);
    std::vector<float> expected(rows * count);
    std::vector<float> row(columns);
    for (uint32_t r = 0; r < rows; ++r) {
      if (!dequantize_row(type, raw(bytes).subview(r * row_bytes, row_bytes), ArrayView<float>(row.data(), columns))) ++failures;
      for (uint32_t t = 0; t < count; ++t) {
        double sum = 0;
        for (uint32_t c = 0; c < columns; ++c) sum += double(row[c]) * x[t * columns + c];
        expected[t * rows + r] = static_cast<float>(sum);
      }
    }
    Weights w{type, columns, rows, put(gpu, raw(bytes), before), before};
    const BufferId in = put(gpu, raw(x), 20), out = gpu.create_buffer(expected.size() * 4 + 12, true);
    gpu.begin();
    gpu.multiply(w, Floats{in, 20}, Floats{out, 12}, count);
    if (!gpu.finish()) printf("failed\n"), ++failures;
    compare(tensor_type_info(type).name, get(gpu, out, 12, expected.size()), expected, 1e-5);
    gpu.destroy_buffer(w.buffer), gpu.destroy_buffer(in), gpu.destroy_buffer(out);
  }

  // The others: the same calls to both devices.
  const uint32_t width = 192, count = 6, heads = 6, kv_heads = 2, head = 32, capacity = 200;
  const std::vector<float> a = numbers(width * count), b = numbers(width * count), c = numbers(width), keys = numbers(kv_heads * head * capacity), values = numbers(kv_heads * head * capacity);
  const uint32_t index[] = {4, 1, 5};
  const std::vector<uint32_t> indexes(index, index + 3);
  std::vector<float> results[2][20];
  for (uint32_t d = 0; d < 2; ++d) {
    ITensorDevice& device = d ? static_cast<ITensorDevice&>(gpu) : cpu;
    const BufferId A = put(device, raw(a), 0), B = put(device, raw(b), 0), C = put(device, raw(c), 0), K = put(device, raw(keys), 0), V = put(device, raw(values), 0), I = put(device, raw(indexes), 0);
    BufferId out[20];
    for (BufferId& o : out) o = put(device, raw(a), 0);
    AttentionLayout layout{heads, kv_heads, head, capacity, device.create_buffer(keys.size() * 2, true), device.create_buffer(values.size() * 2, true)};
    device.begin();
    uint32_t n = 0;
    const auto f = [](BufferId x) { return Floats{x, 0}; };
    device.normalize(f(C), f(A), f(out[n++]), width, count, 1e-5f);
    device.normalize(Floats{}, f(A), f(out[n++]), head, width / head * count, 1e-5f);
    device.add(f(A), 1, f(B), 0.5f, f(out[n++]), width * count);
    device.add(f(A), 3, Floats{}, 0, f(out[n++]), width * count);
    device.add_to_each(f(C), f(out[n++]), width, count);
    device.gate(Activation::Silu, f(A), f(B), f(out[n++]), width * count);
    device.gate(Activation::Gelu, f(A), f(B), f(out[n++]), width * count);
    device.rotate(f(out[n++]), f(B), heads, head, count, false);
    device.rotate(f(out[n++]), f(B), heads, head, count, true);
    device.gather(f(B), f(I), f(out[n++]), width, 3);
    device.scatter_add(f(B), f(I), f(C), f(out[n++]), width, 3);
    device.store_keys(layout, f(K), f(V), 0, 150);
    device.store_keys(layout, f(K).at(kv_heads * head * 150), f(V).at(kv_heads * head * 150), 150, 50);
    device.attend(layout, f(A), f(out[n++]), 0, count, 0, 0.2f, false);
    device.attend(layout, f(A), f(out[n++]), 150, count, 0, 0.2f, false);
    device.attend(layout, f(A), f(out[n++]), 150, count, 20, 0.2f, false);
    device.attend(layout, f(A).at(width), f(out[n++]), 194, 5, 0, 5.0f, false);
    device.attend(layout, f(A), f(out[n++]), 100, count, 0, 0.2f, true);
    device.attend(layout, f(A), f(out[n++]), 150, count, 20, 0.2f, true);
    device.center(f(A), f(out[n++]), width, count);
    device.gate(Activation::ExactGelu, f(A), f(B), f(out[n++]), width * count);
    if (!device.finish()) printf("failed\n"), ++failures;
    for (uint32_t i = 0; i < n; ++i) results[d][i] = get(device, out[i], 0, a.size());
    results[d][n] = get(device, layout.keys, 0, keys.size() / 2);
    for (float& bits : results[d][n]) bits = static_cast<float>(__builtin_bit_cast(uint32_t, bits) % 65521);      // (the halves as numbers, so that any difference shows)
    for (const BufferId o : out) device.destroy_buffer(o);
    for (const BufferId o : {A, B, C, K, V, I, layout.keys, layout.values}) device.destroy_buffer(o);
  }
  const char* const kNames[] = {"normalize", "normalize heads", "add", "scale", "add to each", "gate (silu)", "gate (gelu)", "rotate", "rotate neighbours", "gather", "scatter", "attend at 0", "attend at 150",
                                "attend in a window", "attend sharply", "attend together", "together, window", "center", "gate (exact gelu)", "store keys"};
  for (uint32_t i = 0; i < 20; ++i) compare(kNames[i], results[1][i], results[0][i], i == 19 ? 0 : 1e-4);
  printf(failures ? "%d FAILED\n" : "all right\n", failures);
  return failures != 0;
}
