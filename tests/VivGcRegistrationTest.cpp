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

// The Vivante GC unit through the driver registry (docs/Hardware/DriverArchitecture.md 3.14; GCSeries.md section 4): register_viv_gc(),
// a DriverHost finding "vivante,gc" nodes on a platform bus and starting one instance per core on the board of tests/FakeVivGcBoard.hpp
// (its register window lent through IRegisterSpaceSource, its clocks through FakeResourceControl, its interrupt line), the probe it
// offers, jobs on the cores by pipe number, suspend and resume of all, stop, and start() failing at every step with nothing left on or
// allocated. Built twice: with tests/KernelStubs.cpp (no thread: the core is checked by its callers) and with tests/HostThreads.cpp (the
// deferred work and the watchdog thread run).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakePlatformBus.hpp"
#include "FakeVivGcBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGraphicsDevice.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Kernel/Thread.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;
using driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBase = 0x130000;
constexpr uint64_t kSecondBase = 0x140000;

// Whether this build can start threads (HostThreads) or not (KernelStubs).
bool threads_available() {
  kernel::Thread* thread = kernel::spawn([](void*) {}, nullptr, "probe");
  if (!thread) return false;
  (void)kernel::join(thread, 0);
  return true;
}

// Lends the boards' register windows by address.
class Spaces final : public driver::IRegisterSpaceSource {
 public:
  std::vector<std::pair<uint64_t, driver::IRegisterSpace*>> windows;
  bool refuse = false;
  driver::IRegisterSpace* open(uint64_t physical, uint64_t) override {
    if (refuse) return nullptr;
    for (const auto& [base, space] : windows)
      if (base == physical) return space;
    return nullptr;
  }
};

struct Rig {
  FakeVivGcBoard board;
  FakePlatformBus bus;
  Spaces spaces;
  explicit Rig(FakeVivGcBoard::Chip chip = {}) : board(chip) {
    spaces.windows.push_back({kBase, &board.gc});
    bus.add(board.device);
  }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &board.arena;
    s.register_spaces = &spaces;
    s.time = &board.time;
    s.interrupts = &board.lines;
    s.resources = &board.resources;
    return s;
  }
};

SubmitStatus submit(VivGcGpu& gpu, uint32_t value, uint64_t* fence) {
  const std::vector<uint32_t> words = FakeVivGcBoard::stream(value);
  VivGcJob job;
  job.stream = ArrayView<const uint32_t>(words.data(), words.size());
  return gpu.submit(job, fence);
}

std::string running_text(const char* tail, bool threads) {
  std::string text = std::string("running: GC2000 r5108, MMUv1, ") + tail;
  if (!threads) text += ", checked by its callers";
  return text;
}

