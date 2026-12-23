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

// The section 17 interface (VivGcDevice) over cores on the board of tests/FakeVivGcBoard.hpp, without threads: GET_PARAM, GEM_NEW flags
// and sizes, GEM_INFO and close, every submission check, relocations executed by the FE model, softpin on MMUv2, performance-monitor
// requests, WAIT_FENCE / GEM_WAIT / CPU_PREP / CPU_FINI with NONBLOCK, NOSYNC and deadlines, implicit synchronisation between two cores,
// buffers closed while busy, a core restarted under its buffers, memory running out at every allocation, and the errno values.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeVivGcBoard.hpp"
#include "FakeVivGcProfile.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcUapi.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;
using driver::FenceStatus;
namespace u = hardware::viv_gc::uapi;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

VivGcGpu* g_cores[kMaxPipes] = {};
VivGcGpu* test_cores(uint32_t pipe) { return pipe < kMaxPipes ? g_cores[pipe] : nullptr; }

constexpr uint32_t kMoreMinor = 1u << 21, kMc20 = 1u << 22, kMmuVersion = 1u << 28;
FakeVivGcBoard::Chip gc3000() {
  FakeVivGcBoard::Chip chip;
  chip.model = 0x3000;
  chip.revision = 0x5450;
  chip.features = (1u << 2) | (1u << 9);
  chip.minor[0] = kMoreMinor | kMc20;
  chip.minor[1] = kMmuVersion;
  return chip;
}

// A started core on its board, registered as pipe `pipe`.
struct Core {
  FakeVivGcBoard board;
  VivGcGpu gpu;
  uint32_t pipe;
  Core(FakeVivGcBoard::Chip chip, uint32_t p, bool interrupts = true) : board(chip), pipe(p) {
    board.gpu = &gpu;
    CHECK(gpu.start(board.config(interrupts)) == StartStatus::Done);
    gpu.set_runtime_pm(false);
    g_cores[pipe] = &gpu;
  }
  ~Core() {
    g_cores[pipe] = nullptr;
    gpu.stop();
  }
};

std::vector<uint8_t> bytes_of(const std::vector<uint32_t>& words) {
  std::vector<uint8_t> out;
  for (uint32_t w : words)
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(w >> (8 * i)));
  return out;
}

// The marker stream: LOAD_STATE marker = value (word 1), DRAW_PRIMITIVES.
std::vector<uint8_t> marker_stream(uint32_t value) { return bytes_of(FakeVivGcBoard::stream(value)); }

u::SubmitArgs args_of(const std::vector<uint8_t>& stream, uint32_t pipe = 0) {
  u::SubmitArgs args;
  args.pipe = pipe;
  args.stream = ConstByteView(stream.data(), stream.size());
  return args;
}

uint32_t new_bo(VivGcDevice& device, uint64_t size = 4096, uint32_t flags = u::kBoWc) {
  uint32_t handle = 0;
  CHECK(device.gem_new(size, flags, &handle) == UapiError::None && handle != 0);
  return handle;
}

void test_params() {
  Core core(FakeVivGcBoard::Chip{}, 0);
  VivGcDevice device(core.board.arena, core.board.time, &test_cores);
  const VivGcIdentity& id = core.gpu.identity();
  uint64_t value = 0;
  CHECK(device.get_param(0, u::kParamGpuModel, &value) == UapiError::None && value == 0x2000);
  CHECK(device.get_param(0, u::kParamGpuRevision, &value) == UapiError::None && value == 0x5108);
  for (uint32_t n = 0; n <= 12; ++n) CHECK(device.get_param(0, u::kParamFeatures0 + n, &value) == UapiError::None && value == id.features[n]);
  const uint32_t limits[][2] = {
      {u::kParamStreamCount, id.stream_count}, {u::kParamRegisterMax, id.register_max}, {u::kParamThreadCount, id.thread_count},
      {u::kParamVertexCacheSize, id.vertex_cache_size}, {u::kParamShaderCoreCount, id.shader_core_count}, {u::kParamPixelPipes, id.pixel_pipes},
      {u::kParamVertexOutputBufferSize, id.vertex_output_buffer_size}, {u::kParamBufferSize, id.buffer_size},
      {u::kParamInstructionCount, id.instruction_count}, {u::kParamNumConstants, id.num_constants}, {u::kParamNumVaryings, id.varyings_count},
      {u::kParamProductId, id.product_id}, {u::kParamCustomerId, id.customer_id}, {u::kParamEcoId, id.eco_id}};
  for (const auto& [param, expected] : limits) CHECK(device.get_param(0, param, &value) == UapiError::None && value == expected);
  CHECK(device.get_param(0, u::kParamSoftpinStartAddr, &value) == UapiError::None && value == ~uint64_t{0});   // MMUv1
  CHECK(device.get_param(0, 0, &value) == UapiError::Invalid);
  CHECK(device.get_param(0, 0x1F, &value) == UapiError::Invalid);
  CHECK(device.get_param(0, u::kParamGpuModel, nullptr) == UapiError::Invalid);
  CHECK(device.get_param(1, u::kParamGpuModel, &value) == UapiError::NoDevice);
  CHECK(device.get_param(4, u::kParamGpuModel, &value) == UapiError::Invalid);
  Core v2(gc3000(), 1);
  CHECK(device.get_param(1, u::kParamSoftpinStartAddr, &value) == UapiError::None && value == 4u << 20);
  // The performance queries per core.
  PerfDomainInfo domain;
  CHECK(device.pm_query_domain(1, 8, &domain) == UapiError::None && domain.next == kPerfQueryDomainEnd);   // 3D + 2D core
  CHECK(device.pm_query_domain(0, 8, &domain) == UapiError::Invalid);                                      // 3D only
  CHECK(device.pm_query_domain(2, 0, &domain) == UapiError::NoDevice && device.pm_query_domain(9, 0, &domain) == UapiError::Invalid);
  PerfSignalInfo signal;
  CHECK(device.pm_query_signal(0, 0, 6, &signal) == UapiError::None && signal.next == kPerfQuerySignalEnd);
  CHECK(device.pm_query_signal(0, 0, 7, &signal) == UapiError::Invalid);
  // errno values.
  CHECK(uapi_errno(UapiError::None) == 0 && uapi_errno(UapiError::Invalid) == 22 && uapi_errno(UapiError::NoDevice) == 6);
  CHECK(uapi_errno(UapiError::NoEntry) == 2 && uapi_errno(UapiError::TimedOut) == 110 && uapi_errno(UapiError::Busy) == 16);
  CHECK(uapi_errno(UapiError::OutOfMemory) == 12 && uapi_errno(UapiError::NoSpace) == 28 && uapi_errno(UapiError::Io) == 5);
  CHECK(strcmp(uapi_error_name(UapiError::NoSpace), "ENOSPC") == 0);
}

