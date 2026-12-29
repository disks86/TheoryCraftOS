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

// The Mali Utgard unit through the driver registry (docs/Hardware/DriverArchitecture.md 3.14): every compatible of MaliUtgard.md 1.2 is registered and
// matched, the instance runs the GPU found through DriverServices exactly as on the machine (the board model lent through register_spaces), status()
// names what came up or the step that failed, start() failing at each step and at every allocation leaves nothing on, and suspend/resume/stop go
// through the device. Single-threaded (tests/KernelStubs.cpp).
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeMaliUtgardBoard.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::FakeMaliUtgardBoard;
using drivertest::FakePlatformBus;
using Board = FakeMaliUtgardBoard;
using Status = driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kRegionBase = 0x01C40000;

// Lends the board's GPU model for the node's region; nothing else.
class Lender final : public driver::IRegisterSpaceSource {
 public:
  explicit Lender(Board& board) : board_(board) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    ++opened;
    if (refuse || physical != kRegionBase || bytes > board_.gpu.length()) return nullptr;
    return &board_.gpu;
  }
  bool refuse = false;
  uint32_t opened = 0;

 private:
  Board& board_;
};

struct Rig {
  explicit Rig(Model model = Model::Mali400, uint32_t pp_mask = 0x3, Board::Lines lines = Board::Lines::PerUnit)
      : board(model, pp_mask, true, lines), lender(board) {
    index = bus.add(board.device);
  }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &board.arena;
    s.time = &board.time;
    s.interrupts = &board.interrupts;
    s.resources = &board.resources;
    s.register_spaces = &lender;
    s.platform = &bus;
    return s;
  }
  Board board;
  Lender lender;
  FakePlatformBus bus;
  uint32_t index = 0;
};

void put_be32(std::vector<uint8_t>& out, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(value >> shift));
}

void test_registration() {
  driver::DriverRegistry registry;
  register_mali_utgard(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* description = registry.by_name("mali-utgard");
  CHECK(description && description->kind == driver::DriverKind::Gpu && description->create && description->compatible.size() == compatibles().size());
  // Every compatible of 1.2 (generic, vendor driver and SoC) is matched; others are not.
  for (const StringView compatible : compatibles()) {
    FakePlatformBus::Device node = FakePlatformBus::make("gpu@0", std::string(compatible.data(), compatible.size()).c_str());
    const driver::DriverRegistry::Match match = registry.match_platform(node, 0);
    CHECK(match && match.description == description);
  }
  for (const char* other : {"arm,mali-t860", "arm,mali-bifrost", "arm,mali-200", "allwinner,sun4i-a10-gpu"}) {
    FakePlatformBus::Device node = FakePlatformBus::make("gpu@0", other);
    CHECK(!registry.match_platform(node, 0));
  }
}

void test_life_cycle() {
  Rig rig(Model::Mali400, 0x3);
  // 15.2: the node's operating points (200 and 400 MHz).
  std::vector<uint8_t> points;
  put_be32(points, 400000), put_be32(points, 1100000), put_be32(points, 200000), put_be32(points, 1000000);
  rig.bus.set_property(rig.index, "operating-points", points);
  rig.board.resources.set_rate(rig.board.device, "core", 400'000'000);
  const uint64_t heap_before = rig.board.arena.live_heap_allocations(), device_before = rig.board.arena.live_device_allocations();
  driver::DriverRegistry registry;
  register_mali_utgard(registry);
  {
    driver::DriverHost host(registry, rig.services());
    const driver::DriverHost::Started started = host.start_platform_devices(rig.bus);
    CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance && std::string(instance->name()) == "Arm Mali Utgard GPU");
    if (instance) {
      printf("  status: %s\n", instance->status());
      CHECK(std::string(instance->status()) == "running: Mali-400 MP2 r1p1, interrupts, core clock 200-400 MHz");
      // The 3D device (G1) is offered on the host build (the AArch64 image has none: status file, R5); no display or probe.
      CHECK(instance->graphics_device() && !instance->display() && !instance->probe());
      if (instance->graphics_device()) CHECK(std::string(instance->graphics_device()->info().name) == "Arm Mali-400 (Utgard)");
      // The vertex and fragment compilers are offered while the instance runs.
      CHECK(instance->shader_backend() && instance->shader_backend()->supports(gpu::ShaderBackendStage::Fragment) &&
            instance->shader_backend()->supports(gpu::ShaderBackendStage::Vertex));
    }
    CHECK(rig.board.resources.enable_count(rig.board.device, "core") == 1 && rig.board.interrupts.total_attached() > 0);
    // System sleep and wake through the host.
    CHECK(host.suspend_all() == 1);
    CHECK(instance && std::string(instance->status()) == "suspended" && rig.board.resources.all_off());
    CHECK(host.resume_all() == 1 && host.count() == 1);
    CHECK(instance && std::string(instance->status()).rfind("running: Mali-400 MP2", 0) == 0 && rig.board.resources.enable_count(rig.board.device, "core") == 1);
  }
  // The host stopped it: everything off, nothing leaked.
  CHECK(rig.board.resources.all_off() && rig.board.interrupts.total_attached() == 0 && rig.board.resources.unbalanced == 0);
  CHECK(rig.board.arena.live_heap_allocations() == heap_before && rig.board.arena.live_device_allocations() == device_before);
  CHECK(rig.board.gpu.violations().empty());
}