void test_registry() {
  driver::DriverRegistry registry;
  register_viv_gc(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* description = registry.by_name("vivante-gc");
  CHECK(description && description->kind == driver::DriverKind::Gpu && description->compatible.size() == 1 && description->create);
  driver::PlatformDevice gc = FakePlatformBus::make("gpu@130000", "vivante,gc");
  CHECK(registry.match_platform(gc, 0));
  CHECK(!registry.match_platform(gc, 1));
  const driver::PlatformDevice other = FakePlatformBus::make("gpu@130000", "vivante,gc-npu");
  CHECK(!registry.match_platform(other, 0));
  // A factory without the services it needs makes nothing.
  driver::DriverBindContext context;
  context.platform_device = &gc;
  CHECK(!description->create(context));
}

void test_lifecycle(bool threads) {
  Rig rig;
  const uint64_t heap_before = rig.board.arena.live_heap_allocations();
  driver::DriverRegistry registry;
  register_viv_gc(registry);
  {
    driver::DriverHost host(registry, rig.services());
    const driver::DriverHost::Started started = host.start_platform_devices(rig.bus);
    CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance && std::string(instance->name()) == "Vivante GC gpu@130000");
    CHECK(instance && std::string(instance->status()) == running_text("interrupts, pipe 0", threads));
    if (instance) printf("  status: %s\n", instance->status());
    // The probe: the identity, no memory of its own, no sensor.
    IGpuProbe* probe = instance ? instance->probe() : nullptr;
    CHECK(probe && std::string(probe->name()) == "Vivante GC2000 r5108" && std::string(probe->status()) == "identified");
    CHECK(probe && probe->start() && probe->resume() && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1);
    CHECK(instance && !instance->display() && !instance->neural_processing_unit());
    // The shader compiler for the identity: vertex and fragment programs.
    gpu::IShaderBackend* backend = instance ? instance->shader_backend() : nullptr;
    CHECK(backend && backend->supports(gpu::ShaderBackendStage::Vertex) && backend->supports(gpu::ShaderBackendStage::Fragment) &&
          !backend->supports(gpu::ShaderBackendStage::Compute));
    if (backend) {
      gpu::ShaderBinary bin(rig.board.arena);
      gpu::ShaderSource src;
      src.text = StringView("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0]\nMUL OUT[0], IN[0], CONST[0]\nEND\n");
      CHECK(backend->compile(src, {}, bin) == gpu::ShaderError::None && bin.code.size() == 16 && bin.metadata.uniform_count == 4);
    }
    // The 3D device over the core (not on AArch64 kernels, whose general-registers-only build cannot hold IGraphicsDevice's floats).
    graphics::IGraphicsDevice* device = instance ? instance->graphics_device() : nullptr;
    CHECK(device && device->info().accelerated && device->info().limits.color_targets == 1);
    if (device) {
      graphics::IBuffer* buffer = device->create_buffer(64, graphics::kBufferVertex);
      CHECK(buffer && buffer->size() == 64);
      device->destroy_buffer(buffer);
    }
    // The core runs jobs by its pipe number; the FE model executes them from the ring.
    VivGcGpu* gpu = viv_gc_core(0);
    rig.board.gpu = gpu;
    CHECK(gpu && !viv_gc_core(1) && !viv_gc_core(kMaxPipes));
    uint64_t fence = 0;
    if (gpu) {
      CHECK(submit(*gpu, 0x31, &fence) == SubmitStatus::Done && gpu->wait(fence, 1'000'000) == FenceStatus::Done);
      CHECK(submit(*gpu, 0x32, &fence) == SubmitStatus::Done && gpu->wait(fence, 1'000'000) == FenceStatus::Done);
      CHECK(gpu->interrupt_driven() && gpu->threaded() == threads);
    }
    CHECK(rig.board.markers() == (std::vector<uint32_t>{0x31, 0x32}));
    CHECK(rig.board.violations().empty());
    CHECK(rig.board.lines.attached(FakeVivGcBoard::kLine));
    // Suspend and resume of everything: the core's clocks are off in between, and it works again afterwards.
    CHECK(host.suspend_all() == 1);
    CHECK(instance && std::string(instance->status()) == "suspended");
    CHECK(rig.board.resources.all_off());
    CHECK(host.resume_all() == 1);
    CHECK(host.count() == 1 && instance && std::string(instance->status()) == running_text("interrupts, pipe 0", threads));
    if (gpu) CHECK(submit(*gpu, 0x33, &fence) == SubmitStatus::Done && gpu->wait(fence, 1'000'000) == FenceStatus::Done);
    CHECK(rig.board.markers().back() == 0x33);
    // A stopped instance offers nothing (stop_all() then destroys it).
    if (instance) instance->stop();
    CHECK(instance && !instance->shader_backend() && !instance->probe());
    host.stop_all();
    CHECK(!viv_gc_core(0));
    CHECK(!rig.board.lines.attached(FakeVivGcBoard::kLine));
    CHECK(rig.board.resources.all_off());
  }
  CHECK(rig.board.arena.live_device_allocations() == 0 && rig.board.arena.live_heap_allocations() == heap_before);
}

