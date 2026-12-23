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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmShaderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmScratch.hpp"

namespace hardware::mali_valhall_jm::state {

namespace {

constexpr uint64_t kFourGiB = uint64_t{1} << 32;
constexpr uint32_t kMinWlsBytes = 128;
constexpr uint32_t kMaxWorkgroupDimension = 1024;   // 10 bits, stored minus one
constexpr uint32_t kAddressModePacked = 1;          // Address Mode "Packed"

using detail::log2_floor;
using detail::next_power_of_two64;
template <uint32_t Bytes>
using Scratch = detail::Scratch<Bytes>;

}  // namespace

const char* state_error_name(StateError error) {
  switch (error) {
    case StateError::None: return "none";
    case StateError::BadArguments: return "bad arguments";
    case StateError::Misaligned: return "misaligned address";
    case StateError::NoSpace: return "output too short";
    case StateError::Overflow: return "size overflow";
    case StateError::Unsupported: return "needs a shader or a feature the GPU lacks";
  }
  return "unknown";
}

// --- Shader programs

StateError write_shader_program(ByteView out, const ShaderProgramDesc& program) {
  if (out.size() < kShaderProgramBytes) [[unlikely]] return StateError::NoSpace;
  const bool stage_ok = program.stage == desc::ShaderStage::kCompute || program.stage == desc::ShaderStage::kFragment ||
                        program.stage == desc::ShaderStage::kVertex;
  if (!stage_ok || program.binary == 0 || (program.work_registers != 32 && program.work_registers != 64)) [[unlikely]] {
    return StateError::BadArguments;
  }
  if (program.warp_limit > desc::WarpLimit::kOneHeight || program.flush_to_zero > desc::FlushToZeroMode::kAbrupt) [[unlikely]] {
    return StateError::BadArguments;
  }
  if ((program.preload & 0xFFFF'FFFF'FFFFull) != 0) [[unlikely]] return StateError::BadArguments;   // only r48..r63 can be preloaded
  Scratch<kShaderProgramBytes> s;
  bool ok = s.put(desc::ShaderProgram::kType, desc::DescriptorType::kShader);
  ok &= s.put(desc::ShaderProgram::kStage, program.stage);
  if (program.stage == desc::ShaderStage::kFragment) {
    ok &= s.put(desc::ShaderProgram::kFragmentCoverageBitmaskType, desc::CoverageBitmaskType::kGl);
    ok &= s.put(desc::ShaderProgram::kRequiresHelperThreads, program.helper_threads ? 1 : 0);
  } else if (program.stage == desc::ShaderStage::kVertex) {
    ok &= s.put(desc::ShaderProgram::kVertexWarpLimit, program.warp_limit);
  }
  ok &= s.put(desc::ShaderProgram::kSuppressNaN, program.suppress_nan ? 1 : 0);
  ok &= s.put(desc::ShaderProgram::kSuppressInf, program.suppress_inf ? 1 : 0);
  ok &= s.put(desc::ShaderProgram::kFlushToZeroMode, program.flush_to_zero);
  ok &= s.put(desc::ShaderProgram::kRegisterAllocation,
              program.work_registers == 32 ? desc::ShaderRegisterAllocation::kN32PerThread : desc::ShaderRegisterAllocation::kN64PerThread);
  ok &= s.put(desc::ShaderProgram::kPreload, program.preload >> 48);
  ok &= s.put(desc::ShaderProgram::kBinary, program.binary);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

StateError write_idvs_programs(ByteView out, const ShaderProgramDesc& vertex, uint32_t no_point_size_offset, uint32_t secondary_offset) {
  if (out.size() < 3 * kShaderProgramBytes) [[unlikely]] return StateError::NoSpace;
  if (vertex.stage != desc::ShaderStage::kVertex) [[unlikely]] return StateError::BadArguments;
  if (vertex.binary > ~uint64_t{0} - (no_point_size_offset > secondary_offset ? no_point_size_offset : secondary_offset)) [[unlikely]] {
    return StateError::Overflow;
  }
  ShaderProgramDesc variants[3] = {vertex, vertex, vertex};
  variants[0].warp_limit = desc::WarpLimit::kHalf;
  variants[1].warp_limit = desc::WarpLimit::kHalf;
  variants[1].binary = vertex.binary + no_point_size_offset;
  variants[2].warp_limit = desc::WarpLimit::kFull;
  variants[2].binary = vertex.binary + secondary_offset;
  uint8_t scratch[3 * kShaderProgramBytes] = {};
  for (uint32_t i = 0; i < 3; ++i) {
    const StateError error = write_shader_program(ByteView(scratch + i * kShaderProgramBytes, kShaderProgramBytes), variants[i]);
    if (error != StateError::None) [[unlikely]] return error;
  }
  return out.first(sizeof(scratch)).copy_from(ConstByteView(scratch, sizeof(scratch))) ? StateError::None : StateError::NoSpace;
}

uint32_t threads_per_core(const GpuProperties& properties, uint32_t work_registers) {
  if (work_registers != 32 && work_registers != 64) [[unlikely]] return 0;
  const uint32_t by_registers = properties.registers_per_core / work_registers;
  return by_registers < properties.threads_per_core ? by_registers : properties.threads_per_core;
}

// --- Resource tables

StateError write_resource_table(ByteView out, ArrayView<const ResourceEntry> entries, uint32_t* padded_count) {
  if (!padded_count || entries.size() > kMaxResourceEntries) [[unlikely]] return StateError::BadArguments;
  const uint32_t padded = static_cast<uint32_t>((entries.size() + kResourceCountAlign - 1) & ~uint64_t{kResourceCountAlign - 1});
  const uint64_t bytes = uint64_t{padded} * kResourceEntryBytes;
  if (out.size() < bytes) [[unlikely]] return StateError::NoSpace;
  for (const ResourceEntry& entry : entries) {
    if ((entry.address == 0) != (entry.descriptors == 0)) [[unlikely]] return StateError::BadArguments;
    if (entry.address >= (uint64_t{1} << 56)) [[unlikely]] return StateError::BadArguments;
    if ((entry.address & (kDescriptorBytes - 1)) != 0) [[unlikely]] return StateError::Misaligned;
  }
  out.first(bytes).fill(0);
  uint64_t offset = 0;
  for (const ResourceEntry& entry : entries) {
    ByteView record = out.subview(offset, kResourceEntryBytes);
    if (entry.address != 0) {
      bool ok = pack::put(record, desc::Resource::kAddress, entry.address);
      ok &= pack::put(record, desc::Resource::kContainsDescriptors, 1);
      ok &= pack::put(record, desc::Resource::kSize, uint64_t{entry.descriptors} * kDescriptorBytes);
      if (!ok) [[unlikely]] return StateError::BadArguments;   // (cannot happen: checked above)
    }
    offset += kResourceEntryBytes;
  }
  *padded_count = padded;
  return StateError::None;
}

Optional<uint64_t> resources_word(uint64_t table_address, uint32_t padded_count) {
  if ((table_address & (kResourceTableAlign - 1)) != 0 || table_address == 0) [[unlikely]] return {};
  if (padded_count == 0 || padded_count > kMaxResourceEntries || (padded_count % kResourceCountAlign) != 0) [[unlikely]] return {};
  return table_address | padded_count;
}

// --- Buffers

StateError write_buffer(ByteView out, uint64_t address, uint64_t size) {
  if (out.size() < desc::Buffer::kBytes) [[unlikely]] return StateError::NoSpace;
  if (size > 0xFFFFFFFFull) [[unlikely]] return StateError::Overflow;
  if (address == 0 && size != 0) [[unlikely]] return StateError::BadArguments;
  Scratch<desc::Buffer::kBytes> s;
  bool ok = s.put(desc::Buffer::kType, desc::DescriptorType::kBuffer);
  ok &= s.put(desc::Buffer::kBufferType, desc::BufferType::kSimple);
  ok &= s.put(desc::Buffer::kSize, size);
  ok &= s.put(desc::Buffer::kAddress, address);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

StateError write_vertex_buffer(ByteView out, uint64_t base, uint64_t buffer_size, uint64_t offset) {
  if (offset > buffer_size || base > ~uint64_t{0} - offset) [[unlikely]] return StateError::BadArguments;
  return write_buffer(out, base + offset, buffer_size - offset);
}

// --- Shader Environment

StateError write_shader_environment(ByteView out, const ShaderEnvironmentDesc& environment) {
  if (out.size() < desc::ShaderEnvironment::kBytes) [[unlikely]] return StateError::NoSpace;
  const uint32_t fau_count = (environment.push_words + 1) / 2;
  if (environment.push_words > 2 * 255u) [[unlikely]] return StateError::BadArguments;   // 8-bit FAU count
  if (fau_count != 0 && environment.fau == 0) [[unlikely]] return StateError::BadArguments;
  if (environment.shader == 0) [[unlikely]] return StateError::BadArguments;
  if ((environment.shader & (desc::ShaderProgram::kAlign - 1)) != 0 || (environment.thread_storage & (desc::LocalStorage::kAlign - 1)) != 0 ||
      (environment.fau & 7) != 0) [[unlikely]] {
    return StateError::Misaligned;
  }
  if (environment.resources != 0) {
    const uint32_t count = static_cast<uint32_t>(environment.resources & (kResourceTableAlign - 1));
    if (count == 0 || count % kResourceCountAlign != 0) [[unlikely]] return StateError::BadArguments;
  }
  Scratch<desc::ShaderEnvironment::kBytes> s;
  bool ok = s.put(desc::ShaderEnvironment::kAttributeOffset, environment.attribute_offset);
  ok &= s.put(desc::ShaderEnvironment::kFauCount, fau_count);
  ok &= s.put(desc::ShaderEnvironment::kResources, environment.resources);
  ok &= s.put(desc::ShaderEnvironment::kShader, environment.shader);
  ok &= s.put(desc::ShaderEnvironment::kThreadStorage, environment.thread_storage);
  ok &= s.put(desc::ShaderEnvironment::kFau, environment.fau);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

// --- Local Storage

uint32_t tls_size_field(uint32_t bytes_per_thread) {
  if (bytes_per_thread == 0) return 0;
  const uint64_t units = (uint64_t{bytes_per_thread} + 15) / 16;
  return units <= 1 ? 0 : log2_floor(units - 1) + 1;   // ceil(log2(units))
}

Optional<uint64_t> tls_total_bytes(const GpuProperties& properties, uint32_t bytes_per_thread) {
  if (bytes_per_thread == 0) return uint64_t{0};
  const uint64_t per_thread = next_power_of_two64((uint64_t{bytes_per_thread} + 15) & ~uint64_t{15});
  uint64_t total = 0;
  if (__builtin_mul_overflow(per_thread, uint64_t{properties.tls_instances_per_core}, &total) ||
      __builtin_mul_overflow(total, uint64_t{properties.core_id_range}, &total)) [[unlikely]] {
    return {};
  }
  return total;
}

uint32_t wls_size(uint32_t bytes) { return static_cast<uint32_t>(next_power_of_two64(bytes < kMinWlsBytes ? kMinWlsBytes : bytes)); }

uint32_t wls_instances(const GpuProperties& properties, uint64_t workgroups, uint32_t threads_per_workgroup, uint32_t wls_bytes) {
  if (wls_bytes == 0 || workgroups == 0 || threads_per_workgroup == 0) return kNoWorkgroupMemory;
  const uint32_t tasks = properties.max_tasks_per_core ? properties.max_tasks_per_core : 1;
  const uint64_t threads_per_task = properties.threads_per_core / tasks;
  const uint64_t per_task = (threads_per_task + threads_per_workgroup - 1) / threads_per_workgroup;
  // (per_task x tasks is at most threads per core: small.)
  const uint64_t by_core = next_power_of_two64((per_task ? per_task : 1) * tasks);
  // next_pow2(workgroups) only matters below by_core, which also keeps it from overflowing.
  const uint64_t instances = workgroups >= by_core ? by_core : next_power_of_two64(workgroups);
  return static_cast<uint32_t>(instances);
}

Optional<uint64_t> wls_total_bytes(const GpuProperties& properties, uint32_t wls_bytes, uint32_t instances) {
  if (wls_bytes == 0 || instances == kNoWorkgroupMemory) return uint64_t{0};
  uint64_t total = 0;
  if (__builtin_mul_overflow(uint64_t{instances}, uint64_t{wls_size(wls_bytes)}, &total) ||
      __builtin_mul_overflow(total, uint64_t{properties.core_id_range}, &total)) [[unlikely]] {
    return {};
  }
  return total;
}

StateError write_local_storage(ByteView out, const LocalStorageDesc& storage) {
  if (out.size() < desc::LocalStorage::kBytes) [[unlikely]] return StateError::NoSpace;
  const bool has_tls = storage.tls_bytes_per_thread != 0;
  const bool has_wls = storage.wls_bytes != 0;
  if (has_tls && (storage.tls_base == 0 || (storage.tls_base & (kStorageBaseAlign - 1)) != 0)) [[unlikely]] return StateError::Misaligned;
  if (has_wls) {
    if (storage.wls_instances == kNoWorkgroupMemory || storage.wls_instances == 0 || (storage.wls_instances & (storage.wls_instances - 1)) != 0)
        [[unlikely]] {
      return StateError::BadArguments;
    }
    if (storage.wls_base == 0 || (storage.wls_base & (kStorageBaseAlign - 1)) != 0) [[unlikely]] return StateError::Misaligned;
    // [base, base + total) inside one 4 GiB region.
    if (storage.wls_total == 0 || storage.wls_base > ~uint64_t{0} - storage.wls_total ||
        (storage.wls_base / kFourGiB) != ((storage.wls_base + storage.wls_total - 1) / kFourGiB)) [[unlikely]] {
      return StateError::BadArguments;
    }
  }
  const uint32_t size = has_wls ? wls_size(storage.wls_bytes) : 0;
  Scratch<desc::LocalStorage::kBytes> s;
  bool ok = s.put(desc::LocalStorage::kTlsSize, tls_size_field(storage.tls_bytes_per_thread));
  ok &= s.put(desc::LocalStorage::kTlsBasePointer, has_tls ? storage.tls_base : 0);
  ok &= s.put(desc::LocalStorage::kTlsAddressMode, kAddressModePacked);
  ok &= s.put(desc::LocalStorage::kWlsInstances, has_wls ? storage.wls_instances : kNoWorkgroupMemory);
  ok &= s.put(desc::LocalStorage::kWlsSizeBase, 0);
  ok &= s.put(desc::LocalStorage::kWlsSizeScale, has_wls ? log2_floor(size) + 1 : 0);
  ok &= s.put(desc::LocalStorage::kWlsBasePointer, has_wls ? storage.wls_base : 0);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

// --- Compute job

ChainError add_compute_job(MaliValhallJmChainBuilder& chain, const ComputeJobDesc& job, const GpuProperties& properties, const JobOptions& options,
                           uint64_t* job_address) {
  uint64_t threads = 1;
  for (uint32_t axis = 0; axis < 3; ++axis) {
    if (job.size[axis] == 0 || job.size[axis] > kMaxWorkgroupDimension || job.count[axis] == 0) [[unlikely]] return ChainError::BadArguments;
    threads *= job.size[axis];
  }
  if (properties.max_workgroup_threads != 0 && threads > properties.max_workgroup_threads) [[unlikely]] return ChainError::BadArguments;
  // The payload is built aside: nothing joins the chain when a field is refused.
  Scratch<desc::ComputePayload::kBytes> s;
  bool ok = s.put(desc::ComputePayload::kWorkgroupSizeX, job.size[0]);
  ok &= s.put(desc::ComputePayload::kWorkgroupSizeY, job.size[1]);
  ok &= s.put(desc::ComputePayload::kWorkgroupSizeZ, job.size[2]);
  ok &= s.put(desc::ComputePayload::kAllowMergingWorkgroups, (job.uses_barriers || job.uses_shared_memory) ? 0 : 1);
  ok &= s.put(desc::ComputePayload::kTaskIncrement, 1);
  ok &= s.put(desc::ComputePayload::kTaskAxis, desc::TaskAxis::kZ);
  ok &= s.put(desc::ComputePayload::kWorkgroupCountX, job.count[0]);
  ok &= s.put(desc::ComputePayload::kWorkgroupCountY, job.count[1]);
  ok &= s.put(desc::ComputePayload::kWorkgroupCountZ, job.count[2]);
  ok &= s.put(desc::ComputePayload::kOffsetX, job.offset[0]);
  ok &= s.put(desc::ComputePayload::kOffsetY, job.offset[1]);
  ok &= s.put(desc::ComputePayload::kOffsetZ, job.offset[2]);
  if (!ok) [[unlikely]] return ChainError::BadArguments;
  const uint32_t environment_offset = desc::ComputePayload::kCompute.bit / 8;
  if (write_shader_environment(s.view().subview(environment_offset, desc::ShaderEnvironment::kBytes), job.environment) != StateError::None)
      [[unlikely]] {
    return ChainError::BadArguments;
  }
  ByteView payload;
  const ChainError error = chain.add(desc::JobType::kCompute, desc::ComputePayload::kBytes, options, &payload, job_address);
  if (error != ChainError::None) [[unlikely]] return error;
  return s.commit(payload) ? ChainError::None : ChainError::NoSpace;
}

}  // namespace hardware::mali_valhall_jm::state
