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

#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnNpu.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

namespace hardware::rknn {

namespace {
constexpr uint64_t kListAlignment = 64;   // each task's list starts at a 64-byte boundary (9.3)
constexpr uint64_t list_slot_bytes(uint32_t words) { return (uint64_t{words} * 8 + kListAlignment - 1) & ~(kListAlignment - 1); }

// Copies a list into device memory as little-endian words.
void store_list(ArrayView<const uint64_t> list, ByteView out) {
  uint64_t at = 0;
  for (const uint64_t word : list) {
    for (uint32_t byte = 0; byte < 8; ++byte) out[at + byte] = static_cast<uint8_t>(word >> (8 * byte));
    at += 8;
  }
}

// Refusals that mean "not this operation on this hardware"; the rest (no memory) are failures of the moment.
constexpr bool is_refusal(CompileError error) { return error != CompileError::None && error != CompileError::OutOfMemory; }
}  // namespace

void RknnNpu::shutdown() {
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
  device_.destroy_buffer(add_first_);
  device_.destroy_buffer(add_second_);
  device_.destroy_buffer(add_output_);
  device_.destroy_buffer(add_list_);
}

RknnNpu::Kept* RknnNpu::acquire(ConvolutionId id) {
  kernel::ScopedMutex guard(table_lock_);
  if (id == 0) return nullptr;
  for (UniquePointer<Kept>& kept : kept_) {
    if (kept && kept->id == id) {
      __atomic_fetch_add(&kept->users, 1u, __ATOMIC_ACQUIRE);
      return kept.get();
    }
  }
  return nullptr;
}

void RknnNpu::await_unused(Kept& kept) {
  // (It is out of the table: nobody new can take it. A holder is inside one run, which ends.)
  while (__atomic_load_n(&kept.users, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(100);
}

bool RknnNpu::kept_in_hardware(ConvolutionId convolution) {
  Kept* kept = acquire(convolution);
  if (!kept) return false;
  const bool hardware = kept->hardware;
  release(kept);
  return hardware;
}

void RknnNpu::release_hardware(Kept& kept) {
  device_.destroy_buffer(kept.input);
  device_.destroy_buffer(kept.output);
  device_.destroy_buffer(kept.weight_buffer);
  device_.destroy_buffer(kept.bias_buffer);
  device_.destroy_buffer(kept.lists);
  kept.tasks.clear();
  kept.hardware = false;
}

bool RknnNpu::build_hardware(Kept& kept) {
  const NpuConvolution& c = kept.description;
  ConvolutionSpec spec;
  const TensorInfo in{c.input_height, c.input_width, c.input_channels, c.input.zero_point, c.input.scale_bits};
  const TensorInfo out{c.output_height, c.output_width, c.output_channels, c.output.zero_point, c.output.scale_bits};
  CompileError error = CompileError::None;
  if (c.kind == NpuConvolutionKind::AveragePool) {
    error = (c.pad_top | c.pad_bottom | c.pad_left | c.pad_right) != 0
                ? CompileError::PoolShape
                : average_pool_spec(in, out, c.kernel_height, c.kernel_width, c.stride_y, c.stride_x, kept.pool_weights, &spec);
  } else {
    spec.input = in;
    spec.output = out;
    spec.depthwise = c.kind == NpuConvolutionKind::Depthwise;
    spec.kernel_height = c.kernel_height;
    spec.kernel_width = c.kernel_width;
    spec.stride_y = c.stride_y;
    spec.stride_x = c.stride_x;
    spec.pad_top = c.pad_top;
    spec.pad_bottom = c.pad_bottom;
    spec.pad_left = c.pad_left;
    spec.pad_right = c.pad_right;
    spec.weights = c.weights;
    spec.weights_quantization = c.weights_quantization;
    spec.bias = c.bias;
  }
  if (error == CompileError::None) error = plan_convolution(spec, &kept.plan);
  // All tasks of a plan that keeps its weights in the convolution buffer must be one job (10.5); one that does not fit a job is the CPU's.
  if (error == CompileError::None && kept.plan.reuse_weights && kept.plan.tasks.count() > kMaxTasksPerJob) error = CompileError::TooManyTasks;
  if (error != CompileError::None) {
    if (is_refusal(error)) last_refusal_ = error;
    return false;
  }
  const ConvolutionPlan& plan = kept.plan;
  const uint32_t task_count = static_cast<uint32_t>(plan.tasks.count());
  const uint64_t slot = list_slot_bytes(kConvolutionTaskWords);
  bool ok = device_.create_buffer(plan.input_buffer_bytes, &kept.input) && device_.create_buffer(plan.output_buffer_bytes, &kept.output) &&
            device_.create_buffer(plan.weight_buffer_bytes, &kept.weight_buffer) && device_.create_buffer(plan.bias_buffer_bytes, &kept.bias_buffer) &&
            device_.create_buffer(slot * task_count, &kept.lists) && kept.tasks.reserve(task_count);
  uint64_t written = 0;
  ok = ok && fill_convolution_weights(plan, kept.weight_buffer.view(), &written) == CompileError::None && fill_convolution_bias(plan, kept.bias_buffer.view()) == CompileError::None;
  if (ok) {
    const ConvolutionAddresses addresses{kept.input.iova, kept.output.iova, kept.weight_buffer.iova, kept.bias_buffer.iova, 0};
    List<uint64_t> list(allocator_);
    // Last task first, so that each list can name the one after it (the chain of 10.2, as the vendor stream carries it; every task is started by itself).
    for (uint32_t i = task_count; ok && i-- > 0;) {
      list.clear();
      ok = emit_convolution_task(plan, i, addresses, list) == CompileError::None && list.count() == kConvolutionTaskWords;
      const uint32_t address = kept.lists.iova + static_cast<uint32_t>(slot * i);
      if (ok && plan.reuse_weights && i + 1 < task_count) ok = chain_regcmd_list(list.view(), address + static_cast<uint32_t>(slot), kConvolutionTaskWords);
      if (!ok) break;
      const ByteView bytes = kept.lists.view().subview(slot * i, uint64_t{kConvolutionTaskWords} * 8);
      store_list(list.view(), bytes);
      RegcmdCheck check;
      ok = check_regcmd_list(bytes, &check);
    }
    for (uint32_t i = 0; ok && i < task_count; ++i) ok = kept.tasks.push_back(RknnTask{kept.lists.iova + static_cast<uint32_t>(slot * i), kConvolutionTaskWords});
  }
  if (!ok) [[unlikely]] {
    release_hardware(kept);
    return false;
  }
  kept.weight_buffer.clean();
  kept.bias_buffer.clean();
  kept.lists.clean();
  kept.hardware = true;
  return true;
}

INeuralProcessingUnit::ConvolutionId RknnNpu::keep_convolution(const NpuConvolution& convolution) {
  if (!quantized::convolution_valid(convolution)) [[unlikely]] return 0;
  UniquePointer<Kept> kept = UniquePointer<Kept>::make(allocator_, allocator_);
  if (!kept) [[unlikely]] return 0;
  // Our own copies: the description's views are the caller's only for this call.
  const uint64_t weight_count = quantized::weight_bytes(convolution);
  if (!kept->weights.append(ConstByteView(convolution.weights.data(), convolution.weights.size()).first(weight_count)) || !kept->bias.append(convolution.bias)) [[unlikely]] return 0;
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

void RknnNpu::drop_convolution(ConvolutionId convolution) {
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

bool RknnNpu::submit_job(const RknnJobDescription& job, RknnJobHandle* handle) {
  // A full queue empties by itself (each job ends or times out): wait for room, bounded by what a full queue can take.
  for (uint64_t waited = 0; waited <= (kJobQueueDepth + 1) * kJobTimeoutUs; waited += 1000) {
    const SubmitError error = device_.submit(job, handle);
    if (error == SubmitError::None) return true;
    if (error != SubmitError::QueueFull) [[unlikely]] return false;
    if (!device_.threaded()) device_.poll();
    kernel::sleep_us(1000);
  }
  return false;
}

bool RknnNpu::wait_jobs(ArrayView<const RknnJobHandle> handles) {
  bool ok = true;
  for (const RknnJobHandle& handle : handles) {
    driver::FenceStatus status = device_.wait(handle, kJobWaitUs);
    // The buffers are the job's until it has ended: a job cannot outlive the device's own timeout by much, so keep waiting for it.
    for (uint32_t more = 0; status == driver::FenceStatus::TimedOut && more < 8; ++more) status = device_.wait(handle, kJobWaitUs);
    ok &= status == driver::FenceStatus::Done;
  }
  return ok;
}

void RknnNpu::note_result(bool hardware_ok) {
  if (hardware_ok) {
    __atomic_fetch_add(&hardware_runs_, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&failures_in_a_row_, 0u, __ATOMIC_RELAXED);
    return;
  }
  __atomic_fetch_add(&failed_jobs_, 1u, __ATOMIC_RELAXED);
  if (__atomic_add_fetch(&failures_in_a_row_, 1u, __ATOMIC_RELAXED) >= kBreakAfter) __atomic_store_n(&broken_, true, __ATOMIC_RELEASE);
}

bool RknnNpu::run_hardware(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) {
  const NpuConvolution& c = kept.description;
  const uint64_t in_bytes = quantized::input_bytes(c), out_bytes = quantized::output_bytes(c);
  if (!pack_convolution_input(kept.plan, ConstByteView(input.data(), input.size()).first(in_bytes), kept.input.view())) [[unlikely]] return false;
  kept.input.clean();
  const uint32_t task_count = static_cast<uint32_t>(kept.tasks.count());
  RknnJobHandle handles[kMaxTasksPerJob];
  uint32_t jobs = 0;
  bool ok = true;
  if (kept.plan.reuse_weights || task_count == 1) {
    // One job: later tasks find the weights in the convolution buffer.
    RknnJobDescription job;
    job.task_count = task_count;
    for (uint32_t i = 0; i < task_count; ++i) job.tasks[i] = kept.tasks[i];
    ok = submit_job(job, &handles[0]);
    jobs = ok;
  } else {
    // One job per task, so that the tasks spread over the cores (10.5). More tasks than handles: in rounds.
    for (uint32_t i = 0; ok && i < task_count; ++i) {
      if (jobs == kMaxTasksPerJob) {
        ok = wait_jobs(ArrayView<const RknnJobHandle>(handles, jobs));
        jobs = 0;
        if (!ok) break;
      }
      RknnJobDescription job;
      job.task_count = 1;
      job.tasks[0] = kept.tasks[i];
      ok = submit_job(job, &handles[jobs]);
      jobs += ok;
    }
  }
  ok = wait_jobs(ArrayView<const RknnJobHandle>(handles, jobs)) && ok;
  if (!ok) [[unlikely]] return false;
  kept.output.invalidate();
  return unpack_feature(kept.output.view(), c.output_height, c.output_width, c.output_channels, ByteView(output.data(), output.size()).first(out_bytes));
}

bool RknnNpu::run_cpu(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) {
  __atomic_fetch_add(&cpu_runs_, 1u, __ATOMIC_RELAXED);
  if (kept.fallback_id && fallback_ && fallback_->run_convolution(kept.fallback_id, input, output)) return true;
  return quantized::convolve(kept.description, input, output);
}

bool RknnNpu::run_convolution(ConvolutionId convolution, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) {
  Kept* kept = acquire(convolution);
  if (!kept) [[unlikely]] return false;
  bool done = false;
  if (input.size() >= quantized::input_bytes(kept->description) && output.size() >= quantized::output_bytes(kept->description)) {
    kernel::ScopedMutex guard(kept->run_lock);
    if (kept->hardware && quantized_in_hardware()) {
      done = run_hardware(*kept, input, output);
      note_result(done);
    }
    if (!done) done = run_cpu(*kept, input, output);
  }
  release(kept);
  return done;
}

bool RknnNpu::add_hardware(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out, NpuQuantization qout) {
  const uint64_t count = out.size();
  constexpr uint64_t kMostColumns = 1024;
  const uint64_t atoms = (count + kFeatureAtom - 1) / kFeatureAtom;
  const uint64_t columns = atoms < kMostColumns ? atoms : kMostColumns;
  const uint64_t rows = (atoms + columns - 1) / columns;
  if (count == 0 || rows > 4096) return false;
  AdditionSpec spec;
  spec.first = TensorInfo{static_cast<uint32_t>(rows), static_cast<uint32_t>(columns), kFeatureAtom, qa.zero_point, qa.scale_bits};
  spec.second = TensorInfo{static_cast<uint32_t>(rows), static_cast<uint32_t>(columns), kFeatureAtom, qb.zero_point, qb.scale_bits};
  spec.output = TensorInfo{static_cast<uint32_t>(rows), static_cast<uint32_t>(columns), kFeatureAtom, qout.zero_point, qout.scale_bits};
  AdditionPlan plan;
  const CompileError planned = plan_addition(spec, &plan);
  if (planned != CompileError::None) {
    if (is_refusal(planned)) last_refusal_ = planned;
    return false;
  }
  kernel::ScopedMutex guard(add_lock_);
  // The buffers are kept between calls and grown when a larger addition comes.
  if (add_first_.memory.size() < plan.buffer_bytes) {
    device_.destroy_buffer(add_first_);
    device_.destroy_buffer(add_second_);
    device_.destroy_buffer(add_output_);
    if (!device_.create_buffer(plan.buffer_bytes, &add_first_) || !device_.create_buffer(plan.buffer_bytes, &add_second_) || !device_.create_buffer(plan.buffer_bytes, &add_output_)) [[unlikely]] {
      device_.destroy_buffer(add_first_);
      device_.destroy_buffer(add_second_);
      device_.destroy_buffer(add_output_);
      return false;
    }
  }
  if (!add_list_.valid() && !device_.create_buffer(list_slot_bytes(kAdditionTaskWords), &add_list_)) [[unlikely]] return false;
  // With 16 channels the feature layout of element i is byte i: the stored value is the tensor's minus 0x80, and the tail holds the zero point.
  const uint64_t cube = rows * columns * kFeatureAtom;
  const struct {
    ArrayView<const uint8_t> from;
    uint8_t zero_point;
    ByteView to;
  } operands[] = {{a, qa.zero_point, add_first_.view().first(cube)}, {b, qb.zero_point, add_second_.view().first(cube)}};
  for (const auto& operand : operands) {
    for (uint64_t i = 0; i < count; ++i) operand.to[i] = static_cast<uint8_t>(operand.from[i] - 0x80u);
    operand.to.subview(count, cube - count).fill(static_cast<uint8_t>(operand.zero_point - 0x80u));
  }
  add_first_.clean();
  add_second_.clean();
  List<uint64_t> list(allocator_);
  const AdditionAddresses addresses{add_first_.iova, add_second_.iova, add_output_.iova};
  if (emit_addition_task(plan, addresses, list) != CompileError::None || list.count() != kAdditionTaskWords) [[unlikely]] return false;
  const ByteView bytes = add_list_.view().first(uint64_t{kAdditionTaskWords} * 8);
  store_list(list.view(), bytes);
  add_list_.clean();
  RknnJobDescription job;
  job.task_count = 1;
  job.tasks[0] = RknnTask{add_list_.iova, kAdditionTaskWords};
  RknnJobHandle handle;
  const bool ok = submit_job(job, &handle) && wait_jobs(ArrayView<const RknnJobHandle>(&handle, 1));
  note_result(ok);
  if (!ok) [[unlikely]] return false;
  add_output_.invalidate();
  const ConstByteView result = add_output_.view().first(count);
  for (uint64_t i = 0; i < count; ++i) out[i] = static_cast<uint8_t>(result[i] + 0x80u);
  return true;
}

bool RknnNpu::add_quantized(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out, NpuQuantization qout) {
  if (a.size() < out.size() || b.size() < out.size()) [[unlikely]] return false;
  if (!quantized::scale_usable(qa.scale_bits) || !quantized::scale_usable(qb.scale_bits) || !quantized::scale_usable(qout.scale_bits)) [[unlikely]] return false;
  if (out.empty()) return true;
  if (quantized_in_hardware() && add_hardware(a, qa, b, qb, out, qout)) return true;
  __atomic_fetch_add(&cpu_runs_, 1u, __ATOMIC_RELAXED);
  if (fallback_ && fallback_->add_quantized(a, qa, b, qb, out, qout)) return true;
  return quantized::add(a, qa, b, qb, out, qout);
}

}  // namespace hardware::rknn
