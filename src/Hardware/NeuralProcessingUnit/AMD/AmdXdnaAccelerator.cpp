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

#include "Hardware/NeuralProcessingUnit/AMD/AmdXdnaAccelerator.hpp"
#include "Hardware/NeuralProcessingUnit/NpuMemory.hpp"
#include "Utility/AllocatedView.hpp"

namespace hardware {

namespace {
// Results are whole words that the NPU wrote little endian into memory aligned for them, read in place by the CPU (x86 and ARM are little endian too).
ArrayView<const int32_t> as_sums(ArrayView<uint8_t> bytes) { return ArrayView<const int32_t>(reinterpret_cast<const int32_t*>(bytes.data()), bytes.size() / 4); }
}  // namespace

AmdXdnaAccelerator::AmdXdnaAccelerator(ICentralProcessingUnit& cpu, scheduling::ICPUScheduler& scheduler, AmdXdnaExecutor& executor, allocators::IAllocator& allocator)
    : SoftwareNeuralProcessingUnit(cpu, scheduler), executor_(executor), allocator_(allocator), matrices_(allocator), instructions_(allocator) {
  static_assert(kStripColumns == aie::MatmulKernel::kDepth && kMostVectors == kKernels[kPrograms - 1].columns);
}

AmdXdnaAccelerator::~AmdXdnaAccelerator() {
  works_ = false;
  executor_.stop();
  if (executor_.memory_lost()) return;  // the NPU may still use the buffers
  for (Matrix& m : matrices_.view()) release_view(allocator_, m.data);
  release_view(allocator_, inputs_);
  release_view(allocator_, results_);
}

void AmdXdnaAccelerator::give_up(AmdXdnaError error, const char* problem) {
  works_ = false, last_rows_ = 0;
  error_ = error, problem_ = problem;
  executor_.stop();
}

bool AmdXdnaAccelerator::start() {
  if (works_) return true;
  ByteBuffer small(allocator_), large(allocator_);
  static_assert(kPrograms == 2);
  if (!aie::build_matmul_array(allocator_, kKernels[0], small) || !aie::build_matmul_array(allocator_, kKernels[1], large)) [[unlikely]] {
    give_up(AmdXdnaError::NoMemory, "compile");
    return false;
  }
  const ConstByteView programs[kPrograms] = {small.view(), large.view()};
  const AmdXdnaError e = executor_.start(programs);
  if (e != AmdXdnaError::None) {
    give_up(e, executor_.failed_step());
    return false;
  }
  works_ = true;
  bool wrong = false;
  if (self_test(&wrong)) return true;
  if (works_) give_up(wrong ? AmdXdnaError::None : AmdXdnaError::NoMemory, wrong ? "wrong result" : "self-test");  // (a failed run has said why)
  return false;
}

// Both programs with every lane in use, uneven sizes and extreme values, against sums made here. False with `wrong` set when a sum differs,
// and without it when the test could not be done.
bool AmdXdnaAccelerator::self_test(bool* wrong) {
  constexpr uint32_t kTestRows = 16 * 17 + 5, kTestColumns = 2 * kStripColumns + 99;
  ArrayView<int8_t> a = allocate_view<int8_t>(allocator_, uint64_t{kTestRows} * kTestColumns, 64), b = allocate_view<int8_t>(allocator_, uint64_t{kMostVectors} * kTestColumns, 64);
  bool ok = !a.empty() && !b.empty();
  uint32_t state = 1;
  const auto next = [&] {
    state = state * 1664525 + 1013904223;
    const uint32_t v = state >> 24;
    return static_cast<int8_t>((state >> 16 & 15) == 0 ? -128 : static_cast<int32_t>(v) - 128);
  };
  for (uint64_t i = 0; i < a.size(); ++i) a[i] = next();
  for (uint64_t i = 0; i < b.size(); ++i) b[i] = next();
  const MatrixId id = ok ? keep_matrix(a, kTestRows, kTestColumns) : 0;
  ok = id != 0;
  for (const aie::MatmulKernel& kernel : kKernels) {
    const uint32_t count = kernel.columns - 1;
    ok = ok && multiply_matrix(id, b.first(uint64_t{count} * kTestColumns), count);
    for (uint32_t row = 0; ok && row < kTestRows; row += 3) {
      int32_t sums[3 * kMostVectors];
      ok = matrix_sums(row, ArrayView<int32_t>(sums).first(3 * count));
      for (uint32_t t = 0; ok && t < count; ++t)
        for (uint32_t s = 0; s < 3; ++s) {
          int32_t sum = 0;
          for (uint32_t k = s * kStripColumns; k < kTestColumns && k < (s + 1) * kStripColumns; ++k) sum += int32_t{a[uint64_t{row} * kTestColumns + k]} * b[uint64_t{t} * kTestColumns + k];
          *wrong |= sum != sums[s * count + t];
        }
      ok = ok && !*wrong;
    }
  }
  drop_matrix(id);
  release_view(allocator_, a);
  release_view(allocator_, b);
  return ok;
}

AmdXdnaAccelerator::Matrix* AmdXdnaAccelerator::find(MatrixId matrix) {
  for (Matrix& m : matrices_.view())
    if (m.id == matrix && matrix != 0) return &m;
  return nullptr;
}

bool AmdXdnaAccelerator::grow(ArrayView<uint8_t>* view, uint64_t size) {
  if (view->size() >= size) return true;
  release_view(allocator_, *view);
  *view = allocate_view<uint8_t>(allocator_, size, 4096);
  return !view->empty();
}

INeuralProcessingUnit::MatrixId AmdXdnaAccelerator::keep_matrix(ArrayView<const int8_t> a, uint32_t rows, uint32_t columns) {
  constexpr uint32_t kRows = aie::MatmulKernel::kRows, kDepth = aie::MatmulKernel::kDepth;
  aie::MatmulRun run;
  run.tiles = rows / kRows + (rows % kRows != 0), run.strips = columns / kDepth + (columns % kDepth != 0);
  if (!works_ || !run.valid() || a.size() / columns < rows) return 0;
  Matrix m;
  m.rows = rows, m.columns = columns;
  m.data = allocate_view<uint8_t>(allocator_, run.a_size(), 4096);
  if (m.data.empty()) [[unlikely]] return 0;
  bool ok = true;
  for (uint32_t s = 0; s < run.strips; ++s)
    for (uint32_t t = 0; t < run.tiles; ++t) {
      const uint32_t row = t * kRows, column = s * kDepth;
      ok &= aie::pack_a_tile(a.subview(uint64_t{row} * columns + column), rows - row < kRows ? rows - row : kRows, columns - column < kDepth ? columns - column : kDepth, columns,
                             m.data.subview(run.a_offset(s, t), aie::MatmulKernel::kObjectBytes));
    }
  npu_flush_cache(m.data);
  while (next_id_ == 0 || find(next_id_)) ++next_id_;
  m.id = next_id_++;
  if (!ok || !matrices_.push_back(m)) [[unlikely]] {
    release_view(allocator_, m.data);
    return 0;
  }
  return m.id;
}

void AmdXdnaAccelerator::drop_matrix(MatrixId matrix) {
  for (uint64_t i = 0; i < matrices_.count(); ++i) {
    if (matrices_[i].id != matrix) continue;
    if (!executor_.memory_lost()) release_view(allocator_, matrices_[i].data);
    matrices_.remove_at(i);
    return;
  }
}

bool AmdXdnaAccelerator::multiply_matrix(MatrixId matrix, ArrayView<const int8_t> vectors, uint32_t count) {
  constexpr uint32_t kDepth = aie::MatmulKernel::kDepth, kRows = aie::MatmulKernel::kRows;
  const Matrix* m = find(matrix);
  last_rows_ = 0;
  if (!works_ || !m || count == 0 || count > kMostVectors || vectors.size() / count < m->columns) [[unlikely]] return false;
  const uint32_t program = count > kKernels[0].columns;
  aie::MatmulRun run;
  run.kernel = kKernels[program];
  run.tiles = (m->rows + kRows - 1) / kRows, run.strips = (m->columns + kDepth - 1) / kDepth;
  instructions_.clear();
  if (!grow(&inputs_, run.b_size()) || !grow(&results_, run.c_size()) || !aie::build_matmul_instructions(allocator_, run, instructions_)) [[unlikely]] return false;
  bool ok = aie::pack_headers(run, inputs_);
  for (uint32_t s = 0; s < run.strips; ++s) {
    const uint32_t column = s * kDepth;
    ok &= aie::pack_b(run.kernel, vectors.subview(column), count, m->columns - column < kDepth ? m->columns - column : kDepth, m->columns, inputs_.subview(run.b_offset(s), run.b_stride()));
  }
  if (!ok) [[unlikely]] return false;
  npu_flush_cache(inputs_.first(run.b_size()));
  // Out of the caches before the run, so that nothing old is written over the results, and again after it, for what the CPU read ahead meanwhile.
  npu_flush_cache(results_.first(run.c_size()));
  uint64_t arguments[aie::MatmulRun::kArguments] = {};
  arguments[aie::MatmulRun::kArgumentA] = npu_bus_address(m->data.data());
  arguments[aie::MatmulRun::kArgumentB] = npu_bus_address(inputs_.data());
  arguments[aie::MatmulRun::kArgumentC] = npu_bus_address(results_.data());
  const AmdXdnaError e = executor_.run(program, instructions_.view(), arguments);
  if (e != AmdXdnaError::None) [[unlikely]] {
    give_up(e, "run");
    return false;
  }
  npu_flush_cache(results_.first(run.c_size()));
  last_ = run, last_rows_ = m->rows, last_count_ = count;
  return true;
}

bool AmdXdnaAccelerator::matrix_sums(uint32_t row, ArrayView<int32_t> out) const {
  if (row >= last_rows_ || out.size() < uint64_t{last_.strips} * last_count_) [[unlikely]] return false;
  constexpr uint32_t kRows = aie::MatmulKernel::kRows, kBlock = aie::MatmulKernel::kBlock;
  const uint32_t tile = row / kRows, first = row % kRows;
  for (uint32_t s = 0; s < last_.strips; ++s) {
    const ArrayView<const int32_t> sums = as_sums(results_.subview(last_.c_offset(s, tile), last_.kernel.c_bytes()));
    const ArrayView<int32_t> to = out.subview(uint64_t{s} * last_count_, last_count_);
    for (uint32_t t = 0; t < last_count_; t += kBlock) {
      const uint32_t n = last_count_ - t < kBlock ? last_count_ - t : kBlock;  // the sums of a row for one block of vectors are side by side
      (void)to.subview(t, n).copy_from(sums.subview(aie::c_index(last_.kernel, first, t), n));
    }
  }
  return true;
}

bool AmdXdnaAccelerator::matmul_i8(ArrayView<const int8_t> a, ArrayView<const int8_t> b, ArrayView<int32_t> c, uint32_t m, uint32_t n, uint32_t k) {
  if (!works_ || uint64_t{m} * n < kSmallest / (k ? k : 1) || a.size() / (k ? k : 1) < m || b.size() / (k ? k : 1) < n || c.size() / (n ? n : 1) < m)
    return SoftwareNeuralProcessingUnit::matmul_i8(a, b, c, m, n, k);  // (which refuses views that are too small)
  const MatrixId id = keep_matrix(a, m, k);
  const uint64_t strips = (uint64_t{k} + kStripColumns - 1) / kStripColumns;
  ArrayView<int8_t> vectors = allocate_view<int8_t>(allocator_, uint64_t{kMostVectors} * k, 64);
  ArrayView<int32_t> sums = allocate_view<int32_t>(allocator_, strips * kMostVectors, 64);
  bool ok = id != 0 && !vectors.empty() && !sums.empty();
  for (uint32_t from = 0; ok && from < n; from += kMostVectors) {
    const uint32_t count = n - from < kMostVectors ? n - from : kMostVectors;
    for (uint32_t row = 0; row < k; ++row)
      for (uint32_t t = 0; t < count; ++t) vectors[uint64_t{t} * k + row] = b[uint64_t{row} * n + from + t];
    ok = multiply_matrix(id, vectors, count);
    for (uint32_t row = 0; ok && row < m; ++row) {
      ok = matrix_sums(row, sums);
      const ArrayView<int32_t> to = c.subview(uint64_t{row} * n + from, count);
      to.fill(0);
      for (uint64_t s = 0; s < strips; ++s)
        for (uint32_t t = 0; t < count; ++t) to[t] = static_cast<int32_t>(static_cast<uint32_t>(to[t]) + static_cast<uint32_t>(sums[s * count + t]));
    }
  }
  drop_matrix(id);
  release_view(allocator_, vectors);
  release_view(allocator_, sums);
  return ok || SoftwareNeuralProcessingUnit::matmul_i8(a, b, c, m, n, k);
}

}  // namespace hardware
