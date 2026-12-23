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

// The whole Vc4Display unit through the driver registry (docs/Hardware/DriverArchitecture.md 7.2) on FakeVc4DisplayBoard: one instance for the
// top-level node, which finds the HVS, pixel valve, HDMI, VEC, interrupt controller and mailbox nodes itself; the block nodes are not bound; the
// firmware asked through the mailbox; a firmware KMS node taking the display over (the native instance yields); no resource control; a missing HVS
// node; every allocation failed in turn (start() undoes everything); suspend and resume; interrupts refused (polled). Built twice: with real threads
// (tests/HostThreads.cpp) and with the kernel stubs (no threads: the deferred work is pumped).
#include <stdio.h>
#include <string>
#include "FakeVc4DisplayBoard.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegistration.hpp"

using namespace hardware;
using drivertest::BoardChip;
using drivertest::FakeVc4DisplayBoard;

static int g_failures = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
      ++g_failures;                                                    \
    }                                                                  \
  } while (0)

namespace {

bool starts_with(const char* text, const char* prefix) { return std::string(text).rfind(prefix, 0) == 0; }

const char* chip_text(BoardChip c) { return c == BoardChip::Bcm2837 ? "BCM2837" : c == BoardChip::Bcm2711 ? "BCM2711" : "BCM2712"; }

void test_through_host(BoardChip which) {
  printf("-- %s through the registry\n", chip_text(which));
  driver::DriverRegistry registry;
  vc4_display::register_vc4_display(registry);
  CHECK(registry.by_name("vc4-display") && registry.by_name("vc4-firmware-kms"));
  FakeVc4DisplayBoard board(which);
  {
    driver::DriverHost host(registry, board.services());
    const driver::DriverHost::Started started = host.start_platform_devices(board.bus);
    CHECK(started.matched == 1 && started.started == 1);   // the top node only: the block nodes are found by the instance, not bound
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (!instance) return;
    printf("   status: %s\n", instance->status());
    CHECK(starts_with(instance->status(), "running: native"));
    CHECK(std::string(instance->status()).find("no firmware mailbox") == std::string::npos);
    bool notified = false, asked = false;
    for (const std::string& t : board.mailbox->tags) notified |= t == "notify", asked |= t == "max_clock";
    CHECK(notified && asked);
    CHECK(board.mailbox->bad_messages == 0);
    IGraphicsProcessingUnit* display = instance->display();
    CHECK(display != nullptr);
    if (!display) return;
    // No DDC bus from the devicetree yet: the HDMI fallback list, the largest (1080p) shown.
    CHECK(display->width() == 1920 && display->height() == 1080);
    CHECK(display->monitor_source() && display->monitor_source()->connector_count() >= 1);
    const uint32_t pv = which == BoardChip::Bcm2712D0 ? 0 : 2;
    CHECK(board.pv_running(pv));
    display->fill_rect(0, 0, 32, 32, 0xff0000);
    display->present();
    CHECK(host.suspend_all() == 1);
    CHECK(starts_with(instance->status(), "suspended"));
    CHECK(!board.pv_running(pv));
    CHECK(host.resume_all() == 1);
    CHECK(starts_with(instance->status(), "running: resumed"));
    CHECK(board.pv_running(pv));
    host.stop_all();
  }
  CHECK(board.lines.total_attached() == 0);
  CHECK(board.arena.live() == 0);
  CHECK(board.resources.all_off());
  CHECK(board.violations() == 0);
}

UniquePointer<driver::IDriverInstance> make_instance(const driver::DriverRegistry& registry, FakeVc4DisplayBoard& board, uint32_t node) {
  const driver::PlatformDevice* device = board.bus.device(node);
  if (!device) return UniquePointer<driver::IDriverInstance>();
  const driver::DriverRegistry::Match match = registry.match_platform(*device, 0);
  if (!match) return UniquePointer<driver::IDriverInstance>();
  driver::DriverBindContext context;
  context.services = board.services();
  context.services.platform = &board.bus;
  context.platform_device = device;
  context.match_index = match.match_index;
  return match.description->create(context);
}

void test_firmware_kms_node() {
  printf("-- firmware KMS node enabled\n");
  driver::DriverRegistry registry;
  vc4_display::register_vc4_display(registry);
  FakeVc4DisplayBoard::Options options;
  options.firmware_kms = true;
  FakeVc4DisplayBoard board(BoardChip::Bcm2711, options);
  {
    // HDMI0 (FKMS display id 2) answers with a 1080p EDID; HDMI1 (id 7) gives none.
    const std::vector<uint8_t> edid = drivertest::make_edid({drivertest::k1080p60});
    for (uint32_t i = 0; i < 128; ++i) board.mailbox->kms.edid[2][0][i] = edid[i];
  }
  {
    driver::DriverHost host(registry, board.services());
    const driver::DriverHost::Started started = host.start_platform_devices(board.bus);
    CHECK(started.matched == 2 && started.started == 2);
    driver::IDriverInstance* native = nullptr;
    driver::IDriverInstance* firmware = nullptr;
    for (uint32_t i = 0; i < host.count(); ++i) {
      driver::IDriverInstance* instance = host.instance(i);
      printf("   %s: %s\n", instance->name(), instance->status());
      if (std::string(instance->name()).find("firmware") != std::string::npos) firmware = instance;
      else native = instance;
    }
    CHECK(native && std::string(native->status()) == "display left to the firmware (firmware KMS node enabled)");
    CHECK(native && native->display() == nullptr);
    CHECK(firmware && starts_with(firmware->status(), "running: firmware"));
    CHECK(firmware && firmware->display() && firmware->display()->width() == 1920);
    // The native instance touched no display register.
    CHECK(board.hvs->writes().empty());
    for (uint32_t p = 0; p < board.info->pixel_valve_count; ++p) CHECK(board.pv[p]->writes().empty());
    host.stop_all();
  }
  CHECK(board.arena.live() == 0);
}

void test_refusals() {
  printf("-- refusals\n");
  driver::DriverRegistry registry;
  vc4_display::register_vc4_display(registry);
  {
    // No resource control: the outputs cannot be clocked. start() fails, says why, and leaves nothing behind.
    FakeVc4DisplayBoard board(BoardChip::Bcm2711);
    board.with_resources = false;
    UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board, 0);
    CHECK(instance && !instance->start());
    if (instance) printf("   no resources: %s\n", instance->status());
    CHECK(instance && std::string(instance->status()) == "no clock and reset service for the outputs");
    CHECK(instance && instance->display() == nullptr);
    CHECK(board.lines.total_attached() == 0);
    instance = UniquePointer<driver::IDriverInstance>();
    CHECK(board.arena.live() == 0);
  }
  {
    // The HVS clock refused (BCM2712 core clock): the HVS bring-up's own error in the status.
    FakeVc4DisplayBoard board(BoardChip::Bcm2712D0);
    board.resources.fail("clock_enable", "core", driver::ResourceStatus::Failed, false);
    UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board, 0);
    CHECK(instance && !instance->start());
    if (instance) printf("   HVS clock: %s\n", instance->status());
    CHECK(instance && starts_with(instance->status(), "HVS clock failed"));
    instance = UniquePointer<driver::IDriverInstance>();
    CHECK(board.arena.live() == 0 && board.resources.all_off());
  }
  {
    // No mailbox node: the display still runs, and says the firmware was not reached.
    FakeVc4DisplayBoard::Options options;
    options.mailbox = false;
    FakeVc4DisplayBoard board(BoardChip::Bcm2711, options);
    UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board, 0);
    CHECK(instance && instance->start());
    if (instance) printf("   no mailbox: %s\n", instance->status());
    CHECK(instance && std::string(instance->status()).find("no firmware mailbox") != std::string::npos);
    CHECK(board.mailbox->tags.empty());
    instance = UniquePointer<driver::IDriverInstance>();
    CHECK(board.arena.live() == 0);
  }
  {
    // The mailbox does not answer: the receive times out, the display runs without the firmware's numbers.
    FakeVc4DisplayBoard board(BoardChip::Bcm2711);
    board.mailbox->answers = false;
    UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board, 0);
    CHECK(instance && instance->start());
    if (instance) printf("   dead firmware: %s\n", instance->status());
    CHECK(instance && std::string(instance->status()).find("core clock maximum unknown") != std::string::npos);
    instance = UniquePointer<driver::IDriverInstance>();
    CHECK(board.arena.live() == 0);
  }
  {
    // Interrupts refused: polled, and said so.
    FakeVc4DisplayBoard board(BoardChip::Bcm2711);
    board.lines.refuse_attach = true;
    UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board, 0);
    CHECK(instance && instance->start());
    if (instance) printf("   polled: %s\n", instance->status());
    CHECK(instance && std::string(instance->status()).find(", polled") != std::string::npos);
    CHECK(instance && instance->display() && instance->display()->width() == 1920);
  }
  {
    // The firmware KMS instance without a mailbox: refused.
    FakeVc4DisplayBoard::Options options;
    options.firmware_kms = true;
    options.mailbox = false;
    FakeVc4DisplayBoard board(BoardChip::Bcm2711, options);
    for (uint32_t i = 0; i < board.bus.device_count(); ++i) {
      if (!board.bus.device(i)->is_compatible("raspberrypi,rpi-firmware-kms-2711")) continue;
      UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board, i);
      CHECK(instance && !instance->start());
      CHECK(instance && std::string(instance->status()) == "no firmware mailbox");
    }
    CHECK(board.arena.live() == 0);
  }
  {
    // Cygnus: a VC4 without display outputs.
    FakeVc4DisplayBoard::Options options;
    options.top_node = false;
    FakeVc4DisplayBoard board(BoardChip::Bcm2837, options);
    board.bus.add(drivertest::FakePlatformBus::make("gpu", "brcm,cygnus-vc4"));
    UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board, board.bus.device_count() - 1);
    CHECK(instance && !instance->start());
    CHECK(instance && std::string(instance->status()).find("Cygnus") != std::string::npos);
  }
}

