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

// The split virtqueue (VgpuVirtqueue) and the command engine (VgpuControl) of the virtio-gpu unit: ring layout and chain rules checked by
// hand-written device answers, then the engine against tests/FakeVgpuDevice.hpp (docs/Hardware/Virtual/VirtioGpu.md sections 5 and 6):
// error responses, timeouts with abandoned slots, a device that lies about used ids, fences (in order, out of order, per ring), a full
// queue, bad requests, the cursor queue, and 2D commands with memory entries.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirtqueue.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Fake = FakeVgpuDevice;
using Segment = VgpuVirtqueue::Segment;

// The device side of a queue, by hand (host tests: the bus address is the pointer).
template <class T>
T peek(uint64_t address) {
  T v;
  memcpy(&v, reinterpret_cast<const void*>(address), sizeof v);
  return v;
}
template <class T>
void poke(uint64_t address, T v) { memcpy(reinterpret_cast<void*>(address), &v, sizeof v); }

void test_virtqueue() {
  DmaArena memory;
  VgpuVirtqueue q;
  CHECK(!q.create(memory, 0));
  CHECK(q.create(memory, 1000));
  CHECK(q.size() == 256);
  CHECK(q.create(memory, 100));   // largest power of two not above
  CHECK(q.size() == 64);
  CHECK(q.descriptor_bus() % 16 == 0 && q.driver_bus() % 2 == 0 && q.device_bus() % 4 == 0);
  CHECK(q.free_count() == 64);
  // Producer- and consumer-owned rings are on separate lines.
  CHECK(q.device_bus() - q.driver_bus() >= kCacheLineSeparation - 16);

  driver::DmaBuffer data;
  CHECK(data.allocate(memory, 4096));
  const uint64_t bus = data.bus();
  // Chain rules: empty, zero-byte, writable before readable are refused and take nothing.
  CHECK(!q.add(ArrayView<const Segment>()).has_value());
  const Segment zero[] = {{bus, 0, false}};
  CHECK(!q.add(ArrayView<const Segment>(zero, 1)).has_value());
  const Segment misordered[] = {{bus, 16, true}, {bus + 16, 16, false}};
  CHECK(!q.add(ArrayView<const Segment>(misordered, 2)).has_value());
  CHECK(q.free_count() == 64);

  const Segment chain[] = {{bus, 24, false}, {bus + 64, 32, false}, {bus + 128, 408, true}};
  const Optional<uint16_t> head = q.add(ArrayView<const Segment>(chain, 3));
  CHECK(head.has_value());
  CHECK(q.free_count() == 61 && q.in_flight() == 3);
  CHECK(peek<uint16_t>(q.driver_bus() + 2) == 0);   // not visible before publish
  CHECK(q.publish());
  CHECK(peek<uint16_t>(q.driver_bus() + 2) == 1);
  const uint16_t h = head.value();
  CHECK(peek<uint16_t>(q.driver_bus() + 4) == h);
  // The descriptors as the document lays them out: address, length, flags, next.
  const uint64_t d0 = q.descriptor_bus() + 16ull * h;
  CHECK(peek<uint64_t>(d0) == bus && peek<uint32_t>(d0 + 8) == 24 && peek<uint16_t>(d0 + 12) == 1);
  const uint16_t n1 = peek<uint16_t>(d0 + 14);
  const uint64_t d1 = q.descriptor_bus() + 16ull * n1;
  CHECK(peek<uint64_t>(d1) == bus + 64 && peek<uint16_t>(d1 + 12) == 1);
  const uint64_t d2 = q.descriptor_bus() + 16ull * peek<uint16_t>(d1 + 14);
  CHECK(peek<uint64_t>(d2) == bus + 128 && peek<uint32_t>(d2 + 8) == 408 && peek<uint16_t>(d2 + 12) == 2);

  VgpuVirtqueue::Used used;
  CHECK(q.take(&used) == VgpuVirtqueue::Take::None);
  // The device answers.
  poke<uint32_t>(q.device_bus() + 4, h);
  poke<uint32_t>(q.device_bus() + 8, 408);
  poke<uint16_t>(q.device_bus() + 2, 1);
  CHECK(q.take(&used) == VgpuVirtqueue::Take::Done);
  CHECK(used.head == h && used.written == 408);
  CHECK(q.free_count() == 64);
  CHECK(q.take(&used) == VgpuVirtqueue::Take::None);

  // A device that returns an id not in flight, or more bytes than the chain could take, is reported and skipped.
  const Optional<uint16_t> second = q.add(ArrayView<const Segment>(chain, 3));
  CHECK(second.has_value());
  (void)q.publish();
  poke<uint32_t>(q.device_bus() + 4 + 8, 200);   // never handed out (and out of range for 64)
  poke<uint32_t>(q.device_bus() + 8 + 8, 0);
  poke<uint16_t>(q.device_bus() + 2, 2);
  CHECK(q.take(&used) == VgpuVirtqueue::Take::DeviceError);
  CHECK(q.device_errors() == 1);
  poke<uint32_t>(q.device_bus() + 4 + 16, second.value());
  poke<uint32_t>(q.device_bus() + 8 + 16, 100000);
  poke<uint16_t>(q.device_bus() + 2, 3);
  CHECK(q.take(&used) == VgpuVirtqueue::Take::DeviceError);
  CHECK(q.device_errors() == 2);
  // The used index running ahead of what is in flight is an error, not a wrap.
  poke<uint16_t>(q.device_bus() + 2, 60);
  CHECK(q.take(&used) == VgpuVirtqueue::Take::DeviceError);
  q.forget_in_flight();
  CHECK(q.free_count() == 64);

  // Fill the queue: one-descriptor chains until no room.
  VgpuVirtqueue small;
  CHECK(small.create(memory, 4));
  const Segment one[] = {{bus, 8, false}};
  for (int i = 0; i < 4; ++i) CHECK(small.add(ArrayView<const Segment>(one, 1)).has_value());
  CHECK(!small.add(ArrayView<const Segment>(one, 1)).has_value());
  // Allocation failure leaves nothing.
  VgpuVirtqueue failing;
  memory.fail_after(0);
  CHECK(!failing.create(memory, 64));
  CHECK(!failing.valid());
  memory.fail_after(~0u);
  q.destroy();
  small.destroy();
  data.release();
  CHECK(memory.live_device_allocations() == 0);
}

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
    return s;   // no line: polled
  }
  bool start() { return mmio.probe() == VgpuMmioTransport::Probe::Ok && device.start(); }
  VgpuControl& control() { return device.control(); }
};

