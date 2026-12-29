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

// 3D contexts (VgpuContexts) and classic 3D resources (VgpuResources::create_3d*) of docs/Hardware/Virtual/VirtioGpu.md sections 6, 9,
// 10 and 17 against tests/FakeVgpuDevice.hpp: CTX_CREATE's exact bytes and every rule checked before it is sent (VIRGL, CONTEXT_INIT, the
// capset mask, 63, 64 rings, 64-byte names), context IDs reused only after an answered destroy, attach/detach, RESOURCE_CREATE_3D with
// ATTACH_BACKING back to back, TRANSFER_TO/FROM_HOST_3D data round trips with derived and explicit strides, SUBMIT_3D inline and from DMA
// segments with the 4 MiB limit, fences on the global timeline and on rings (FLAG_INFO_RING_IDX, out-of-order completion across rings),
// timeouts, allocation failures, and device reset.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuResources.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fake = FakeVgpuDevice;

uint32_t le32(const std::vector<uint8_t>& b, size_t o) {
  uint32_t v = 0;
  if (o + 4 <= b.size()) memcpy(&v, &b[o], 4);
  return v;
}

struct Rig {
  DmaArena memory;
  Fake fake{memory};
  FakeDriverTime time;
  FakeInterruptLines lines;
  VgpuMmioTransport mmio{fake.mmio()};
  Optional<VgpuDevice> device;
  Optional<VgpuResources> resources;
  Optional<VgpuContexts> contexts;
  explicit Rig(bool virgl = true, bool context_init = true) {
    if (virgl) fake.offered |= Fake::kVirgl;
    if (context_init) fake.offered |= Fake::kContextInit;
    fake.capsets.push_back({2, 2, std::vector<uint8_t>(64)});
    fake.capsets.push_back({4, 0, std::vector<uint8_t>(64)});
  }
  bool start() {
    VgpuDevice::Settings s;
    s.allocator = &memory;
    s.time = &time;
    s.interrupts = &lines;
    device.emplace(mmio, s);
    if (mmio.probe() != VgpuMmioTransport::Probe::Ok || !device.value().start()) return false;
    resources.emplace(device.value().control(), memory, &device.value().resource_ids());
    contexts.emplace(device.value(), memory);
    return true;
  }
  VgpuContexts& ctx() { return contexts.value(); }
  VgpuResources& res() { return resources.value(); }
};

bool no_violations(Fake& fake) {
  const std::vector<std::string> v = fake.violations();
  for (const std::string& s : v) printf("  device model: %s\n", s.c_str());
  return v.empty();
}

void test_create_destroy() {
  {
    Rig rig(false, false);   // no VIRGL: no contexts at all (section 9)
    CHECK(rig.start());
    uint32_t id = 99;
    CHECK(rig.ctx().create(VgpuContextParams(), &id) == VgpuStatus::BadRequest);
    CHECK(id == 0);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0);
  }
  Rig rig;
  CHECK(rig.start());
  VgpuContextParams params;
  params.debug_name = StringView("glxgears", 8);
  uint32_t a = 0, b = 0, c = 0;
  CHECK(rig.ctx().create(params, &a) == VgpuStatus::Ok);
  CHECK(a == 1);
  const std::vector<std::vector<uint8_t>> raw = rig.fake.raw(wire::kCmdCtxCreate);
  CHECK(raw.size() == 1 && raw[0].size() == 96);
  if (raw.size() == 1 && raw[0].size() == 96) {
    CHECK(le32(raw[0], 16) == 1);     // hdr.ctx_id: the new context
    CHECK(le32(raw[0], 24) == 8);     // nlen
    CHECK(le32(raw[0], 28) == 0);     // context_init: the default type
    CHECK(memcmp(&raw[0][32], "glxgears", 8) == 0);
    CHECK(raw[0][40] == 0 && raw[0][95] == 0);
  }
  CHECK(rig.fake.contexts().count(1) == 1 && rig.fake.contexts()[1].name == "glxgears");
  CHECK(rig.ctx().create(VgpuContextParams(), &b) == VgpuStatus::Ok && b == 2);
  CHECK(rig.ctx().count() == 2 && rig.ctx().exists(1) && rig.ctx().exists(2));
  CHECK(rig.ctx().destroy(a) == VgpuStatus::Ok);
  CHECK(rig.fake.contexts().count(1) == 0);
  CHECK(!rig.ctx().exists(1));
  CHECK(rig.ctx().destroy(a) == VgpuStatus::BadRequest);   // gone already
  CHECK(rig.ctx().create(VgpuContextParams(), &c) == VgpuStatus::Ok && c == 1);   // reused after the answered destroy
  CHECK(rig.ctx().count() == 2);
  CHECK(no_violations(rig.fake));
}

