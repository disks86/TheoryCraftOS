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

// The 2D resource commands (VgpuResources) against tests/FakeVgpuDevice.hpp: a framebuffer created, backed by scattered pages, shown,
// presented with damage rectangles at the right backing offsets, flushed, turned off and freed; the checks made before sending; the device's
// error answers; a large entry table in DMA memory, its allocation failure and its timeout.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuResources.hpp"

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

void set_pixel(driver::DmaBuffer& b, uint64_t index, uint32_t v) {
  b.view().subview(index * 4, 4).copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(&v), 4));
}

void test_framebuffer() {
  Rig rig;
  CHECK(rig.start());
  VgpuResources res(rig.device.control(), rig.memory);
  const uint32_t id = res.allocate_id();
  CHECK(id == 1 && res.allocate_id() == 2);   // never 0, never reused
  constexpr uint32_t W = 64, H = 48;
  CHECK(res.create_2d(id, wire::kFormatB8g8r8x8Unorm, W, H) == VgpuStatus::Ok);
  // Backing in three pieces of unequal length, given in that order.
  driver::DmaBuffer a, b, c;
  CHECK(a.allocate(rig.memory, 4096) && b.allocate(rig.memory, 4096) && c.allocate(rig.memory, 4096));
  const VgpuMemoryEntry entries[] = {{a.bus(), 4096}, {b.bus(), 4096}, {c.bus(), W * H * 4 - 8192}};
  CHECK(res.attach_backing(id, ArrayView<const VgpuMemoryEntry>(entries, 3)) == VgpuStatus::Ok);
  const auto resources = rig.fake.resources();
  CHECK(resources.count(id) == 1);
  CHECK(resources.at(id).backing.size() == 3 && resources.at(id).backing[2].second == W * H * 4 - 8192);
  // A pixel in the third piece: row 40, column 5 -> byte 40*256+20 = 10260 -> piece c at 2068.
  set_pixel(c, (40ull * W + 5) * 4 / 4 - 2048, 0x00ABCDEFu);
  // Show it, then present a damage rectangle that holds the pixel.
  CHECK(res.set_scanout(0, id, {0, 0, W, H}) == VgpuStatus::Ok);
  CHECK(res.present(id, W, {4, 38, 8, 4}) == VgpuStatus::Ok);
  CHECK(rig.fake.host_pixel(id, 5, 40) == 0x00ABCDEFu);
  CHECK(rig.fake.host_pixel(id, 3, 40) == 0);   // outside the damage: not moved
  const auto flushes = rig.fake.flushes();
  CHECK(flushes.size() == 1 && flushes[0].x == 4 && flushes[0].y == 38 && flushes[0].w == 8 && flushes[0].h == 4);
  // The transfer's offset is y * pitch + x * 4.
  CHECK(rig.fake.violations().empty());
  // Off, detach, unref.
  CHECK(res.set_scanout(0, 0, {}) == VgpuStatus::Ok);
  CHECK(res.detach_backing(id) == VgpuStatus::Ok);
  CHECK(res.unref(id) == VgpuStatus::Ok);
  CHECK(rig.fake.resources().empty());
  rig.device.stop();
  res.device_reset();
  a.release();
  b.release();
  c.release();
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_checks_and_errors() {
  Rig rig;
  CHECK(rig.start());
  VgpuResources res(rig.device.control(), rig.memory);
  const size_t before = rig.fake.commands().size();
  // Refused before sending.
  CHECK(res.create_2d(0, wire::kFormatB8g8r8x8Unorm, 8, 8) == VgpuStatus::BadRequest);
  CHECK(res.create_2d(5, 99, 8, 8) == VgpuStatus::BadRequest);
  CHECK(res.create_2d(5, wire::kFormatB8g8r8x8Unorm, 0, 8) == VgpuStatus::BadRequest);
  CHECK(res.attach_backing(5, ArrayView<const VgpuMemoryEntry>()) == VgpuStatus::BadRequest);
  const VgpuMemoryEntry empty[] = {{0x1000, 0}};
  CHECK(res.attach_backing(5, ArrayView<const VgpuMemoryEntry>(empty, 1)) == VgpuStatus::BadRequest);
  CHECK(res.set_scanout(16, 5, {0, 0, 64, 64}) == VgpuStatus::BadRequest);
  CHECK(res.set_scanout(0, 5, {0, 0, 8, 64}) == VgpuStatus::BadRequest);
  CHECK(res.present(5, 64, {60, 0, 8, 8}) == VgpuStatus::BadRequest);
  CHECK(res.present(5, 64, {0xFFFFFFF0u, 0, 0x20, 8}) == VgpuStatus::BadRequest);   // would wrap
  CHECK(res.flush(0, {}) == VgpuStatus::BadRequest && res.unref(0) == VgpuStatus::BadRequest && res.detach_backing(0) == VgpuStatus::BadRequest);
  CHECK(rig.fake.commands().size() == before);
  // The device's answers.
  CHECK(res.unref(77) == VgpuStatus::DeviceError && res.last_response() == wire::kRespErrInvalidResourceId);
  CHECK(res.create_2d(5, wire::kFormatB8g8r8a8Unorm, 32, 32) == VgpuStatus::Ok);
  CHECK(res.create_2d(5, wire::kFormatB8g8r8a8Unorm, 32, 32) == VgpuStatus::DeviceError);   // ID in use
  CHECK(res.transfer_to_host_2d(5, {0, 0, 32, 32}, 0) == VgpuStatus::DeviceError);          // no backing yet
  CHECK(res.set_scanout(3, 5, {0, 0, 32, 32}) == VgpuStatus::DeviceError && res.last_response() == wire::kRespErrInvalidScanoutId);
  CHECK(res.set_scanout(0, 5, {8, 8, 32, 32}) == VgpuStatus::DeviceError && res.last_response() == wire::kRespErrInvalidParameter);
  CHECK(res.flush(5, {0, 0, 64, 1}) == VgpuStatus::DeviceError);
  rig.device.stop();
  CHECK(res.create_2d(9, wire::kFormatB8g8r8a8Unorm, 8, 8) == VgpuStatus::NotRunning);
}

void test_large_table() {
  Rig rig;
  CHECK(rig.start());
  VgpuResources res(rig.device.control(), rig.memory);
  CHECK(res.create_2d(1, wire::kFormatX8r8g8b8Unorm, 256, 256) == VgpuStatus::Ok);
  driver::DmaBuffer pages;
  CHECK(pages.allocate(rig.memory, 256 * 256 * 4));
  std::vector<VgpuMemoryEntry> entries;
  for (uint32_t i = 0; i < 64; ++i) entries.push_back({pages.bus() + 4096ull * i, 4096});   // 64 entries: beyond the inline limit
  CHECK(res.attach_backing(1, ArrayView<const VgpuMemoryEntry>(entries.data(), entries.size())) == VgpuStatus::Ok);
  CHECK(rig.fake.resources().at(1).backing.size() == 64);
  CHECK(rig.fake.violations().empty());
  // The table's allocation fails: OutOfMemory, nothing sent.
  CHECK(res.create_2d(2, wire::kFormatX8r8g8b8Unorm, 256, 256) == VgpuStatus::Ok);
  const size_t before = rig.fake.commands().size();
  rig.memory.fail_after(0);
  CHECK(res.attach_backing(2, ArrayView<const VgpuMemoryEntry>(entries.data(), entries.size())) == VgpuStatus::OutOfMemory);
  rig.memory.fail_after(~0u);
  CHECK(rig.fake.commands().size() == before);
  // No answer: the table is kept for the device; after kOrphans of them, further large attaches are refused until the device is reset.
  rig.fake.auto_answer = false;
  for (uint32_t i = 0; i < VgpuResources::kOrphans; ++i)
    CHECK(res.attach_backing(2, ArrayView<const VgpuMemoryEntry>(entries.data(), entries.size())) == VgpuStatus::Timeout);
  CHECK(res.held_tables() == VgpuResources::kOrphans);
  CHECK(res.attach_backing(2, ArrayView<const VgpuMemoryEntry>(entries.data(), entries.size())) == VgpuStatus::QueueFull);
  rig.device.stop();
  res.device_reset();
  CHECK(res.held_tables() == 0);
  pages.release();
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_too_many_entries() {
  Rig rig;
  CHECK(rig.start());
  VgpuResources res(rig.device.control(), rig.memory);
  std::vector<VgpuMemoryEntry> entries(VgpuResources::kMaxEntries + 1, VgpuMemoryEntry{0x1000, 16});
  CHECK(res.attach_backing(1, ArrayView<const VgpuMemoryEntry>(entries.data(), entries.size())) == VgpuStatus::BadRequest);
  rig.device.stop();
}

uint32_t rd32(const std::vector<uint8_t>& b, size_t o) {
  uint32_t v = 0;
  memcpy(&v, &b[o], 4);
  return v;
}

// Section 9 and 12 policy: creation queued back to back, UNREF after the scanout is off, the all-zero disable, a fenced DETACH.
void test_policy() {
  Rig rig;
  CHECK(rig.start());
  VgpuResources res(rig.device.control(), rig.memory);
  driver::DmaBuffer pages;
  CHECK(pages.allocate(rig.memory, 64 * 64 * 4));
  const VgpuMemoryEntry entry{pages.bus(), 64 * 64 * 4};
  const ArrayView<const VgpuMemoryEntry> one(&entry, 1);
  // Both commands are queued before either is answered: with the device holding its answers, both wait in the queue.
  rig.fake.auto_answer = false;
  CHECK(res.create_2d_backed(3, wire::kFormatB8g8r8x8Unorm, 64, 64, one) == VgpuStatus::Timeout);
  CHECK(rig.fake.pending() == 2);
  rig.fake.answer_pending();
  rig.fake.auto_answer = true;
  CHECK(rig.fake.resources().count(3) == 1 && rig.fake.resources().at(3).has_backing);
  // Answered at once: Ok, fenced, adjacent fences.
  const size_t before = rig.fake.commands().size();
  CHECK(res.create_2d_backed(4, wire::kFormatB8g8r8x8Unorm, 64, 64, one) == VgpuStatus::Ok);
  const auto commands = rig.fake.commands();
  CHECK(commands.size() == before + 2 && commands[before].type == wire::kCmdResourceCreate2d &&
        commands[before + 1].type == wire::kCmdResourceAttachBacking);
  CHECK((commands[before].flags & 1) && commands[before + 1].fence == commands[before].fence + 1);
  // Creation refused by the device (ID in use): the attach fails too; nothing is unreferenced (the resource is not ours).
  CHECK(res.create_2d_backed(4, wire::kFormatB8g8r8x8Unorm, 64, 64, one) == VgpuStatus::DeviceError);
  CHECK(rig.fake.resources().count(4) == 1);
  // An attach that cannot be built (no entries) is refused before the create is sent: nothing reaches the device.
  CHECK(res.create_2d_backed(5, wire::kFormatB8g8r8x8Unorm, 64, 64, ArrayView<const VgpuMemoryEntry>()) == VgpuStatus::BadRequest);
  CHECK(rig.fake.resources().count(5) == 0);
  // UNREF of a shown resource turns the scanout off first.
  CHECK(res.set_scanout(0, 4, {0, 0, 64, 64}) == VgpuStatus::Ok && res.shown(0) == 4);
  const size_t scans = rig.fake.raw(wire::kCmdSetScanout).size();
  CHECK(res.unref(4) == VgpuStatus::Ok);
  const auto raw = rig.fake.raw(wire::kCmdSetScanout);
  CHECK(raw.size() == scans + 1);
  const auto& off = raw.back();
  CHECK(rd32(off, 0x18) == 0 && rd32(off, 0x1C) == 0 && rd32(off, 0x20) == 0 && rd32(off, 0x24) == 0 && rd32(off, 0x28) == 0 && rd32(off, 0x2C) == 0);
  CHECK(rig.fake.unrefs_while_shown() == 0 && res.shown(0) == 0);
  const auto types = rig.fake.command_types();
  CHECK(types[types.size() - 2] == wire::kCmdSetScanout && types.back() == wire::kCmdResourceUnref);
  // A configured scanout without a framebuffer: resource 0 with the mode's size, sent as given.
  CHECK(res.set_scanout(0, 0, {0, 0, 1024, 768}) == VgpuStatus::Ok);
  CHECK(rd32(rig.fake.raw(wire::kCmdSetScanout).back(), 0x20) == 1024 && rig.fake.scanout_resource(0) == 0);
  CHECK(res.disable_scanout(16) == VgpuStatus::BadRequest);
  // DETACH_BACKING is fenced.
  CHECK(res.detach_backing(3) == VgpuStatus::Ok);
  CHECK((rig.fake.commands().back().flags & 1) && rig.fake.commands().back().type == wire::kCmdResourceDetachBacking);
  CHECK(!rig.fake.resources().at(3).has_backing);
  // retire() keeps a buffer until the device is reset; can_retire says whether there is room.
  driver::DmaBuffer kept;
  CHECK(kept.allocate(rig.memory, 4096));
  CHECK(res.can_retire(VgpuResources::kOrphans) && res.retire(static_cast<driver::DmaBuffer&&>(kept)) && !kept.valid());
  CHECK(res.held_tables() == 1 && !res.can_retire(VgpuResources::kOrphans));
  CHECK(rig.fake.violations().empty());
  rig.device.stop();
  res.device_reset();
  CHECK(res.held_tables() == 0 && res.shown(0) == 0);
  pages.release();
  CHECK(rig.memory.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_policy();
  test_framebuffer();
  test_checks_and_errors();
  test_large_table();
  test_too_many_entries();
  if (g_failed) {
    printf("VgpuResourcesTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuResourcesTest: all passed\n");
  return 0;
}