void test_buffers() {
  Core core(FakeVivGcBoard::Chip{}, 0);
  const uint64_t heap = core.board.arena.live_heap_allocations();
  const uint64_t device_allocations = core.board.arena.live_device_allocations();
  {
    VivGcDevice device(core.board.arena, core.board.time, &test_cores);
    uint32_t handle = 0;
    for (uint32_t bad : {0u, u::kBoCached | u::kBoWc, u::kBoCacheMask, 0x80000u, u::kBoWc | 1u, u::kBoForceMmu, u::kBoWc | 0x200000u})
      CHECK(device.gem_new(4096, bad, &handle) == UapiError::Invalid && handle == 0);
    CHECK(device.gem_new(0, u::kBoWc, &handle) == UapiError::Invalid);
    CHECK(device.gem_new(4096, u::kBoWc, nullptr) == UapiError::Invalid);
    CHECK(device.gem_new(uint64_t{1} << 33, u::kBoWc, &handle) == UapiError::OutOfMemory);
    const uint32_t a = new_bo(device, 1, u::kBoCached);
    const uint32_t b = new_bo(device, 4097, u::kBoUncached | u::kBoForceMmu);
    CHECK(a != b);
    ByteView view;
    CHECK(device.gem_info(a, &view) == UapiError::None && view.size() == 4096 && view[0] == 0);
    CHECK(device.gem_info(b, &view) == UapiError::None && view.size() == 8192);
    CHECK(device.gem_info(999, &view) == UapiError::NoEntry && device.gem_info(a, nullptr) == UapiError::Invalid);
    CHECK(device.buffer_count() == 2);
    CHECK(device.gem_close(a) == UapiError::None && device.gem_close(a) == UapiError::NoEntry);
    CHECK(device.buffer_count() == 1);
    CHECK(device.gem_cpu_fini(b, 1) == UapiError::Invalid && device.gem_cpu_fini(a, 0) == UapiError::NoEntry);
    CHECK(device.gem_cpu_fini(b, 0) == UapiError::None);
    CHECK(device.gem_cpu_prep(b, 8, 0) == UapiError::Invalid && device.gem_cpu_prep(a, u::kPrepRead, 0) == UapiError::NoEntry);
    CHECK(device.gem_cpu_prep(b, u::kPrepRead | u::kPrepWrite | u::kPrepNoSync, 0) == UapiError::None);   // idle
    // Memory running out at each allocation of gem_new (the hive block, the memory, the handle table).
    bool made = false;
    for (uint32_t n = 0; n < 8 && !made; ++n) {
      core.board.arena.fail_after(n);
      const UapiError error = device.gem_new(4096, u::kBoWc, &handle);
      core.board.arena.clear_failures();
      made = error == UapiError::None;
      CHECK(made || error == UapiError::OutOfMemory);
      if (made) CHECK(device.gem_close(handle) == UapiError::None);
    }
    CHECK(made);
  }
  CHECK(core.board.arena.live_device_allocations() == device_allocations && core.board.arena.live_heap_allocations() == heap);
}

