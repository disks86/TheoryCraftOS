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

// The native backend (NativeOutputs) and the display device over it on FakeVc4DisplayBoard, with real threads (tests/HostThreads.cpp): bring-up on
// BCM2837, BCM2711 and BCM2712, the first monitor shown from its EDID, the display list holding the framebuffer, a vblank finishing the flip, hotplug
// through the always-on interrupt controller, interrupts refused (polled), suspend and resume, every allocation failed in turn and the HVS clock
// refused (nothing left attached or allocated), and a stress run with vblanks, hotplug and present() from several threads at once.
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>
#include "FakeVc4DisplayBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayNative.hpp"

using namespace hardware::vc4_display;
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

// Advances the clock and presents until `done` holds (the deferred half may run on its own thread), at most about a second of real time.
template <class Done>
bool settle(FakeVc4DisplayBoard& board, Vc4DisplayDevice& device, uint64_t step_us, Done done) {
  for (int i = 0; i < 500; ++i) {
    if (done()) return true;
    board.time.advance(step_us);
    device.present();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return done();
}

const char* chip_text(BoardChip c) { return c == BoardChip::Bcm2837 ? "BCM2837" : c == BoardChip::Bcm2711 ? "BCM2711" : "BCM2712"; }

// The pixel valve that feeds HDMI0 on each chip (section 4).
uint32_t hdmi0_valve(BoardChip c) { return c == BoardChip::Bcm2712D0 ? 0 : 2; }

struct Stack {
  FakeVc4DisplayBoard& board;
  drivertest::FakeVc4DisplayDdc ddc0, ddc1;
  UniquePointer<NativeOutputs> backend;
  UniquePointer<Vc4DisplayDevice> device;
  explicit Stack(FakeVc4DisplayBoard& b) : board(b) {
    ddc0.edid = drivertest::make_edid({drivertest::k1080p60, drivertest::k720p60}, true);
    ddc1.edid = drivertest::make_edid({drivertest::k720p60});
  }
  NativeStatus start() {
    backend = UniquePointer<NativeOutputs>::make(board.arena, board.native_setup(&ddc0, board.hdmi[1] ? &ddc1 : nullptr));
    if (!backend) return NativeStatus::OutOfMemory;
    return backend->start();
  }
  bool show() {
    device = UniquePointer<Vc4DisplayDevice>::make(board.arena, board.arena, *backend, board.time, "vc4");
    return device && device->initialize();
  }
  void stop() {
    device = UniquePointer<Vc4DisplayDevice>();
    backend = UniquePointer<NativeOutputs>();
  }
};

void test_bring_up(BoardChip which) {
  printf("-- bring-up %s\n", chip_text(which));
  FakeVc4DisplayBoard board(which);
  {
    Stack s(board);
    const NativeStatus status = s.start();
    CHECK(status == NativeStatus::Ok);
    if (status != NativeStatus::Ok) {
      printf("   start: %s (%s)\n", native_status_name(status), s.backend ? s.backend->last_error() : "");
      return;
    }
    CHECK(s.backend->output_count() >= 1);
    CHECK(s.backend->output_type(0) == hardware::ConnectorType::Hdmi);
    // No mailbox in this setup: the core clock maximum is unknown (the registration test has the firmware).
    CHECK(s.backend->firmware_max_core_hz() == 0);
    if (which == BoardChip::Bcm2837) CHECK(s.backend->attached_lines() == 0 && s.backend->polled_lines() != 0);   // GEN4: not GIC lines
    else CHECK(s.backend->attached_lines() != 0 && s.backend->polled_lines() == 0);
    CHECK(s.show());
    if (!s.device) return;
    if (s.device->last_error() != DeviceError::None) printf("   device: %s / %s\n", device_error_name(s.device->last_error()), s.device->backend_error());
    CHECK(s.device->active_outputs() == 1 && s.device->width() == 1920 && s.device->height() == 1080);
    const uint32_t pv = hdmi0_valve(which);
    CHECK(board.pv_running(pv));
    // The plane entry holds the framebuffer's bus address (low 32 bits on GEN4/GEN5; GEN6 splits it, so the low word is still there).
    CHECK(board.dlist_holds(static_cast<uint32_t>(s.device->framebuffer_bus_address())));
    CHECK(board.dlist_holds(static_cast<uint32_t>(s.device->framebuffer_bus_address())) || which == BoardChip::Bcm2712D0);
    // A vblank: the deferred half runs (thread or pump) and the flip is done.
    board.vblank(pv);
    s.device->present();
    board.time.advance(kHousekeepingIntervalUs);
    s.device->present();
    // A mode change to 720p and back.
    CHECK(s.device->set_display_mode(0, 1280, 720));
    CHECK(s.device->width() == 1280 && board.pv_running(pv));
    board.vblank(pv);
    CHECK(s.device->set_mode(0) && s.device->width() == 1920);
    // Hotplug (BCM2711/2712 through aon_intr; BCM2837 by the connector poll, and its DDC probe must fail too): unplugged, the output goes off.
    const uint64_t step = which == BoardChip::Bcm2837 ? kConnectorPollUs : kHousekeepingIntervalUs;
    board.hotplug(0, false);
    s.ddc0.present = false;
    CHECK(settle(board, *s.device, step, [&] { return !s.device->output_active(0); }));
    // The other connected output (HDMI1, or the composite output that shares the BCM2835's pixel valve 2) is shown instead.
    CHECK(s.device->active_outputs() == 1 && s.device->primary_output() != 0);
    if (which != BoardChip::Bcm2837) CHECK(!board.pv_running(pv));
    // Plugged in again: the connector says so; what is shown stays until the desktop asks for it (as a new monitor is not added by itself).
    board.hotplug(0, true);
    s.ddc0.present = true;
    hardware::ConnectorInfo info;
    CHECK(settle(board, *s.device, step, [&] { return s.device->connector_info(0, &info) && info.connected; }));
    CHECK(info.preferred_width == 1920);
    CHECK(s.device->set_display_mode(0, 1920, 1080));
    CHECK(s.device->output_active(0) && s.device->active_outputs() == 1 && board.pv_running(pv));
    // Suspend: everything off; resume: the picture again.
    CHECK(s.device->suspend());
    CHECK(!board.pv_running(pv));
    CHECK(s.device->resume());
    CHECK(board.pv_running(pv));
    s.stop();
    CHECK(board.pv_off(pv));
  }
  CHECK(board.lines.total_attached() == 0);
  CHECK(board.arena.live() == 0);
  CHECK(board.resources.all_off());
  if (board.violations()) {
    printf("   %llu model violations\n", static_cast<unsigned long long>(board.violations()));
    CHECK(board.violations() == 0);
  }
}

void test_polled() {
  printf("-- interrupts refused (polled)\n");
  FakeVc4DisplayBoard board(BoardChip::Bcm2711);
  board.lines.refuse_attach = true;
  Stack s(board);
  CHECK(s.start() == NativeStatus::Ok);
  CHECK(s.backend->attached_lines() == 0 && s.backend->polled_lines() != 0);
  CHECK(s.show() && s.device->active_outputs() == 1);
  // The unplug is seen by the periodic poll alone (the controller's status bit, no line).
  board.hotplug(0, false);
  CHECK(settle(board, *s.device, kHousekeepingIntervalUs, [&] { return !board.pv_running(2); }));
  CHECK(!s.device->output_active(0));
  s.stop();
  CHECK(board.arena.live() == 0);
}

void test_hvs_clock_refused() {
  printf("-- HVS clock refused\n");
  FakeVc4DisplayBoard board(BoardChip::Bcm2712D0);
  board.resources.fail("clock_enable", "core", hardware::driver::ResourceStatus::Failed);
  Stack s(board);
  CHECK(s.start() == NativeStatus::HvsClock);
  CHECK(board.lines.total_attached() == 0);
  s.stop();
  CHECK(board.arena.live() == 0 && board.resources.all_off());
}

void test_no_resources() {
  printf("-- no resource control\n");
  FakeVc4DisplayBoard board(BoardChip::Bcm2711);
  NativeSetup setup = board.native_setup();
  setup.resources = nullptr;
  NativeOutputs backend(setup);
  CHECK(backend.start() == NativeStatus::NoResources);
  CHECK(board.lines.total_attached() == 0);
}

void test_allocation_failures(BoardChip which) {
  printf("-- allocation failures %s\n", chip_text(which));
  uint32_t succeeded_at = 0;
  for (uint32_t n = 0; n < 200 && !succeeded_at; ++n) {
    FakeVc4DisplayBoard board(which);
    {
      Stack s(board);
      board.arena.fail_after(n);
      const NativeStatus status = s.start();
      const bool shown = status == NativeStatus::Ok && s.show();
      board.arena.clear_failures();
      if (status == NativeStatus::Ok && shown && s.device->active_outputs() == 1) succeeded_at = n + 1;
      if (status != NativeStatus::Ok) CHECK(board.lines.total_attached() == 0);
      s.stop();
    }
    CHECK(board.arena.live() == 0);
    CHECK(board.lines.total_attached() == 0);
    CHECK(board.resources.all_off());
  }
  CHECK(succeeded_at != 0);
}

void test_stress() {
  printf("-- threads\n");
  FakeVc4DisplayBoard board(BoardChip::Bcm2711);
  Stack s(board);
  CHECK(s.start() == NativeStatus::Ok);
  CHECK(s.show());
  if (!s.device || s.device->active_outputs() == 0) return;
  std::atomic<bool> done{false};
  std::thread vblanks([&] {
    while (!done.load()) {
      board.vblank(2);
      board.vblank(4);
      std::this_thread::yield();
    }
  });
  std::thread plugs([&] {
    for (int i = 0; i < 40; ++i) {
      board.hotplug(1, (i & 1) != 0);
      std::this_thread::yield();
    }
  });
  std::thread presenter([&] {
    for (int i = 0; i < 400; ++i) {
      s.device->fill_rect(0, 0, 64, 4, static_cast<uint32_t>(i));
      s.device->present();
      board.time.advance(kHousekeepingIntervalUs / 4);
    }
  });
  for (int i = 0; i < 20; ++i) {
    (void)s.device->set_display_mode(0, (i & 1) ? 1280 : 1920, (i & 1) ? 720 : 1080);
    (void)s.device->refresh_connectors();
  }
  plugs.join();
  presenter.join();
  done.store(true);
  vblanks.join();
  CHECK(s.device->active_outputs() >= 1);
  s.stop();
  CHECK(board.lines.total_attached() == 0);
  CHECK(board.arena.live() == 0);
}

}  // namespace

int main() {
  test_bring_up(BoardChip::Bcm2711);
  test_bring_up(BoardChip::Bcm2712D0);
  test_bring_up(BoardChip::Bcm2837);
  test_polled();
  test_hvs_clock_refused();
  test_no_resources();
  test_allocation_failures(BoardChip::Bcm2711);
  test_stress();
  if (g_failures) {
    printf("Vc4DisplayNativeTest: %d failures\n", g_failures);
    return 1;
  }
  printf("Vc4DisplayNativeTest: all passed\n");
  return 0;
}