void test_allocation_failures(BoardChip which) {
  printf("-- allocation failures %s\n", chip_text(which));
  driver::DriverRegistry registry;
  vc4_display::register_vc4_display(registry);
  uint32_t succeeded_at = 0;
  for (uint32_t n = 0; n < 300 && !succeeded_at; ++n) {
    FakeVc4DisplayBoard board(which);
    {
      UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board, 0);
      if (!instance) continue;
      board.arena.fail_after(n);
      const bool started = instance->start();
      board.arena.clear_failures();
      if (started && instance->display() && instance->display()->width() == 1920) succeeded_at = n + 1;
      if (!started) {
        CHECK(instance->display() == nullptr);
        CHECK(board.lines.total_attached() == 0);
        CHECK(board.resources.all_off());
        // The same instance starts once memory is there again.
        CHECK(instance->start() && instance->display());
      }
    }
    CHECK(board.arena.live() == 0);
    CHECK(board.lines.total_attached() == 0);
    CHECK(board.resources.all_off());
  }
  CHECK(succeeded_at != 0);
  printf("   %u allocations to a running display\n", succeeded_at - 1);
}

}  // namespace

int main() {
  test_through_host(BoardChip::Bcm2711);
  test_through_host(BoardChip::Bcm2712D0);
  test_through_host(BoardChip::Bcm2837);
  test_firmware_kms_node();
  test_refusals();
  test_allocation_failures(BoardChip::Bcm2711);
  test_allocation_failures(BoardChip::Bcm2712D0);
  if (g_failures) {
    printf("Vc4DisplayRegistrationTest: %d failures\n", g_failures);
    return 1;
  }
  printf("Vc4DisplayRegistrationTest: all passed\n");
  return 0;
}
