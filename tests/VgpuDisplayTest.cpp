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

// The display layer of the virtio-gpu unit (VgpuDisplay, VgpuCursor) against tests/FakeVgpuDevice.hpp, with no thread and no interrupt
// line (tests/KernelStubs.cpp: the completion work is pumped from the wait loops):
//  - bring-up: the preferred mode, CREATE_2D and ATTACH_BACKING queued back to back, the scanout set, the picture presented;
//  - drawing and present() of the damaged rectangle (pixels reach the host copy at the right place);
//  - a mode change and a two-monitor layout: the new resource is shown before the old one is unreferenced, no UNREF ever finds its
//    resource on a scanout, a scanout left out is disabled with the all-zero SET_SCANOUT, refused layouts send nothing;
//  - connectors (names, EDID, mode lists) and a display change seen through refresh_connectors();
//  - the cursor: fenced transfer before UPDATE_CURSOR, signed positions, MOVE_CURSOR with the resource ID, hiding;
//  - suspend and resume (the same resource IDs re-created, the picture and the cursor back), a suspend that fails because a queue does not
//    drain, shutdown, a render-only device, memory running out at every allocation, a device that stops answering.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fake = FakeVgpuDevice;

struct Rig {
  DmaArena memory;
  Fake fake{memory};
  FakeDriverTime time;
  FakeInterruptLines lines;
  VgpuMmioTransport mmio{fake.mmio()};
  VgpuDevice device{mmio, settings()};
  VgpuDevice::Settings settings() {
    VgpuDevice::Settings s;
    s.allocator = &memory;
    s.time = &time;
    s.interrupts = &lines;
    return s;
  }
  bool start() { return mmio.probe() == VgpuMmioTransport::Probe::Ok && device.start(); }
};

bool clean(Fake& fake) {
  const std::vector<std::string> v = fake.violations();
  for (const std::string& s : v) printf("  device model: %s\n", s.c_str());
  return v.empty() && fake.unrefs_while_shown() == 0;
}

uint32_t le32(const std::vector<uint8_t>& b, size_t o) {
  uint32_t v = 0;
  memcpy(&v, &b[o], 4);
  return v;
}

int index_of(const std::vector<uint32_t>& types, uint32_t type, int from = 0) {
  for (size_t i = static_cast<size_t>(from); i < types.size(); ++i)
    if (types[i] == type) return static_cast<int>(i);
  return -1;
}

