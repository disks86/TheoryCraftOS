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

// The VIP NPU unit through the driver registry (docs/Hardware/DriverArchitecture.md 3.14; VipNpu.md 1, 4, 7.1): register_viv_vip() next to
// the GC unit's register_viv_gc(), both matching "vivante,gc". A DriverHost offers the node to this unit first (priority 1): an NPU core
// becomes a neural-unit instance whose convolutions and additions run on the board of tests/FakeVivVipBoard.hpp; a GPU core is refused
// untouched and the GC unit takes it. Suspend, resume, stop, and start() failing at every allocation with nothing left on or allocated.
// Built twice: with tests/KernelStubs.cpp (no thread: the core is checked by its callers) and with tests/HostThreads.cpp (the watchdog
// thread runs, and several threads use the unit at once).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <string>
#include <vector>
#include "FakePlatformBus.hpp"
#include "FakeVivVipBoard.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGpu.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipNpu.hpp"
#include "Kernel/Thread.hpp"
#include "VivVipTestShapes.hpp"

using namespace hardware;
using namespace hardware::viv_vip;
using namespace drivertest;
using vivviptest::Convolution;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBase = 0x130000;

bool threads_available() {
  kernel::Thread* thread = kernel::spawn([](void*) {}, nullptr, "probe");
  if (!thread) return false;
  (void)kernel::join(thread, 0);
  return true;
}

class Spaces final : public driver::IRegisterSpaceSource {
 public:
  driver::IRegisterSpace* window = nullptr;
  driver::IRegisterSpace* open(uint64_t physical, uint64_t) override { return physical == kBase ? window : nullptr; }
};

struct Rig {
  FakeVivVipBoard board;
  FakePlatformBus bus;
  Spaces spaces;
  explicit Rig(const FakeVivGcBoard::Chip& chip) : board(chip) {
    spaces.window = &board.gc.gc;
    bus.add(board.gc.device);
  }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &board.gc.arena;
    s.register_spaces = &spaces;
    s.time = &board.time;
    s.interrupts = &board.gc.lines;
    s.resources = &board.gc.resources;
    return s;
  }
};

void make_registry(driver::DriverRegistry& registry) {
  // (The order of registration does not matter: the priority does.)
  viv_gc::register_viv_gc(registry);
  register_viv_vip(registry);
}

void test_registry() {
  driver::DriverRegistry registry;
  register_viv_vip(registry);
  const driver::DriverDescription* description = registry.by_name("vivante-vip");
  CHECK(description && description->kind == driver::DriverKind::NeuralProcessingUnit && description->create && description->priority == 1);
  const driver::PlatformDevice gc = FakePlatformBus::make("npu@130000", "vivante,gc");
  CHECK(registry.match_platform(gc, 0));
  driver::DriverBindContext context;
  context.platform_device = &gc;
  CHECK(!description->create(context));   // no services
  // Next to the GC unit: offered first.
  driver::DriverRegistry both;
  make_registry(both);
  const driver::DriverRegistry::Match first = both.match_platform(gc, 0), second = both.match_platform(gc, 1);
  CHECK(first && first.description == both.by_name("vivante-vip"));
  CHECK(second && second.description == both.by_name("vivante-gc"));
}

// Runs one convolution and one addition through the instance's neural unit; true when both match the CPU reference.
bool use_unit(INeuralProcessingUnit& npu, uint32_t seed) {
  vivviptest::Random random{seed};
  Convolution c;
  vivviptest::make_convolution(NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, random, c);
  const INeuralProcessingUnit::ConvolutionId id = npu.keep_convolution(c.description);
  if (!id) return false;
  std::vector<uint8_t> out(quantized::output_bytes(c.description));
  const bool ran = npu.run_convolution(id, ArrayView<const uint8_t>(c.input.data(), c.input.size()), ArrayView<uint8_t>(out.data(), out.size()));
  npu.drop_convolution(id);
  if (!ran || vivviptest::mismatches(out, vivviptest::reference(c)) != 0) return false;
  const NpuQuantization q{vivviptest::bits_of(0.04f), 128};
  std::vector<uint8_t> a(300), b(300), got(300), expected(300);
  for (uint8_t& v : a) v = static_cast<uint8_t>(random.next());
  for (uint8_t& v : b) v = static_cast<uint8_t>(random.next());
  if (!npu.add_quantized(ArrayView<const uint8_t>(a.data(), 300), q, ArrayView<const uint8_t>(b.data(), 300), q, ArrayView<uint8_t>(got.data(), 300), q))
    return false;
  if (!quantized::add(ArrayView<const uint8_t>(a.data(), 300), q, ArrayView<const uint8_t>(b.data(), 300), q, ArrayView<uint8_t>(expected.data(), 300), q))
    return false;
  return vivviptest::mismatches(got, expected) == 0;
}

