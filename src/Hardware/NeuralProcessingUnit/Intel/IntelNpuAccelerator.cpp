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

#include "Hardware/NeuralProcessingUnit/Intel/IntelNpuAccelerator.hpp"

namespace hardware {

namespace {
using vpu::MatmulShape;
constexpr uint32_t kDepth = MatmulShape::kDepth;

constexpr uint32_t round_up(uint32_t value, uint32_t unit) { return value / unit * unit + (value % unit != 0 ? unit : 0); }
constexpr uint32_t smaller(uint32_t a, uint32_t b) { return a < b ? a : b; }

// Results are whole words that the NPU wrote little endian into memory aligned for them, read in place by the CPU (x86 and ARM are little endian too).
ArrayView<const int32_t> as_sums(ArrayView<uint8_t> bytes) { return ArrayView<const int32_t>(reinterpret_cast<const int32_t*>(bytes.data()), bytes.size() / 4); }

// The numbers of `width` columns, as the bytes the NPU reads. (What follows them in the NPU's memory is zero.)
void put(ArrayView<uint8_t> to, ArrayView<const int8_t> from) {
  for (uint64_t i = 0; i < from.size(); ++i) to[i] = static_cast<uint8_t>(from[i]);
}
}  // namespace

const char* intel_npu_run_status_name(IntelNpuExecutor::Status status) {
  switch (status) {
    case IntelNpuExecutor::Status::Ok: return "no error";
    case IntelNpuExecutor::Status::NotRunning: return "NPU not running";
    case IntelNpuExecutor::Status::Empty: return "nothing to run";
    case IntelNpuExecutor::Status::NoMemory: return "out of memory";
    case IntelNpuExecutor::Status::Rejected: return "job not taken";
    case IntelNpuExecutor::Status::Failed: return "job failed";
    case IntelNpuExecutor::Status::Faulted: return "job faulted";
    case IntelNpuExecutor::Status::Aborted: return "NPU reset under the job";
    case IntelNpuExecutor::Status::Timeout: return "no answer in time";
  }
  return "?";
}

IntelNpuAccelerator::~IntelNpuAccelerator() { stop(); }

void IntelNpuAccelerator::stop() {
  works_ = false, last_rows_ = 0;
  for (Matrix& m : matrices_.view()) executor_.release_buffer(m.weights);
  matrices_.clear();
  executor_.release_buffer(tables_);
  executor_.release_buffer(program_);
  executor_.release_buffer(inputs_);
  executor_.release_buffer(results_);
}

void IntelNpuAccelerator::give_up(const char* problem, const IntelNpuExecutor::Result& run) {
  stop();
  problem_ = problem, failed_ = run;
}

bool IntelNpuAccelerator::start() {
  if (works_) return true;
  constexpr uint32_t kLunarLakeTiles = 6;
  const IntelNpuInfo& info = executor_.device().info();
  problem_ = "", failed_ = IntelNpuExecutor::Result{IntelNpuExecutor::Status::Ok, 0, 0};
  switch (executor_.device().platform().ip) {
    case IntelNpuIp::Ip37xx:
      generation_ = vpu::Generation::V37xx;
      tiles_ = 2;
      break;
    case IntelNpuIp::Ip40xx:
      generation_ = vpu::Generation::V40xx;
      tiles_ = kLunarLakeTiles - static_cast<uint32_t>(__builtin_popcount(info.tile_disable_mask & ((1u << kLunarLakeTiles) - 1)));
      break;
    default:
      problem_ = "no compiler for this generation";
      return false;
  }
  const IntelNpuExecutor::Result fine = failed_;
  if (tiles_ == 0 || !grow(&tables_, vpu::kTablesBytes, IntelNpuExecutor::Space::Data, false) || !vpu::write_weight_tables(tables_.memory)) [[unlikely]] {
    give_up(tiles_ == 0 ? "no tiles" : "out of memory", fine);
    return false;
  }
  executor_.flush(tables_.memory);
  works_ = true;
  // Enough for every tile to use both its sets of buffers more than once, and for every way of dividing the multipliers.
  constexpr uint32_t kCounts[] = {1, 11, kMostVectors - 1};
  const Check check = check_products(3 * MatmulShape::kChunkRows + 5, 3 * kStripColumns + 99, kCounts);
  if (check == Check::Right) return true;
  if (works_) give_up(check == Check::Wrong ? "wrong result" : "out of memory for the test", fine);  // (a failed run has said why)
  return false;
}

const IntelNpuAccelerator::Matrix* IntelNpuAccelerator::find(MatrixId matrix) const {
  for (const Matrix& m : matrices_.view())
    if (m.id == matrix && matrix != 0) return &m;
  return nullptr;
}

vpu::MatmulShape IntelNpuAccelerator::shape(uint32_t rows, uint32_t columns, uint32_t vectors) const {
  MatmulShape s;
  s.generation = generation_, s.tiles = tiles_;
  s.strips = round_up(columns, kDepth) / kDepth;
  s.rows = rows > UINT32_MAX - MatmulShape::kRowUnit ? 0 : round_up(rows, MatmulShape::kRowUnit);
  s.vectors = vectors;
  return s;
}

bool IntelNpuAccelerator::grow(IntelNpuExecutor::Buffer* buffer, uint64_t bytes, IntelNpuExecutor::Space space, bool writable) {
  if (buffer->memory.size() >= bytes) return true;
  executor_.release_buffer(*buffer);
  *buffer = executor_.create_buffer(bytes, space, writable);
  return !buffer->empty();
}

INeuralProcessingUnit::MatrixId IntelNpuAccelerator::keep_matrix(ArrayView<const int8_t> a, uint32_t rows, uint32_t columns) {
  static_assert(kStripColumns == kDepth && kMostVectors == MatmulShape::kMostVectors);
  const MatmulShape s = shape(rows, columns, 1);
  if (!works_ || !s.valid() || a.size() / columns < rows) return 0;
  Matrix m;
  m.rows = rows, m.columns = columns;
  m.weights = executor_.create_buffer(s.weights_bytes(), IntelNpuExecutor::Space::Data, false);
  if (m.weights.empty()) [[unlikely]] return 0;
  for (uint32_t strip = 0; strip < s.strips; ++strip) {
    const uint32_t from = strip * kDepth, width = smaller(columns - from, kDepth);
    for (uint32_t row = 0; row < rows; ++row) put(m.weights.memory.subview(s.weights_offset(strip, row), width), a.subview(uint64_t{row} * columns + from, width));
  }
  executor_.flush(m.weights.memory);
  while (next_id_ == 0 || find(next_id_)) ++next_id_;
  m.id = next_id_++;
  if (!matrices_.push_back(m)) [[unlikely]] {
    executor_.release_buffer(m.weights);
    return 0;
  }
  return m.id;
}

void IntelNpuAccelerator::drop_matrix(MatrixId matrix) {
  for (uint64_t i = 0; i < matrices_.count(); ++i) {
    if (matrices_[i].id != matrix) continue;
    executor_.release_buffer(matrices_[i].weights);
    matrices_.remove_at(i);
    return;
  }
}

bool IntelNpuAccelerator::multiply_matrix(MatrixId matrix, ArrayView<const int8_t> vectors, uint32_t count) {
  const Matrix* m = find(matrix);
  last_rows_ = 0;
  if (!works_ || !m || count == 0 || count > kMostVectors || vectors.size() / count < m->columns) [[unlikely]] return false;
  const MatmulShape s = shape(m->rows, m->columns, count);
  using Space = IntelNpuExecutor::Space;
  if (!grow(&inputs_, s.inputs_bytes(), Space::Data, false) || !grow(&results_, s.results_bytes(), Space::Data, true) || !grow(&program_, s.program_bytes(), Space::Programs, true)) [[unlikely]]
    return false;
  const ArrayView<uint8_t> inputs = inputs_.memory.first(s.inputs_bytes()), results = results_.memory.first(s.results_bytes()), program = program_.memory.first(s.program_bytes());
  inputs.fill(0);
  for (uint32_t strip = 0; strip < s.strips; ++strip) {
    const uint32_t from = strip * kDepth, width = smaller(m->columns - from, kDepth);
    for (uint32_t t = 0; t < count; ++t) put(inputs.subview(s.inputs_offset(strip, t), width), vectors.subview(uint64_t{t} * m->columns + from, width));
  }
  vpu::MatmulAddresses at;
  at.program = program_.address, at.tables = tables_.address, at.weights = m->weights.address, at.inputs = inputs_.address, at.results = results_.address;
  if (!vpu::build_matmul_program(s, at, program)) [[unlikely]] return false;
  executor_.flush(inputs);
  executor_.flush(program);
  // Out of the caches before the run, so that nothing old is written over the results, and again after it, for what the CPU read ahead meanwhile.
  executor_.flush(results);
  const IntelNpuExecutor::Result run = executor_.run(program_);
  if (run.status != IntelNpuExecutor::Status::Ok) [[unlikely]] {
    give_up("run", run);
    return false;
  }
  executor_.flush(results);
  last_ = s, last_rows_ = m->rows;
  return true;
}

bool IntelNpuAccelerator::matrix_sums(uint32_t row, ArrayView<int32_t> out) const {
  if (row >= last_rows_ || out.size() < uint64_t{last_.strips} * last_.vectors) [[unlikely]] return false;
  const uint32_t chunk = row / MatmulShape::kChunkRows, first = row % MatmulShape::kChunkRows, rows = last_.chunk_rows(chunk);
  for (uint32_t strip = 0; strip < last_.strips; ++strip) {
    const ArrayView<const int32_t> sums = as_sums(results_.memory.subview(last_.results_offset(strip, chunk, 0), uint64_t{last_.positions()} * rows * 4));
    const ArrayView<int32_t> to = out.subview(uint64_t{strip} * last_.vectors, last_.vectors);
    for (uint32_t t = 0; t < last_.vectors; ++t) to[t] = sums[uint64_t{t} * rows + first];
  }
  return true;
}

}  // namespace hardware