void test_bring_up_and_present() {
  Rig rig;
  CHECK(rig.start());
  VgpuDisplay display(rig.device, rig.memory);
  const size_t before = rig.fake.commands().size();
  CHECK(display.initialize());
  CHECK(display.initialize());   // idempotent
  CHECK(display.width() == 1280 && display.height() == 800);   // the model's preferred size, no EDID: the standard modes plus that one
  CHECK(display.mode_count() > 1 && display.current_mode() == 0);
  DisplayMode first;
  CHECK(display.mode_info(0, &first) && first.width == 1280 && first.height == 800);
  CHECK(!display.mode_info(display.mode_count(), &first));
  const uint32_t id = display.framebuffer_resource();
  CHECK(id != 0);
  // CREATE_2D and ATTACH_BACKING back to back, both fenced; then SET_SCANOUT, TRANSFER and FLUSH of the whole picture.
  const std::vector<Fake::Command> commands = rig.fake.commands();
  std::vector<uint32_t> types;
  for (size_t i = before; i < commands.size(); ++i) types.push_back(commands[i].type);
  const int create = index_of(types, wire::kCmdResourceCreate2d);
  CHECK(create >= 0 && types[create + 1] == wire::kCmdResourceAttachBacking);
  CHECK((commands[before + create].flags & 1) && (commands[before + create + 1].flags & 1));
  CHECK(commands[before + create + 1].fence == commands[before + create].fence + 1);
  const int scan = index_of(types, wire::kCmdSetScanout, create);
  const int transfer = index_of(types, wire::kCmdTransferToHost2d, scan);
  CHECK(scan > create && transfer > scan && index_of(types, wire::kCmdResourceFlush, transfer) > transfer);
  CHECK(rig.fake.scanout_resource(0) == id);
  CHECK(rig.fake.scanout_rect(0) == std::vector<uint32_t>({0, 0, 1280, 800}));
  const auto res = rig.fake.resources();
  CHECK(res.count(id) && res.at(id).format == wire::kFormatB8g8r8x8Unorm && res.at(id).width == 1280 && res.at(id).backing.size() == 1);
  // Draw, then present only the damage.
  display.fill_rect(100, 200, 10, 5, 0x00123456);
  const size_t flushes = rig.fake.flushes().size();
  display.present();
  const auto f = rig.fake.flushes();
  CHECK(f.size() == flushes + 1 && f.back().x == 100 && f.back().y == 200 && f.back().w == 10 && f.back().h == 5);
  CHECK(rig.fake.host_pixel(id, 105, 202) == 0x00123456u);   // B8G8R8X8 in memory: the 0x00RRGGBB value as a little-endian word
  CHECK(rig.fake.host_pixel(id, 99, 202) == 0);
  // The transfer of that rectangle starts at y * pitch + x * 4.
  const auto transfers = rig.fake.raw(wire::kCmdTransferToHost2d);
  uint64_t offset = 0;
  memcpy(&offset, &transfers.back()[0x28], 8);
  CHECK(offset == 200ull * 1280 * 4 + 100 * 4);
  display.present();   // nothing new: nothing sent
  CHECK(rig.fake.flushes().size() == flushes + 1);
  CHECK(display.present_errors() == 0);
  CHECK(display.monitor_source() == &display);
  CHECK(clean(rig.fake));
  display.shutdown();
  CHECK(rig.fake.resources().empty() && rig.fake.scanout_resource(0) == 0);
  CHECK(display.width() == 0 && display.framebuffer_resource() == 0);
  rig.device.stop();
  display.device_reset();
  CHECK(clean(rig.fake));
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_mode_change_and_layout() {
  Rig rig;
  rig.fake.num_scanouts = 2;
  rig.fake.scanouts[1].enabled = true;
  rig.fake.scanouts[1].width = 1024;
  rig.fake.scanouts[1].height = 768;
  CHECK(rig.start());
  VgpuDisplay display(rig.device, rig.memory);
  CHECK(display.initialize());
  CHECK(display.supports_multiple_displays() && display.connector_count() == 2);
  const uint32_t first = display.framebuffer_resource();
  // A mode change: a new resource shown, the old one gone, never unreferenced while shown.
  uint32_t target = 0;
  for (uint32_t i = 0; i < display.mode_count(); ++i) {
    DisplayMode m;
    CHECK(display.mode_info(i, &m));
    if (m.width == 800 && m.height == 600) target = i;
  }
  CHECK(target != 0 && display.set_mode(target));
  const uint32_t second = display.framebuffer_resource();
  CHECK(second != first && second > first);   // IDs never reused
  CHECK(display.width() == 800 && rig.fake.scanout_resource(0) == second);
  CHECK(rig.fake.resources().count(first) == 0 && rig.fake.resources().size() == 1);
  CHECK(display.current_mode() == target);
  // Two monitors side by side on one 2304x800 picture.
  const ScanoutPlacement both[] = {{0, 0, 0, 1280, 800}, {1, 1280, 0, 1024, 768}};
  CHECK(display.apply_layout(both, 2, 2304, 800));
  const uint32_t third = display.framebuffer_resource();
  CHECK(rig.fake.scanout_resource(0) == third && rig.fake.scanout_resource(1) == third);
  CHECK(rig.fake.scanout_rect(1) == std::vector<uint32_t>({1280, 0, 1024, 768}));
  display.fill_rect(1300, 10, 4, 4, 0x00ABCDEF);
  display.present();
  CHECK(rig.fake.host_pixel(third, 1301, 11) == 0x00ABCDEFu);
  // Back to one monitor: scanout 1 is disabled with SET_SCANOUT whose fields are all 0 but its scanout_id.
  const size_t raw_before = rig.fake.raw(wire::kCmdSetScanout).size();
  const ScanoutPlacement one[] = {{0, 0, 0, 1280, 800}};
  CHECK(display.apply_layout(one, 1, 1280, 800));
  CHECK(rig.fake.scanout_resource(1) == 0);
  const auto scans = rig.fake.raw(wire::kCmdSetScanout);
  bool disabled = false;
  for (size_t i = raw_before; i < scans.size(); ++i) {
    const auto& c = scans[i];
    if (le32(c, 0x28) == 1)
      disabled = le32(c, 0x18) == 0 && le32(c, 0x1C) == 0 && le32(c, 0x20) == 0 && le32(c, 0x24) == 0 && le32(c, 0x2C) == 0;
  }
  CHECK(disabled);
  // Refused layouts: nothing is sent, nothing changes.
  const size_t sent = rig.fake.commands().size();
  const uint32_t shown = display.framebuffer_resource();
  const ScanoutPlacement twice[] = {{0, 0, 0, 640, 480}, {0, 0, 0, 640, 480}};
  CHECK(!display.apply_layout(twice, 2, 1280, 800));
  const ScanoutPlacement outside[] = {{0, 1000, 0, 640, 480}};
  CHECK(!display.apply_layout(outside, 1, 1280, 800));
  const ScanoutPlacement tiny[] = {{0, 0, 0, 8, 8}};
  CHECK(!display.apply_layout(tiny, 1, 1280, 800));
  const ScanoutPlacement missing[] = {{5, 0, 0, 640, 480}};
  CHECK(!display.apply_layout(missing, 1, 1280, 800));
  CHECK(!display.apply_layout(one, 1, 9000, 800));
  CHECK(!display.apply_layout(nullptr, 1, 1280, 800) && !display.apply_layout(one, 0, 1280, 800));
  CHECK(!display.set_mode(display.mode_count()));
  CHECK(!display.set_display_mode(7, 640, 480));
  CHECK(rig.fake.commands().size() == sent && display.framebuffer_resource() == shown);
  // set_display_mode on connector 1 alone.
  CHECK(display.set_display_mode(1, 1024, 768));
  CHECK(rig.fake.scanout_resource(1) == display.framebuffer_resource() && rig.fake.scanout_resource(0) == 0);
  CHECK(clean(rig.fake));
  display.shutdown();
  rig.device.stop();
  display.device_reset();
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_connectors_and_hotplug() {
  Rig rig;
  rig.fake.offered |= Fake::kEdid;
  rig.fake.num_scanouts = 2;
  std::vector<uint8_t> edid(256);
  for (size_t i = 0; i < edid.size(); ++i) edid[i] = static_cast<uint8_t>(i * 7);
  rig.fake.scanouts[0].edid = edid;
  CHECK(rig.start());
  VgpuDisplay display(rig.device, rig.memory);
  CHECK(display.initialize());
  ConnectorInfo info;
  CHECK(display.connector_info(0, &info) && info.connected && info.type == ConnectorType::Virtual);
  CHECK(strcmp(info.name, "Virtual-1") == 0 && info.preferred_width == 1280 && info.preferred_height == 800);
  CHECK(display.connector_info(1, &info) && !info.connected && strcmp(info.name, "Virtual-2") == 0 && info.preferred_width == 0);
  CHECK(!display.connector_info(2, &info));
  uint8_t out[512] = {};
  CHECK(display.read_edid(0, ByteView(out, sizeof(out))) == 256 && memcmp(out, edid.data(), 256) == 0);
  CHECK(display.read_edid(0, ByteView(out, 100)) == 100);
  CHECK(display.read_edid(1, ByteView(out, sizeof(out))) == 0);
  MonitorMode modes[8];
  CHECK(display.device_modes(1, modes, 8) == 8 && modes[0].width == 1024 && modes[0].preferred);   // disconnected: 1024x768 preferred
  CHECK(display.device_modes(0, modes, 8) == 8 && modes[0].width == 1280);
  CHECK(display.device_modes(0, nullptr, 8) == 0 && display.device_modes(9, modes, 8) == 0);
  CHECK(display.mode_available(0, 32, 32) && !display.mode_available(0, 31, 32) && !display.mode_available(3, 640, 480));
  CHECK(!display.refresh_connectors());   // nothing changed
  // The host plugs a second monitor in and resizes the first: EVENT_DISPLAY, found by polling.
  rig.fake.scanouts[0].width = 1600;
  rig.fake.scanouts[0].height = 900;
  rig.fake.scanouts[1].enabled = true;
  rig.fake.scanouts[1].width = 1920;
  rig.fake.scanouts[1].height = 1080;
  const uint32_t edids = rig.fake.count(wire::kCmdGetEdid);
  rig.fake.display_event();
  CHECK(display.refresh_connectors());
  CHECK(!display.refresh_connectors());
  CHECK(rig.fake.events_read() == 0 && rig.fake.events_cleared() == 1);
  CHECK(rig.fake.count(wire::kCmdGetEdid) == edids + 2);   // GET_EDID for every scanout, then GET_DISPLAY_INFO
  CHECK(display.connector_info(1, &info) && info.connected && info.preferred_width == 1920);
  DisplayMode m;
  CHECK(display.mode_info(0, &m) && m.width == 1600 && m.height == 900);   // the primary's list follows the new size
  CHECK(display.width() == 1280);                                          // the picture stays until someone sets a mode
  CHECK(display.current_mode() < display.mode_count());
  CHECK(clean(rig.fake));
  display.shutdown();
  rig.device.stop();
  display.device_reset();
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_cursor() {
  Rig rig;
  CHECK(rig.start());
  VgpuDisplay display(rig.device, rig.memory);
  CHECK(display.initialize());
  std::vector<uint32_t> image(64 * 64);
  for (uint32_t i = 0; i < image.size(); ++i) image[i] = 0x80000000u | i;
  const size_t before = rig.fake.commands().size();
  CHECK(display.set_cursor(ArrayView<const uint32_t>(image.data(), image.size()), 3, 4, 0, -5, -7) == VgpuStatus::Ok);
  Fake::CursorState c = rig.fake.cursor();
  const uint32_t cursor_id = display.cursor().resource();
  CHECK(cursor_id != 0 && cursor_id != display.framebuffer_resource());
  CHECK(c.visible && c.resource == cursor_id && c.x == -5 && c.y == -7 && c.hot_x == 3 && c.hot_y == 4 && c.updates == 1);
  CHECK(c.image.size() == 64 * 64 * 4);
  uint32_t px = 0;
  memcpy(&px, &c.image[(10 * 64 + 20) * 4], 4);
  CHECK(px == (0x80000000u | (10 * 64 + 20)));
  // The resource is 64x64 B8G8R8A8; the transfer was fenced, and answered before UPDATE_CURSOR went out.
  const auto res = rig.fake.resources();
  CHECK(res.count(cursor_id) && res.at(cursor_id).width == 64 && res.at(cursor_id).height == 64 && res.at(cursor_id).format == wire::kFormatB8g8r8a8Unorm);
  const std::vector<Fake::Command> commands = rig.fake.commands();
  int transfer = -1, update = -1;
  for (size_t i = before; i < commands.size(); ++i) {
    if (commands[i].type == wire::kCmdTransferToHost2d && transfer < 0) transfer = static_cast<int>(i);
    if (commands[i].type == wire::kCmdUpdateCursor) update = static_cast<int>(i);
  }
  CHECK(transfer >= 0 && update > transfer && (commands[transfer].flags & 1) && commands[update].queue == 1);
  // Moves carry the resource ID; position in two's complement.
  CHECK(display.move_cursor(0, 100, -1) == VgpuStatus::Ok);
  c = rig.fake.cursor();
  CHECK(c.moves == 1 && c.visible && c.resource == cursor_id && c.x == 100 && c.y == -1);
  const auto moves = rig.fake.raw(wire::kCmdMoveCursor);
  CHECK(moves.size() == 1 && le32(moves[0], 0x28) == cursor_id && le32(moves[0], 0x20) == 0xFFFFFFFFu && moves[0].size() == 56);
  // Hidden: UPDATE_CURSOR with 0, and moves keep 0.
  CHECK(display.hide_cursor() == VgpuStatus::Ok);
  CHECK(!rig.fake.cursor().visible && rig.fake.cursor().updates == 2);
  CHECK(display.move_cursor(0, 5, 5) == VgpuStatus::Ok);
  CHECK(!rig.fake.cursor().visible && le32(rig.fake.raw(wire::kCmdMoveCursor).back(), 0x28) == 0);
  CHECK(display.cursor().show() == VgpuStatus::Ok && rig.fake.cursor().visible);
  // A new image re-uses the resource (no second CREATE_2D).
  const uint32_t creates = rig.fake.count(wire::kCmdResourceCreate2d);
  CHECK(display.set_cursor(ArrayView<const uint32_t>(image.data(), image.size()), 0, 0, 0, 1, 1) == VgpuStatus::Ok);
  CHECK(rig.fake.count(wire::kCmdResourceCreate2d) == creates && display.cursor().resource() == cursor_id);
  // Refused before anything is sent.
  const size_t sent = rig.fake.commands().size();
  CHECK(display.set_cursor(ArrayView<const uint32_t>(image.data(), 100), 0, 0, 0, 0, 0) == VgpuStatus::BadRequest);
  CHECK(display.set_cursor(ArrayView<const uint32_t>(image.data(), image.size()), 64, 0, 0, 0, 0) == VgpuStatus::BadRequest);
  CHECK(display.set_cursor(ArrayView<const uint32_t>(image.data(), image.size()), 0, 0, 1, 0, 0) == VgpuStatus::BadRequest);
  CHECK(display.move_cursor(1, 0, 0) == VgpuStatus::BadRequest);
  CHECK(rig.fake.commands().size() == sent);
  CHECK(clean(rig.fake));
  display.shutdown();
  CHECK(!rig.fake.cursor().visible && rig.fake.resources().empty());
  rig.device.stop();
  display.device_reset();
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_suspend_resume() {
  Rig rig;
  CHECK(rig.start());
  VgpuDisplay display(rig.device, rig.memory);
  CHECK(display.initialize());
  display.fill_rect(0, 0, 8, 8, 0x00FF0000);
  display.present();
  std::vector<uint32_t> image(64 * 64, 0xFF00FF00u);
  CHECK(display.set_cursor(ArrayView<const uint32_t>(image.data(), image.size()), 1, 1, 0, 10, 20) == VgpuStatus::Ok);
  const uint32_t fb = display.framebuffer_resource(), cursor = display.cursor().resource();
  // Suspend: cursor and scanouts off first, then the device.
  display.suspend_display();
  CHECK(rig.fake.scanout_resource(0) == 0 && !rig.fake.cursor().visible);
  CHECK(display.set_cursor(ArrayView<const uint32_t>(image.data(), image.size()), 1, 1, 0, 0, 0) == VgpuStatus::NotRunning);
  display.fill_rect(8, 8, 8, 8, 0x0000FF00);
  display.present();   // suspended: nothing is sent, the damage waits
  CHECK(rig.device.suspend());
  display.device_reset();
  CHECK(rig.fake.resources().empty());   // the reset took everything
  // Resume: the same IDs re-created from the unit's records, the picture (drawn before and during the suspend) and the cursor back.
  CHECK(rig.device.resume());
  CHECK(display.resume_display());
  const auto res = rig.fake.resources();
  CHECK(res.count(fb) && res.count(cursor) && res.size() == 2);
  CHECK(display.framebuffer_resource() == fb && display.cursor().resource() == cursor);
  CHECK(rig.fake.scanout_resource(0) == fb);
  CHECK(rig.fake.host_pixel(fb, 1, 1) == 0x00FF0000u && rig.fake.host_pixel(fb, 9, 9) == 0x0000FF00u);
  const Fake::CursorState c = rig.fake.cursor();
  CHECK(c.visible && c.resource == cursor && c.x == 10 && c.y == 20 && c.image.size() == 64 * 64 * 4);
  CHECK(clean(rig.fake));

  // A suspend that fails: a command the device never answers keeps a queue from draining; the display comes back.
  rig.fake.drop_types = {wire::kCmdResourceFlush};
  display.fill_rect(0, 0, 4, 4, 1);
  display.present();   // its flush is never answered (5 s)
  CHECK(display.present_errors() == 1);
  rig.fake.drop_types.clear();
  display.suspend_display();
  CHECK(rig.fake.scanout_resource(0) == 0);
  CHECK(!rig.device.suspend());
  display.restore_display();
  CHECK(rig.fake.scanout_resource(0) == fb && rig.fake.cursor().visible);
  CHECK(rig.device.running());
  display.shutdown();
  rig.device.stop();
  display.device_reset();
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_render_only_and_failures() {
  {
    // num_scanouts 0: no display.
    Rig rig;
    rig.fake.num_scanouts = 0;
    CHECK(rig.start());
    VgpuDisplay display(rig.device, rig.memory);
    CHECK(!display.initialize() && display.connector_count() == 0 && display.mode_count() == 0);
    rig.device.stop();
  }
  {
    // Not started: nothing.
    Rig rig;
    VgpuDisplay display(rig.device, rig.memory);
    CHECK(!display.initialize());
    display.shutdown();
  }
  // Memory runs out at every allocation of initialize(): either it fails, or it shows a mode; nothing leaks.
  for (uint32_t n = 0; n < 16; ++n) {
    Rig rig;
    CHECK(rig.start());
    VgpuDisplay display(rig.device, rig.memory);
    rig.memory.fail_after(n);
    const bool ok = display.initialize();
    rig.memory.fail_after(~0u);
    if (ok) CHECK(rig.fake.scanout_resource(0) == display.framebuffer_resource() && display.width() != 0);
    else CHECK(display.framebuffer_resource() == 0 && rig.fake.resources().empty());
    CHECK(clean(rig.fake));
    display.shutdown();
    rig.device.stop();
    display.device_reset();
    CHECK(rig.memory.live_device_allocations() == 0);
  }
  {
    // ATTACH_BACKING is never answered: the framebuffer memory stays with the device (retired) until the device is reset.
    Rig rig;
    CHECK(rig.start());
    VgpuDisplay display(rig.device, rig.memory);
    rig.fake.drop_types = {wire::kCmdResourceAttachBacking};
    CHECK(!display.initialize());   // every mode times out, until no place is left to keep the memory
    CHECK(rig.time.now_us() >= 5'000'000);
    CHECK(display.resources().held_tables() > 0);
    CHECK(rig.memory.live_device_allocations() > 0);
    display.shutdown();
    rig.device.stop();
    display.device_reset();
    CHECK(display.resources().held_tables() == 0);
    CHECK(rig.memory.live_device_allocations() == 0);
  }
}

}  // namespace

int main() {
  test_bring_up_and_present();
  test_mode_change_and_layout();
  test_connectors_and_hotplug();
  test_cursor();
  test_suspend_resume();
  test_render_only_and_failures();
  if (g_failed) {
    printf("VgpuDisplayTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuDisplayTest: all passed\n");
  return 0;
}