void test_context_init_rules() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.device.value().capset_mask() == ((1ull << 2) | (1ull << 4)));
  uint32_t id = 0;
  VgpuContextParams p;
  p.capset_id = 4;   // Venus
  p.num_rings = 64;
  CHECK(rig.ctx().create(p, &id) == VgpuStatus::Ok);
  const std::vector<std::vector<uint8_t>> raw = rig.fake.raw(wire::kCmdCtxCreate);
  CHECK(!raw.empty() && le32(raw.back(), 28) == 4);   // context_init bits 7:0
  CHECK(rig.ctx().capset(id) == 4 && rig.ctx().rings(id) == 64);
  CHECK(rig.fake.contexts()[id].capset == 4);
  const uint32_t sent = rig.fake.count(wire::kCmdCtxCreate);
  auto refused = [&](const VgpuContextParams& q) {
    uint32_t out = 7;
    const bool bad = rig.ctx().create(q, &out) == VgpuStatus::BadRequest && out == 0;
    return bad && rig.fake.count(wire::kCmdCtxCreate) == sent;
  };
  VgpuContextParams q;
  q.capset_id = 6;   // not reported by the device
  CHECK(refused(q));
  q.capset_id = 64;
  CHECK(refused(q));
  q = VgpuContextParams();
  q.num_rings = 65;
  CHECK(refused(q));
  q = VgpuContextParams();
  char name[65];
  memset(name, 'n', sizeof(name));
  q.debug_name = StringView(name, 65);
  CHECK(refused(q));
  q.debug_name = StringView(name, 64);   // exactly 64 is fine
  CHECK(rig.ctx().create(q, &id) == VgpuStatus::Ok);
  {
    Rig plain(true, false);   // VIRGL without CONTEXT_INIT: only the default type, no rings, context_init 0
    CHECK(plain.start());
    VgpuContextParams v;
    v.capset_id = 2;
    uint32_t out = 0;
    CHECK(plain.ctx().create(v, &out) == VgpuStatus::BadRequest);
    v = VgpuContextParams();
    v.num_rings = 2;
    CHECK(plain.ctx().create(v, &out) == VgpuStatus::BadRequest);
    CHECK(plain.ctx().create(VgpuContextParams(), &out) == VgpuStatus::Ok);
    CHECK(le32(plain.fake.raw(wire::kCmdCtxCreate).back(), 28) == 0);
  }
}

