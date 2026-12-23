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
// The display upper interface (Svga.md 12; DriverArchitecture.md 4.2) on each back end against the device model: the preferred mode shown at
// initialize(), drawing that reaches the model's screens through present() (UPDATE on the legacy unit, GMRFB blits to screen objects, the CPU upload to
// screen targets), mode changes, connectors and their refresh, a multi-screen layout placed exactly, layouts refused before anything changes, a
// device step failing with the previous layout put back, shutdown leaving nothing on the device.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDisplay.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;
using hardware::ConnectorInfo;
using hardware::DisplayMode;
using hardware::MonitorMode;
using hardware::ScanoutPlacement;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t vram_word(const FakeVmwSvgaDevice& d, uint64_t offset) {
  uint32_t v = 0;
  memcpy(&v, d.vram.data() + offset, 4);
  return v;
}

struct FailingSink final : IVmwSvgaCommandSink {
  explicit FailingSink(IVmwSvgaCommandSink& s) : inner(s) {}
  bool submit_commands(ConstByteView commands) override {
    if (fail_at-- == 0) return false;
    return inner.submit_commands(commands);
  }
  IVmwSvgaCommandSink& inner;
  int fail_at = -1;
};

DeviceConfig legacy_config() {
  DeviceConfig c;
  c.capabilities = reg::kCapExtendedFifo | reg::kCapIrqmask | reg::kCapTraces | reg::kCapPitchlock;
  return c;
}

void test_legacy() {
  FifoRig rig(legacy_config());
  CHECK(rig.bring_up());
  VmwSvgaLegacyDisplay legacy(rig.registers, &rig.fifo, &rig.sink, rig.info, 0);
  VmwSvgaDisplayParts parts;
  parts.info = &rig.info;
  parts.registers = &rig.registers;
  parts.vram = ByteView(rig.device.vram.data(), rig.device.vram.size());
  parts.legacy = &legacy;
  VmwSvgaDisplay display(rig.arena, parts);
  CHECK(display.initialize());
  CHECK(display.initialize());   // idempotent
  // 7.1 step 4: max(1024, 1280) x max(768, 800).
  CHECK(display.width() == 1280 && display.height() == 800 && rig.device.reg_value(reg::kRegWidth) == 1280);
  CHECK(rig.device.reg_value(reg::kRegPitchlock) == 5120);
  CHECK(display.mode_count() > 3);
  DisplayMode m;
  CHECK(display.mode_info(0, &m) && m.width == 1280 && m.height == 800 && display.current_mode() == 0);
  CHECK(!display.mode_info(display.mode_count(), &m));

  // Drawing lands in VRAM at once; present() reports the rectangle with UPDATE.
  const size_t updates = executed_with(rig.device, cmd::kUpdate).size();
  display.fill_rect(10, 20, 4, 2, 0x00112233);
  display.present();
  CHECK(vram_word(rig.device, 21 * 5120 + 12 * 4) == 0x00112233);
  const auto u = executed_with(rig.device, cmd::kUpdate);
  CHECK(u.size() == updates + 1 && u.back() == std::vector<uint32_t>({cmd::kUpdate, 10, 20, 4, 2}));
  display.present();   // nothing new
  CHECK(executed_with(rig.device, cmd::kUpdate).size() == updates + 1);

  // A mode change.
  uint32_t idx_1024 = 0;
  for (uint32_t i = 0; i < display.mode_count(); ++i)
    if (display.mode_info(i, &m) && m.width == 1024 && m.height == 768) idx_1024 = i;
  CHECK(idx_1024 != 0 && display.set_mode(idx_1024) && display.width() == 1024 && display.current_mode() == idx_1024);
  CHECK(rig.device.reg_value(reg::kRegWidth) == 1024 && rig.device.reg_value(reg::kRegPitchlock) == 4096);
  CHECK(!display.set_mode(display.mode_count()));

  // Connectors: one unit, "Virtual-1", connected, no EDID.
  CHECK(display.connector_count() == 1 && !display.supports_multiple_displays());
  ConnectorInfo ci;
  CHECK(display.connector_info(0, &ci) && ci.connected && std::string(ci.name) == "Virtual-1" && ci.type == hardware::ConnectorType::Virtual);
  CHECK(ci.preferred_width == 1280 && ci.preferred_height == 800);
  CHECK(!display.connector_info(1, &ci));
  uint8_t edid[128];
  CHECK(display.read_edid(0, ByteView(edid, sizeof(edid))) == 0);
  MonitorMode modes[8];
  CHECK(display.device_modes(0, modes, 8) == 8 && modes[0].preferred);
  CHECK(display.device_modes(1, modes, 8) == 0);
  CHECK(display.mode_available(0, 800, 600) && !display.mode_available(0, 9000, 600) && !display.mode_available(1, 800, 600));
  // VRAM 16 MiB: 2048 x 2048 x 4 = 16 MiB is not below it.
  CHECK(!display.mode_available(0, 2048, 2048) && display.mode_available(0, 2048, 2047));
  CHECK(!display.refresh_connectors());
  rig.device.reg_ref(reg::kRegNumDisplays) = 0;
  CHECK(display.refresh_connectors() && display.connector_info(0, &ci) && ci.connected);   // unit 0 stays connected at 0

  // set_display_mode and apply_layout on the one unit; refusals change nothing.
  CHECK(display.set_display_mode(0, 800, 600) && display.width() == 800);
  CHECK(!display.set_display_mode(1, 800, 600) && !display.set_display_mode(0, 9000, 600) && display.width() == 800);
  ScanoutPlacement p{0, 0, 0, 640, 480};
  CHECK(display.apply_layout(&p, 1, 640, 480) && display.width() == 640);
  ScanoutPlacement two[2] = {{0, 0, 0, 640, 480}, {1, 640, 0, 640, 480}};
  CHECK(!display.apply_layout(two, 2, 1280, 480) && display.width() == 640);
  ScanoutPlacement outside{0, 100, 0, 640, 480};
  CHECK(!display.apply_layout(&outside, 1, 640, 480));
  CHECK(!display.apply_layout(nullptr, 0, 640, 480));
  CHECK(display.present_errors() == 0 && rig.device.object_errors.empty());

  // restore_layout() after a reset shows the layout again.
  CHECK(display.restore_layout() && display.width() == 640);
  display.shutdown();
  CHECK(!display.shown() && display.width() == 0);
  CHECK(!display.restore_layout());
}

