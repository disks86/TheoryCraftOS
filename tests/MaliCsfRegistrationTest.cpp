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

// The Mali CSF unit through the driver registry (MaliCsfRegistration.cpp; docs/Hardware/DriverArchitecture.md): matched on the RK3588 node of
// tests/FakeMaliCsfBoard.hpp by a DriverHost, started with the board's firmware, register window, interrupt lines and resources; its status texts;
// the probe; suspend and resume through the host; the failures a start reports (no firmware, no register window, a GPU that does not reset).
#include <stdio.h>
#include <string>
#include "FakeMaliCsfBoard.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using drivertest::FakeMaliCsfBoard;

namespace {

int failures = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

// The board's register window at the node's address.
class Spaces final : public driver::IRegisterSpaceSource {
 public:
  explicit Spaces(FakeMaliCsfBoard& board) : board_(board) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    ++opens;
    if (missing || physical != FakeMaliCsfBoard::kMmioBase || bytes > FakeMaliCsfBoard::kMmioBytes) return nullptr;
    return &board_.gpu.registers();
  }
  bool missing = false;
  uint32_t opens = 0;

 private:
  FakeMaliCsfBoard& board_;
};

struct Rig {
  explicit Rig(FakeMaliCsfBoard::Options options = {}) : board(options), spaces(board) {}
  driver::DriverServices services(bool with_firmware = true) {
    driver::DriverServices s;
    s.allocator = &board.arena;
    s.register_spaces = &spaces;
    s.time = &board.time;
    s.interrupts = &board.lines;
    s.resources = &board.resources;
    s.platform = &board.bus;
    s.firmware = with_firmware ? board.firmware.get() : nullptr;
    return s;
  }
  FakeMaliCsfBoard board;
  Spaces spaces;
};

bool released(FakeMaliCsfBoard& board) {
  return board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == 0 && board.resources.all_off() && board.resources.unbalanced == 0 &&
         board.lines.total_attached() == 0;
}

void test_registry_entry() {
  driver::DriverRegistry registry;
  register_mali_csf(registry);
  // Every compatible of section 1 is claimed; the first is the RK3588's.
  const driver::DriverRegistry::Match match = registry.match_platform(FakeMaliCsfBoard::node(), 0);
  CHECK(match.description != nullptr);
  if (match.description) {
    CHECK(StringView(match.description->name).equals(StringView("mali-csf")));
    CHECK(match.description->kind == driver::DriverKind::Gpu);
  }
  auto other = drivertest::FakePlatformBus::make("gpu@13000000", "arm,mali-bifrost");
  CHECK(registry.match_platform(other, 0).description == nullptr);
}

void test_start_through_host() {
  Rig rig;
  driver::DriverRegistry registry;
  register_mali_csf(registry);
  {
    driver::DriverHost host(registry, rig.services());
    const driver::DriverHost::Started started = host.start_platform_devices(rig.board.bus);
    CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (instance) {
      const std::string status = instance->status();
      CHECK(status == "running: Mali-G610, 4 cores, arm/mali/arch10.8/mali_csffw.bin, interrupts");
      if (status != "running: Mali-G610, 4 cores, arm/mali/arch10.8/mali_csffw.bin, interrupts") printf("  status: %s\n", status.c_str());
      CHECK(std::string(instance->name()) == "Mali-G610");
      IGpuProbe* probe = instance->probe();
      CHECK(probe != nullptr);
      if (probe) {
        CHECK(std::string(probe->name()) == "Mali-G610");
        CHECK(probe->start() && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1);
        CHECK(std::string(probe->status()) == "identified");
      }
      // The 3D device (I3d, I4f: host builds; the AArch64 image has none, integration request R6).
      graphics::IGraphicsDevice* gd = instance->graphics_device();
      CHECK(gd != nullptr && std::string(gd->info().name) == "Arm Mali-G610" && gd->info().accelerated);
      CHECK(rig.board.lines.attached(FakeMaliCsfBoard::kJobIrq) == 1);
      CHECK(rig.board.mcu.boots == 1);
      // Suspend and resume through the host.
      CHECK(host.suspend_all() == 1);
      CHECK(std::string(instance->status()) == "suspended");
      CHECK(rig.board.resources.enable_count(rig.board.device(), "core") == 0);
      CHECK(host.resume_all() == 1);
      CHECK(host.count() == 1 && std::string(host.instance(0)->status()).rfind("running (resumed): Mali-G610", 0) == 0);
    }
    host.stop_all();
    CHECK(host.count() == 0);
  }
  CHECK(released(rig.board));
  CHECK(rig.board.violations().empty());
}

void test_start_failures() {
  driver::DriverRegistry registry;
  register_mali_csf(registry);
  {
    Rig rig;
    driver::DriverHost host(registry, rig.services(false));
    const driver::DriverHost::Started started = host.start_platform_devices(rig.board.bus);
    CHECK(started.matched == 1 && started.started == 0 && host.count() == 0);
    CHECK(released(rig.board));
  }
  {
    // The status text of the instance that did not start (made as the host makes it).
    Rig rig;
    driver::DriverServices services = rig.services(false);
    driver::DriverBindContext context;
    context.services = services;
    context.platform_device = &rig.board.device();
    const driver::DriverRegistry::Match match = registry.match_platform(rig.board.device(), 0);
    CHECK(match.description && match.description->create);
    if (match.description && match.description->create) {
      UniquePointer<driver::IDriverInstance> instance = match.description->create(context);
      CHECK(instance && !instance->start());
      if (instance) {
        CHECK(std::string(instance->status()) == "no firmware: arm/mali/arch10.8/mali_csffw.bin");
        CHECK(instance->probe() == nullptr);
      }
      instance = UniquePointer<driver::IDriverInstance>();
      CHECK(released(rig.board));
      // No register window.
      rig.spaces.missing = true;
      context.services = rig.services();
      instance = match.description->create(context);
      CHECK(instance && !instance->start());
      if (instance) CHECK(std::string(instance->status()) == "registers could not be mapped");
      instance = UniquePointer<driver::IDriverInstance>();
      rig.spaces.missing = false;
      // A GPU that does not finish its soft reset.
      rig.board.gpu.reset_never = true;
      instance = match.description->create(context);
      CHECK(instance && !instance->start());
      if (instance) CHECK(std::string(instance->status()) == "soft reset: " + std::string(status_name(Status::Timeout)));
      instance = UniquePointer<driver::IDriverInstance>();
      rig.board.gpu.reset_never = false;
      CHECK(released(rig.board));
      // No context: nothing is made.
      driver::DriverBindContext empty;
      CHECK(!match.description->create(empty));
    }
  }
}

}  // namespace

int main() {
  test_registry_entry();
  test_start_through_host();
  test_start_failures();
  if (failures) {
    printf("MaliCsfRegistrationTest: %d failures\n", failures);
    return 1;
  }
  printf("MaliCsfRegistrationTest: all passed\n");
  return 0;
}