void test_polled_and_disabled(bool threads) {
  Rig rig;
  rig.board.lines.refuse_attach = true;
  // A second node that is disabled: listed, never touched.
  driver::PlatformDevice off = FakePlatformBus::make("gpu@140000", "vivante,gc");
  FakePlatformBus::add_range(off, "", kSecondBase, 0x4000);
  off.enabled = false;
  rig.bus.add(off);
  driver::DriverRegistry registry;
  register_viv_gc(registry);
  driver::DriverHost host(registry, rig.services());
  const driver::DriverHost::Started started = host.start_platform_devices(rig.bus);
  CHECK(started.started == 1 && host.count() == 1);
  CHECK(host.instance(0) && std::string(host.instance(0)->status()) == running_text("polled, pipe 0", threads));
  VivGcGpu* gpu = viv_gc_core(0);
  rig.board.gpu = gpu;
  uint64_t fence = 0;
  if (gpu) CHECK(submit(*gpu, 0x41, &fence) == SubmitStatus::Done && gpu->wait(fence, 1'000'000) == FenceStatus::Done);
  CHECK(rig.board.markers() == std::vector<uint32_t>{0x41});
  host.stop_all();
  CHECK(rig.board.resources.all_off());
}

// Two GC cores (a 3D core and a second one, the usual i.MX layout): two instances, pipes 0 and 1 in bus order.
void test_two_cores(bool threads) {
  Rig first;
  FakeVivGcBoard::Chip chip;
  chip.model = 0x320;
  chip.revision = 0x5341;
  chip.features = 1u << 9;   // PIPE_2D only
  FakeVivGcBoard second_board(chip);
  driver::PlatformDevice second = FakePlatformBus::make("gpu@140000", "vivante,gc");
  FakePlatformBus::add_range(second, "", kSecondBase, 0x4000);
  for (const char* clock_name : {"bus", "core"}) FakePlatformBus::add_reference(second, driver::PlatformReferenceKind::Clock, clock_name, 3);
  first.bus.add(second);
  first.spaces.windows.push_back({kSecondBase, &second_board.gc});
  driver::DriverRegistry registry;
  register_viv_gc(registry);
  driver::DriverHost host(registry, first.services());
  const driver::DriverHost::Started started = host.start_platform_devices(first.bus);
  CHECK(started.matched == 2 && started.started == 2);
  CHECK(host.instance(1) && strstr(host.instance(1)->status(), "GC320 r5341") && strstr(host.instance(1)->status(), "pipe 1"));
  CHECK(host.instance(1) && strstr(host.instance(1)->status(), ", polled"));   // the node lists no interrupt
  CHECK(viv_gc_core(0) && viv_gc_core(1) && viv_gc_core(0) != viv_gc_core(1));
  CHECK(viv_gc_core(1) && viv_gc_core(1)->identity().pipe_2d() && !viv_gc_core(1)->identity().pipe_3d());
  host.stop_all();
  CHECK(!viv_gc_core(0) && !viv_gc_core(1));
  (void)threads;
}

