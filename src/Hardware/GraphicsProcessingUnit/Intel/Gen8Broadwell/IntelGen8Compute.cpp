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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Compute.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Draw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_gen8 {
namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint32_t kMaxGroupThreads = 64;          // GPGPU_WALKER thread width counter: 6 bits
constexpr uint32_t kMaxSlmBytes = 64u << 10;
constexpr uint32_t kVfeUrbEntries = 2, kVfeUrbEntrySize = 2;
constexpr uint32_t kVfeResetGatewayTimer = 1u << 7, kVfeBypassGatewayControl = 1u << 6;

MemStatus put(IntelMemCommandWriter& w, ArrayView<const uint32_t> d) { return w.emit(d) ? MemStatus::Ok : MemStatus::NoSpace; }

// Shared Local Memory Size: 0 for none, else the size rounded up to a power of two from 4 KiB, encoded as KiB / 4.
uint32_t slm_encoding(uint32_t bytes) {
  if (bytes == 0) return 0;
  uint32_t size = 4u << 10;
  while (size < bytes) size <<= 1;   // at most 5 steps: bytes <= 64 KiB is checked first
  return size >> 12;
}

}  // namespace

MemStatus gen8_compute_shape(const Gen8ComputeKernel& k, uint32_t threads_per_subslice, Gen8ComputeShape* out) {
  if (k.local_x == 0 || k.local_y == 0 || k.local_z == 0) [[unlikely]] return MemStatus::BadArgument;
  if (k.shared_local_memory_bytes > kMaxSlmBytes || static_cast<uint8_t>(k.simd) > 2) [[unlikely]] return MemStatus::BadArgument;
  uint64_t invocations = uint64_t{k.local_x} * k.local_y;
  if (invocations > 0xffffffffu) [[unlikely]] return MemStatus::BadArgument;
  invocations *= k.local_z;
  if (invocations > 0xffffffffu) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t simd = gen8_simd_width(k.simd);
  const uint64_t threads = (invocations + simd - 1) / simd;
  const uint32_t limit = threads_per_subslice < kMaxGroupThreads ? threads_per_subslice : kMaxGroupThreads;
  if (threads > limit) [[unlikely]] return MemStatus::BadArgument;
  Gen8ComputeShape s;
  s.invocations = static_cast<uint32_t>(invocations);
  s.threads = static_cast<uint32_t>(threads);
  const uint32_t remainder = s.invocations & (simd - 1);
  // The last thread runs `remainder` channels, or all of them.
  s.right_mask = remainder != 0 ? (1u << remainder) - 1 : (simd == 32 ? 0xffffffffu : (1u << simd) - 1);
  const uint64_t curbe = uint64_t{k.per_thread_constant_registers} * s.threads + k.cross_thread_constant_registers;
  if (curbe > 0xfffe) [[unlikely]] return MemStatus::BadArgument;   // CURBE Allocation Size is 16 bits
  s.curbe_registers = static_cast<uint32_t>((curbe + 1) & ~uint64_t{1});
  s.slm_encoding = slm_encoding(k.shared_local_memory_bytes);
  *out = s;
  return MemStatus::Ok;
}

MemStatus gen8_interface_descriptor(const Gen8ComputeKernel& k, const Gen8ComputeShape& s, uint32_t (&d)[8]) {
  if ((k.kernel_offset & 63) != 0 || k.kernel_offset >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
  if ((k.sampler_state & 31) != 0 || k.sampler_count > 16 || (k.binding_table & 31) != 0 || k.binding_table >= (1u << 16)) [[unlikely]]
    return MemStatus::BadArgument;
  if (k.binding_table_entries > 31 || k.per_thread_constant_registers > 0xffff || k.cross_thread_constant_registers > 0xff) [[unlikely]]
    return MemStatus::BadArgument;
  if (s.threads == 0 || s.threads > 1023) [[unlikely]] return MemStatus::BadArgument;
  d[0] = static_cast<uint32_t>(k.kernel_offset);
  d[1] = static_cast<uint32_t>(k.kernel_offset >> 32);
  d[2] = 0;   // IEEE floating point, normal priority, denormals flushed
  d[3] = k.sampler_state | (((k.sampler_count + 3) / 4) << 2);
  d[4] = k.binding_table | k.binding_table_entries;
  d[5] = k.per_thread_constant_registers << 16;   // read offset 0
  d[6] = s.threads | (s.slm_encoding << 16) | (k.barrier ? 1u << 21 : 0u);   // rounding RTNE
  d[7] = k.cross_thread_constant_registers;
  return MemStatus::Ok;
}

MemStatus gen8_vfe_state(const Gen8ComputeDispatch& p, const Gen8ComputeShape& s, uint32_t (&d)[9]) {
  if (p.threads_per_subslice == 0 || p.subslices == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t max_threads = uint64_t{p.threads_per_subslice} * p.subslices - 1;
  if (max_threads > 0xffff) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t& x : d) x = 0;
  d[0] = cmd::kMediaVfeState;
  if (p.kernel.scratch_per_thread != 0) {
    uint32_t field = 0;
    uint64_t needed = 0;
    if (!gen8_scratch_field(p.kernel.scratch_per_thread, &field)) [[unlikely]] return MemStatus::BadArgument;
    if (!gen8_scratch_buffer_bytes(p.kernel.scratch_per_thread, p.threads_per_subslice * p.subslices, &needed)) [[unlikely]]
      return MemStatus::BadArgument;
    if ((p.scratch_base & 0x3ff) != 0 || p.scratch_base >= kAddressLimit || p.scratch_bytes < needed) [[unlikely]] return MemStatus::BadArgument;
    d[1] = static_cast<uint32_t>(p.scratch_base) | field;
    d[2] = static_cast<uint32_t>(p.scratch_base >> 32);
  }
  d[3] = (static_cast<uint32_t>(max_threads) << 16) | (kVfeUrbEntries << 8) | kVfeResetGatewayTimer | kVfeBypassGatewayControl;
  d[5] = (kVfeUrbEntrySize << 16) | s.curbe_registers;
  return MemStatus::Ok;
}

MemStatus gen8_gpgpu_walker(const Gen8ComputeDispatch& p, const Gen8ComputeShape& s, uint32_t (&d)[15]) {
  if (s.threads == 0 || s.threads > kMaxGroupThreads) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t& x : d) x = 0;
  d[0] = cmd::kGpgpuWalker | (p.predicated ? 1u << 8 : 0u) | (p.indirect ? 1u << 10 : 0u);
  d[4] = (uint32_t{static_cast<uint8_t>(p.kernel.simd)} << 30) | (s.threads - 1);   // width counter; height and depth 0
  d[5] = p.group_start[0];
  d[8] = p.group_start[1];
  d[11] = p.group_start[2];
  if (!p.indirect) {
    if (p.groups[0] == 0 || p.groups[1] == 0 || p.groups[2] == 0) [[unlikely]] return MemStatus::BadArgument;
    d[7] = p.groups[0];
    d[10] = p.groups[1];
    d[12] = p.groups[2];
  }
  d[13] = s.right_mask;
  d[14] = 0xffffffffu;
  return MemStatus::Ok;
}