void test_submit_checks() {
  Core core(FakeVivGcBoard::Chip{}, 0);
  VivGcDevice device(core.board.arena, core.board.time, &test_cores);
  const uint32_t bo = new_bo(device);
  const std::vector<uint8_t> stream = marker_stream(0);
  u::SubmitBo bos[1] = {{u::kSubmitBoRead, bo, 0}};
  u::SubmitReloc reloc{4, 0, 0, 0};
  uint64_t fence = 0;
  auto submit = [&](u::SubmitArgs args) { return device.gem_submit(args, &fence); };
  u::SubmitArgs good = args_of(stream);
  good.bos = ArrayView<const u::SubmitBo>(bos);
  good.relocs = ArrayView<const u::SubmitReloc>(&reloc, 1);
  u::SubmitArgs a = good;
  CHECK(device.gem_submit(a, nullptr) == UapiError::Invalid);
  a.pipe = 4;
  CHECK(submit(a) == UapiError::Invalid);
  a = good, a.pipe = 2;
  CHECK(submit(a) == UapiError::NoDevice);
  a = good, a.exec_state = 3;
  CHECK(submit(a) == UapiError::Invalid);
  a = good, a.exec_state = u::kPipeVg;   // the 3D core has no VG pipe (VivGcGpu: BadPipe)
  CHECK(submit(a) == UapiError::Invalid);
  a = good, a.flags = 0x10;
  CHECK(submit(a) == UapiError::Invalid);
  a = good, a.flags = u::kSubmitFenceFdIn;
  CHECK(submit(a) == UapiError::Invalid);
  a = good, a.flags = u::kSubmitFenceFdOut;
  CHECK(submit(a) == UapiError::Invalid);
  a = good, a.flags = u::kSubmitSoftpin, a.relocs = {};
  CHECK(submit(a) == UapiError::Invalid);   // softpin on MMUv1
  a = good, a.stream = ConstByteView(stream.data(), 6);
  CHECK(submit(a) == UapiError::Invalid);
  a = good, a.stream = ConstByteView();
  CHECK(submit(a) == UapiError::Invalid);
  std::vector<uint8_t> huge(u::kMaxStreamBytes + 8, 0);
  a = good, a.stream = ConstByteView(huge.data(), huge.size());
  CHECK(submit(a) == UapiError::Invalid);
  u::SubmitBo bad_flags[1] = {{4, bo, 0}};
  a = good, a.bos = ArrayView<const u::SubmitBo>(bad_flags);
  CHECK(submit(a) == UapiError::Invalid);
  u::SubmitBo unknown[1] = {{u::kSubmitBoRead, 777, 0}};
  a = good, a.bos = ArrayView<const u::SubmitBo>(unknown);
  CHECK(submit(a) == UapiError::NoEntry);
  const u::SubmitReloc bad_relocs[] = {{2, 0, 0, 0}, {uint32_t(stream.size() - 2), 0, 0, 0}, {uint32_t(stream.size()), 0, 0, 0}, {4, 1, 0, 0}, {4, 0, 0, 1},
                                       {4, 0, 4093, 0}};
  for (const u::SubmitReloc& r : bad_relocs) {
    a = good, a.relocs = ArrayView<const u::SubmitReloc>(&r, 1);
    CHECK(submit(a) == UapiError::Invalid);
  }
  const u::SubmitReloc twice[] = {{4, 0, 0, 0}, {4, 0, 0, 0}};
  a = good, a.relocs = ArrayView<const u::SubmitReloc>(twice);
  CHECK(submit(a) == UapiError::Invalid);   // not increasing
  u::SubmitPmr pmr;
  pmr.flags = kPerfPre;
  pmr.read_offset = 1;
  pmr.read_idx = 1;
  a = good, a.pmrs = ArrayView<const u::SubmitPmr>(&pmr, 1);
  CHECK(submit(a) == UapiError::Invalid);   // read_idx past the buffers
  pmr.read_idx = 0;
  pmr.read_offset = 1024;
  CHECK(submit(a) == UapiError::Invalid);   // outside the buffer
  pmr.read_offset = 1;
  pmr.domain = 8;
  CHECK(submit(a) == UapiError::Invalid);   // no such 3D domain
  std::vector<u::SubmitPmr> many(u::kMaxSubmitPmrs + 1, u::SubmitPmr{kPerfPre, 0, 0, 0, 1, 0});
  a = good, a.pmrs = ArrayView<const u::SubmitPmr>(many.data(), many.size());
  CHECK(submit(a) == UapiError::Invalid);
  // MMUv1 stream check: an END in the stream.
  std::vector<uint32_t> ending = FakeVivGcBoard::stream(1);
  ending[2] = 0x10000000;   // END
  ending[3] = 0;
  const std::vector<uint8_t> ending_bytes = bytes_of(ending);
  a = good, a.stream = ConstByteView(ending_bytes.data(), ending_bytes.size());
  CHECK(submit(a) == UapiError::Invalid);
  CHECK(fence == 0 && core.gpu.jobs_in_flight() == 0 && core.board.starts == 0);
  // And the good one runs: the relocated word is the buffer's GPU address.
  CHECK(submit(good) == UapiError::None && fence == 1);
  CHECK(device.wait_fence(0, fence, 0, core.board.clock.now_us() + 1'000'000) == UapiError::None);
  const uint32_t address = device.gpu_address(bo, 0);
  CHECK(address != 0 && core.board.markers() == std::vector<uint32_t>{address});
  CHECK(core.gpu.address_space()->translate(address).has_value());
  // A relocation with an offset into the buffer.
  reloc.reloc_offset = 0x40;
  CHECK(submit(good) == UapiError::None && device.wait_fence(0, fence, 0, core.board.clock.now_us() + 1'000'000) == UapiError::None);
  CHECK(core.board.markers().back() == address + 0x40);
  CHECK(core.board.violations().empty());
}

