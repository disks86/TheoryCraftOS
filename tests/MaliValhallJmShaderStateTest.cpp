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
// Shader state and the compute job (MaliValhallJm.md 10.5, 11.1 to 11.4, 11.10): every descriptor writer bit by bit against the Descriptors
// companion, its refusals, the TLS and WLS sizing rules with worked numbers, and compute dispatches run on the device model, which walks the
// descriptors as the document lays them out (job -> Shader Environment -> Shader Program, Local Storage, resource table -> Buffer) and stores
// every invocation's global ID through them.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeMaliValhallJmBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmShaderState.hpp"

using namespace hardware::mali_valhall_jm;
using drivertest::FakeMaliValhallJmBoard;
using drivertest::FakeMaliValhallJmGpu;
using hardware::driver::DmaBuffer;
using hardware::driver::FenceStatus;
using state::StateError;

namespace {

int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

constexpr uint64_t MiB = uint64_t{1} << 20;

uint64_t get(const uint8_t* record, uint32_t bytes, const desc::DescriptorField& field) { return *pack::get_raw(ConstByteView(record, bytes), field); }

GpuProperties properties_g57() {
  GpuProperties p;
  p.threads_per_core = 512;
  p.max_workgroup_threads = 512;
  p.max_tasks_per_core = 4;
  p.registers_per_core = 512 * 32;
  p.tls_instances_per_core = 512;
  p.core_id_range = 5;
  return p;
}

void test_shader_program() {
  uint8_t out[32];
  memset(out, 0xEE, sizeof(out));
  state::ShaderProgramDesc program;
  program.stage = desc::ShaderStage::kFragment;
  program.binary = 0x1234'5678'9AC0ull;
  program.work_registers = 64;
  program.preload = 0xC003ull << 48;
  program.helper_threads = true;
  program.flush_to_zero = desc::FlushToZeroMode::kDx11;
  program.suppress_nan = true;
  CHECK(state::write_shader_program(ByteView(out, 32), program) == StateError::None);
  CHECK(get(out, 32, desc::ShaderProgram::kType) == desc::DescriptorType::kShader);
  CHECK(get(out, 32, desc::ShaderProgram::kStage) == desc::ShaderStage::kFragment);
  CHECK(get(out, 32, desc::ShaderProgram::kFragmentCoverageBitmaskType) == desc::CoverageBitmaskType::kGl);
  CHECK(get(out, 32, desc::ShaderProgram::kRequiresHelperThreads) == 1);
  CHECK(get(out, 32, desc::ShaderProgram::kRegisterAllocation) == desc::ShaderRegisterAllocation::kN64PerThread);
  CHECK(get(out, 32, desc::ShaderProgram::kPreload) == 0xC003);
  CHECK(get(out, 32, desc::ShaderProgram::kFlushToZeroMode) == 1 && get(out, 32, desc::ShaderProgram::kSuppressNaN) == 1);
  CHECK(get(out, 32, desc::ShaderProgram::kBinary) == 0x1234'5678'9AC0ull);
  CHECK(*pack::get_u32(ConstByteView(out, 32), 16) == 0 && *pack::get_u32(ConstByteView(out, 32), 28) == 0);   // unused words cleared
  // Refusals leave the output alone.
  uint8_t keep[32];
  memset(keep, 0x5A, sizeof(keep));
  state::ShaderProgramDesc bad = program;
  bad.work_registers = 48;
  CHECK(state::write_shader_program(ByteView(keep, 32), bad) == StateError::BadArguments);
  bad = program;
  bad.preload = 1;   // r0 cannot be preloaded
  CHECK(state::write_shader_program(ByteView(keep, 32), bad) == StateError::BadArguments);
  bad = program;
  bad.binary = 0;
  CHECK(state::write_shader_program(ByteView(keep, 32), bad) == StateError::BadArguments);
  bad = program;
  bad.stage = 0;
  CHECK(state::write_shader_program(ByteView(keep, 32), bad) == StateError::BadArguments);
  CHECK(state::write_shader_program(ByteView(keep, 31), program) == StateError::NoSpace);
  for (uint8_t byte : keep) CHECK(byte == 0x5A);

  // IDVS: three descriptors, warp limits half/half/full, binaries at the offsets.
  uint8_t idvs[96] = {};
  state::ShaderProgramDesc vertex;
  vertex.stage = desc::ShaderStage::kVertex;
  vertex.binary = 0x10000;
  CHECK(state::write_idvs_programs(ByteView(idvs, 96), vertex, 0x40, 0x180) == StateError::None);
  CHECK(get(idvs, 32, desc::ShaderProgram::kVertexWarpLimit) == desc::WarpLimit::kHalf && get(idvs, 32, desc::ShaderProgram::kBinary) == 0x10000);
  CHECK(get(idvs + 32, 32, desc::ShaderProgram::kVertexWarpLimit) == desc::WarpLimit::kHalf && get(idvs + 32, 32, desc::ShaderProgram::kBinary) == 0x10040);
  CHECK(get(idvs + 64, 32, desc::ShaderProgram::kVertexWarpLimit) == desc::WarpLimit::kFull && get(idvs + 64, 32, desc::ShaderProgram::kBinary) == 0x10180);
  CHECK(get(idvs + 64, 32, desc::ShaderProgram::kStage) == desc::ShaderStage::kVertex);
  CHECK(state::write_idvs_programs(ByteView(idvs, 95), vertex, 0, 0) == StateError::NoSpace);
  CHECK(state::write_idvs_programs(ByteView(idvs, 96), program, 0, 0) == StateError::BadArguments);
  vertex.binary = ~uint64_t{0} - 8;
  CHECK(state::write_idvs_programs(ByteView(idvs, 96), vertex, 0x40, 0x10) == StateError::Overflow);

  // Threads: min(max threads, registers per core / registers per thread).
  const GpuProperties p = properties_g57();
  CHECK(state::threads_per_core(p, 32) == 512 && state::threads_per_core(p, 64) == 256 && state::threads_per_core(p, 16) == 0);
}

void test_resource_tables() {
  alignas(64) uint8_t table[16 * 8];
  memset(table, 0xEE, sizeof(table));
  state::ResourceEntry entries[7] = {};
  entries[state::kTableUbo] = {0x2000, 2};
  entries[state::kTableSsbo] = {0x3020, 3};
  uint32_t count = 0;
  CHECK(state::write_resource_table(ByteView(table, sizeof(table)), ArrayView<const state::ResourceEntry>(entries, 7), &count) == StateError::None);
  CHECK(count == 8);
  CHECK(get(table, 16, desc::Resource::kAddress) == 0x2000 && get(table, 16, desc::Resource::kContainsDescriptors) == 1 &&
        get(table, 16, desc::Resource::kSize) == 64);
  CHECK(get(table + 96, 16, desc::Resource::kAddress) == 0x3020 && get(table + 96, 16, desc::Resource::kSize) == 96);
  for (uint32_t i : {1u, 2u, 3u, 4u, 5u, 7u}) {
    for (uint32_t b = 0; b < 16; ++b) CHECK(table[16 * i + b] == 0);   // unused and padding entries are zero
  }
  CHECK(*state::resources_word(0x40000, count) == 0x40008);
  CHECK(!state::resources_word(0x40020, 8).has_value());   // not 64-byte aligned
  CHECK(!state::resources_word(0x40000, 6).has_value());   // not padded
  CHECK(!state::resources_word(0x40000, 64).has_value());
  CHECK(!state::resources_word(0, 4).has_value());
  // Refusals.
  state::ResourceEntry bad[1] = {{0x2010, 1}};
  CHECK(state::write_resource_table(ByteView(table, sizeof(table)), ArrayView<const state::ResourceEntry>(bad, 1), &count) == StateError::Misaligned);
  bad[0] = {0x2000, 0};
  CHECK(state::write_resource_table(ByteView(table, sizeof(table)), ArrayView<const state::ResourceEntry>(bad, 1), &count) == StateError::BadArguments);
  bad[0] = {uint64_t{1} << 56, 1};
  CHECK(state::write_resource_table(ByteView(table, sizeof(table)), ArrayView<const state::ResourceEntry>(bad, 1), &count) == StateError::BadArguments);
  CHECK(state::write_resource_table(ByteView(table, 16 * 7), ArrayView<const state::ResourceEntry>(entries, 7), &count) == StateError::NoSpace);
  static state::ResourceEntry many[61] = {};
  CHECK(state::write_resource_table(ByteView(table, sizeof(table)), ArrayView<const state::ResourceEntry>(many, 61), &count) == StateError::BadArguments);
  // Handles and the immediate forms.
  CHECK(state::resource_handle(6, 3) == 0x06000003u);
  CHECK(state::handle_is_immediate(11, 1023, false) && !state::handle_is_immediate(12, 0, false) && state::handle_is_immediate(61, 0, true));
  CHECK(!state::handle_is_immediate(4, 1024, false) && !state::handle_is_immediate(6, 256, true) && state::handle_is_immediate(6, 255, true));
  CHECK(!state::handle_is_immediate(59, 0, false) && state::handle_is_immediate(63, 0, false) && !state::handle_is_immediate(64, 0, false));
}

void test_buffers_and_environment() {
  uint8_t buffer[32] = {};
  CHECK(state::write_buffer(ByteView(buffer, 32), 0xABC000, 4096) == StateError::None);
  CHECK(get(buffer, 32, desc::Buffer::kType) == desc::DescriptorType::kBuffer && get(buffer, 32, desc::Buffer::kBufferType) == desc::BufferType::kSimple);
  CHECK(get(buffer, 32, desc::Buffer::kAddress) == 0xABC000 && get(buffer, 32, desc::Buffer::kSize) == 4096);
  CHECK(state::write_vertex_buffer(ByteView(buffer, 32), 0x10000, 1000, 24) == StateError::None);
  CHECK(get(buffer, 32, desc::Buffer::kAddress) == 0x10018 && get(buffer, 32, desc::Buffer::kSize) == 976);
  CHECK(state::write_vertex_buffer(ByteView(buffer, 32), 0x10000, 10, 24) == StateError::BadArguments);
  CHECK(state::write_buffer(ByteView(buffer, 32), 0x1000, uint64_t{1} << 32) == StateError::Overflow);
  CHECK(state::write_buffer(ByteView(buffer, 32), 0, 16) == StateError::BadArguments);
  CHECK(state::write_buffer(ByteView(buffer, 31), 0x1000, 16) == StateError::NoSpace);

  uint8_t env[64] = {};
  state::ShaderEnvironmentDesc e;
  e.attribute_offset = 7;
  e.push_words = 5;
  e.resources = 0x40008;
  e.shader = 0x5020;
  e.thread_storage = 0x6040;
  e.fau = 0x7008;
  CHECK(state::write_shader_environment(ByteView(env, 64), e) == StateError::None);
  CHECK(get(env, 64, desc::ShaderEnvironment::kAttributeOffset) == 7 && get(env, 64, desc::ShaderEnvironment::kFauCount) == 3);
  CHECK(get(env, 64, desc::ShaderEnvironment::kResources) == 0x40008 && get(env, 64, desc::ShaderEnvironment::kShader) == 0x5020);
  CHECK(get(env, 64, desc::ShaderEnvironment::kThreadStorage) == 0x6040 && get(env, 64, desc::ShaderEnvironment::kFau) == 0x7008);
  state::ShaderEnvironmentDesc bad = e;
  bad.fau = 0;
  CHECK(state::write_shader_environment(ByteView(env, 64), bad) == StateError::BadArguments);
  bad = e;
  bad.shader = 0x5010;
  CHECK(state::write_shader_environment(ByteView(env, 64), bad) == StateError::Misaligned);
  bad = e;
  bad.thread_storage = 0x6020;
  CHECK(state::write_shader_environment(ByteView(env, 64), bad) == StateError::Misaligned);
  bad = e;
  bad.resources = 0x40006;
  CHECK(state::write_shader_environment(ByteView(env, 64), bad) == StateError::BadArguments);
  bad = e;
  bad.push_words = 511;
  CHECK(state::write_shader_environment(ByteView(env, 64), bad) == StateError::BadArguments);
  bad = e;
  bad.shader = 0;
  CHECK(state::write_shader_environment(ByteView(env, 64), bad) == StateError::BadArguments);
}

void test_local_storage() {
  const GpuProperties p = properties_g57();
  CHECK(state::tls_size_field(0) == 0 && state::tls_size_field(16) == 0 && state::tls_size_field(17) == 1 && state::tls_size_field(48) == 2);
  CHECK(state::tls_size_field(64) == 2 && state::tls_size_field(65) == 3 && state::tls_size_field(1024) == 6);
  CHECK(*state::tls_total_bytes(p, 0) == 0);
  CHECK(*state::tls_total_bytes(p, 40) == 64ull * 512 * 5);   // 40 -> 48 -> 64 bytes per thread
  CHECK(state::wls_size(1) == 128 && state::wls_size(129) == 256 && state::wls_size(4096) == 4096);
  // Workgroups per task = ceil((512 / 4) / 64) = 2; by core = next_pow2(2 x 4) = 8; by dispatch = next_pow2(workgroups).
  CHECK(state::wls_instances(p, 3, 64, 100) == 4);
  CHECK(state::wls_instances(p, 1000, 64, 100) == 8);
  CHECK(state::wls_instances(p, ~uint64_t{0}, 64, 100) == 8);
  CHECK(state::wls_instances(p, 1000, 1024, 100) == 4);   // ceil(128 / 1024) = 1 per task
  CHECK(state::wls_instances(p, 1000, 64, 0) == state::kNoWorkgroupMemory);
  CHECK(*state::wls_total_bytes(p, 100, 8) == 8ull * 128 * 5);
  CHECK(*state::wls_total_bytes(p, 0, state::kNoWorkgroupMemory) == 0);

  uint8_t out[32];
  state::LocalStorageDesc s;
  s.tls_bytes_per_thread = 40;
  s.tls_base = 0x100000;
  s.wls_bytes = 300;
  s.wls_instances = 8;
  s.wls_base = 0x200000;
  s.wls_total = *state::wls_total_bytes(p, 300, 8);
  CHECK(state::write_local_storage(ByteView(out, 32), s) == StateError::None);
  CHECK(get(out, 32, desc::LocalStorage::kTlsSize) == 2 && get(out, 32, desc::LocalStorage::kTlsBasePointer) == 0x100000);
  CHECK(get(out, 32, desc::LocalStorage::kTlsAddressMode) == 1);
  CHECK(get(out, 32, desc::LocalStorage::kWlsInstances) == 3 && get(out, 32, desc::LocalStorage::kWlsSizeBase) == 0);
  CHECK(get(out, 32, desc::LocalStorage::kWlsSizeScale) == 10);   // 512 bytes: log2 9, plus one
  CHECK(get(out, 32, desc::LocalStorage::kWlsBasePointer) == 0x200000);
  // No storage at all: "no workgroup memory" (31) and zero pointers.
  CHECK(state::write_local_storage(ByteView(out, 32), state::LocalStorageDesc()) == StateError::None);
  CHECK(get(out, 32, desc::LocalStorage::kWlsInstances) == 31 && get(out, 32, desc::LocalStorage::kTlsSize) == 0 &&
        get(out, 32, desc::LocalStorage::kWlsBasePointer) == 0 && get(out, 32, desc::LocalStorage::kTlsBasePointer) == 0);
  // Refusals.
  state::LocalStorageDesc bad = s;
  bad.tls_base = 0x100100;
  CHECK(state::write_local_storage(ByteView(out, 32), bad) == StateError::Misaligned);
  bad = s;
  bad.wls_instances = 6;
  CHECK(state::write_local_storage(ByteView(out, 32), bad) == StateError::BadArguments);
  bad = s;
  bad.wls_base = (uint64_t{1} << 32) - 4096;   // crosses the 4 GiB line
  CHECK(state::write_local_storage(ByteView(out, 32), bad) == StateError::BadArguments);
  bad = s;
  bad.wls_base = 0;
  CHECK(state::write_local_storage(ByteView(out, 32), bad) == StateError::Misaligned);
  CHECK(state::write_local_storage(ByteView(out, 16), s) == StateError::NoSpace);
}

// --- Compute jobs on the device model

struct ComputeRig {
  FakeMaliValhallJmBoard board;
  MaliValhallJmDevice device{board.arena};
  ComputeRig() {
    board.power_on_by_hand();
    DeviceSetup setup;
    setup.registers = &board.gpu.registers();
    setup.time = &board.time;
    setup.window_bytes = board.gpu.registers().length();
    setup.start_housekeeping = false;
    if (device.start(setup) != StartError::None) abort();
  }
};

struct ComputeContext {
  MaliValhallJmVm vm;
  DmaBuffer memory, code, output;
  uint64_t memory_va = 0, code_va = 0, output_va = 0;
  explicit ComputeContext(ComputeRig& rig) : vm(rig.board.arena, rig.device.mmu()) {
    if (!vm.initialize()) abort();
    if (!memory.allocate(rig.board.arena, 64 * 1024) || !code.allocate(rig.board.arena, 4096) || !output.allocate(rig.board.arena, 64 * 1024)) abort();
    if (vm.map(memory.bus(), memory.size(), kMapRead | kMapWrite, &memory_va) != MapError::None) abort();
    if (vm.map(code.bus(), code.size(), kMapRead | kMapExecute, &code_va) != MapError::None) abort();
    if (vm.map(output.bus(), output.size(), kMapRead | kMapWrite, &output_va) != MapError::None) abort();
  }
  uint32_t out(uint32_t i) {
    output.invalidate();
    return *pack::get_u32(ConstByteView(output.view()), 4ull * i);
  }
};

// Layout in `memory`: jobs at 0, descriptors from 8 KiB: program 0x2000, local storage 0x2040, resource table 0x2080, SSBO descriptors 0x2400.
bool build_dispatch(ComputeContext& c, const GpuProperties& properties, const state::ComputeJobDesc& shape, uint32_t output_words,
                    MaliValhallJmChainBuilder& chain, ChainError* error) {
  ByteView m = c.memory.view();
  m.fill(0);
  // The test program: store the global ID through SSBO table 6, index 0.
  ByteView code = c.code.view();
  bool ok = pack::put_u32(code, 0, FakeMaliValhallJmGpu::kFakeProgramMagic) && pack::put_u32(code, 4, FakeMaliValhallJmGpu::kFakeOpStoreGlobalId) &&
            pack::put_u32(code, 8, state::resource_handle(state::kTableSsbo, 0));
  state::ShaderProgramDesc program;
  program.binary = c.code_va;
  ok &= state::write_shader_program(m.subview(0x2000, 32), program) == StateError::None;
  state::LocalStorageDesc storage;
  ok &= state::write_local_storage(m.subview(0x2040, 32), storage) == StateError::None;
  ok &= state::write_buffer(m.subview(0x2400, 32), c.output_va, 4ull * output_words) == StateError::None;
  state::ResourceEntry entries[7] = {};
  entries[state::kTableSsbo] = {c.memory_va + 0x2400, 1};
  uint32_t count = 0;
  ok &= state::write_resource_table(m.subview(0x2080, 128), ArrayView<const state::ResourceEntry>(entries, 7), &count) == StateError::None;
  state::ComputeJobDesc job = shape;
  job.environment.resources = *state::resources_word(c.memory_va + 0x2080, count);
  job.environment.shader = c.memory_va + 0x2000;
  job.environment.thread_storage = c.memory_va + 0x2040;
  *error = state::add_compute_job(chain, job, properties);
  c.memory.clean();
  c.code.clean();
  c.output.view().fill(0);
  c.output.clean();
  return ok;
}

void test_compute_on_model() {
  ComputeRig rig;
  ComputeContext c(rig);
  const GpuProperties& properties = rig.device.properties();
  // 2 x 3 x 1 workgroups of 4 x 2 x 1 threads, offset (1, 0, 0).
  state::ComputeJobDesc shape;
  shape.size[0] = 4;
  shape.size[1] = 2;
  shape.count[0] = 2;
  shape.count[1] = 3;
  shape.offset[0] = 1;
  MaliValhallJmChainBuilder chain(c.memory.view().first(0x2000), c.memory_va);
  ChainError error = ChainError::None;
  CHECK(build_dispatch(c, properties, shape, 48, chain, &error) && error == ChainError::None);
  c.memory.clean();
  ChainSubmission submission;
  submission.slot = 1;
  submission.first_job = chain.first();
  submission.vm = &c.vm;
  submission.memory = ConstByteView(c.memory.view());
  submission.memory_gpu_address = c.memory_va;
  uint64_t fence = 0;
  CHECK(rig.device.submit(submission, &fence) == SubmitError::None);
  CHECK(rig.device.wait(1, fence, 1'000'000) == FenceStatus::Done);
  CHECK(rig.board.gpu.compute_jobs() == 1 && rig.board.gpu.compute_invocations() == 48);
  // Invocation (x, y) of the dispatch has global ID (x + 4, y): the offset is one workgroup.
  for (uint32_t y = 0; y < 6; ++y) {
    for (uint32_t x = 0; x < 8; ++x) CHECK(c.out(x + 8 * y) == (x + 4) + 1000 * y);
  }
  const FakeMaliValhallJmGpu::ComputeSeen seen = rig.board.gpu.last_compute();
  CHECK(seen.size[0] == 4 && seen.size[1] == 2 && seen.size[2] == 1 && seen.count[0] == 2 && seen.count[1] == 3 && seen.count[2] == 1);
  CHECK(seen.merging && seen.task_increment == 1 && seen.task_axis == desc::TaskAxis::kZ);
  CHECK(seen.register_allocation == desc::ShaderRegisterAllocation::kN32PerThread && seen.wls_instances_log2 == 31);
  CHECK(rig.board.gpu.violations().empty());

  // Barriers forbid merging; the dispatch still runs.
  shape.uses_barriers = true;
  shape.offset[0] = 0;
  MaliValhallJmChainBuilder second(c.memory.view().first(0x2000), c.memory_va);
  CHECK(build_dispatch(c, properties, shape, 48, second, &error) && error == ChainError::None);
  submission.first_job = second.first();
  CHECK(rig.device.submit(submission, &fence) == SubmitError::None);
  CHECK(rig.device.wait(1, fence, 1'000'000) == FenceStatus::Done);
  CHECK(!rig.board.gpu.last_compute().merging && c.out(9) == 1 + 1000);
  // A buffer one word too small: the store leaves its bounds and the chain fails (DATA_INVALID_FAULT in the model).
  MaliValhallJmChainBuilder third(c.memory.view().first(0x2000), c.memory_va);
  CHECK(build_dispatch(c, properties, shape, 47, third, &error) && error == ChainError::None);
  submission.first_job = third.first();
  CHECK(rig.device.submit(submission, &fence) == SubmitError::None);
  CHECK(rig.device.wait(1, fence, 1'000'000) == FenceStatus::Failed);
  CHECK(rig.device.jobs().last_failure().status == 0x58);
  CHECK(rig.board.gpu.violations().empty());
}

void test_compute_refusals() {
  const GpuProperties p = properties_g57();
  alignas(128) static uint8_t memory[4096];
  MaliValhallJmChainBuilder chain(ByteView(memory, sizeof(memory)), 0x10000);
  state::ComputeJobDesc job;
  job.environment.shader = 0x5000;
  job.environment.thread_storage = 0x6000;
  job.size[0] = 1025;
  CHECK(state::add_compute_job(chain, job, p) == ChainError::BadArguments);
  job.size[0] = 0;
  CHECK(state::add_compute_job(chain, job, p) == ChainError::BadArguments);
  job.size[0] = 32;
  job.size[1] = 32;   // 1024 threads > 512
  CHECK(state::add_compute_job(chain, job, p) == ChainError::BadArguments);
  job.size[1] = 1;
  job.count[2] = 0;
  CHECK(state::add_compute_job(chain, job, p) == ChainError::BadArguments);
  job.count[2] = 1;
  job.environment.shader = 0x5008;
  CHECK(state::add_compute_job(chain, job, p) == ChainError::BadArguments);
  CHECK(chain.job_count() == 0);   // nothing joined the chain
  job.environment.shader = 0x5000;
  uint64_t address = 0;
  CHECK(state::add_compute_job(chain, job, p, JobOptions(), &address) == ChainError::None && address == 0x10000);
  CHECK(chain.job_count() == 1 && (chain.job_types() & (1u << desc::JobType::kCompute)) != 0);
  // The record as the companion lays it out: payload at 32, the environment at 32 + 32.
  CHECK(*pack::get(ConstByteView(memory + 32, 96), desc::ComputePayload::kWorkgroupSizeX) == 32);
  CHECK(*pack::get_u64(ConstByteView(memory, sizeof(memory)), 32 + 32 + 40) == 0x5000);   // Shader at byte 40 of the environment
  CHECK(check_chain(ConstByteView(memory, sizeof(memory)), 0x10000, 0x10000, nullptr) == ChainCheck::Ok);
  // No room left.
  MaliValhallJmChainBuilder tiny(ByteView(memory, 100), 0x10000);
  CHECK(state::add_compute_job(tiny, job, p) == ChainError::NoSpace);
}

}  // namespace

int main() {
  test_shader_program();
  test_resource_tables();
  test_buffers_and_environment();
  test_local_storage();
  test_compute_on_model();
  test_compute_refusals();
  if (g_failed) {
    printf("MaliValhallJmShaderStateTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliValhallJmShaderStateTest: all passed\n");
  return 0;
}
