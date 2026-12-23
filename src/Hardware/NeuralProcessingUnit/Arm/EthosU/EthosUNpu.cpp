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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUNpu.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUMemory.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::ethos_u {

namespace {

constexpr uint64_t round_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// Refusals mean "not this operation on this hardware"; OutOfMemory is a failure of the moment.
constexpr bool is_refusal(CompileError error) { return error != CompileError::None && error != CompileError::OutOfMemory; }

// The stream as the bytes EthosUDevice::submit takes (little-endian words, 10.2).
[[nodiscard]] bool store_words(const List<uint32_t>& words, ByteBuffer& out) {
  out.clear();
  for (const uint32_t word : words) {
    if (!out.put32(word)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace

void EthosUNpu::note_refusal(CompileError error) {
  if (is_refusal(error)) __atomic_store_n(&last_refusal_, static_cast<uint8_t>(error), __ATOMIC_RELAXED);
}

void EthosUNpu::shutdown() {
  for (uint32_t i = 0; i < kMaxKept; ++i) {
    UniquePointer<Kept> kept;
    {
      kernel::ScopedMutex guard(table_lock_);
      kept = util::move(kept_[i]);
    }
    if (!kept) continue;
    await_unused(*kept);
    release_hardware(*kept);
    if (kept->fallback_id && fallback_) fallback_->drop_convolution(kept->fallback_id);
  }
  kernel::ScopedMutex guard(add_lock_);
  add_io_.release();
}

EthosUNpu::Kept* EthosUNpu::acquire(ConvolutionId id) {
  kernel::ScopedMutex guard(table_lock_);
  if (id == 0) [[unlikely]] return nullptr;
  for (UniquePointer<Kept>& kept : kept_) {
    if (kept && kept->id == id) {
      __atomic_fetch_add(&kept->users, 1u, __ATOMIC_ACQUIRE);
      return kept.get();
    }
  }
  return nullptr;
}

void EthosUNpu::await_unused(Kept& kept) {
  // (It is out of the table: nobody new can take it. A holder is inside one run, which ends.)
  while (__atomic_load_n(&kept.users, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(100);
}

bool EthosUNpu::kept_in_hardware(ConvolutionId convolution) {
  Kept* kept = acquire(convolution);
  if (!kept) return false;
  const bool hardware = kept->hardware;
  release(kept);
  return hardware;
}

void EthosUNpu::release_hardware(Kept& kept) {
  kept.coefficients.release();
  kept.io.release();
  kept.stream.clear();
  kept.hardware = false;
}

bool EthosUNpu::build_hardware(Kept& kept) {
  if (!device_.started()) [[unlikely]] return false;
  const Identity& identity = device_.identity();
  const NpuConvolution& c = kept.description;
  kept.ifm_bytes = quantized::input_bytes(c);
  kept.ofm_bytes = quantized::output_bytes(c);
  Placement placement;
  placement.coefficient_region = 0;
  placement.coefficient_base = 0;
  placement.ifm_region = 1;
  placement.ofm_region = 1;
  placement.ifm_base = 0;
  placement.ofm_base = round_up(kept.ifm_bytes, kMapAlignment);
  kept.ofm_offset = placement.ofm_base;
  ConvolutionPlan plan(allocator_);
  CompileError error = plan_convolution(identity, c, placement, &plan);
  List<uint32_t> words(allocator_);
  if (error == CompileError::None) {
    EthosUStreamBuilder builder(identity, words);
    error = builder.compute(plan.op);
    if (error == CompileError::None) error = builder.finish();
  }
  if (error != CompileError::None) {
    note_refusal(error);
    return false;
  }
  // (The plan's own byte counts are what the stream reads and writes; the interface's dense NHWC maps are the same bytes.)
  if (plan.ifm_bytes > kept.ifm_bytes || plan.ofm_bytes > kept.ofm_bytes) [[unlikely]] return false;
  const Product product = identity.product;
  bool ok = store_words(words, kept.stream);
  ok = ok && allocate_region_buffer(allocator_, product, placement.ofm_base + kept.ofm_bytes, kept.io) == MemoryError::None;
  if (ok && plan.coefficients.size() != 0) {
    ok = allocate_region_buffer(allocator_, product, plan.coefficients.size(), kept.coefficients) == MemoryError::None &&
         kept.coefficients.view().first(plan.coefficients.size()).copy_from(plan.coefficients.view());
  }
  if (!ok) [[unlikely]] {
    release_hardware(kept);
    return false;
  }
  kept.hardware = true;
  return true;
}

INeuralProcessingUnit::ConvolutionId EthosUNpu::keep_convolution(const NpuConvolution& convolution) {
  if (!quantized::convolution_valid(convolution)) [[unlikely]] return 0;
  UniquePointer<Kept> kept = UniquePointer<Kept>::make(allocator_, allocator_);
  if (!kept) [[unlikely]] return 0;
  // Our own copies: the description's views are the caller's only for this call.
  const uint64_t weight_count = quantized::weight_bytes(convolution);
  ConstByteView weights;
  if (!ConstByteView(convolution.weights.data(), convolution.weights.size()).try_subview(0, weight_count, &weights)) [[unlikely]] return 0;
  if (!kept->weights.append(weights) || !kept->bias.append(convolution.bias)) [[unlikely]] return 0;
  kept->description = convolution;
  kept->description.weights = ArrayView<const uint8_t>(kept->weights.view().data(), kept->weights.view().size());
  kept->description.bias = kept->bias.view();
  if (!build_hardware(*kept)) {
    // The CPU computes it: through the unit behind us when there is one (it may use every core), else with the reference itself.
    if (fallback_) kept->fallback_id = fallback_->keep_convolution(kept->description);
  }
  kernel::ScopedMutex guard(table_lock_);
  for (UniquePointer<Kept>& slot : kept_) {
    if (slot) continue;
    kept->id = next_id_++;
    if (next_id_ == 0) next_id_ = 1;
    const ConvolutionId id = kept->id;
    slot = util::move(kept);
    return id;
  }
  // The table is full.
  release_hardware(*kept);
  if (kept->fallback_id) fallback_->drop_convolution(kept->fallback_id);
  return 0;
}

void EthosUNpu::drop_convolution(ConvolutionId convolution) {
  UniquePointer<Kept> kept;
  {
    kernel::ScopedMutex guard(table_lock_);
    if (convolution == 0) return;
    for (UniquePointer<Kept>& slot : kept_) {
      if (slot && slot->id == convolution) {
        kept = util::move(slot);
        break;
      }
    }
  }
  if (!kept) return;
  await_unused(*kept);   // (a run of another thread that already holds the object ends first)
  release_hardware(*kept);
  if (kept->fallback_id && fallback_) fallback_->drop_convolution(kept->fallback_id);
}

EthosUNpu::RunResult EthosUNpu::run_job(ConstByteView stream, const driver::DmaBuffer* region0, const driver::DmaBuffer* region1) {
  EthosUJob job;
  job.stream = stream;
  job.regions[0] = region0;
  job.regions[1] = region1;
  EthosUJobHandle handle;
  // A full queue empties by itself (each job ends or times out): wait for room, bounded by what a full queue can take.
  JobError error = JobError::QueueFull;
  for (uint64_t waited = 0; waited <= (kJobQueueDepth + 1) * kJobTimeoutUs * 2; waited += 1000) {
    error = device_.submit(job, &handle);
    if (error != JobError::QueueFull) break;
    if (!device_.threaded()) device_.poll();
    kernel::sleep_us(1000);
  }
  if (error != JobError::None) [[unlikely]] {
    // A stream or a buffer the device refuses is this adapter's mistake on the hardware path: counted. Memory, a full queue or a stopped device is not.
    const bool refused = error == JobError::BadStream || error == JobError::BadRegions || error == JobError::Unreachable;
    return refused ? RunResult::Failed : RunResult::NotRun;
  }
  driver::FenceStatus status = device_.wait(handle, kJobWaitUs);
  // The buffers are the job's until it has ended, and it cannot outlive the device's own timeout by much: keep waiting for it.
  for (uint32_t more = 0; status == driver::FenceStatus::TimedOut && more < 8; ++more) status = device_.wait(handle, kJobWaitUs);
  return status == driver::FenceStatus::Done ? RunResult::Done : RunResult::Failed;
}

void EthosUNpu::note_result(RunResult result) {
  if (result == RunResult::NotRun) return;
  if (result == RunResult::Done) {
    __atomic_fetch_add(&hardware_runs_, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&failures_in_a_row_, 0u, __ATOMIC_RELAXED);
    return;
  }
  __atomic_fetch_add(&failed_jobs_, 1u, __ATOMIC_RELAXED);
  if (__atomic_add_fetch(&failures_in_a_row_, 1u, __ATOMIC_RELAXED) >= kBreakAfter) __atomic_store_n(&broken_, true, __ATOMIC_RELEASE);
}

EthosUNpu::RunResult EthosUNpu::run_hardware(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) {
  const ByteView io = kept.io.view();
  if (!io.first(kept.ifm_bytes).copy_from(ConstByteView(input.data(), input.size()).first(kept.ifm_bytes))) [[unlikely]] return RunResult::NotRun;
  const RunResult result = run_job(kept.stream.view(), kept.coefficients.valid() ? &kept.coefficients : nullptr, &kept.io);
  if (result != RunResult::Done) [[unlikely]] return result;
  // (The device invalidated the written region before it signalled the job.)
  const bool copied = ByteView(output.data(), output.size()).first(kept.ofm_bytes).copy_from(ConstByteView(io.subview(kept.ofm_offset, kept.ofm_bytes)));
  return copied ? RunResult::Done : RunResult::NotRun;
}

bool EthosUNpu::run_cpu(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) {
  __atomic_fetch_add(&cpu_runs_, 1u, __ATOMIC_RELAXED);
  if (kept.fallback_id && fallback_ && fallback_->run_convolution(kept.fallback_id, input, output)) return true;
  return quantized::convolve(kept.description, input, output);
}

bool EthosUNpu::run_convolution(ConvolutionId convolution, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) {
  Kept* kept = acquire(convolution);
  if (!kept) [[unlikely]] return false;
  bool done = false;
  if (input.size() >= quantized::input_bytes(kept->description) && output.size() >= quantized::output_bytes(kept->description)) {
    kernel::ScopedMutex guard(kept->run_lock);
    if (kept->hardware && quantized_in_hardware()) {
      const RunResult result = run_hardware(*kept, input, output);
      note_result(result);
      done = result == RunResult::Done;
    }
    if (!done) done = run_cpu(*kept, input, output);
  }
  release(kept);
  return done;
}

bool EthosUNpu::add_hardware(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out,
                             NpuQuantization qout) {
  const uint64_t count = out.size();
  const uint64_t atoms = (count + kAddChannels - 1) / kAddChannels;
  const uint64_t columns = atoms < kAddMostColumns ? atoms : kAddMostColumns;
  const uint64_t rows = (atoms + columns - 1) / columns;
  if (rows > kAddMostRows) return false;   // (more than 2^30 elements: the CPU's)
  const uint64_t cube = rows * columns * kAddChannels;
  const uint64_t slot = round_up(cube, kMapAlignment);
  if (!device_.started()) [[unlikely]] return false;
  const Identity& identity = device_.identity();
  Placement placement;
  placement.ifm_region = placement.ifm2_region = placement.ofm_region = 1;
  placement.ifm_base = 0;
  placement.ifm2_base = slot;
  placement.ofm_base = 2 * slot;
  ComputeOp op;
  CompileError error = plan_addition(identity, static_cast<uint32_t>(rows), static_cast<uint32_t>(columns), kAddChannels, qa, qb, qout, placement, &op);
  List<uint32_t> words(allocator_);
  if (error == CompileError::None) {
    EthosUStreamBuilder builder(identity, words);
    error = builder.compute(op);
    if (error == CompileError::None) error = builder.finish();
  }
  if (error != CompileError::None) {
    note_refusal(error);
    return false;
  }
  ByteBuffer stream(allocator_);
  if (!store_words(words, stream)) [[unlikely]] return false;
  kernel::ScopedMutex guard(add_lock_);
  // The buffer is kept between calls and grown when a larger addition comes.
  if (add_io_.size() < 3 * slot) {
    add_io_.release();
    if (allocate_region_buffer(allocator_, identity.product, 3 * slot, add_io_) != MemoryError::None) [[unlikely]] return false;
  }
  const ByteView io = add_io_.view();
  const struct {
    ArrayView<const uint8_t> from;
    uint8_t zero_point;
    ByteView to;
  } operands[] = {{a, qa.zero_point, io.subview(0, cube)}, {b, qb.zero_point, io.subview(slot, cube)}};
  for (const auto& operand : operands) {
    if (!operand.to.first(count).copy_from(ConstByteView(operand.from.data(), operand.from.size()).first(count))) [[unlikely]] return false;
    operand.to.subview(count).fill(operand.zero_point);
  }
  const RunResult result = run_job(stream.view(), nullptr, &add_io_);
  note_result(result);
  if (result != RunResult::Done) [[unlikely]] return false;
  return ByteView(out.data(), out.size()).copy_from(ConstByteView(io.subview(2 * slot, count)));
}

bool EthosUNpu::add_quantized(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out,
                              NpuQuantization qout) {
  if (a.size() < out.size() || b.size() < out.size()) [[unlikely]] return false;
  if (!quantized::scale_usable(qa.scale_bits) || !quantized::scale_usable(qb.scale_bits) || !quantized::scale_usable(qout.scale_bits)) [[unlikely]] {
    return false;
  }
  if (out.empty()) return true;
  if (quantized_in_hardware() && add_hardware(a, qa, b, qb, out, qout)) return true;
  __atomic_fetch_add(&cpu_runs_, 1u, __ATOMIC_RELAXED);
  if (fallback_ && fallback_->add_quantized(a, qa, b, qb, out, qout)) return true;
  return quantized::add(a, qa, b, qb, out, qout);
}

}  // namespace hardware::ethos_u