void test_create_failures() {
  Rig rig;
  CHECK(rig.start());
  // No answer: the context may exist on the host, so its ID stays reserved until the device is reset.
  rig.fake.drop_types = {wire::kCmdCtxCreate};
  uint32_t id = 0;
  CHECK(rig.ctx().create(VgpuContextParams(), &id) == VgpuStatus::Timeout);
  CHECK(id == 0 && rig.ctx().count() == 0);
  rig.fake.drop_types.clear();
  CHECK(rig.ctx().create(VgpuContextParams(), &id) == VgpuStatus::Ok && id == 2);
  // Out of memory for the record: nothing is sent.
  const uint32_t sent = rig.fake.count(wire::kCmdCtxCreate);
  bool saw_oom = false;
  for (uint32_t n = 0; n < 4 && !saw_oom; ++n) {
    rig.memory.fail_after(n);
    uint32_t other = 0;
    const VgpuStatus status = rig.ctx().create(VgpuContextParams(), &other);
    rig.memory.fail_after(~0u);
    if (status == VgpuStatus::OutOfMemory) {
      saw_oom = true;
      CHECK(rig.fake.count(wire::kCmdCtxCreate) == sent);
    } else {
      CHECK(status == VgpuStatus::Ok);
      CHECK(rig.ctx().destroy(other) == VgpuStatus::Ok);
    }
  }
  rig.memory.clear_failures();
  // A destroy that is not answered keeps the ID reserved; device_reset() gives every ID back.
  rig.fake.drop_types = {wire::kCmdCtxDestroy};
  CHECK(rig.ctx().destroy(id) == VgpuStatus::Timeout);
  CHECK(!rig.ctx().exists(id));
  rig.fake.drop_types.clear();
  uint32_t next = 0;
  CHECK(rig.ctx().create(VgpuContextParams(), &next) == VgpuStatus::Ok && next != 1 && next != 2);
  rig.ctx().device_reset();
  CHECK(rig.ctx().count() == 0);
  CHECK(!rig.device.value().context_ids().in_use(1) && !rig.device.value().context_ids().in_use(2));
}