// ETNA_PIPE_VG on a GC355-class core (PIPE_VG with FE20, section 13): the stream is FE20 commands, relocations are written in as for the
// other pipes, and the other exec states are refused there.
void test_vg_exec_state() {
  FakeVivGcBoard::Chip chip;
  chip.model = 0x355;
  chip.revision = 0x1215;
  chip.features = (1u << 26) | (1u << 28);   // PIPE_VG, FE20
  chip.minor[0] = 1u << 18;                  // VG21
  Core core(chip, 0);
  CHECK(core.gpu.vg_core());
  VivGcDevice device(core.board.arena, core.board.time, &test_cores);
  const uint32_t bo = new_bo(device);
  std::vector<uint32_t> words(2, 0);
  VivGcFe20Writer writer(ArrayView<uint32_t>(words.data(), words.size()));
  writer.state(FakeVivGcBoard::kMarkerState, 0);
  CHECK(writer.ok());
  const std::vector<uint8_t> stream = bytes_of(words);
  u::SubmitBo bos[1] = {{u::kSubmitBoRead, bo, 0}};
  u::SubmitReloc reloc{};
  reloc.submit_offset = 4;   // the STATE's value
  reloc.reloc_idx = 0;
  u::SubmitArgs args = args_of(stream);
  args.exec_state = u::kPipeVg;
  args.bos = ArrayView<const u::SubmitBo>(bos);
  args.relocs = ArrayView<const u::SubmitReloc>(&reloc, 1);
  uint64_t fence = 0;
  CHECK(device.gem_submit(args, &fence) == UapiError::None && fence == 1);
  CHECK(device.wait_fence(0, fence, 0, core.board.clock.now_us() + 1'000'000) == UapiError::None);
  const uint32_t address = device.gpu_address(bo, 0);
  CHECK(address != 0 && core.board.markers() == std::vector<uint32_t>{address});
  // A 3D or 2D exec state, or a 3D stream, is refused on the VG core.
  args.exec_state = u::kPipe3d;
  CHECK(device.gem_submit(args, &fence) == UapiError::Invalid);
  args.exec_state = u::kPipe2d;
  CHECK(device.gem_submit(args, &fence) == UapiError::Invalid);
  const std::vector<uint8_t> three_d = marker_stream(1);
  u::SubmitArgs wrong = args_of(three_d);
  wrong.exec_state = u::kPipeVg;
  CHECK(device.gem_submit(wrong, &fence) == UapiError::Invalid);
  CHECK(core.gpu.statistics().jobs_submitted == 1 && core.board.violations().empty());
}