VgpuRequest unref(VgpuCommandBuffer<32>& cmd, uint32_t id) {
  cmd.out().le32(id);
  cmd.out().le32(0);
  VgpuRequest r;
  r.command = cmd.view();
  return r;
}

void test_errors_and_timeouts() {
  Rig rig;
  CHECK(rig.start());
  // An error response: the type, the command, the count.
  {
    VgpuCommandBuffer<32> cmd(wire::kCmdResourceUnref);
    const VgpuResult r = rig.control().execute(unref(cmd, 77));
    CHECK(r.status == VgpuStatus::DeviceError);
    CHECK(r.type == wire::kRespErrInvalidResourceId);
    CHECK(rig.control().last_error_command() == wire::kCmdResourceUnref);
  }
  // The right OK type is required when asked for.
  {
    VgpuCommandBuffer<wire::CtrlHdr::kBytes> cmd(wire::kCmdGetDisplayInfo);
    VgpuRequest r;
    r.command = cmd.view();
    r.response_bytes = wire::RespDisplayInfo::kBytes;
    r.expect = wire::kRespOkEdid;
    CHECK(rig.control().execute(r).status == VgpuStatus::DeviceError);
    r.expect = wire::kRespOkDisplayInfo;
    uint8_t out[wire::RespDisplayInfo::kBytes] = {};
    const VgpuResult ok = rig.control().execute(r, ByteView(out, sizeof out));
    CHECK(ok.status == VgpuStatus::Ok && ok.written == wire::RespDisplayInfo::kBytes);
    uint32_t width;
    memcpy(&width, out + wire::RespDisplayInfo::kPmodesR + 8, 4);
    CHECK(width == 1280);
    // A response shorter than the caller wants.
    r.response_bytes = wire::RespDisplayInfo::kBytes + 8;
    CHECK(rig.control().execute(r).status == VgpuStatus::ShortResponse);
  }
  // No answer: Timeout after the request's bound; the slot stays busy until the device answers late.
  {
    rig.fake.auto_answer = false;
    VgpuCommandBuffer<wire::CtrlHdr::kBytes> cmd(wire::kCmdGetDisplayInfo);
    VgpuRequest r;
    r.command = cmd.view();
    r.response_bytes = wire::RespDisplayInfo::kBytes;
    r.timeout_us = 20'000;
    const uint64_t before = rig.time.now_us();
    const VgpuResult t = rig.control().execute(r);
    CHECK(t.status == VgpuStatus::Timeout);
    CHECK(rig.time.now_us() - before >= 20'000 && rig.time.now_us() - before < 21'000);
    CHECK(rig.control().timeouts() == 1);
    CHECK(rig.control().busy_slots() == 1);
    rig.fake.answer_pending();
    rig.device.poll();
    CHECK(rig.control().busy_slots() == 0);
    rig.fake.auto_answer = true;
  }
  // A device that answers with an id it was never given: counted, the real chain then times out.
  {
    rig.fake.bad_used_id = 9999;
    VgpuCommandBuffer<wire::CtrlHdr::kBytes> cmd(wire::kCmdGetDisplayInfo);
    VgpuRequest r;
    r.command = cmd.view();
    r.response_bytes = wire::RespDisplayInfo::kBytes;
    r.timeout_us = 10'000;
    CHECK(rig.control().execute(r).status == VgpuStatus::Timeout);
    CHECK(rig.control().device_errors() >= 1);
  }
  // Bad requests touch nothing.
  {
    const uint32_t before = static_cast<uint32_t>(rig.fake.commands().size());
    VgpuRequest r;
    CHECK(rig.control().execute(r).status == VgpuStatus::BadRequest);   // no command
    VgpuCommandBuffer<32> cmd(wire::kCmdResourceUnref);
    VgpuRequest ring = unref(cmd, 1);
    ring.fence = true;
    ring.ring = 64;
    CHECK(rig.control().execute(ring).status == VgpuStatus::BadRequest);
    VgpuStatus status = VgpuStatus::Ok;
    VgpuRequest nofence = unref(cmd, 1);
    CHECK(rig.control().submit_async(nofence, &status) == 0 && status == VgpuStatus::BadRequest);
    CHECK(rig.fake.commands().size() == before);
    CHECK(rig.control().wait_fence(0, 1000) == VgpuStatus::BadRequest);
    CHECK(rig.control().wait_fence(rig.control().last_fence() + 1, 1000) == VgpuStatus::BadRequest);
  }
  rig.device.stop();
  VgpuCommandBuffer<32> cmd(wire::kCmdResourceUnref);
  CHECK(rig.control().execute(unref(cmd, 1)).status == VgpuStatus::NotRunning);
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_fences() {
  Rig rig;
  CHECK(rig.start());
  rig.fake.auto_answer = false;
  VgpuCommandBuffer<wire::CtrlHdr::kBytes> cmd(wire::kCmdGetDisplayInfo);
  VgpuRequest r;
  r.command = cmd.view();
  r.response_bytes = wire::RespDisplayInfo::kBytes;
  r.fence = true;
  VgpuStatus status = VgpuStatus::Ok;
  const uint64_t f1 = rig.control().submit_async(r, &status);
  const uint64_t f2 = rig.control().submit_async(r, &status);
  CHECK(f1 != 0 && f2 == f1 + 1);
  CHECK(!rig.control().fence_done(f1) && !rig.control().fence_done(f2));
  // The device answers the newer one first: with FLAG_FENCE, the older fence of the same timeline is signalled too.
  rig.fake.answer_last();
  CHECK(rig.control().fence_done(f2));
  CHECK(rig.control().fence_done(f1));
  rig.fake.answer_pending();   // the older chain's own answer arrives; its slot is freed
  rig.device.poll();
  CHECK(rig.control().busy_slots() == 0);
  // The header the device saw: FLAG_FENCE and the fence numbers.
  const std::vector<Fake::Command> commands = rig.fake.commands();
  CHECK(commands.size() >= 2);
  CHECK(commands[commands.size() - 1].fence == f1 && commands[commands.size() - 2].fence == f2);
  CHECK(commands.back().flags == wire::kFlagFence);

  // Fences on different rings are separate timelines.
  VgpuRequest ring0 = r, ring1 = r;
  ring0.ring = 0;
  ring1.ring = 1;
  const uint64_t a = rig.control().submit_async(ring0, &status);
  const uint64_t b = rig.control().submit_async(ring1, &status);
  rig.fake.answer_last();   // ring 1 answered: ring 0's lower fence is not
  CHECK(rig.control().fence_done(b));
  CHECK(!rig.control().fence_done(a));
  rig.fake.answer_pending();
  CHECK(rig.control().wait_fence(a, 1000) == VgpuStatus::Ok);
  const Fake::Command last = rig.fake.commands().back();
  CHECK(last.flags == (wire::kFlagFence | wire::kFlagInfoRingIdx) && last.ring == 0);

  // Without FLAG_FENCE in the answer nothing lower is signalled.
  rig.fake.omit_fence_flag = true;
  const uint64_t c = rig.control().submit_async(r, &status);
  const uint64_t d = rig.control().submit_async(r, &status);
  rig.fake.answer_last();
  CHECK(rig.control().fence_done(d));
  CHECK(!rig.control().fence_done(c));
  rig.fake.answer_pending();
  CHECK(rig.control().fence_done(c));
  rig.fake.omit_fence_flag = false;

  // A fenced command that fails: the fence is done, and failed.
  VgpuCommandBuffer<32> bad(wire::kCmdResourceUnref);
  VgpuRequest failing = unref(bad, 1234);
  failing.fence = true;
  const uint64_t e = rig.control().submit_async(failing, &status);
  rig.fake.answer_pending();
  CHECK(rig.control().wait_fence(e, 1000) == VgpuStatus::DeviceError);
  CHECK(rig.control().fence_failed(e));
  CHECK(!rig.control().fence_failed(c));
  // A fence that never comes.
  const uint64_t g = rig.control().submit_async(r, &status);
  CHECK(rig.control().wait_fence(g, 5'000) == VgpuStatus::Timeout);

  // A full set of slots: QueueFull, and nothing lost once answered.
  uint32_t queued = 1;   // g is still out
  for (uint32_t i = 0; i < VgpuControl::kSlots + 4; ++i) {
    VgpuStatus s = VgpuStatus::Ok;
    if (rig.control().submit_async(r, &s) != 0) ++queued;
    else CHECK(s == VgpuStatus::QueueFull);
  }
  CHECK(queued <= VgpuControl::kSlots);
  r.timeout_us = 10'000;
  r.fence = false;
  CHECK(rig.control().execute(r).status == VgpuStatus::QueueFull);
  rig.fake.answer_pending();
  rig.device.poll();
  CHECK(rig.control().busy_slots() == 0);
  CHECK(rig.control().drain(1000));
  rig.device.stop();
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_cursor_queue() {
  Rig rig;
  CHECK(rig.start());
  VgpuCommandBuffer<wire::UpdateCursor::kBytes> cmd(wire::kCmdMoveCursor);
  cmd.out().le32(0);     // scanout
  cmd.out().le32(100);   // x
  cmd.out().le32(50);    // y
  cmd.out().le32(0);
  cmd.out().le32(0);     // resource
  cmd.out().le32(0);
  cmd.out().le32(0);
  cmd.out().le32(0);
  VgpuRequest r;
  r.command = cmd.view();
  r.queue = VgpuControl::kCursorQueue;
  r.response_bytes = 0;
  CHECK(rig.control().execute(r).status == VgpuStatus::Ok);
  const Fake::Command last = rig.fake.commands().back();
  CHECK(last.queue == 1 && last.type == wire::kCmdMoveCursor);
  CHECK(rig.fake.violations().empty());
  rig.device.stop();
}

// 2D through the engine: create, attach backing (memory entries inline), transfer, scanout, flush (section 9).
void test_2d_through_engine() {
  Rig rig;
  CHECK(rig.start());
  driver::DmaBuffer pixels;
  CHECK(pixels.allocate(rig.memory, 64 * 64 * 4));
  for (uint32_t i = 0; i < 64 * 64; ++i) {
    uint32_t v = 0xFF000000u | i;
    pixels.view().subview(4ull * i, 4).copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(&v), 4));
  }
  {
    VgpuCommandBuffer<wire::ResourceCreate2d::kBytes> c(wire::kCmdResourceCreate2d);
    c.out().le32(1);
    c.out().le32(wire::kFormatB8g8r8x8Unorm);
    c.out().le32(64);
    c.out().le32(64);
    VgpuRequest r;
    r.command = c.view();
    CHECK(rig.control().execute(r).status == VgpuStatus::Ok);
  }
  {
    VgpuCommandBuffer<wire::ResourceAttachBacking::kBytes> c(wire::kCmdResourceAttachBacking);
    c.out().le32(1);
    c.out().le32(1);
    uint8_t entry[wire::MemEntry::kBytes] = {};
    ByteWriter w(ByteView(entry, sizeof entry));
    w.le64(pixels.bus());
    w.le32(64 * 64 * 4);
    w.le32(0);
    VgpuRequest r;
    r.command = c.view();
    r.inline_data = ConstByteView(entry, sizeof entry);
    CHECK(rig.control().execute(r).status == VgpuStatus::Ok);
  }
  {
    VgpuCommandBuffer<wire::TransferToHost2d::kBytes> c(wire::kCmdTransferToHost2d);
    c.out().le32(0);
    c.out().le32(0);
    c.out().le32(64);
    c.out().le32(64);
    c.out().le64(0);
    c.out().le32(1);
    c.out().le32(0);
    VgpuRequest r;
    r.command = c.view();
    CHECK(rig.control().execute(r).status == VgpuStatus::Ok);
  }
  CHECK(rig.fake.host_pixel(1, 3, 2) == (0xFF000000u | (2 * 64 + 3)));
  CHECK(rig.fake.host_pixel(1, 63, 63) == (0xFF000000u | (63 * 64 + 63)));
  CHECK(rig.fake.violations().empty());
  rig.device.stop();
  pixels.release();
  CHECK(rig.memory.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_virtqueue();
  test_errors_and_timeouts();
  test_fences();
  test_cursor_queue();
  test_2d_through_engine();
  if (g_failed) {
    printf("VgpuControlTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuControlTest: all passed\n");
  return 0;
}