void test_resources_3d() {
  Rig rig;
  CHECK(rig.start());
  uint32_t ctx = 0;
  CHECK(rig.ctx().create(VgpuContextParams(), &ctx) == VgpuStatus::Ok);
  // A 2D texture of 16x8 B8G8R8A8 with 512 bytes of guest backing in two runs.
  driver::DmaBuffer backing;
  CHECK(backing.allocate(rig.memory, 8192));
  VgpuResources::Create3d d;
  d.id = rig.device.value().resource_ids().allocate();
  d.ctx = ctx;
  d.target = 2;
  d.format = 1;
  d.bind = 0x2;   // render target
  d.width = 16;
  d.height = 8;
  d.depth = 1;
  d.array_size = 1;
  d.flags = wire::kResourceFlagY0Top;
  const VgpuMemoryEntry entries[2] = {{backing.bus(), 256}, {backing.bus() + 4096, 256}};
  CHECK(rig.res().create_3d_backed(d, ArrayView<const VgpuMemoryEntry>(entries, 2)) == VgpuStatus::Ok);
  const std::vector<Fake::Command> cmds = rig.fake.commands();
  CHECK(cmds.size() >= 2 && cmds[cmds.size() - 2].type == wire::kCmdResourceCreate3d && cmds.back().type == wire::kCmdResourceAttachBacking);
  CHECK((cmds[cmds.size() - 2].flags & 1) && (cmds.back().flags & 1));   // both fenced, queued back to back
  std::map<uint32_t, Fake::Resource> res = rig.fake.resources();
  CHECK(res.count(d.id) == 1);
  if (res.count(d.id)) {
    CHECK(res[d.id].is_3d && res[d.id].target == 2 && res[d.id].bind == 2 && res[d.id].width == 16 && res[d.id].height == 8 && res[d.id].flags3d == 1);
    CHECK(res[d.id].has_backing && res[d.id].backing.size() == 2);
  }
  CHECK(rig.ctx().attach_resource(ctx, d.id) == VgpuStatus::Ok);
  CHECK(rig.fake.contexts()[ctx].attached == std::vector<uint32_t>{d.id});
  // TRANSFER_TO_HOST_3D of the whole box with derived strides (0): the host copy takes rows of 64 bytes from both runs.
  ByteView mem = backing.view();
  for (uint32_t i = 0; i < 256; ++i) mem[i] = static_cast<uint8_t>(i);
  for (uint32_t i = 0; i < 256; ++i) mem[4096 + i] = static_cast<uint8_t>(0x80 ^ i);
  VgpuTransfer3d t;
  t.ctx = ctx;
  t.resource = d.id;
  t.box = {0, 0, 0, 16, 8, 1};
  CHECK(rig.ctx().transfer_to_host_3d(t) == VgpuStatus::Ok);
  std::vector<uint8_t> host = rig.fake.host_copy(d.id);
  CHECK(host.size() == 512 && host[0] == 0 && host[255] == 255 && host[256] == 0x80 && host[511] == (0x80 ^ 255));
  // TRANSFER_FROM_HOST_3D of a 2x2 box at (1, 1) with an explicit 8-byte stride into offset 0: fenced, the backing then holds the box.
  for (size_t i = 0; i < host.size(); ++i) host[i] = static_cast<uint8_t>(i * 7);
  rig.fake.set_host_copy(d.id, host);
  t.box = {1, 1, 0, 2, 2, 1};
  t.stride = 8;
  mem.first(64).fill(0xEE);
  CHECK(rig.ctx().transfer_from_host_3d(t, ConstByteView(mem.first(256))) == VgpuStatus::Ok);
  CHECK(rig.fake.commands().back().type == wire::kCmdTransferFromHost3d && (rig.fake.commands().back().flags & 1));
  for (uint32_t row = 0; row < 2; ++row)
    for (uint32_t b = 0; b < 8; ++b) CHECK(mem[row * 8 + b] == host[((1 + row) * 16 + 1) * 4 + b]);
  CHECK(mem[16] == 0xEE);   // nothing beyond the box
  // Rules checked before sending: an empty box, resource 0, an unknown context.
  const uint32_t sent = static_cast<uint32_t>(rig.fake.commands().size());
  VgpuTransfer3d bad = t;
  bad.box.d = 0;
  CHECK(rig.ctx().transfer_to_host_3d(bad) == VgpuStatus::BadRequest);
  bad = t;
  bad.resource = 0;
  CHECK(rig.ctx().transfer_to_host_3d(bad) == VgpuStatus::BadRequest);
  bad = t;
  bad.ctx = 77;
  CHECK(rig.ctx().transfer_to_host_3d(bad) == VgpuStatus::BadRequest);
  CHECK(rig.ctx().attach_resource(77, d.id) == VgpuStatus::BadRequest);
  CHECK(rig.ctx().attach_resource(ctx, 0) == VgpuStatus::BadRequest);
  VgpuResources::Create3d e = d;
  e.target = 9;
  CHECK(rig.res().create_3d(e) == VgpuStatus::BadRequest);
  e = d;
  e.depth = 0;
  CHECK(rig.res().create_3d(e) == VgpuStatus::BadRequest);
  CHECK(rig.fake.commands().size() == sent);
  // A box outside the resource: the device's ERR_INVALID_PARAMETER.
  bad = t;
  bad.box = {10, 0, 0, 8, 1, 1};
  CHECK(rig.ctx().transfer_to_host_3d(bad) == VgpuStatus::DeviceError);
  CHECK(rig.fake.commands().back().response == Fake::kErrParameter);
  CHECK(rig.ctx().detach_resource(ctx, d.id) == VgpuStatus::Ok);
  CHECK(rig.fake.contexts()[ctx].attached.empty());
  // A buffer resource (target 0) without backing: created alone.
  VgpuResources::Create3d buffer;
  buffer.id = rig.device.value().resource_ids().allocate();
  buffer.ctx = ctx;
  buffer.target = 0;
  buffer.format = 64;
  buffer.width = 1024;
  buffer.height = 1;
  buffer.depth = 1;
  buffer.array_size = 1;
  CHECK(rig.res().create_3d(buffer) == VgpuStatus::Ok);
  CHECK(rig.fake.resources()[buffer.id].host.size() == 1024);
  CHECK(buffer.id == d.id + 1);   // one counter, never reused
  CHECK(rig.res().unref(d.id) == VgpuStatus::Ok);
  CHECK(no_violations(rig.fake));
}

