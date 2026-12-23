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

// Shader state of the v9 descriptor format (docs/Hardware/Arm/MaliValhallJm.md 11.1 to 11.4, 11.10, 10.5): the Shader Program descriptor (and
// the three of an IDVS vertex shader), resource tables and handles, Buffer descriptors, the Shader Environment, the Local Storage descriptor
// with its TLS and WLS sizing, and the compute job. Every writer checks its arguments first and writes nothing when one is refused.
//
//   state::ShaderProgramDesc program;  program.stage = desc::ShaderStage::kCompute;  program.binary = va;
//   if (state::write_shader_program(program_view, program) != state::StateError::None) [[unlikely]] return false;
//   state::ResourceEntry entries[7] = {};  entries[state::kTableSsbo] = {ssbo_descriptors_va, 1};
//   uint32_t count = 0;
//   (void)state::write_resource_table(table_view, ArrayView<const state::ResourceEntry>(entries, 7), &count);
//   state::ComputeJobDesc job;  job.size[0] = 64;  job.count[0] = 16;  job.environment.resources = *state::resources_word(table_va, count);  ...
//   if (state::add_compute_job(chain, job, properties) != ChainError::None) ...
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmChain.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmModel.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_valhall_jm::state {

enum class StateError : uint8_t {
  None,
  BadArguments,   // a value outside its field or the document's rules
  Misaligned,     // an address that breaks its alignment rule
  NoSpace,        // the output view is too short
  Overflow,       // a size that does not fit
  Unsupported,    // valid, but fixed function cannot do it (a blend shader is needed) or the document gives no encoding
};
const char* state_error_name(StateError error);

// --- 11.2 Shader Program descriptor (32 bytes, 32-byte aligned)
inline constexpr uint32_t kShaderProgramBytes = desc::ShaderProgram::kBytes;
struct ShaderProgramDesc {
  uint32_t stage = desc::ShaderStage::kCompute;                  // 1 compute, 2 fragment, 3 vertex
  uint64_t binary = 0;                                           // the code's GPU address (the 16 MiB rule of 9.4 is the VA allocator's)
  uint32_t work_registers = 32;                                  // 32 (allocation 2) or 64 (allocation 0) per thread
  uint64_t preload = 0;                                          // the compiler's preload set: bits 48..63 (r48..r63) go to the descriptor
  bool helper_threads = false;                                   // fragment: derivatives or helper invocations
  uint32_t warp_limit = desc::WarpLimit::kFull;                  // vertex: half for the position variant, full for the varying one
  uint32_t flush_to_zero = desc::FlushToZeroMode::kPreserveSubnormals;
  bool suppress_nan = false, suppress_inf = false;
};
[[nodiscard]] StateError write_shader_program(ByteView out, const ShaderProgramDesc& program);
// The three descriptors of an IDVS vertex shader (96 bytes): [0] position for points (warp limit half, at the binary), [1] position for other
// primitives (half, at binary + no_point_size_offset), [2] varying (full, at binary + secondary_offset). `vertex.stage` must be vertex.
[[nodiscard]] StateError write_idvs_programs(ByteView out, const ShaderProgramDesc& vertex, uint32_t no_point_size_offset, uint32_t secondary_offset);
// Threads one core runs with `work_registers` per thread: min(max threads, registers per core / registers per thread); 0 for a register count that
// is neither 32 nor 64.
uint32_t threads_per_core(const GpuProperties& properties, uint32_t work_registers);

// --- 11.3 Resource tables and handles
inline constexpr uint32_t kTableUbo = 0, kTableAttribute = 1, kTableAttributeBuffer = 2, kTableSampler = 3, kTableTexture = 4, kTableImage = 5,
                          kTableSsbo = 6;                            // the driver's convention (Mesa's Gallium tables)
inline constexpr uint32_t kTableVertexPacket = 61, kTableDescriptors = 62;   // fixed by the hardware
inline constexpr uint32_t kResourceEntryBytes = desc::Resource::kBytes;      // 16
inline constexpr uint32_t kResourceTableAlign = 64, kResourceCountAlign = 4;
// The entry count lives in the low 6 bits of the 64-byte-aligned table pointer: at most 60 entries once padded to 4.
inline constexpr uint32_t kMaxResourceEntries = 60;
inline constexpr uint32_t kDescriptorBytes = 32;

// One table: an array of `descriptors` 32-byte descriptors at `address` (0, 0 for an unused table).
struct ResourceEntry {
  uint64_t address = 0;
  uint32_t descriptors = 0;
};
// Writes `entries` as Resource records into `out` (64-byte aligned memory), padded with zero entries to a multiple of 4; `padded_count` gets the
// padded count. Refused: more than 60 entries, an address above 56 bits, an address not 32-byte aligned, a used entry without descriptors.
[[nodiscard]] StateError write_resource_table(ByteView out, ArrayView<const ResourceEntry> entries, uint32_t* padded_count);
// The Shader Environment's Resources word: the table pointer with the padded count in its low bits.
Optional<uint64_t> resources_word(uint64_t table_address, uint32_t padded_count);
constexpr uint32_t resource_handle(uint32_t table, uint32_t index) { return (table << 24) | (index & 0xFFFFFFu); }
// Whether a shader can name the resource with an immediate operand: tables 0..11 and 60..63, index below 1024 (texture and sampler handles) or
// below 256 (the buffer-address instruction).
constexpr bool handle_is_immediate(uint32_t table, uint32_t index, bool buffer_address) {
  return (table <= 11 || (table >= 60 && table <= 63)) && index < (buffer_address ? 256u : 1024u);
}

// --- 11.4 Buffer descriptors (32 bytes)
// A UBO or SSBO: type Buffer, buffer type Simple, address and size. Size is 32 bits.
[[nodiscard]] StateError write_buffer(ByteView out, uint64_t address, uint64_t size);
// A vertex buffer bound at `offset` into a buffer of `buffer_size` bytes: address = base + offset, size = size - offset.
[[nodiscard]] StateError write_vertex_buffer(ByteView out, uint64_t base, uint64_t buffer_size, uint64_t offset);

// --- 11.1 Shader Environment (64 bytes, 64-byte aligned)
struct ShaderEnvironmentDesc {
  uint32_t attribute_offset = 0;
  uint32_t push_words = 0;     // 32-bit push-constant words: FAU count = ceil(push_words / 2)
  uint64_t resources = 0;      // resources_word(), or 0 for none
  uint64_t shader = 0;         // Shader Program descriptor (32-byte aligned)
  uint64_t thread_storage = 0; // Local Storage descriptor (64-byte aligned)
  uint64_t fau = 0;            // the push-constant array (8-byte aligned), required when push_words > 0
};
[[nodiscard]] StateError write_shader_environment(ByteView out, const ShaderEnvironmentDesc& environment);

// --- 11.10 Local Storage (32 bytes, 64-byte aligned)
inline constexpr uint64_t kStorageBaseAlign = 4096;
inline constexpr uint32_t kNoWorkgroupMemory = 0x80000000u;   // WLS Instances "no workgroup memory" (stored as 31)
// TLS Size: ceil(log2(ceil(bytes / 16))), 0 for no stack.
uint32_t tls_size_field(uint32_t bytes_per_thread);
// The TLS memory a context needs: next_pow2(round_up(bytes, 16)) x TLS instances per core x core ID range; 0 for no stack.
Optional<uint64_t> tls_total_bytes(const GpuProperties& properties, uint32_t bytes_per_thread);
// The WLS size a workgroup is given: next_pow2(max(bytes, 128)).
uint32_t wls_size(uint32_t bytes);
// WLS instances (Mesa's rule): min(next_pow2(workgroups), next_pow2(workgroups per task x maximum tasks per core)) with workgroups per task =
// ceil((threads per core / max tasks per core) / threads per workgroup). kNoWorkgroupMemory when `wls_bytes` is 0.
uint32_t wls_instances(const GpuProperties& properties, uint64_t workgroups, uint32_t threads_per_workgroup, uint32_t wls_bytes);
// instances x wls_size(bytes) x core ID range; 0 without workgroup memory.
Optional<uint64_t> wls_total_bytes(const GpuProperties& properties, uint32_t wls_bytes, uint32_t instances);

struct LocalStorageDesc {
  uint32_t tls_bytes_per_thread = 0;
  uint64_t tls_base = 0;        // 4 KiB aligned when there is a stack
  uint32_t wls_bytes = 0;       // per workgroup, before rounding
  uint32_t wls_instances = kNoWorkgroupMemory;
  uint64_t wls_base = 0;        // 4 KiB aligned; [base, base + total) must not cross a 4 GiB boundary
  uint64_t wls_total = 0;       // the bytes allocated at wls_base (checked against the 4 GiB rule)
};
[[nodiscard]] StateError write_local_storage(ByteView out, const LocalStorageDesc& storage);

// --- 10.5 Compute job (type 4): header, Compute Payload, Shader Environment
struct ComputeJobDesc {
  uint32_t size[3] = {1, 1, 1};     // threads per workgroup, each 1..1024, product at most the GPU's maximum workgroup size
  uint32_t count[3] = {1, 1, 1};    // workgroups, each at least 1
  uint32_t offset[3] = {0, 0, 0};   // the first workgroup's ID (a base for split dispatches)
  bool uses_barriers = false, uses_shared_memory = false;   // either one forbids merging workgroups
  ShaderEnvironmentDesc environment;
};
// Adds the job to `chain`. BadArguments: a size or count outside the rules, or an environment the writer refuses.
[[nodiscard]] ChainError add_compute_job(MaliValhallJmChainBuilder& chain, const ComputeJobDesc& job, const GpuProperties& properties,
                                         const JobOptions& options = JobOptions(), uint64_t* job_address = nullptr);

}  // namespace hardware::mali_valhall_jm::state
