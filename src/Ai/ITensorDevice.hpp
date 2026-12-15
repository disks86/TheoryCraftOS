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

// What inference runs on: an accelerator, or the CPU where there is none. A device has memory of its own kind, in buffers, and does the dozen operations a
// transformer is made of (Engine.hpp) on what is in them. All values are 32-bit floats except the weights (TensorType) and the cache of keys and values (halves).
//
// The operations between begin() and finish() take effect in the order they were given, but perhaps only at finish(), which waits for them; an operation that
// could not be done makes finish() return false. write() and read() go to the memory at once: for a buffer that operations not yet finished use they may be called
// only before begin() or after finish(). One thread gives the operations; another may write() other buffers meanwhile (the loader of WeightStore.hpp).
#pragma once
#include <stdint.h>
#include "Ai/TensorType.hpp"
#include "Utility/StringView.hpp"

namespace ai {

// In the order they are preferred in: the assistant uses the first kind the machine has.
enum class DeviceKind : uint8_t { TensorUnit, NeuralUnit, Graphics, Processor };
StringView device_kind_name(DeviceKind kind);

using BufferId = uint32_t;      // 0: none

// Floats in a buffer, from byte `offset` (a multiple of 4) on.
struct Floats {
  BufferId buffer = 0;
  uint64_t offset = 0;
  Floats at(uint64_t index) const { return Floats{buffer, offset + index * 4}; }
};

// A matrix of weights in a buffer: `rows` rows of `columns` weights, one after the other.
struct Weights {
  TensorType type = TensorType::F32;
  uint32_t columns = 0, rows = 0;
  BufferId buffer = 0;
  uint64_t offset = 0;      // bytes, even
  explicit operator bool() const { return buffer != 0; }
  // The rows [first, first + count) alone.
  Weights part(uint32_t first, uint32_t count) const {
    Weights w = *this;
    w.rows = count;
    w.offset += first * tensor_row_bytes(type, columns);
    return w;
  }
};

enum class Activation : uint8_t { Silu, Gelu, ExactGelu };      // (Gelu: the tanh form, which most models are trained with; ExactGelu: the error function's)

// One layer's attention. The cache has, for each key/value head, `capacity` positions of `head_width` halves, for the keys at `keys` and for the values at `values`.
struct AttentionLayout {
  uint32_t heads = 0, kv_heads = 0, head_width = 0;
  uint32_t capacity = 0;
  BufferId keys = 0, values = 0;
};

class ITensorDevice {
 public:
  virtual DeviceKind kind() const = 0;
  virtual StringView name() const = 0;
  // The memory there is for buffers as a whole (an estimate: create_buffer() has the last word).
  virtual uint64_t memory_bytes() const = 0;
  // How much of it the buffers take now.
  virtual uint64_t used_bytes() const = 0;
  // Whether that memory is the machine's RAM, so that a second copy of the weights in RAM would be a waste.
  virtual bool shares_memory() const = 0;
  // The device memory attend() needs besides the buffers, for `batch` queries of which each has `scores_of_one` bytes of scores.
  virtual uint64_t working_bytes(uint64_t scores_of_one, uint32_t batch) const {
    (void)scores_of_one, (void)batch;
    return 0;
  }

  // 0: no memory. The contents are undefined. Only a `readable` buffer may be given to read(): the others may be where the CPU cannot look.
  virtual BufferId create_buffer(uint64_t bytes, bool readable = false) = 0;
  virtual void destroy_buffer(BufferId buffer) = 0;
  [[nodiscard]] virtual bool write(BufferId buffer, uint64_t offset, ConstByteView bytes) = 0;
  [[nodiscard]] virtual bool read(BufferId buffer, uint64_t offset, ByteView bytes) = 0;

  virtual void begin() = 0;
  [[nodiscard]] virtual bool finish() = 0;

  // (Widths are multiples of 4, and those of attention heads of 8: a device may refuse others.)

  // Each of `count` vectors of w.columns floats at x times the matrix: y gets count vectors of w.rows floats.
  virtual void multiply(const Weights& w, Floats x, Floats y, uint32_t count) = 0;
  // Each vector of `width` floats divided by its root mean square, times `weight` (width floats) if there is one. x and y may be the same.
  virtual void normalize(Floats weight, Floats x, Floats y, uint32_t width, uint32_t count, float epsilon) = 0;
  // Each vector of `width` floats less its mean. x and y may be the same.
  virtual void center(Floats x, Floats y, uint32_t width, uint32_t count) = 0;
  // y = a * a_scale + b * b_scale over n floats (b may be none: then y = a * a_scale). y may be a or b.
  virtual void add(Floats a, float a_scale, Floats b, float b_scale, Floats y, uint32_t n) = 0;
  // Adds the vector `bias` (width floats) to each of count vectors.
  virtual void add_to_each(Floats bias, Floats x, uint32_t width, uint32_t count) = 0;
  // y = activation(gate) * up over n floats. y may be either.
  virtual void gate(Activation activation, Floats gate, Floats up, Floats y, uint32_t n) = 0;
  // Turns each pair of floats of each head by the angle of its position. `turns` has, for each of count vectors, width / 2 pairs (cosine, sine). `neighbours`: a pair is
  // x[2i], x[2i+1]; otherwise x[i], x[i + width/2].
  virtual void rotate(Floats x, Floats turns, uint32_t heads, uint32_t width, uint32_t count, bool neighbours) = 0;
  // Puts the keys and values of `count` tokens (kv_heads * head_width floats each) into the cache from position `past` on.
  virtual void store_keys(const AttentionLayout& a, Floats keys, Floats values, uint32_t past, uint32_t count) = 0;
  // For `count` queries (heads * head_width floats each) at the positions from `past` on: each looks at the positions up to its own, at most the last `window` of them (0: all).
  // `together`: they look at all positions up to the last of them, later ones included (the parts of a picture see each other).
  // `scale` is what the products are multiplied by before the softmax. y gets heads * head_width floats for each.
  virtual void attend(const AttentionLayout& a, Floats queries, Floats y, uint32_t past, uint32_t count, uint32_t window, float scale, bool together) = 0;
  // y[i] = x[index[i]] and y[index[i]] += x[i] * scale[i], vectors of `width` floats; `index` holds `count` 32-bit numbers (for scatter_add() all different).
  virtual void gather(Floats x, Floats index, Floats y, uint32_t width, uint32_t count) = 0;
  virtual void scatter_add(Floats x, Floats index, Floats scale, Floats y, uint32_t width, uint32_t count) = 0;

 protected:
  constexpr ITensorDevice() = default;
  ~ITensorDevice() = default;
};

}  // namespace ai
