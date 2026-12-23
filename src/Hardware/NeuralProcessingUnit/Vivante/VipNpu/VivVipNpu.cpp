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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipNpu.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::viv_vip {

namespace {
// Refusals mean "not this operation on this hardware"; running out of memory is a failure of the moment (the CPU computes it anyway).
constexpr bool is_refusal(CompileError error) { return error != CompileError::None && error != CompileError::OutOfMemory; }
constexpr bool same(NpuQuantization a, NpuQuantization b) { return a.scale_bits == b.scale_bits && a.zero_point == b.zero_point; }
}  // namespace

bool VivVipNpu::addition_shape(uint64_t count, uint32_t* height, uint32_t* width, uint32_t* planes) {
  if (count == 0) [[unlikely]] return false;
  const uint64_t w = count < kAddWidth ? count : kAddWidth;
  const uint64_t per_plane = w * kAddMaxRows;
  const uint64_t c = (count + per_plane - 1) / per_plane;
  if (c > kAddMaxPlanes) [[unlikely]] return false;
  const uint64_t h = (count + w * c - 1) / (w * c);
  *width = static_cast<uint32_t>(w);
  *height = static_cast<uint32_t>(h);
  *planes = static_cast<uint32_t>(c);
  return true;
}

void VivVipNpu::discard(UniquePointer<Kept> kept) {
  if (!kept) return;
  await_unused(*kept);
  device_.destroy_buffer(kept->buffer);
  if (kept->fallback_id && fallback_) fallback_->drop_convolution(kept->fallback_id);
}

void VivVipNpu::shutdown() {
  for (UniquePointer<Kept>& slot : kept_) {
    UniquePointer<Kept> kept;
    {
      kernel::ScopedMutex guard(table_lock_);
      kept = util::move(slot);
    }
    discard(util::move(kept));
  }
  kernel::ScopedMutex guard(add_lock_);
  if (addition_) device_.destroy_buffer(addition_->buffer);
  addition_ = UniquePointer<Addition>();
}

VivVipNpu::Kept* VivVipNpu::acquire(ConvolutionId id) {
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

void VivVipNpu::await_unused(Kept& kept) {
  // (It is out of the table: nobody new can take it. A holder is inside one run, which ends.)
  while (__atomic_load_n(&kept.users, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(100);
}

bool VivVipNpu::kept_in_hardware(ConvolutionId convolution) {
  Kept* kept = acquire(convolution);
  if (!kept) return false;
  const bool hardware = kept->hardware;
  release(kept);
  return hardware;
}

VivVipJobReport VivVipNpu::last_failure() {
  kernel::ScopedMutex guard(failure_lock_);
  return last_failure_;
}

void VivVipNpu::note_refusal(const VivVipOperation&, CompileError error) {
  if (is_refusal(error)) __atomic_store_n(&last_refusal_, static_cast<uint8_t>(error), __ATOMIC_RELAXED);
}

void VivVipNpu::note_result(bool hardware_ok, const VivVipJobReport& report) {
  if (hardware_ok) {
    __atomic_fetch_add(&hardware_runs_, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&failures_in_a_row_, 0u, __ATOMIC_RELAXED);
    return;
  }
  __atomic_fetch_add(&failed_jobs_, 1u, __ATOMIC_RELAXED);
  {
    kernel::ScopedMutex guard(failure_lock_);
    last_failure_ = report;
  }
  if (__atomic_add_fetch(&failures_in_a_row_, 1u, __ATOMIC_RELAXED) >= kBreakAfter) __atomic_store_n(&broken_, true, __ATOMIC_RELEASE);
}

bool VivVipNpu::build_hardware(Kept& kept) {
  if (!device_.started()) [[unlikely]] return false;
  const CompileError error = kept.operation.compile_convolution(kept.description, device_.chip(), VivVipLoweringOptions());
  if (error != CompileError::None) {
    note_refusal(kept.operation, error);
    return false;
  }
  if (device_.create_buffer(kept.operation.layout().total, &kept.operation, &kept.buffer) != JobStatus::Done) [[unlikely]] return false;
  kept.hardware = true;
  return true;
}

INeuralProcessingUnit::ConvolutionId VivVipNpu::keep_convolution(const NpuConvolution& convolution) {
  if (!quantized::convolution_valid(convolution)) [[unlikely]] return 0;
  UniquePointer<Kept> kept = UniquePointer<Kept>::make(allocator_, allocator_);
  if (!kept) [[unlikely]] return 0;
  // Our own copies: the description's views are the caller's only for this call.
  const uint64_t weight_count = quantized::weight_bytes(convolution);
  if (!kept->weights.append(ConstByteView(convolution.weights.data(), convolution.weights.size()).first(weight_count)) ||
      !kept->bias.append(convolution.bias)) [[unlikely]]
    return 0;
  kept->description = convolution;
  kept->description.weights = ArrayView<const uint8_t>(kept->weights.view().data(), kept->weights.view().size());
  kept->description.bias = kept->bias.view();
  if (!build_hardware(*kept) && fallback_) kept->fallback_id = fallback_->keep_convolution(kept->description);
  {
    kernel::ScopedMutex guard(table_lock_);
    for (UniquePointer<Kept>& slot : kept_) {
      if (slot) continue;
      kept->id = next_id_++;
      if (next_id_ == 0) next_id_ = 1;
      const ConvolutionId id = kept->id;
      slot = util::move(kept);
      return id;
    }
  }
  discard(util::move(kept));   // the table is full
  return 0;
}

void VivVipNpu::drop_convolution(ConvolutionId convolution) {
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
  discard(util::move(kept));
}

bool VivVipNpu::run_hardware(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) {
  const VivVipLayout& l = kept.operation.layout();
  const uint64_t in_bytes = quantized::input_bytes(kept.description), out_bytes = quantized::output_bytes(kept.description);
  if (l.input_bytes != in_bytes || l.output_bytes != out_bytes) [[unlikely]] return false;
  // The device was stopped and started again since the buffer was made: its mapping is gone, so map a new one (the operation stays).
  if (kept.buffer.session != device_.session() &&
      device_.create_buffer(l.total, &kept.operation, &kept.buffer) != JobStatus::Done) [[unlikely]]
    return false;
  const ByteView memory = kept.buffer.view();
  if (!memory.subview(l.input, in_bytes).copy_from(ConstByteView(input.data(), input.size()).first(in_bytes))) [[unlikely]] return false;
  VivVipJobReport report;
  const bool ok = device_.run(kept.operation, kept.buffer, kJobWaitUs, &report) == JobStatus::Done;
  note_result(ok, report);
  if (!ok) [[unlikely]] return false;
  return ByteView(output.data(), output.size()).first(out_bytes).copy_from(memory.subview(l.output, out_bytes));
}

bool VivVipNpu::run_cpu(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) {
  __atomic_fetch_add(&cpu_runs_, 1u, __ATOMIC_RELAXED);
  if (kept.fallback_id && fallback_ && fallback_->run_convolution(kept.fallback_id, input, output)) return true;
  return quantized::convolve(kept.description, input, output);
}

bool VivVipNpu::run_convolution(ConvolutionId convolution, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) {
  Kept* kept = acquire(convolution);
  if (!kept) [[unlikely]] return false;
  bool done = false;
  if (input.size() >= quantized::input_bytes(kept->description) && output.size() >= quantized::output_bytes(kept->description)) {
    kernel::ScopedMutex guard(kept->run_lock);
    if (kept->hardware && quantized_in_hardware()) done = run_hardware(*kept, input, output);
    if (!done) done = run_cpu(*kept, input, output);
  }
  release(kept);
  return done;
}

bool VivVipNpu::add_hardware(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb,
                             ArrayView<uint8_t> out, NpuQuantization qout) {
  const uint64_t count = out.size();
  uint32_t height = 0, width = 0, planes = 0;
  if (!addition_shape(count, &height, &width, &planes)) return false;
  kernel::ScopedMutex guard(add_lock_);
  if (!addition_) {
    addition_ = UniquePointer<Addition>::make(allocator_, allocator_);
    if (!addition_) [[unlikely]] return false;
  }
  Addition& add = *addition_;
  // (A buffer of an earlier device session is unmapped: compile and allocate again rather than fail every run with BadBuffer.)
  const bool reuse = add.compiled && add.buffer.valid() && add.buffer.session == device_.session() && add.height == height && add.width == width && add.planes == planes && same(add.qa, qa) &&
                     same(add.qb, qb) && same(add.qout, qout);
  if (!reuse) {
    add.compiled = false;
    const CompileError error = add.operation.compile_addition(height, width, planes, qa, qb, qout, false, device_.chip());
    if (error != CompileError::None) {
      note_refusal(add.operation, error);
      return false;
    }
    if (add.buffer.view().size() < add.operation.layout().total || add.buffer.session != device_.session()) {
      if (device_.create_buffer(add.operation.layout().total, &add.operation, &add.buffer) != JobStatus::Done) [[unlikely]] return false;
    }
    add.compiled = true;
    add.height = height;
    add.width = width;
    add.planes = planes;
    add.qa = qa;
    add.qb = qb;
    add.qout = qout;
  }
  const VivVipLayout& l = add.operation.layout();
  const uint64_t elements = uint64_t{height} * width * planes;
  if (l.input_bytes != 2 * elements || l.output_bytes != elements) [[unlikely]] return false;
  const ByteView memory = add.buffer.view();
  const ByteView first = memory.subview(l.input, elements), second = memory.subview(l.input + elements, elements);
  if (!first.first(count).copy_from(ConstByteView(a.data(), a.size()).first(count)) ||
      !second.first(count).copy_from(ConstByteView(b.data(), b.size()).first(count))) [[unlikely]]
    return false;
  first.subview(count, elements - count).fill(qa.zero_point);
  second.subview(count, elements - count).fill(qb.zero_point);
  VivVipJobReport report;
  const bool ok = device_.run(add.operation, add.buffer, kJobWaitUs, &report) == JobStatus::Done;
  note_result(ok, report);
  if (!ok) [[unlikely]] return false;
  return ByteView(out.data(), out.size()).copy_from(memory.subview(l.output, count));
}

bool VivVipNpu::add_quantized(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out,
                              NpuQuantization qout) {
  if (a.size() < out.size() || b.size() < out.size()) [[unlikely]] return false;
  if (!quantized::scale_usable(qa.scale_bits) || !quantized::scale_usable(qb.scale_bits) || !quantized::scale_usable(qout.scale_bits)) [[unlikely]]
    return false;
  if (out.empty()) return true;
  if (quantized_in_hardware() && add_hardware(a, qa, b, qb, out, qout)) return true;
  __atomic_fetch_add(&cpu_runs_, 1u, __ATOMIC_RELAXED);
  if (fallback_ && fallback_->add_quantized(a, qa, b, qb, out, qout)) return true;
  return quantized::add(a, qa, b, qb, out, qout);
}

}  // namespace hardware::viv_vip