uint32_t IntelGen8Compute::dispatch_dwords(const Gen8ComputeDispatch& p, const Gen8ComputeShape& s) {
  const uint32_t curbe = s.curbe_registers != 0 ? 4 : 0;   // no push data: no MEDIA_CURBE_LOAD
  return 6 + 9 + curbe + 4 + (p.indirect ? 3 * 4 : 0) + 15 + 2;
}

MemStatus IntelGen8Compute::emit_dispatch(IntelMemCommandWriter& w, const Gen8ComputeDispatch& p, uint32_t (&descriptor)[8]) {
  Gen8ComputeShape shape;
  MemStatus s = gen8_compute_shape(p.kernel, p.threads_per_subslice, &shape);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  uint32_t vfe[9], walker[15];
  if ((s = gen8_interface_descriptor(p.kernel, shape, descriptor)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = gen8_vfe_state(p, shape, vfe)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = gen8_gpgpu_walker(p, shape, walker)) != MemStatus::Ok) [[unlikely]] return s;
  if ((p.curbe_offset & 31) != 0 || (p.descriptor_offset & 31) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (p.indirect && ((p.indirect_address & 3) != 0 || p.indirect_address > kAddressLimit - 12)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(dispatch_dwords(p, shape))) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  // CS stall before MEDIA_VFE_STATE (rule 1 adds the scoreboard stall).
  s = IntelGen8PipeControl::emit_checked(w, {pc::kCsStall, 0, 0}, Gen8Pipeline::Gpgpu, 0);
  if (s == MemStatus::Ok) s = put(w, ArrayView<const uint32_t>(vfe));
  if (s == MemStatus::Ok && shape.curbe_registers != 0) {
    // MEDIA_CURBE_LOAD: total length in bytes (registers of 32 bytes) and the start in dynamic state.
    const uint32_t curbe[4] = {cmd::kMediaCurbeLoad, 0, shape.curbe_registers * 32, p.curbe_offset};
    s = put(w, ArrayView<const uint32_t>(curbe));
  }
  if (s == MemStatus::Ok) {
    const uint32_t load[4] = {cmd::kMediaInterfaceDescriptorLoad, 0, 8 * 4, p.descriptor_offset};
    s = put(w, ArrayView<const uint32_t>(load));
  }
  if (s == MemStatus::Ok && p.indirect) {
    const intel_mem::IntelMemCommands c(800);
    const intel_mem::RegisterCommandFlags ppgtt{false, false};
    s = c.load_register_mem(w, reg::kGen7GpgpuDispatchdimx, p.indirect_address, ppgtt);
    if (s == MemStatus::Ok) s = c.load_register_mem(w, reg::kGen7GpgpuDispatchdimy, p.indirect_address + 4, ppgtt);
    if (s == MemStatus::Ok) s = c.load_register_mem(w, reg::kGen7GpgpuDispatchdimz, p.indirect_address + 8, ppgtt);
  }
  if (s == MemStatus::Ok) s = put(w, ArrayView<const uint32_t>(walker));
  if (s == MemStatus::Ok) {
    const uint32_t flush[2] = {cmd::kMediaStateFlush, 0};
    s = put(w, ArrayView<const uint32_t>(flush));
  }
  return s;
}

}  // namespace hardware::intel_gen8
