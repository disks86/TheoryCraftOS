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

#include "Ai/NpuTensorDevice.hpp"
#include "Utility/AllocatedView.hpp"

namespace ai {

namespace {
template <class T>
bool grow(allocators::IAllocator& allocator, ArrayView<T>* view, uint64_t count) {
  if (view->size() >= count) return true;
  release_view(allocator, *view);
  *view = allocate_view<T>(allocator, count, 64);
  return !view->empty();
}

// `from` as integers -127 .. 127 times the scale that is returned.
float to_bytes(ArrayView<const float> from, ArrayView<int8_t> to) {
  float most = 0;
  for (const float f : from) {
    const float size = f < 0 ? -f : f;
    most = size > most ? size : most;
  }
  const float scale = most / 127, inverse = most > 0 ? 127 / most : 0;
  for (uint64_t i = 0; i < from.size(); ++i) to[i] = static_cast<int8_t>(__builtin_floorf(from[i] * inverse + 0.5f));
  return scale;
}
}  // namespace

NpuTensorDevice::~NpuTensorDevice() {
  for (Prepared& p : prepared_.view()) forget(p);
  release_view(allocator_, inputs_);
  release_view(allocator_, input_scales_);
  release_view(allocator_, products_);
}

void NpuTensorDevice::forget(Prepared& p) {
  if (p.matrix) npu_.drop_matrix(p.matrix);
  p.matrix = 0;
  release_view(allocator_, p.scales);
}

void NpuTensorDevice::destroy_buffer(BufferId buffer) {
  for (uint64_t i = prepared_.count(); i-- > 0;)
    if (prepared_[i].weights.buffer == buffer) {
      forget(prepared_[i]);
      prepared_.remove_at(i);
    }
  CpuTensorDevice::destroy_buffer(buffer);
}

uint32_t NpuTensorDevice::writes_of(BufferId buffer) {
  kernel::ScopedMutex guard(lock_);
  return buffer <= writes_.count() ? writes_[buffer - 1] : 0;
}

bool NpuTensorDevice::write(BufferId buffer, uint64_t offset, ConstByteView bytes) {
  {
    kernel::ScopedMutex guard(lock_);
    while (writes_.count() < buffer)
      if (!writes_.push_back(0)) [[unlikely]] return false;
    if (buffer) ++writes_[buffer - 1];
  }
  return CpuTensorDevice::write(buffer, offset, bytes);
}

const NpuTensorDevice::Prepared* NpuTensorDevice::prepare(const Weights& w) {
  const uint32_t writes = writes_of(w.buffer);
  for (uint64_t i = 0; i < prepared_.count(); ++i) {
    Prepared& p = prepared_[i];
    if (p.weights.buffer != w.buffer || p.weights.offset != w.offset || p.weights.rows != w.rows || p.weights.columns != w.columns) continue;
    if (p.writes == writes) return &p;
    forget(p);
    prepared_.remove_at(i);
    break;
  }
  const uint64_t row_bytes = tensor_row_bytes(w.type, w.columns), strips = (w.columns + kStrip - 1) / kStrip;
  const ArrayView<const uint8_t> raw = view<uint8_t>(w.buffer, w.offset, row_bytes * w.rows);
  Prepared p;
  p.weights = w, p.writes = writes;
  p.scales = allocate_view<float>(allocator_, strips * w.rows, 64);
  ArrayView<int8_t> numbers = allocate_view<int8_t>(allocator_, uint64_t{w.columns} * w.rows, 64);
  ArrayView<float> rows = allocate_view<float>(allocator_, uint64_t{w.columns} * w.rows, 64);
  bool ok = !raw.empty() && !numbers.empty() && !p.scales.empty() && !rows.empty();
  if (ok) {
    bool failed = false;
    pool_.run(w.rows, [&](uint32_t r) {
      const ArrayView<float> row = rows.subview(uint64_t{r} * w.columns, w.columns);
      const ArrayView<int8_t> to = numbers.subview(uint64_t{r} * w.columns, w.columns);
      if (!dequantize_row(w.type, raw.subview(r * row_bytes, row_bytes), row)) [[unlikely]] __atomic_store_n(&failed, true, __ATOMIC_RELAXED);
      for (uint64_t s = 0; s < strips; ++s) p.scales[r * strips + s] = to_bytes(row.dropped(s * kStrip).at_most(kStrip), to.dropped(s * kStrip).at_most(kStrip));
    });
    if (!failed) p.matrix = npu_.keep_matrix(numbers, w.rows, w.columns);
    ok = !failed && prepared_.push_back(p);
  }
  release_view(allocator_, rows);
  release_view(allocator_, numbers);
  if (!ok) [[unlikely]] {
    forget(p);
    return nullptr;
  }
  return &prepared_[prepared_.count() - 1];
}

void NpuTensorDevice::multiply(const Weights& w, Floats x, Floats y, uint32_t count) {
  const uint64_t strips = (uint64_t{w.columns} + kStrip - 1) / kStrip;
  const uint32_t groups = w.rows < 64 ? w.rows : 64;  // pieces of work for the CPU's cores, each with room for the sums of one row
  const uint64_t row_sums = strips * count;
  const bool possible = npu_.computes_in_hardware() && w && tensor_row_bytes(w.type, w.columns) && count && count <= hardware::INeuralProcessingUnit::kMostVectors;
  const Prepared* p = possible ? prepare(w) : nullptr;
  if (!p || !p->matrix || !grow(allocator_, &inputs_, uint64_t{w.columns} * count) || !grow(allocator_, &input_scales_, row_sums) || !grow(allocator_, &products_, groups * row_sums))
    return CpuTensorDevice::multiply(w, x, y, count);
  const ArrayView<const float> in = floats(x, uint64_t{w.columns} * count);
  const ArrayView<float> out = floats(y, uint64_t{w.rows} * count);
  if (failed_) [[unlikely]] return;
  pool_.run(count, [&](uint32_t t) {
    const ArrayView<const float> from = in.subview(uint64_t{t} * w.columns, w.columns);
    const ArrayView<int8_t> to = inputs_.subview(uint64_t{t} * w.columns, w.columns);
    for (uint64_t s = 0; s < strips; ++s) input_scales_[t * strips + s] = to_bytes(from.dropped(s * kStrip).at_most(kStrip), to.dropped(s * kStrip).at_most(kStrip));
  });
  if (!npu_.multiply_matrix(p->matrix, inputs_.first(uint64_t{w.columns} * count), count)) [[unlikely]] return CpuTensorDevice::multiply(w, x, y, count);
  bool failed = false;
  pool_.run(groups, [&](uint32_t g) {
    const ArrayView<int32_t> sums = products_.subview(g * row_sums, row_sums);
    const uint32_t end = static_cast<uint32_t>(uint64_t{g + 1} * w.rows / groups);
    for (uint32_t r = static_cast<uint32_t>(uint64_t{g} * w.rows / groups); r < end; ++r) {
      if (!npu_.matrix_sums(r, sums)) [[unlikely]] return __atomic_store_n(&failed, true, __ATOMIC_RELAXED);
      const ArrayView<const float> scales = p->scales.subview(r * strips, strips);
      for (uint32_t t = 0; t < count; ++t) {
        const ArrayView<const float> input_scales = input_scales_.subview(t * strips, strips);
        float sum = 0;
        for (uint64_t s = 0; s < strips; ++s) sum += static_cast<float>(sums[s * count + t]) * scales[s] * input_scales[s];
        out[uint64_t{t} * w.rows + r] = sum;
      }
    }
  });
  if (failed) [[unlikely]] CpuTensorDevice::multiply(w, x, y, count);
}

}  // namespace ai