void test_npu_core(bool threads) {
  for (const FakeVivGcBoard::Chip& chip : {FakeVivVipBoard::a311d(), FakeVivVipBoard::imx8mp()}) {
    Rig rig(chip);
    const uint64_t heap_before = rig.board.gc.arena.live_heap_allocations();
    driver::DriverRegistry registry;
    make_registry(registry);
    {
      driver::DriverHost host(registry, rig.services());
      const driver::DriverHost::Started started = host.start_platform_devices(rig.bus);
      CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
      driver::IDriverInstance* instance = host.instance(0);
      CHECK(instance && std::string(instance->name()) == "Vivante VIP NPU gpu@130000");
      const std::string status = instance ? instance->status() : "";
      printf("  status: %s\n", status.c_str());
      CHECK(status.rfind("running: ", 0) == 0 && status.find(" NN v") != std::string::npos && status.find("interrupts") != std::string::npos);
      CHECK((status.find("checked by its callers") == std::string::npos) == threads);
      INeuralProcessingUnit* unit = instance ? instance->neural_processing_unit() : nullptr;
      CHECK(unit && unit == host.neural_processing_unit());
      CHECK(instance && !instance->display());
      if (!unit) continue;
      VivVipNpu& npu = *static_cast<VivVipNpu*>(unit);
      rig.board.attach(npu.device());
      CHECK(npu.quantized_in_hardware());
      CHECK(use_unit(npu, 1));
      CHECK(npu.hardware_runs() == 2 && npu.cpu_runs() == 0);
      if (threads) {
        // Several threads at once: their own convolutions side by side, the shared addition taking turns.
        std::atomic<uint32_t> good{0};
        struct Context {
          VivVipNpu* npu;
          std::atomic<uint32_t>* good;
          uint32_t seed;
        } contexts[4];
        kernel::Thread* workers[4] = {};
        for (uint32_t t = 0; t < 4; ++t) {
          contexts[t] = {&npu, &good, 100 + t};
          workers[t] = kernel::spawn(
              [](void* p) {
                Context& c = *static_cast<Context*>(p);
                for (uint32_t i = 0; i < 6; ++i) *c.good += use_unit(*c.npu, c.seed * 10 + i);
              },
              &contexts[t], "vip-user");
          CHECK(workers[t]);
        }
        for (kernel::Thread* worker : workers)
          if (worker) (void)kernel::join(worker, 0);
        CHECK(good.load() == 24);
        CHECK(npu.cpu_runs() == 0 && npu.failed_jobs() == 0);
      }
      // System suspend and resume of the instance; the unit works afterwards.
      CHECK(host.suspend_all() == 1);
      CHECK(!npu.device().gpu().powered());
      CHECK(host.resume_all() == 1 && host.count() == 1);
      CHECK(use_unit(npu, 2));
      CHECK(rig.board.model_errors.empty() && rig.board.gc.violations().empty());
      host.stop_all();
      CHECK(host.count() == 0 || !host.instance(0) || !host.instance(0)->neural_processing_unit());
    }
    CHECK(rig.board.gc.resources.all_off() && rig.board.gc.arena.live_device_allocations() == 0);
    CHECK(rig.board.gc.arena.live_heap_allocations() == heap_before);
  }
}

void test_gpu_core_goes_to_the_gc_unit() {
  Rig rig(FakeVivVipBoard::gc2000());
  driver::DriverRegistry registry;
  make_registry(registry);
  driver::DriverHost host(registry, rig.services());
  const driver::DriverHost::Started started = host.start_platform_devices(rig.bus);
  CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
  driver::IDriverInstance* instance = host.instance(0);
  CHECK(instance && std::string(instance->name()) == "Vivante GC gpu@130000");
  CHECK(instance && !instance->neural_processing_unit() && !host.neural_processing_unit());
  // The NPU unit's look did one power-up and power-down and no reset of the core before the GC unit started it: the GC unit's start is
  // the first FE start.
  CHECK(rig.board.gc.starts <= 1);
  host.stop_all();
  CHECK(rig.board.gc.resources.all_off());
  // Without the GC unit, the core stays as it was found.
  Rig alone(FakeVivVipBoard::gc2000());
  driver::DriverRegistry only;
  register_viv_vip(only);
  {
    driver::DriverHost host2(only, alone.services());
    CHECK(host2.start_platform_devices(alone.bus).started == 0 && host2.count() == 0);
  }
  CHECK(alone.board.gc.resources.all_off() && alone.board.gc.starts == 0 && alone.board.gc.arena.live_device_allocations() == 0);
  CHECK(alone.board.gc.lines.attached(FakeVivGcBoard::kLine) == 0);
}

void test_start_failures() {
  {
    // A window too small, and one nobody lends.
    Rig rig(FakeVivVipBoard::a311d());
    rig.bus.at(0).ranges[0].bytes = 0x400;
    driver::DriverRegistry registry;
    register_viv_vip(registry);
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 0);
    CHECK(rig.board.gc.resources.all_off() && rig.board.gc.gc.writes().empty());
  }
  {
    Rig rig(FakeVivVipBoard::a311d());
    rig.spaces.window = nullptr;
    driver::DriverRegistry registry;
    register_viv_vip(registry);
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 0 && rig.board.gc.resources.all_off());
  }
  {
    // Memory running out at every allocation of start(): it fails cleanly until it succeeds.
    Rig rig(FakeVivVipBoard::a311d());
    const uint64_t heap_before = rig.board.gc.arena.live_heap_allocations();
    driver::DriverRegistry registry;
    register_viv_vip(registry);
    bool succeeded = false;
    uint32_t n = 0;
    for (; n < 200 && !succeeded; ++n) {
      rig.board.gc.arena.fail_after(n);
      {
        driver::DriverHost host(registry, rig.services());
        succeeded = host.start_platform_devices(rig.bus).started == 1;
        rig.board.gc.arena.clear_failures();
        host.stop_all();
      }
      CHECK(rig.board.gc.resources.all_off() && rig.board.gc.arena.live_device_allocations() == 0);
      CHECK(rig.board.gc.arena.live_heap_allocations() == heap_before);
    }
    CHECK(succeeded && n > 2);
  }
}

}  // namespace

int main() {
  const bool threads = threads_available();
  printf("  threads: %s\n", threads ? "yes" : "no");
  test_registry();
  test_npu_core(threads);
  test_gpu_core_goes_to_the_gc_unit();
  test_start_failures();
  if (g_failed) {
    printf("VivVipRegistrationTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("VivVipRegistrationTest: all passed\n");
  return 0;
}