void test_waits() {
  Core core(FakeVivGcBoard::Chip{}, 0);
  VivGcDevice device(core.board.arena, core.board.time, &test_cores);
  const uint32_t written = new_bo(device), read = new_bo(device);
  const std::vector<uint8_t> stream = marker_stream(5);
  const u::SubmitBo bos[] = {{u::kSubmitBoWrite, written, 0}, {u::kSubmitBoRead, read, 0}};
  u::SubmitArgs args = args_of(stream);
  args.bos = ArrayView<const u::SubmitBo>(bos);
  core.board.hold_events = true;
  uint64_t fence = 0;
  CHECK(device.gem_submit(args, &fence) == UapiError::None && fence == 1);
  const uint64_t now = core.board.clock.now_us();
  CHECK(device.wait_fence(0, fence, u::kWaitNonblock, now + 1'000'000) == UapiError::Busy);
  CHECK(device.wait_fence(0, fence, 2, now) == UapiError::Invalid);
  CHECK(device.wait_fence(0, fence + 1, 0, now) == UapiError::Invalid);   // never issued
  CHECK(device.wait_fence(1, fence, 0, now) == UapiError::NoDevice);
  CHECK(device.wait_fence(0, fence, 0, now) == UapiError::TimedOut);       // the deadline is now
  CHECK(device.wait_fence(0, fence, 0, core.board.clock.now_us() + 100'000) == UapiError::TimedOut);
  CHECK(device.gem_wait(0, written, u::kWaitNonblock, 0) == UapiError::Busy);
  CHECK(device.gem_wait(0, read, u::kWaitNonblock, 0) == UapiError::Busy);
  CHECK(device.gem_wait(0, 999, 0, 0) == UapiError::NoEntry && device.gem_wait(0, read, 4, 0) == UapiError::Invalid);
  CHECK(device.gem_wait(3, read, 0, 0) == UapiError::NoDevice);
  CHECK(device.gem_cpu_prep(written, u::kPrepRead | u::kPrepNoSync, 0) == UapiError::Busy);    // being written
  CHECK(device.gem_cpu_prep(read, u::kPrepRead | u::kPrepNoSync, 0) == UapiError::None);       // only read: reading may go on
  CHECK(device.gem_cpu_prep(read, u::kPrepWrite | u::kPrepNoSync, 0) == UapiError::Busy);      // writing may not
  CHECK(device.gem_cpu_prep(read, u::kPrepWrite, core.board.clock.now_us() + 50'000) == UapiError::TimedOut);
  // Closed while busy: the handle is gone, the memory stays until the job is over.
  CHECK(device.gem_close(read) == UapiError::None && device.buffer_count() == 2);
  core.board.deliver_held();
  core.board.hold_events = false;
  CHECK(device.wait_fence(0, fence, 0, core.board.clock.now_us() + 1'000'000) == UapiError::None);
  CHECK(device.gem_cpu_prep(written, u::kPrepRead | u::kPrepWrite, core.board.clock.now_us() + 1'000) == UapiError::None);
  CHECK(device.gem_wait(0, written, u::kWaitNonblock, 0) == UapiError::None);
  CHECK(device.wait_fence(0, 0, u::kWaitNonblock, 0) == UapiError::None);
  uint32_t another = 0;
  CHECK(device.gem_new(4096, u::kBoWc, &another) == UapiError::None);   // (any call reaps the idle closed buffer)
  CHECK(device.buffer_count() == 2);
  CHECK(core.gpu.address_space()->user_mappings() <= 1);
  // A job that hangs: its fence fails, which ends the wait (the buffer is no longer used).
  core.board.hang_marker = 0xBAD;
  const std::vector<uint8_t> bad = marker_stream(0xBAD);
  u::SubmitArgs hang = args_of(bad);
  hang.bos = ArrayView<const u::SubmitBo>(bos, 1);
  CHECK(device.gem_submit(hang, &fence) == UapiError::None);
  CHECK(device.gem_cpu_prep(written, u::kPrepWrite, core.board.clock.now_us() + 5'000'000) == UapiError::None);
  CHECK(core.gpu.wait(fence, 0) == FenceStatus::Failed);
}

void test_softpin() {
  Core core(gc3000(), 0);
  VivGcDevice device(core.board.arena, core.board.time, &test_cores);
  const uint32_t a = new_bo(device), b = new_bo(device);
  const std::vector<uint8_t> stream = marker_stream(1);
  u::SubmitBo bos[1] = {{u::kSubmitBoRead, a, 0x01000000}};
  u::SubmitArgs args = args_of(stream);
  args.flags = u::kSubmitSoftpin;
  args.bos = ArrayView<const u::SubmitBo>(bos);
  uint64_t fence = 0;
  for (uint64_t presumed : {uint64_t{0x1000}, uint64_t{(4u << 20) - 4096}, uint64_t{0x01000010}, uint64_t{1} << 32, uint64_t{0xFFFFF000}}) {
    bos[0].presumed = presumed;
    CHECK(device.gem_submit(args, &fence) == UapiError::Invalid);
  }
  bos[0].presumed = 0x01000000;
  CHECK(device.gem_submit(args, &fence) == UapiError::None && device.gpu_address(a, 0) == 0x01000000);
  CHECK(device.wait_fence(0, fence, 0, core.board.clock.now_us() + 1'000'000) == UapiError::None);
  // The same buffer at another address: refused; another buffer over it: no space.
  bos[0].presumed = 0x02000000;
  CHECK(device.gem_submit(args, &fence) == UapiError::Invalid);
  bos[0] = {u::kSubmitBoRead, b, 0x01000000};
  CHECK(device.gem_submit(args, &fence) == UapiError::NoSpace);
  // A kernel-chosen address in a context that uses softpin (this unit's limit: status file).
  bos[0] = {u::kSubmitBoRead, b, 0};
  args.flags = 0;
  CHECK(device.gem_submit(args, &fence) == UapiError::NoSpace);
  // After a restart of the core the address space is new: the buffer is mapped again where it is asked to be.
  core.gpu.stop();
  CHECK(core.gpu.start(core.board.config(true)) == StartStatus::Done);
  CHECK(device.gpu_address(a, 0) == 0);
  bos[0] = {u::kSubmitBoRead, a, 0x03000000};
  args.flags = u::kSubmitSoftpin;
  CHECK(device.gem_submit(args, &fence) == UapiError::None && device.gpu_address(a, 0) == 0x03000000);
  CHECK(device.wait_fence(0, fence, 0, core.board.clock.now_us() + 1'000'000) == UapiError::None);
  CHECK(core.board.violations().empty());
}

void test_perf_requests() {
  Core core(FakeVivGcBoard::Chip{}, 0);
  FakeVivGcProfile profile(core.board.gc);
  VivGcDevice device(core.board.arena, core.board.time, &test_cores);
  const uint32_t results = new_bo(device);
  const std::vector<uint8_t> stream = marker_stream(3);
  const u::SubmitBo bos[] = {{u::kSubmitBoRead, results, 0}};
  const u::SubmitPmr pmrs[] = {{kPerfPre, 6, 3, 0x51, 1, 0}, {kPerfPost, 6, 3, 0x51, 2, 0}};   // TX TOTAL_TEXTURE_REQUESTS
  u::SubmitArgs args = args_of(stream);
  args.bos = ArrayView<const u::SubmitBo>(bos);
  args.pmrs = ArrayView<const u::SubmitPmr>(pmrs);
  uint64_t fence = 0;
  CHECK(device.gem_submit(args, &fence) == UapiError::None);
  CHECK(device.gem_cpu_prep(results, u::kPrepRead, core.board.clock.now_us() + 2'000'000) == UapiError::None);   // waits for the samples
  ByteView view;
  CHECK(device.gem_info(results, &view) == UapiError::None);
  auto word = [&](uint32_t i) { return uint32_t(view[i * 4]) | uint32_t(view[i * 4 + 1]) << 8 | uint32_t(view[i * 4 + 2]) << 16 | uint32_t(view[i * 4 + 3]) << 24; };
  CHECK(word(0) == 0x51);
  CHECK(word(1) == FakeVivGcProfile::value(reg::kMcProfileTxRead, 3, 0) && word(2) == word(1));
  CHECK(core.gpu.statistics().sync_points == 2);
  // A flag other than exactly PRE or POST is refused by the core's check.
  const u::SubmitPmr both[] = {{kPerfPre | kPerfPost, 0, 0, 1, 1, 0}};
  args.pmrs = ArrayView<const u::SubmitPmr>(both);
  CHECK(device.gem_submit(args, &fence) == UapiError::Invalid);
}

void test_implicit_sync() {
  Core first(FakeVivGcBoard::Chip{}, 0);
  Core second(FakeVivGcBoard::Chip{}, 1);
  VivGcDevice device(first.board.arena, first.board.time, &test_cores);
  const uint32_t shared = new_bo(device);
  const std::vector<uint8_t> stream = marker_stream(9);
  u::SubmitBo write[1] = {{u::kSubmitBoWrite, shared, 0}};
  u::SubmitBo read[1] = {{u::kSubmitBoRead, shared, 0}};
  // Core 0 writes the buffer; its event comes 300 ms later.
  first.board.event_delay_us = 300'000;
  u::SubmitArgs on_first = args_of(stream, 0);
  on_first.bos = ArrayView<const u::SubmitBo>(write);
  uint64_t f0 = 0, f1 = 0;
  CHECK(device.gem_submit(on_first, &f0) == UapiError::None);
  // Core 1 reads it with NO_IMPLICIT: it goes in at once, core 0's job still runs.
  u::SubmitArgs on_second = args_of(stream, 1);
  on_second.bos = ArrayView<const u::SubmitBo>(read);
  on_second.flags = u::kSubmitNoImplicit;
  CHECK(device.gem_submit(on_second, &f1) == UapiError::None);
  CHECK(first.gpu.completed_fence() < f0);
  CHECK(device.wait_fence(1, f1, 0, second.board.clock.now_us() + 1'000'000) == UapiError::None);
  // Without it, core 1's submission waits for core 0's writer.
  CHECK(device.gem_submit(on_first, &f0) == UapiError::None);
  on_second.flags = 0;
  CHECK(device.gem_submit(on_second, &f1) == UapiError::None);
  CHECK(first.gpu.completed_fence() >= f0);
  CHECK(device.wait_fence(1, f1, 0, second.board.clock.now_us() + 1'000'000) == UapiError::None);
  // Both cores map the buffer, each in its own address space.
  CHECK(device.gpu_address(shared, 0) != 0 && device.gpu_address(shared, 1) != 0);
}

void test_out_of_memory_in_submit() {
  Core core(FakeVivGcBoard::Chip{}, 0);
  VivGcDevice device(core.board.arena, core.board.time, &test_cores);
  const uint32_t bo = new_bo(device);
  const std::vector<uint8_t> stream = marker_stream(4);
  const u::SubmitBo bos[] = {{u::kSubmitBoRead, bo, 0}};
  const u::SubmitReloc relocs[] = {{4, 0, 8, 0}};
  const u::SubmitPmr pmrs[] = {{kPerfPost, 0, 2, 1, 1, 0}};
  u::SubmitArgs args = args_of(stream);
  args.bos = ArrayView<const u::SubmitBo>(bos);
  args.relocs = ArrayView<const u::SubmitReloc>(relocs);
  args.pmrs = ArrayView<const u::SubmitPmr>(pmrs);
  // A buffer stays mapped on a core once a submission named it (section 17, as Linux): the first submission maps it, so the counts are
  // taken after one that went through.
  uint64_t fence = 0;
  CHECK(device.gem_submit(args, &fence) == UapiError::None);
  CHECK(device.wait_fence(0, fence, 0, core.board.clock.now_us() + 2'000'000) == UapiError::None);
  CHECK(device.gem_close(new_bo(device)) == UapiError::None);   // GEM_NEW drops the finished submission's requests
  const uint64_t heap = core.board.arena.live_heap_allocations();
  bool done = false;
  for (uint32_t n = 0; n < 16 && !done; ++n) {
    core.board.arena.fail_after(n);
    const UapiError error = device.gem_submit(args, &fence);
    core.board.arena.clear_failures();
    done = error == UapiError::None;
    CHECK(done || error == UapiError::OutOfMemory);
    if (!done) CHECK(core.board.arena.live_heap_allocations() == heap && core.gpu.jobs_in_flight() == 0);
  }
  CHECK(done && device.wait_fence(0, fence, 0, core.board.clock.now_us() + 2'000'000) == UapiError::None);
}

void test_destruction_waits() {
  Core core(FakeVivGcBoard::Chip{}, 0);
  const uint64_t device_allocations = core.board.arena.live_device_allocations();
  const std::vector<uint8_t> stream = marker_stream(8);
  {
    VivGcDevice device(core.board.arena, core.board.time, &test_cores);
    const uint32_t bo = new_bo(device, 4096, u::kBoCached | u::kBoForceMmu);
    const u::SubmitBo bos[] = {{u::kSubmitBoWrite, bo, 0}};
    u::SubmitArgs args = args_of(stream);
    args.bos = ArrayView<const u::SubmitBo>(bos);
    core.board.event_delay_us = 200'000;
    uint64_t fence = 0;
    CHECK(device.gem_submit(args, &fence) == UapiError::None);
    CHECK(device.gpu_address(bo, 0) >= VivGcAddressSpace::kMmuv1Base);   // FORCE_MMU: through the table, not the linear window
    CHECK(core.gpu.address_space()->user_mappings() == 1);
  }
  // The device waited for the job, then unmapped and freed the buffer.
  CHECK(core.gpu.completed_fence() == 1);
  CHECK(core.gpu.address_space()->user_mappings() == 0);
  CHECK(core.board.arena.live_device_allocations() == device_allocations);
}

// The pinned user memory of GEM_USERPTR: counts how often the device gave it back.
struct UserPages final : IVivGcUserPages {
  uint32_t released = 0;
  void release() override { ++released; }
};

void test_userptr() {
  Core core(gc3000(), 0);
  // The "user" memory: two pages, below 4 GiB, handed over in reverse order (scattered).
  driver::DmaBuffer user;
  CHECK(user.allocate(core.board.arena, 8192, 4096, driver::DmaZone::Below4G));
  const uint64_t heap = core.board.arena.live_heap_allocations();
  const uint64_t pages[] = {user.bus() + 4096, user.bus()};
  UserPages owner;
  {
    VivGcDevice device(core.board.arena, core.board.time, &test_cores);
    u::UserptrArgs args;
    args.cpu = user.view();
    args.pages = ArrayView<const uint64_t>(pages);
    args.flags = u::kUserptrRead | u::kUserptrWrite;
    args.owner = &owner;
    uint32_t handle = 0;
    // Refused: no flag, an unknown flag, an unaligned or partial view, a page list that does not match, an unaligned page, no handle.
    u::UserptrArgs bad = args;
    bad.flags = 0;
    CHECK(device.gem_userptr(bad, &handle) == UapiError::Invalid && handle == 0);
    bad.flags = 4 | u::kUserptrRead;
    CHECK(device.gem_userptr(bad, &handle) == UapiError::Invalid);
    bad = args, bad.cpu = user.view().subview(16, 4096);
    CHECK(device.gem_userptr(bad, &handle) == UapiError::Invalid);
    bad = args, bad.cpu = user.view().first(4000);
    CHECK(device.gem_userptr(bad, &handle) == UapiError::Invalid);
    bad = args, bad.cpu = ByteView();
    CHECK(device.gem_userptr(bad, &handle) == UapiError::Invalid);
    bad = args, bad.pages = ArrayView<const uint64_t>(pages).first(1);
    CHECK(device.gem_userptr(bad, &handle) == UapiError::Invalid);
    const uint64_t odd[] = {user.bus(), user.bus() + 4100};
    bad = args, bad.pages = ArrayView<const uint64_t>(odd);
    CHECK(device.gem_userptr(bad, &handle) == UapiError::Invalid);
    CHECK(device.gem_userptr(args, nullptr) == UapiError::Invalid);
    CHECK(device.buffer_count() == 0 && owner.released == 0);
    // Memory running out at each allocation (the hive block, the page list, the handle table): the owner keeps its pages.
    bool made = false;
    for (uint32_t n = 0; n < 8 && !made; ++n) {
      core.board.arena.fail_after(n);
      const UapiError error = device.gem_userptr(args, &handle);
      core.board.arena.clear_failures();
      made = error == UapiError::None;
      CHECK(made || error == UapiError::OutOfMemory);
      if (made) CHECK(device.gem_close(handle) == UapiError::None && owner.released == 1);
    }
    CHECK(made);
    owner.released = 0;

    CHECK(device.gem_userptr(args, &handle) == UapiError::None && handle != 0);
    ByteView view;
    CHECK(device.gem_info(handle, &view) == UapiError::None && view.data() == user.view().data() && view.size() == 8192);
    // A submission maps the pages in the order given, through the MMU, and the relocation gets the buffer's GPU address.
    const std::vector<uint8_t> stream = marker_stream(6);
    const u::SubmitBo bos[] = {{u::kSubmitBoRead | u::kSubmitBoWrite, handle, 0}};
    const u::SubmitReloc relocs[] = {{4, 0, 8, 0}};
    const u::SubmitPmr pmrs[] = {{kPerfPost, 6, 3, 0x77, 1, 0}};
    u::SubmitArgs submit = args_of(stream);
    submit.bos = ArrayView<const u::SubmitBo>(bos);
    submit.relocs = ArrayView<const u::SubmitReloc>(relocs);
    submit.pmrs = ArrayView<const u::SubmitPmr>(pmrs);
    core.board.event_delay_us = 200'000;
    uint64_t fence = 0;
    CHECK(device.gem_submit(submit, &fence) == UapiError::None);
    const uint32_t gpu = device.gpu_address(handle, 0);
    CHECK(gpu >= VivGcAddressSpace::kSoftpinStart);
    CHECK(*core.gpu.address_space()->translate(gpu + 8) == user.bus() + 4096 + 8);
    CHECK(*core.gpu.address_space()->translate(gpu + 4096) == user.bus());
    // A relocation past the end of the buffer is refused.
    const u::SubmitReloc outside[] = {{4, 0, 8192 - 2, 0}};
    u::SubmitArgs too_far = submit;
    too_far.relocs = ArrayView<const u::SubmitReloc>(outside);
    too_far.pmrs = ArrayView<const u::SubmitPmr>();
    CHECK(device.gem_submit(too_far, &fence) == UapiError::Invalid);
    // CPU_PREP waits for the job (it writes the buffer); the sample and the sequence number are in the user memory.
    CHECK(device.gem_cpu_prep(handle, u::kPrepRead | u::kPrepNoSync, 0) == UapiError::Busy);
    CHECK(device.gem_cpu_prep(handle, u::kPrepRead, core.board.clock.now_us() + 2'000'000) == UapiError::None);
    const ByteView bytes = user.view();
    CHECK((uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8) == 0x77);
    CHECK(device.gem_cpu_fini(handle, 0) == UapiError::None);
    // Closed while the GPU still uses it: the owner is told only once the job is over.
    core.board.event_delay_us = 200'000;
    const u::SubmitBo read_only[] = {{u::kSubmitBoRead, handle, 0}};
    u::SubmitArgs again = args_of(stream);
    again.bos = ArrayView<const u::SubmitBo>(read_only);
    CHECK(device.gem_submit(again, &fence) == UapiError::None);
    CHECK(device.gem_close(handle) == UapiError::None && owner.released == 0 && device.buffer_count() == 1);
    CHECK(device.wait_fence(0, fence, 0, core.board.clock.now_us() + 2'000'000) == UapiError::None);
    CHECK(device.gem_close(new_bo(device)) == UapiError::None);   // the next call frees it
    CHECK(owner.released == 1 && device.buffer_count() == 0 && core.gpu.address_space()->user_mappings() == 0);
    // An open userptr buffer is given back when the device goes away.
    owner.released = 0;
    CHECK(device.gem_userptr(args, &handle) == UapiError::None);
  }
  CHECK(owner.released == 1);
  CHECK(core.board.arena.live_heap_allocations() == heap);
  // MMUv1: the pages go through the table even when the linear window could reach them; a read-only buffer maps.
  {
    Core v1(FakeVivGcBoard::Chip{}, 1);
    VivGcDevice device(v1.board.arena, v1.board.time, &test_cores);
    driver::DmaBuffer low;
    CHECK(low.allocate(v1.board.arena, 4096, 4096, driver::DmaZone::Below4G));
    const uint64_t one[] = {low.bus()};
    u::UserptrArgs args;
    args.cpu = low.view();
    args.pages = ArrayView<const uint64_t>(one);
    args.flags = u::kUserptrRead;
    uint32_t handle = 0;
    CHECK(device.gem_userptr(args, &handle) == UapiError::None);
    const std::vector<uint8_t> stream = marker_stream(7);
    const u::SubmitBo bos[] = {{u::kSubmitBoRead, handle, 0}};
    u::SubmitArgs submit = args_of(stream, 1);
    submit.bos = ArrayView<const u::SubmitBo>(bos);
    uint64_t fence = 0;
    CHECK(device.gem_submit(submit, &fence) == UapiError::None);
    CHECK(device.gpu_address(handle, 1) >= VivGcAddressSpace::kMmuv1Base);
    CHECK(device.wait_fence(1, fence, 0, v1.board.clock.now_us() + 2'000'000) == UapiError::None);
    CHECK(device.gem_close(handle) == UapiError::None);
  }
  user.release();
}

}  // namespace

int main() {
  test_params();
  test_buffers();
  test_submit_checks();
  test_waits();
  test_vg_exec_state();
  test_softpin();
  test_perf_requests();
  test_implicit_sync();
  test_out_of_memory_in_submit();
  test_destruction_waits();
  test_userptr();
  if (g_failed) {
    printf("VivGcUapiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcUapiTest: all passed\n");
  return 0;
}