void test_submit() {
  Rig rig;
  CHECK(rig.start());
  uint32_t plain = 0, ringed = 0;
  CHECK(rig.ctx().create(VgpuContextParams(), &plain) == VgpuStatus::Ok);
  VgpuContextParams p;
  p.capset_id = 4;
  p.num_rings = 4;
  CHECK(rig.ctx().create(p, &ringed) == VgpuStatus::Ok);
  // Inline stream on the global timeline: copied, FLAG_FENCE only.
  uint8_t stream[64];
  for (uint32_t i = 0; i < sizeof(stream); ++i) stream[i] = static_cast<uint8_t>(i + 1);
  VgpuStatus status = VgpuStatus::NotRunning;
  const uint64_t f1 = rig.ctx().submit(plain, ConstByteView(stream, sizeof(stream)), -1, &status);
  CHECK(status == VgpuStatus::Ok && f1 != 0);
  memset(stream, 0, sizeof(stream));   // the stream was copied: the caller may reuse its buffer at once
  CHECK(rig.ctx().wait(f1, 1'000'000) == VgpuStatus::Ok);
  std::vector<Fake::Submit> subs = rig.fake.submits();
  CHECK(subs.size() == 1);
  if (subs.size() == 1) {
    CHECK(subs[0].ctx == plain && subs[0].flags == 1 && subs[0].stream.size() == 64 && subs[0].stream[0] == 1 && subs[0].stream[63] == 64);
    CHECK(subs[0].fence == f1);
  }
  // Ring 2 of the ringed context: FLAG_INFO_RING_IDX and ring_idx 2.
  uint8_t word[4] = {1, 2, 3, 4};
  const uint64_t f2 = rig.ctx().submit(ringed, ConstByteView(word, 4), 2, &status);
  CHECK(status == VgpuStatus::Ok && f2 > f1);
  CHECK(rig.ctx().wait(f2, 1'000'000) == VgpuStatus::Ok);
  subs = rig.fake.submits();
  CHECK(subs.size() == 2 && subs[1].flags == 3 && subs[1].ring == 2 && subs[1].ctx == ringed);
  // Rings that do not exist, a context without rings, -2, a bad context, an oversized inline stream: nothing sent.
  CHECK(rig.ctx().submit(ringed, ConstByteView(word, 4), 4, &status) == 0 && status == VgpuStatus::BadRequest);
  CHECK(rig.ctx().submit(plain, ConstByteView(word, 4), 0, &status) == 0 && status == VgpuStatus::BadRequest);
  CHECK(rig.ctx().submit(plain, ConstByteView(word, 4), -2, &status) == 0 && status == VgpuStatus::BadRequest);
  CHECK(rig.ctx().submit(99, ConstByteView(word, 4), -1, &status) == 0 && status == VgpuStatus::BadRequest);
  // An empty stream is a SUBMIT_3D of size 0: only its fence (section 17 EXECBUFFER with size 0).
  const uint64_t f_empty = rig.ctx().submit(plain, ConstByteView(), -1, &status);
  CHECK(f_empty != 0 && status == VgpuStatus::Ok && rig.ctx().wait(f_empty, 1'000'000) == VgpuStatus::Ok);
  CHECK(rig.fake.submits().back().stream.empty() && rig.fake.submits().back().fence == f_empty);
  std::vector<uint8_t> big(VgpuContexts::kInlineStream + 1, 0);
  CHECK(rig.ctx().submit(plain, ConstByteView(big.data(), big.size()), -1, &status) == 0 && status == VgpuStatus::BadRequest);
  big.resize(VgpuContexts::kInlineStream);   // exactly the slot's room
  CHECK(rig.ctx().submit(plain, ConstByteView(big.data(), big.size()), -1, &status) != 0 && status == VgpuStatus::Ok);
  // A stream in DMA segments the caller owns (two of them), chained after the command.
  driver::DmaBuffer dma;
  CHECK(dma.allocate(rig.memory, 3 * 4096));
  for (uint64_t i = 0; i < dma.size(); ++i) dma.view()[i] = static_cast<uint8_t>(i * 3);
  const VgpuVirtqueue::Segment parts[2] = {{dma.bus(), 8192, false}, {dma.bus() + 8192, 4096, false}};
  const uint64_t f3 = rig.ctx().submit_segments(ringed, ArrayView<const VgpuVirtqueue::Segment>(parts, 2), 0, &status);
  CHECK(status == VgpuStatus::Ok && f3 != 0);
  CHECK(rig.ctx().wait(f3, 1'000'000) == VgpuStatus::Ok);
  subs = rig.fake.submits();
  CHECK(subs.back().stream.size() == 12288 && subs.back().stream[5] == 15 && subs.back().stream[12287] == static_cast<uint8_t>(12287 * 3));
  CHECK(subs.back().ring == 0 && subs.back().flags == 3);
  // Segments beyond 4 MiB, writable or empty segments: refused.
  const VgpuVirtqueue::Segment huge[2] = {{dma.bus(), 4u << 20, false}, {dma.bus(), 1, false}};
  CHECK(rig.ctx().submit_segments(plain, ArrayView<const VgpuVirtqueue::Segment>(huge, 2), -1, &status) == 0 && status == VgpuStatus::BadRequest);
  const VgpuVirtqueue::Segment writable[1] = {{dma.bus(), 16, true}};
  CHECK(rig.ctx().submit_segments(plain, ArrayView<const VgpuVirtqueue::Segment>(writable, 1), -1, &status) == 0);
  const VgpuVirtqueue::Segment empty[1] = {{dma.bus(), 0, false}};
  CHECK(rig.ctx().submit_segments(plain, ArrayView<const VgpuVirtqueue::Segment>(empty, 1), -1, &status) == 0);
  CHECK(rig.ctx().submit_segments(plain, ArrayView<const VgpuVirtqueue::Segment>(), -1, &status) == 0);
  // A destroyed context takes no more work.
  CHECK(rig.ctx().destroy(plain) == VgpuStatus::Ok);
  CHECK(rig.ctx().submit(plain, ConstByteView(word, 4), -1, &status) == 0 && status == VgpuStatus::BadRequest);
  CHECK(no_violations(rig.fake));
}