void test_screen_objects() {
  DeviceConfig c;
  c.num_displays = 2;
  FifoRig rig(c);
  CHECK(rig.bring_up());
  CHECK(rig.info.backend == DisplayBackend::ScreenObjects);
  VmwSvgaScreenObjects so(rig.sink, rig.fences);
  CHECK(so.start(rig.info) == ScreenStatus::Ok);
  VmwSvgaDisplayParts parts;
  parts.info = &rig.info;
  parts.registers = &rig.registers;
  parts.vram = ByteView(rig.device.vram.data(), rig.device.vram.size());
  parts.screen_objects = &so;
  VmwSvgaDisplay display(rig.arena, parts);
  // Missing back end: refused.
  VmwSvgaDisplayParts wrong = parts;
  wrong.screen_objects = nullptr;
  VmwSvgaDisplay broken(rig.arena, wrong);
  CHECK(!broken.initialize());

  CHECK(display.initialize() && display.width() == 1280);
  CHECK(rig.device.screens.size() == 1 && rig.device.screens[0].width == 1280 && rig.device.gmrfb.defined && rig.device.gmrfb.offset == 0);
  // The backing store follows the picture, page-aligned.
  CHECK(rig.device.screens[0].backing_offset == 1280u * 800 * 4);
  display.put_pixel(7, 9, 0x00ABCDEF);
  display.present();
  CHECK(rig.device.screens[0].image[9 * 1280 + 7] == 0x00ABCDEF);

  // Two screens side by side, the second one lower.
  CHECK(display.connector_count() == 8 && display.supports_multiple_displays());
  ConnectorInfo ci;
  CHECK(display.connector_info(1, &ci) && ci.connected && std::string(ci.name) == "Virtual-2" && ci.preferred_width == 0);
  CHECK(display.connector_info(2, &ci) && !ci.connected);
  ScanoutPlacement two[2] = {{0, 0, 0, 640, 480}, {1, 640, 100, 320, 200}};
  CHECK(display.apply_layout(two, 2, 960, 480));
  CHECK(display.width() == 960 && display.height() == 480);
  CHECK(rig.device.screens.size() == 2 && rig.device.screens[1].x == 640 && rig.device.screens[1].y == 100 && rig.device.screens[1].width == 320);
  CHECK(display.screen(1).active && display.screen(1).x == 640);
  display.fill_rect(630, 150, 20, 1, 0x00FF0000);   // across both screens
  display.present();
  CHECK(rig.device.screens[0].image[150 * 640 + 635] == 0x00FF0000);
  CHECK(rig.device.screens[1].image[50 * 320 + 5] == 0x00FF0000);
  CHECK(rig.device.screens[1].image[50 * 320 + 10] == 0);
  CHECK(display.present_errors() == 0);

  // A layout that does not fit VRAM (picture + backing stores) or the limits: refused, nothing changes.
  const size_t sent = rig.device.executed.size();
  ScanoutPlacement big[2] = {{0, 0, 0, 2048, 1024}, {1, 0, 1024, 2048, 1000}};
  CHECK(!display.apply_layout(big, 2, 2048, 2024));
  ScanoutPlacement dup[2] = {{1, 0, 0, 640, 480}, {1, 640, 0, 320, 480}};
  CHECK(!display.apply_layout(dup, 2, 960, 480));
  ScanoutPlacement bad_unit{8, 0, 0, 640, 480};
  CHECK(!display.apply_layout(&bad_unit, 1, 640, 480));
  CHECK(rig.device.executed.size() == sent && display.width() == 960 && rig.device.screens.size() == 2);

  // The device stops consuming: the destroy's sync times out, so VRAM is not reused and the mode change fails; the previous layout is queued again.
  rig.device.stalled = true;
  CHECK(!display.set_display_mode(0, 800, 600));
  rig.device.stalled = false;
  rig.device.process();
  CHECK(display.shown() && display.width() == 960 && rig.device.screens.size() == 2 && rig.device.screens[1].width == 320);
  CHECK(display.set_display_mode(0, 800, 600) && display.width() == 800 && rig.device.screens.size() == 1);
  display.shutdown();
  CHECK(rig.device.screens.empty() && so.defined_count() == 0);
  CHECK(rig.device.object_errors.empty());
}