void test_mali450_and_polling() {
  Rig rig(Model::Mali450, 0x3, Board::Lines::Merged);
  rig.board.interrupts.refuse_attach = true;
  // A SoC compatible first, as in the trees (H5: Mali-450).
  rig.bus.set_property(rig.index, "operating-points-v2", {0, 0, 0, 1});
  driver::DriverRegistry registry;
  register_mali_utgard(registry);
  driver::DriverHost host(registry, rig.services());
  CHECK(host.start_platform_devices(rig.bus).started == 1);
  driver::IDriverInstance* instance = host.instance(0);
  CHECK(instance && std::string(instance->status()) ==
                        "running: Mali-450 MP2 r1p0, polled, core clock as the firmware set it (operating-points-v2 not readable)");
  host.stop_all();
  CHECK(rig.board.resources.all_off());
}

// start() failing at each step: false, a status naming the step, nothing left on, and the next candidate (none here) gets the device.
void test_start_failures() {
  driver::DriverRegistry registry;
  register_mali_utgard(registry);
  auto start_once = [&](Rig& rig, std::string* status) {
    driver::DriverHost host(registry, rig.services());
    const driver::DriverHost::Started started = host.start_platform_devices(rig.bus);
    // (a failed instance is dropped: read its status through a direct bind)
    if (started.started == 0) {
      driver::DriverBindContext context;
      context.services = rig.services();
      context.platform_device = rig.bus.device(rig.index);
      UniquePointer<driver::IDriverInstance> instance = registry.match_platform(*context.platform_device, 0).description->create(context);
      CHECK(instance && !instance->start());
      if (instance) *status = instance->status();
    }
    return started.started;
  };
  std::string status;
  {
    // The region cannot be reached.
    Rig rig;
    rig.lender.refuse = true;
    CHECK(start_once(rig, &status) == 0 && status == "the register region could not be mapped");
    CHECK(rig.board.resources.all_off() && rig.board.gpu.access_count() == 0);
  }
  {
    // A clock that does not come on.
    Rig rig;
    rig.board.resources.fail("clock_enable", "core", Status::Failed, false);
    CHECK(start_once(rig, &status) == 0);
    CHECK(status == "did not start: clock core (failed)");
    CHECK(rig.board.resources.all_off() && rig.board.resources.unbalanced == 0 && rig.board.interrupts.total_attached() == 0);
  }
  {
    // A Mali-200 behind a Mali-400 compatible (MaliUtgard.md 19).
    Rig rig;
    rig.board.gpu.gp_version = 0x0A070000u;
    rig.board.gpu.pp_version = 0xC8070000u;
    CHECK(start_once(rig, &status) == 0 && status == "not supported: Mali-200 is not supported");
    CHECK(rig.board.resources.all_off());
  }
  {
    // Versions of another product than the compatible names.
    Rig rig;
    rig.board.gpu.gp_version = 0x0D070100u;
    rig.board.gpu.pp_version = 0xCF070100u;
    CHECK(start_once(rig, &status) == 0 && status == "not supported: the GPU's version registers do not match its compatible");
    CHECK(rig.board.resources.all_off());
  }
  {
    // No region in the node.
    Rig rig;
    FakePlatformBus::Device bare = rig.board.device;
    bare.range_count = 0;
    FakePlatformBus bus;
    const uint32_t index = bus.add(bare);
    driver::DriverBindContext context;
    context.services = rig.services();
    context.services.platform = &bus;
    context.platform_device = bus.device(index);
    UniquePointer<driver::IDriverInstance> instance = registry.match_platform(*context.platform_device, 0).description->create(context);
    CHECK(instance && !instance->start() && std::string(instance->status()) == "no register region");
  }
  {
    // The factory refuses without an allocator or a clock.
    Rig rig;
    driver::DriverBindContext context;
    context.services = rig.services();
    context.platform_device = rig.bus.device(rig.index);
    context.services.time = nullptr;
    CHECK(!registry.match_platform(*context.platform_device, 0).description->create(context));
    context.services = rig.services();
    context.services.allocator = nullptr;
    CHECK(!registry.match_platform(*context.platform_device, 0).description->create(context));
    context.services = rig.services();
    context.platform_device = nullptr;
    CHECK(!registry.by_name("mali-utgard")->create(context));
  }
  {
    // A bad operating-points property: the GPU runs, at the clock it has, and the status says why.
    Rig rig;
    rig.bus.set_property(rig.index, "operating-points", {0, 0, 0, 0, 0, 0, 0, 1});
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 1);
    CHECK(host.instance(0) && std::string(host.instance(0)->status()) ==
                                  "running: Mali-400 MP2 r1p1, interrupts, core clock as the firmware set it (an operating point of 0 kHz)");
  }
  {
    // Memory running out at every allocation of start(): nothing left behind each time, then it starts.
    Rig rig;
    const uint64_t heap_before = rig.board.arena.live_heap_allocations(), device_before = rig.board.arena.live_device_allocations();
    uint32_t n = 0;
    for (; n < 64; ++n) {
      rig.board.arena.fail_after(n);
      driver::DriverBindContext context;
      context.services = rig.services();
      context.platform_device = rig.bus.device(rig.index);
      UniquePointer<driver::IDriverInstance> instance = registry.match_platform(*context.platform_device, 0).description->create(context);
      const bool started = instance && instance->start();
      rig.board.arena.clear_failures();
      if (started) {
        instance->stop();
        break;
      }
      if (instance) CHECK(std::string(instance->status()) == "did not start: out of memory");
      instance = UniquePointer<driver::IDriverInstance>();
      CHECK(rig.board.arena.live_heap_allocations() == heap_before && rig.board.arena.live_device_allocations() == device_before);
      CHECK(rig.board.resources.all_off() && rig.board.interrupts.total_attached() == 0);
    }
    CHECK(n > 2 && n < 64);
    CHECK(rig.board.arena.live_heap_allocations() == heap_before && rig.board.arena.live_device_allocations() == device_before);
  }
}

}  // namespace

int main() {
  test_registration();
  test_life_cycle();
  test_mali450_and_polling();
  test_start_failures();
  if (g_failed) {
    printf("MaliUtgardRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardRegistrationTest: all passed\n");
  return 0;
}