// Section 6: fences of different rings complete in any order; within one ring, in order.
void test_ring_fences_out_of_order() {
  Rig rig;
  CHECK(rig.start());
  VgpuContextParams p;
  p.capset_id = 4;
  p.num_rings = 2;
  uint32_t ctx = 0;
  CHECK(rig.ctx().create(p, &ctx) == VgpuStatus::Ok);
  rig.fake.auto_answer = false;
  uint8_t word[4] = {};
  VgpuStatus status;
  const uint64_t r0 = rig.ctx().submit(ctx, ConstByteView(word, 4), 0, &status);
  const uint64_t r1 = rig.ctx().submit(ctx, ConstByteView(word, 4), 1, &status);
  CHECK(r0 != 0 && r1 > r0);
  CHECK(!rig.ctx().done(r0) && !rig.ctx().done(r1));
  rig.fake.answer_last();   // ring 1 first
  CHECK(rig.ctx().done(r1));
  CHECK(!rig.ctx().done(r0));   // another ring: not signalled by ring 1's fence
  rig.fake.answer_pending();
  CHECK(rig.ctx().done(r0));
  // A submission whose answer never comes times out; its fence stays undone.
  rig.fake.drop = true;
  const uint64_t lost = rig.ctx().submit(ctx, ConstByteView(word, 4), 0, &status);
  CHECK(lost != 0 && rig.ctx().wait(lost, 10'000) == VgpuStatus::Timeout);
  CHECK(!rig.ctx().done(lost));
}

}  // namespace

int main() {
  test_create_destroy();
  test_context_init_rules();
  test_create_failures();
  test_resources_3d();
  test_submit();
  test_ring_fences_out_of_order();
  if (g_failed) {
    printf("VgpuContextsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuContextsTest: all passed\n");
  return 0;
}