struct TargetRig : CbRig {
  explicit TargetRig(const DeviceConfig& c) : CbRig(c), mobs(arena, cbs, fences), surfaces(arena, cbs, fences, mobs), failing(cbs),
                                              targets(failing, fences, surfaces) {}
  ~TargetRig() {
    surfaces.forget_all();
    mobs.release_all();
  }
  bool up() {
    return bring_up() && mobs.start(info) == MobLifeStatus::Ok && mobs.setup_otables() == MobLifeStatus::Ok &&
           surfaces.start(info) == SurfaceOpStatus::Ok && targets.start(info) == TargetStatus::Ok;
  }
  VmwSvgaMobs mobs;
  VmwSvgaGbSurfaces surfaces;
  FailingSink failing;
  VmwSvgaScreenTargets targets;
};

void test_screen_targets() {
  DeviceConfig c = svga3_gb_config();
  c.num_displays = 2;
  c.st_max_width = 2048;
  c.st_max_height = 2048;
  TargetRig rig(c);
  CHECK(rig.up());
  VmwSvgaDisplayParts parts;
  parts.info = &rig.info;
  parts.registers = &rig.registers;
  parts.screen_targets = &rig.targets;
  VmwSvgaDisplay display(rig.arena, parts);
  CHECK(display.initialize() && display.width() == 1280 && display.height() == 800);
  CHECK(rig.device.targets.size() == 1 && rig.device.targets[0].width == 1280);
  display.put_pixel(100, 200, 0x00C0FFEE);
  display.present();
  CHECK(rig.device.targets[0].image[200 * 1280 + 100] == 0x00C0FFEE);
  // The mode list stays within SCREENTARGET_MAX.
  DisplayMode m;
  for (uint32_t i = 0; i < display.mode_count(); ++i) CHECK(display.mode_info(i, &m) && m.width <= 2048 && m.height <= 2048);

  ScanoutPlacement two[2] = {{0, 0, 0, 800, 600}, {1, 800, 0, 400, 300}};
  CHECK(display.apply_layout(two, 2, 1200, 600));
  CHECK(rig.device.targets.size() == 2 && rig.device.targets[1].x == 800 && rig.device.targets[1].width == 400);
  CHECK(rig.surfaces.live() == 2);
  display.fill_rect(790, 10, 20, 2, 0x00010203);
  display.present();
  CHECK(rig.device.targets[0].image[11 * 800 + 799] == 0x00010203 && rig.device.targets[1].image[10 * 400 + 9] == 0x00010203);
  CHECK(rig.device.targets[1].image[10 * 400 + 10] == 0);
  CHECK(display.picture().size() == 1200u * 600 * 4);

  // The second target's creation fails: the previous layout comes back.
  rig.failing.fail_at = 5;   // through the targets' sink: destroy 0, destroy 1, define 0, bind 0, define 1, then the bind of target 1 fails
  ScanoutPlacement other[2] = {{0, 0, 0, 640, 480}, {1, 640, 0, 640, 480}};
  CHECK(!display.apply_layout(other, 2, 1280, 480));
  rig.failing.fail_at = -1;
  CHECK(display.shown() && display.width() == 1200 && rig.device.targets.size() == 2 && rig.device.targets[1].width == 400);
  CHECK(rig.surfaces.live() == 2);

  display.shutdown();
  CHECK(rig.device.targets.empty() && rig.surfaces.live() == 0 && display.picture().empty());
  (void)rig.mobs.reclaim();
  CHECK(rig.device.object_errors.empty());
  CHECK(display.present_errors() == 0);
}

}  // namespace

int main() {
  test_legacy();
  test_screen_objects();
  test_screen_targets();
  if (g_failed) {
    printf("VmwSvgaDisplayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VmwSvgaDisplayTest: all passed\n");
  return 0;
}