// start() failing at each step: the status names the step, nothing is left on, nothing allocated, the pipe number is free again.
void test_start_failures() {
  driver::DriverRegistry registry;
  register_viv_gc(registry);
  auto start_one = [&](Rig& rig) -> std::string {
    driver::DriverHost host(registry, rig.services());
    const driver::DriverHost::Started started = host.start_platform_devices(rig.bus);
    std::string status = started.started ? host.instance(0)->status() : "";
    host.stop_all();
    return status;
  };
  {
    // No register window at all, and one too small.
    Rig rig;
    rig.bus.at(0).range_count = 0;
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 0 && host.count() == 0);
    rig.bus.at(0).range_count = 1;
    rig.bus.at(0).ranges[0].bytes = 0x400;
    CHECK(host.start_platform_devices(rig.bus).started == 0);
    CHECK(rig.board.gc.writes().empty() && rig.board.resources.all_off() && !viv_gc_core(0));
  }
  {
    // Neither lent nor mappable.
    Rig rig;
    rig.spaces.refuse = true;
    CHECK(start_one(rig).empty());
    CHECK(rig.board.resources.all_off() && !viv_gc_core(0));
  }
  {
    // The core clock refuses: nothing stays on.
    Rig rig;
    rig.board.resources.fail("clock_enable", "core", driver::ResourceStatus::Failed);
    CHECK(start_one(rig).empty());
    CHECK(rig.board.resources.all_off() && !viv_gc_core(0));
    // And the next start works.
    CHECK(start_one(rig).rfind("running: GC2000", 0) == 0);
  }
  {
    // Nothing answers (model 0).
    FakeVivGcBoard::Chip chip;
    chip.model = 0;
    chip.revision = 0;
    Rig rig(chip);
    CHECK(start_one(rig).empty());
    CHECK(rig.board.resources.all_off() && rig.board.arena.live_device_allocations() == 0 && !viv_gc_core(0));
  }
  {
    // Memory running out at every allocation of start(): it fails cleanly until it succeeds.
    Rig rig;
    const uint64_t heap_before = rig.board.arena.live_heap_allocations();
    bool succeeded = false;
    for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
      rig.board.arena.fail_after(n);
      {
        driver::DriverHost host(registry, rig.services());
        succeeded = host.start_platform_devices(rig.bus).started == 1;
        host.stop_all();
      }
      rig.board.arena.clear_failures();
      CHECK(rig.board.resources.all_off());
      CHECK(rig.board.arena.live_device_allocations() == 0 && rig.board.arena.live_heap_allocations() == heap_before);
      CHECK(!viv_gc_core(0));
    }
    CHECK(succeeded);
  }
}

// A fifth core gets no pipe number and does not start (section 17: pipes 0..3).
void test_pipe_limit() {
  std::vector<std::unique_ptr<FakeVivGcBoard>> boards;
  FakePlatformBus bus;
  Spaces spaces;
  for (uint32_t i = 0; i < 5; ++i) {
    boards.push_back(std::make_unique<FakeVivGcBoard>(FakeVivGcBoard::Chip{}));
    char name[32];
    snprintf(name, sizeof name, "gpu@%x", 0x200000 + i * 0x10000);
    driver::PlatformDevice node = FakePlatformBus::make(name, "vivante,gc");
    FakePlatformBus::add_range(node, "", 0x200000 + i * 0x10000, 0x4000);
    bus.add(node);
    spaces.windows.push_back({0x200000 + i * 0x10000, &boards.back()->gc});
  }
  driver::DriverRegistry registry;
  register_viv_gc(registry);
  driver::DriverServices services;
  services.allocator = &boards[0]->arena;
  services.register_spaces = &spaces;
  services.time = &boards[0]->time;
  {
    driver::DriverHost host(registry, services);
    const driver::DriverHost::Started started = host.start_platform_devices(bus);
    CHECK(started.matched == 5 && started.started == 4);
    for (uint32_t i = 0; i < kMaxPipes; ++i) CHECK(viv_gc_core(i) != nullptr);
    CHECK(boards[4]->gc.writes().empty());   // the fifth was never touched
    host.stop_all();
  }
  for (uint32_t i = 0; i < kMaxPipes; ++i) CHECK(viv_gc_core(i) == nullptr);
}

}  // namespace

int main() {
  const bool threads = threads_available();
  test_registry();
  test_lifecycle(threads);
  test_polled_and_disabled(threads);
  test_two_cores(threads);
  test_start_failures();
  test_pipe_limit();
  const char* name = threads ? "VivGcRegistrationThreadTest" : "VivGcRegistrationTest";
  if (g_failed) {
    printf("%s: %d failed\n", name, g_failed);
    return 1;
  }
  printf("%s: all passed\n", name);
  return 0;
}
