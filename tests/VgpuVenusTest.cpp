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

// The Venus encoding (VgpuVenusEncoding) and transport (VgpuVenusContext, VgpuVenusRing) of docs/Hardware/Virtual/VirtioGpu.md section 10
// "Venus (capset 4)" and VirtioGpu.Venus.md, against tests/FakeVgpuDevice.hpp with the host model tests/FakeVgpuVenusHost.hpp: the encoding
// rules byte for byte (written here from the companion's tables, not from the encoder), pNext nesting, the generated command table, the ring
// checks the encoder applies, reply decoding under truncation and bit flips; open, shared memory, ring creation and its layout, submission
// with wrap-around, a full ring, IDLE notification at most once per idle timeout, FATAL, the SUBMIT_3D-only commands, replies, indirect
// streams for large commands, ordering in both directions, queue rings and queue submissions, the extra area, the ring monitor, device-memory
// blobs and destruction.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "FakeVgpuVenusHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVenus.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fake = FakeVgpuDevice;
using Host = FakeVgpuVenusHost;
constexpr uint64_t kWindow = 4 * 1024 * 1024;

// The expected bytes, built word by word from the companion's rules.
struct Bytes {
  std::vector<uint8_t> b;
  Bytes& u32(uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
    return *this;
  }
  Bytes& u64(uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
    return *this;
  }
  Bytes& raw(std::initializer_list<uint8_t> v) {
    b.insert(b.end(), v);
    return *this;
  }
};
bool same(ConstByteView got, const Bytes& want) { return got.size() == want.b.size() && memcmp(got.data(), want.b.data(), got.size()) == 0; }

std::vector<uint8_t> venus_capset(uint32_t wire = 1, uint32_t protocol_version = 4) {
  std::vector<uint8_t> c(160, 0);
  auto put = [&](uint32_t at, uint32_t v) { memcpy(&c[at], &v, 4); };
  put(0x000, wire);
  put(0x004, (1u << 22) | (4u << 12) | 300u);   // vk_xml_version
  put(0x008, 1);
  put(0x00c, protocol_version);
  put(0x010, 1);   // supports_blob_id_0
  put(0x094, 1);   // allow_vk_wait_syncs
  put(0x098, 1);   // supports_multiple_timelines
  return c;
}

struct Rig {
  DmaArena memory;
  Fake fake{memory};
  FakeDriverTime time;
  FakeInterruptLines lines;
  VgpuMmioTransport mmio{fake.mmio()};
  std::vector<uint8_t> window = std::vector<uint8_t>(kWindow + 65536);
  Optional<VgpuDevice> device;
  Optional<VgpuResources> resources;
  Optional<VgpuContexts> contexts;
  Optional<VgpuBlobs> blobs;
  Optional<VgpuCapsets> capsets;
  Optional<VgpuVenusContext> venus;
  Optional<Host> host;
  explicit Rig(std::vector<uint8_t> capset = venus_capset(), uint64_t features = Fake::kVirgl | Fake::kBlob | Fake::kContextInit,
               bool with_window = true) {
    fake.offered |= features;
    fake.capsets.push_back({4, 0, capset});
    if (with_window) {
      fake.shm_base = (reinterpret_cast<uint64_t>(window.data()) + 65535) & ~uint64_t{65535};
      fake.shm_length = kWindow;
    }
    host.emplace(fake, time);
    host.value().idle_after_us = 0;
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
    blobs.emplace(device.value(), resources.value(), contexts.value(), memory);
    capsets.emplace(device.value(), memory);
    venus.emplace(device.value(), capsets.value(), contexts.value(), blobs.value(), resources.value(), fake.mapper(), memory);
    return blobs.value().initialize();
  }
  bool open() { return start() && v().open(StringView("venus")) == VgpuVenusStatus::Ok; }
  VgpuVenusContext& v() { return venus.value(); }
  Host& h() { return host.value(); }
};

bool clean(Rig& rig) {
  bool ok = true;
  for (const std::string& s : rig.fake.violations()) {
    printf("  device model: %s\n", s.c_str());
    ok = false;
  }
  for (const std::string& s : rig.h().violations()) {
    printf("  host model: %s\n", s.c_str());
    ok = false;
  }
  return ok;
}

VgpuVenusRing::Params small_ring(uint32_t buffer = 4096, uint32_t order = 4) {
  VgpuVenusRing::Params p;
  p.buffer_size = buffer;
  p.direct_order = order;
  return p;
}

// vkDeviceWaitIdle(device): 8 + 8 bytes.
ConstByteView wait_idle(uint8_t (&buffer)[64], uint64_t device, uint32_t flags = 0) {
  VgpuVenusEncoder enc{ByteView(buffer)};
  enc.command(wire::venus::kVkDeviceWaitIdle, flags);
  enc.handle(device);
  return enc.bytes();
}

// ---------------------------------------------------------------- the generated table

void test_table() {
  using namespace wire::venus;
  uint32_t assigned = 0;
  for (const CommandInfo& c : kCommands) assigned += c.name != nullptr;
  CHECK(assigned == 349);
  CHECK(kCommandTypeCount == 350);
  CHECK(vgpu_venus_command(195) == nullptr);   // the one unassigned value
  CHECK(vgpu_venus_command(350) == nullptr);
  CHECK(strcmp(vgpu_venus_command(188)->name, "vkCreateRingMESA") == 0);
  CHECK(strcmp(vgpu_venus_command(253)->name, "vkWaitRingSeqnoMESA") == 0);
  CHECK(vgpu_venus_command(0)->returns == Returns::Result);
  CHECK(vgpu_venus_command(1)->returns == Returns::Void);
  CHECK(vgpu_venus_command(175)->returns == Returns::U64);   // vkGetBufferDeviceAddress
  CHECK(vgpu_venus_command(301)->returns == Returns::U32);   // vkGetDeferredOperationMaxConcurrencyKHR
  CHECK(vgpu_venus_command(9)->returns == Returns::NotSerializable);
  CHECK(kVkCmdDrawIndirectCountAMD == 165 && kVkCmdDrawIndirectCountKHR == 165);
  CHECK(kVkCmdEndRendering2EXT == 346);
  CHECK(kStructureTypeRingCreateInfoMesa == 1000384000 && kStructureTypeCopyMemoryToImageInfoMesa == 1000384010);
  CHECK(kRingHeadOffset == 0 && kRingTailOffset == 0x40 && kRingStatusOffset == 0x80 && kRingBufferOffset == 0xc0);
  CHECK(kRingStatusIdle == 1 && kRingStatusFatal == 2 && kRingStatusAlive == 4 && kCommandFlagGenerateReply == 1);
}

// ---------------------------------------------------------------- encoding rules

void test_primitives() {
  uint8_t buffer[256];
  {
    VgpuVenusEncoder e{ByteView(buffer)};
    e.command(wire::venus::kVkCmdSetLineWidth);
    e.u8(0x12);
    e.u16(0x3456);
    e.u64(0x1122334455667788ull);
    e.f32_bits(__builtin_bit_cast(uint32_t, 1.0f));
    e.f64_bits(__builtin_bit_cast(uint64_t, -2.0));
    e.handle(0);
    e.bool32(true);
    e.union_tag(2);
    CHECK(e.ok());
    Bytes want;
    want.u32(96).u32(0).u32(0x12).u32(0x3456).u64(0x1122334455667788ull).u32(0x3f800000).u64(0xc000000000000000ull).u64(0).u32(1).u32(2);
    CHECK(same(e.bytes(), want));
  }
  {
    // Strings count their NUL; padding once after the bytes.
    VgpuVenusEncoder e{ByteView(buffer)};
    e.string(StringView("abc"));
    e.string(StringView("abcd"));
    e.null_string();
    e.blob(ConstByteView(reinterpret_cast<const uint8_t*>("xyz12"), 5));
    const uint16_t shorts[3] = {1, 2, 3};
    e.array_u16(ArrayView<const uint16_t>(shorts));
    CHECK(e.ok());
    Bytes want;
    want.u64(4).raw({'a', 'b', 'c', 0});
    want.u64(5).raw({'a', 'b', 'c', 'd', 0, 0, 0, 0});
    want.u64(0);
    want.u64(5).raw({'x', 'y', 'z', '1', '2', 0, 0, 0});
    want.u64(3).raw({1, 0, 2, 0, 3, 0, 0, 0});
    CHECK(same(e.bytes(), want));
  }
  {
    // pNext in nested order: each structure's tail follows everything chained after it.
    VgpuVenusEncoder e{ByteView(buffer)};
    e.chain_begin(100);
    e.chain_begin(200);
    e.chain_end();
    e.u32(0xBB);
    e.u32(0xAA);
    Bytes want;
    want.u64(1).u32(100).u64(1).u32(200).u64(0).u32(0xBB).u32(0xAA);
    CHECK(same(e.bytes(), want));
  }
  {
    // Unassigned type, undefined flags, raw data not a multiple of 4: refused, and the failure sticks.
    VgpuVenusEncoder a{ByteView(buffer)};
    a.command(195);
    a.u32(1);
    CHECK(!a.ok());
    VgpuVenusEncoder b{ByteView(buffer)};
    b.command(20, 2);
    CHECK(!b.ok());
    VgpuVenusEncoder c{ByteView(buffer)};
    const uint8_t odd[3] = {1, 2, 3};
    c.raw(ConstByteView(odd));
    CHECK(!c.ok());
    uint8_t tiny[12];
    VgpuVenusEncoder d{ByteView(tiny)};
    d.command(20);
    d.handle(5);
    CHECK(!d.ok());
    d.u32(1);
    CHECK(!d.ok());
  }
}

void test_mesa_commands() {
  using namespace wire::venus;
  uint8_t buffer[512];
  {
    VgpuVenusRingInfo info;
    info.resource = 7;
    info.size = 0x1000;
    info.idle_timeout_ns = 1'000'000;
    info.head = 0;
    info.tail = 0x40;
    info.status = 0x80;
    info.buffer = 0xc0;
    info.buffer_size = 0x800;
    info.extra = 0x8c0;
    info.extra_size = 4;
    info.monitor_period_us = 3'000'000;
    info.has_priority = true;
    info.priority = -3;
    VgpuVenusEncoder e{ByteView(buffer)};
    e.create_ring(0x55, info);
    CHECK(e.ok());
    Bytes want;
    want.u32(188).u32(0).u64(0x55).u64(1).u32(1000384000);
    want.u64(1).u32(1000384006).u64(1).u32(1000384007).u64(0).u32(static_cast<uint32_t>(-3)).u32(3'000'000);
    want.u32(0).u32(7).u64(0).u64(0x1000).u64(1'000'000).u64(0).u64(0x40).u64(0x80).u64(0xc0).u64(0x800).u64(0x8c0).u64(4);
    CHECK(same(e.bytes(), want));
    // The ring checks the encoder applies.
    const char* why = nullptr;
    VgpuVenusRingInfo bad = info;
    bad.buffer_size = 0x600;
    CHECK(!vgpu_venus_ring_info_valid(bad, &why) && why);
    bad = info;
    bad.tail = 0x42;
    CHECK(!vgpu_venus_ring_info_valid(bad));
    bad = info;
    bad.status = 0x100;   // inside the buffer
    CHECK(!vgpu_venus_ring_info_valid(bad));
    bad = info;
    bad.extra = 0x1000;   // beyond the end
    CHECK(!vgpu_venus_ring_info_valid(bad));
    bad = info;
    bad.size = 64ull << 20;
    bad.buffer_size = 32ull << 20;
    CHECK(!vgpu_venus_ring_info_valid(bad));
    bad = info;
    bad.offset = ~uint64_t{0};
    CHECK(!vgpu_venus_ring_info_valid(bad));
    VgpuVenusEncoder refused{ByteView(buffer)};
    bad = info;
    bad.buffer_size = 0;
    refused.create_ring(1, bad);
    CHECK(!refused.ok());
  }
  {
    VgpuVenusEncoder e{ByteView(buffer)};
    const VgpuVenusStream streams[2] = {{3, 0x10, 0x20}, {4, 0, 8}};
    const uint64_t positions[2] = {0, 64};
    const VgpuVenusStreamDependency deps[1] = {{0, 1}};
    e.execute_command_streams(ArrayView<const VgpuVenusStream>(streams), ArrayView<const uint64_t>(positions),
                              ArrayView<const VgpuVenusStreamDependency>(deps));
    Bytes want;
    want.u32(180).u32(0).u32(2).u64(2).u32(3).u64(0x10).u64(0x20).u32(4).u64(0).u64(8).u64(2).u64(0).u64(64).u32(1).u64(1).u32(0).u32(1).u32(0);
    CHECK(e.ok() && same(e.bytes(), want));
    VgpuVenusEncoder f{ByteView(buffer)};
    f.execute_command_streams(ArrayView<const VgpuVenusStream>(streams), ArrayView<const uint64_t>(positions).first(1),
                              ArrayView<const VgpuVenusStreamDependency>());
    CHECK(!f.ok());   // reply positions: none or one per stream
    VgpuVenusEncoder g{ByteView(buffer)};
    g.execute_command_streams(ArrayView<const VgpuVenusStream>(streams), ArrayView<const uint64_t>(), ArrayView<const VgpuVenusStreamDependency>(), 1);
    CHECK(!g.ok());   // no flag bits are defined
  }
  {
    VgpuVenusEncoder e{ByteView(buffer)};
    e.set_reply_command_stream(VgpuVenusStream{9, 0x40, 0x100});
    e.seek_reply_command_stream(12);
    e.notify_ring(3, 0x80);
    e.write_ring_extra(3, 0, 0xdead);
    e.submit_virtqueue_seqno(3, 1);
    e.wait_virtqueue_seqno(1);
    e.wait_ring_seqno(3, 0x80);
    e.destroy_ring(3);
    e.reset_fence_resource(10, 11);
    e.wait_semaphore_resource(10, 12);
    e.import_semaphore_resource(10, 12, 44);
    e.get_memory_resource_properties(10, 45, true);
    CHECK(e.ok());
    Bytes want;
    want.u32(178).u32(0).u64(1).u32(9).u64(0x40).u64(0x100);
    want.u32(179).u32(0).u64(12);
    want.u32(190).u32(0).u64(3).u32(0x80).u32(0);
    want.u32(191).u32(0).u64(3).u64(0).u32(0xdead);
    want.u32(251).u32(0).u64(3).u64(1);
    want.u32(252).u32(0).u64(1);
    want.u32(253).u32(0).u64(3).u64(0x80);
    want.u32(189).u32(0).u64(3);
    want.u32(244).u32(0).u64(10).u64(11);
    want.u32(245).u32(0).u64(10).u64(12);
    want.u32(246).u32(0).u64(10).u64(1).u32(1000384004).u64(0).u64(12).u32(44);
    want.u32(192).u32(1).u64(10).u32(45).u64(1).u32(1000384001).u64(1).u32(1000384003).u64(0);
    CHECK(same(e.bytes(), want));
    VgpuVenusEncoder n{ByteView(buffer)};
    n.notify_ring(3, 1, 1);
    CHECK(!n.ok());
  }
  {
    // Host image copies (VkImageSubresourceLayers, VkOffset3D, VkExtent3D after the row layout).
    VgpuVenusImageRegion r;
    r.row_length = 1;
    r.image_height = 2;
    r.aspect_mask = 3;
    r.mip_level = 4;
    r.base_array_layer = 5;
    r.layer_count = 6;
    r.x = -7;
    r.y = 8;
    r.z = 9;
    r.width = 10;
    r.height = 11;
    r.depth = 12;
    VgpuVenusEncoder e{ByteView(buffer)};
    e.copy_image_to_memory(20, 0, 21, 2, r, 6);
    Bytes want;
    want.u32(297).u32(1).u64(20).u64(1).u32(1000384008).u64(0).u32(0).u64(21).u32(2);
    want.u32(1).u32(2).u32(3).u32(4).u32(5).u32(6).u32(static_cast<uint32_t>(-7)).u32(8).u32(9).u32(10).u32(11).u32(12);
    want.u64(6).u64(6);
    CHECK(e.ok() && same(e.bytes(), want));
    const uint8_t data[5] = {1, 2, 3, 4, 5};
    const VgpuVenusMemoryToImageCopy copy{ConstByteView(data), r};
    VgpuVenusEncoder f{ByteView(buffer)};
    f.copy_memory_to_image(20, 0, 21, 2, ArrayView<const VgpuVenusMemoryToImageCopy>(&copy, 1));
    Bytes w2;
    w2.u32(298).u32(1).u64(20).u64(1).u32(1000384010).u64(0).u32(0).u64(21).u32(2).u32(1).u64(1);
    w2.u32(1000384009).u64(0).u64(5).u64(5).raw({1, 2, 3, 4, 5, 0, 0, 0});
    w2.u32(1).u32(2).u32(3).u32(4).u32(5).u32(6).u32(static_cast<uint32_t>(-7)).u32(8).u32(9).u32(10).u32(11).u32(12);
    CHECK(f.ok() && same(f.bytes(), w2));
  }
}

void test_decoder() {
  Bytes reply;
  reply.u32(192).u32(0).u64(1).u32(1000384001).u64(1).u32(1000384003).u64(0).u64(0x12345).u32(0x7);
  VgpuVenusMemoryResourceProperties p;
  CHECK(vgpu_venus_decode_memory_resource_properties(ConstByteView(reply.b.data(), reply.b.size()), &p));
  CHECK(p.result == 0 && p.memory_type_bits == 7 && p.has_allocation_size && p.allocation_size == 0x12345);
  // Every truncation fails.
  for (size_t n = 0; n < reply.b.size(); ++n) CHECK(!vgpu_venus_decode_memory_resource_properties(ConstByteView(reply.b.data(), n), &p));
  // Bit flips: never a read beyond the reply; flips in the type, the counts and the sTypes are caught.
  for (size_t i = 0; i < reply.b.size(); ++i)
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = reply.b;
      flipped[i] ^= static_cast<uint8_t>(1u << bit);
      const bool ok = vgpu_venus_decode_memory_resource_properties(ConstByteView(flipped.data(), flipped.size()), &p);
      // The type, the pointer count, the sType, the chained sType and its own (empty) chain. (A chain count flipped to 0 reads as a
      // reply without the chained structure: indistinguishable, since a reply buffer is larger than its reply.)
      const bool structural = i < 4 || (i >= 8 && i < 20) || (i >= 28 && i < 40);
      if (structural) CHECK(!ok);
    }
  Bytes copy;
  copy.u32(297).u32(0).u64(5).raw({1, 2, 3, 4, 5, 0, 0, 0});
  uint8_t out[8];
  uint64_t n = 0;
  int32_t result = -1;
  CHECK(vgpu_venus_decode_copy_image_to_memory(ConstByteView(copy.b.data(), copy.b.size()), &result, ByteView(out), &n));
  CHECK(result == 0 && n == 5 && out[4] == 5);
  CHECK(!vgpu_venus_decode_copy_image_to_memory(ConstByteView(copy.b.data(), copy.b.size()), &result, ByteView(out).first(4), &n));
  for (size_t k = 0; k < copy.b.size() - 3; ++k) CHECK(!vgpu_venus_decode_copy_image_to_memory(ConstByteView(copy.b.data(), k), &result, ByteView(out), &n));
  Bytes r;
  r.u32(298).u32(static_cast<uint32_t>(-2));
  CHECK(vgpu_venus_decode_result(ConstByteView(r.b.data(), r.b.size()), 298, &result) && result == -2);
  CHECK(!vgpu_venus_decode_result(ConstByteView(r.b.data(), r.b.size()), 1, &result));   // vkDestroyInstance returns nothing
  CHECK(!vgpu_venus_decode_result(ConstByteView(r.b.data(), 6), 298, &result));
  VgpuVenusObjectIds ids;
  CHECK(ids.next() == 1 && ids.next() == 2 && ids.last() == 2);
}

// ---------------------------------------------------------------- open and shared memory

void test_open() {
  {
    Rig rig(venus_capset(), Fake::kVirgl | Fake::kBlob);   // no CONTEXT_INIT
    CHECK(rig.start());
    CHECK(rig.v().open(StringView("v")) == VgpuVenusStatus::Unsupported);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0);
  }
  {
    Rig rig(venus_capset(), Fake::kVirgl | Fake::kBlob | Fake::kContextInit, false);   // no HOST_VISIBLE window
    CHECK(rig.start());
    CHECK(rig.v().open(StringView("v")) == VgpuVenusStatus::Unsupported);
  }
  {
    Rig rig(venus_capset(0));   // wire_format_version 0
    CHECK(rig.start());
    CHECK(rig.v().open(StringView("v")) == VgpuVenusStatus::Unsupported);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0);
  }
  {
    Rig rig;
    CHECK(rig.open());
    const auto contexts = rig.fake.contexts();
    CHECK(contexts.size() == 1 && contexts.begin()->second.capset == 4);
    CHECK(rig.v().capset().supports_blob_id_0());
    VgpuVenusShmem shmem;
    CHECK(rig.v().create_shmem(100, &shmem) == VgpuVenusStatus::Ok);
    CHECK(shmem.size == 4096 && shmem.memory.valid());
    const auto res = rig.fake.resources();
    const auto it = res.find(shmem.resource);
    CHECK(it != res.end() && it->second.blob_mem == 2 && it->second.blob_flags == 1 && it->second.blob_id == 0 && it->second.mapped);
    rig.v().destroy_shmem(shmem);
    CHECK(rig.fake.resources().count(it->first) == 0);
    rig.v().close();
    CHECK(rig.fake.contexts().empty());
    CHECK(clean(rig));
  }
}

// ---------------------------------------------------------------- rings

void test_ring_create_and_submit() {
  Rig rig;
  CHECK(rig.open());
  VgpuVenusRing ring(rig.v());
  VgpuVenusRing::Params bad = small_ring(3000);
  CHECK(ring.create(bad) == VgpuVenusStatus::BadRequest);
  CHECK(ring.create(small_ring()) == VgpuVenusStatus::Ok);
  const Host::Ring* hr = rig.h().ring(ring.id());
  CHECK(hr != nullptr);
  if (hr) {
    CHECK(hr->head == 0 && hr->tail == 0x40 && hr->status == 0x80 && hr->buffer == 0xc0 && hr->buffer_size == 4096);
    CHECK(hr->extra == 0xc0 + 4096 && hr->extra_size == 4 && hr->idle_ns == 1'000'000 && hr->resource == ring.resource());
    CHECK(hr->size == 0xc0 + 4096 + 4 && hr->monitor_us == 0 && !hr->has_priority);
  }
  // vkCreateRingMESA went by SUBMIT_3D on ring 0 (FLAG_INFO_RING_IDX, ring 0).
  const auto submits = rig.fake.submits();
  CHECK(!submits.empty() && submits.back().ring == 0 && (submits.back().flags & 2u) != 0);
  uint8_t buffer[64];
  uint32_t seqno = 0;
  CHECK(ring.submit(wait_idle(buffer, 77), &seqno) == VgpuVenusStatus::Ok);
  CHECK(seqno == 16 && ring.tail() == 16);
  CHECK(ring.wait(seqno) == VgpuVenusStatus::Ok);
  CHECK(ring.head() == 16 && ring.done(seqno));
  CHECK(rig.h().executed().size() == 1 && rig.h().executed()[0] == wire::venus::kVkDeviceWaitIdle);
  // Malformed, and the SUBMIT_3D-only commands, never reach the ring.
  const uint8_t short_cmd[4] = {20, 0, 0, 0};
  CHECK(ring.submit(ConstByteView(short_cmd), &seqno) == VgpuVenusStatus::BadRequest);
  uint8_t notify[64];
  VgpuVenusEncoder e{ByteView(notify)};
  e.notify_ring(ring.id(), 0);
  CHECK(ring.submit(e.bytes(), &seqno) == VgpuVenusStatus::BadRequest);
  VgpuVenusEncoder d{ByteView(notify)};
  d.destroy_ring(ring.id());
  CHECK(ring.submit(d.bytes(), &seqno) == VgpuVenusStatus::BadRequest);
  CHECK(ring.tail() == 16);
  CHECK(!rig.h().fatal());
  CHECK(ring.destroy() == VgpuVenusStatus::Ok);
  CHECK(rig.h().ring_count() == 0);
  CHECK(clean(rig));
}

void test_wrap() {
  Rig rig;
  CHECK(rig.open());
  VgpuVenusRing ring(rig.v());
  CHECK(ring.create(small_ring(64, 0)) == VgpuVenusStatus::Ok);   // 64 bytes: four commands of 16 bytes fill it
  uint8_t buffer[64];
  uint32_t last = 0;
  for (uint64_t i = 0; i < 40; ++i) {
    uint32_t seqno = 0;
    CHECK(ring.submit(wait_idle(buffer, 1000 + i), &seqno) == VgpuVenusStatus::Ok);
    CHECK(seqno == last + 16);
    last = seqno;
  }
  CHECK(ring.wait(last) == VgpuVenusStatus::Ok);
  CHECK(rig.h().executed().size() == 40);
  CHECK(ring.head() == 640 && !rig.h().fatal());
  // Commands larger than the whole buffer (here the direct limit too) go through a blob of their own.
  uint8_t five[80];
  for (int i = 0; i < 5; ++i) memcpy(five + 16 * i, wait_idle(buffer, 2000 + i).data(), 16);
  CHECK(ring.submit(ConstByteView(five), &last) == VgpuVenusStatus::Ok);
  CHECK(ring.wait(last) == VgpuVenusStatus::Ok);
  CHECK(rig.h().indirect_streams() == 1 && rig.h().executed().size() == 46);   // 40, the execute command, the five inside
  CHECK(clean(rig));
}

void test_full_ring() {
  Rig rig;
  CHECK(rig.open());
  VgpuVenusRing ring(rig.v());
  CHECK(ring.create(small_ring(64, 0)) == VgpuVenusStatus::Ok);
  rig.h().running = false;   // the host stops consuming
  uint8_t buffer[64];
  uint32_t seqno = 0;
  for (int i = 0; i < 4; ++i) CHECK(ring.submit(wait_idle(buffer, 5), &seqno) == VgpuVenusStatus::Ok);
  const uint64_t before = rig.time.now_us();
  CHECK(ring.submit(wait_idle(buffer, 5), &seqno) == VgpuVenusStatus::Timeout);
  CHECK(rig.time.now_us() - before >= VgpuVenusContext::kWaitUs);
  CHECK(ring.tail() == 64);   // nothing written beyond what fits
  CHECK(ring.wait(64, 100'000) == VgpuVenusStatus::Timeout);
  rig.h().running = true;
  CHECK(ring.submit(wait_idle(buffer, 5), &seqno) == VgpuVenusStatus::Ok && seqno == 80);
  CHECK(ring.wait(seqno) == VgpuVenusStatus::Ok);
  CHECK(clean(rig));
}

void test_idle_notify() {
  Rig rig;
  CHECK(rig.open());
  VgpuVenusRing ring(rig.v());
  CHECK(ring.create(small_ring()) == VgpuVenusStatus::Ok);
  uint8_t buffer[64];
  uint32_t seqno = 0;
  // Not idle: no notification.
  CHECK(ring.submit(wait_idle(buffer, 1), &seqno) == VgpuVenusStatus::Ok);
  CHECK(ring.wait(seqno) == VgpuVenusStatus::Ok);
  CHECK(ring.notifications() == 0 && rig.h().ring(ring.id())->notifies == 0);
  // The host sleeps: the submission notifies it (vkNotifyRingMESA on ring 0 naming the new tail).
  rig.h().sleep(ring.id());
  CHECK(ring.submit(wait_idle(buffer, 2), &seqno) == VgpuVenusStatus::Ok);
  CHECK(ring.notifications() == 1 && rig.h().ring(ring.id())->notifies == 1);
  const auto submits = rig.fake.submits();
  CHECK(submits.back().ring == 0 && submits.back().stream.size() == 24);
  uint32_t notified_seqno = 0;
  memcpy(&notified_seqno, submits.back().stream.data() + 16, 4);
  CHECK(notified_seqno == seqno);
  CHECK(ring.wait(seqno) == VgpuVenusStatus::Ok);
  // Asleep again at once: within the idle timeout the submission does not notify; the wait notifies once the period has passed.
  rig.h().sleep(ring.id());
  CHECK(ring.submit(wait_idle(buffer, 3), &seqno) == VgpuVenusStatus::Ok);
  CHECK(ring.notifications() == 1);
  CHECK(ring.wait(seqno) == VgpuVenusStatus::Ok);
  CHECK(ring.notifications() == 2);
  // The host's own idle timeout.
  rig.h().idle_after_us = 2'000;
  rig.time.advance(10'000);
  CHECK((ring.status() & wire::venus::kRingStatusIdle) != 0);
  rig.time.advance(1'000'000);
  CHECK(ring.submit(wait_idle(buffer, 4), &seqno) == VgpuVenusStatus::Ok);
  CHECK(ring.notifications() == 3);
  CHECK(ring.wait(seqno) == VgpuVenusStatus::Ok);
  CHECK(clean(rig));
}

void test_fatal() {
  Rig rig;
  CHECK(rig.open());
  VgpuVenusRing ring(rig.v());
  CHECK(ring.create(small_ring()) == VgpuVenusStatus::Ok);
  // vkEnumerateInstanceVersion with a wrong pointer count: a decode failure in the ring.
  uint8_t buffer[64];
  VgpuVenusEncoder e{ByteView(buffer)};
  e.command(wire::venus::kVkEnumerateInstanceVersion);
  e.count(2);
  uint32_t seqno = 0;
  CHECK(ring.submit(e.bytes(), &seqno) == VgpuVenusStatus::Ok);
  CHECK(ring.wait(seqno) == VgpuVenusStatus::Fatal);
  CHECK(rig.h().fatal() && rig.v().fatal());
  CHECK((ring.status() & wire::venus::kRingStatusFatal) != 0);
  CHECK(ring.submit(wait_idle(buffer, 1), &seqno) == VgpuVenusStatus::Fatal);
  CHECK(rig.v().submit_cpu(ConstByteView(buffer).first(16)) == VgpuVenusStatus::Fatal);
  VgpuVenusRing second(rig.v());
  CHECK(second.create(small_ring()) == VgpuVenusStatus::Fatal);
  CHECK(ring.destroy() == VgpuVenusStatus::Ok);   // nothing sent to a fatal context; the memory is released
  CHECK(clean(rig));
}

void test_fatal_seen_on_submit() {
  Rig rig;
  CHECK(rig.open());
  VgpuVenusRing ring(rig.v());
  CHECK(ring.create(small_ring()) == VgpuVenusStatus::Ok);
  uint8_t buffer[64];
  VgpuVenusEncoder e{ByteView(buffer)};
  e.command(wire::venus::kVkCreateInstance);   // not a command this host runs: fatal
  uint32_t seqno = 0;
  CHECK(ring.submit(e.bytes(), &seqno) == VgpuVenusStatus::Ok);
  rig.time.advance(1'000);   // the host thread runs
  CHECK(rig.h().fatal());
  CHECK(ring.submit(wait_idle(buffer, 1), &seqno) == VgpuVenusStatus::Fatal);   // status read after the tail store
  CHECK(rig.v().fatal());
  CHECK(clean(rig));
}

void test_replies() {
  Rig rig;
  CHECK(rig.open());
  VgpuVenusRing ring(rig.v());
  CHECK(ring.create(small_ring()) == VgpuVenusStatus::Ok);
  uint8_t command[64];
  VgpuVenusEncoder e{ByteView(command)};
  e.command(wire::venus::kVkEnumerateInstanceVersion, wire::venus::kCommandFlagGenerateReply);
  e.count(1);   // pApiVersion: an output, its count only
  uint8_t reply[64] = {};
  CHECK(ring.call(e.bytes(), ByteView(reply)) == VgpuVenusStatus::Ok);
  VgpuVenusDecoder in{ConstByteView(reply)};
  CHECK(in.command(wire::venus::kVkEnumerateInstanceVersion));
  CHECK(in.result() == 0);
  CHECK(in.count(1) == 1);
  CHECK(in.u32() == Host::kApiVersion && in.ok());
  // The reply stream was named first, in the same submission.
  const auto executed = rig.h().executed();
  CHECK(executed.size() == 2 && executed[0] == wire::venus::kVkSetReplyCommandStreamMESA);
  // vkGetMemoryResourcePropertiesMESA with the allocation size chained.
  VgpuVenusEncoder g{ByteView(command)};
  g.get_memory_resource_properties(1, 0x21, true);
  CHECK(ring.call(g.bytes(), ByteView(reply)) == VgpuVenusStatus::Ok);
  VgpuVenusMemoryResourceProperties p;
  CHECK(vgpu_venus_decode_memory_resource_properties(ConstByteView(reply), &p));
  CHECK(p.memory_type_bits == 7 && p.has_allocation_size && p.allocation_size == 0x10021);
  // A command without GENERATE_REPLY, an empty or unaligned reply: refused.
  CHECK(ring.call(wait_idle(command, 1), ByteView(reply)) == VgpuVenusStatus::BadRequest);
  CHECK(ring.call(g.bytes(), ByteView()) == VgpuVenusStatus::BadRequest);
  CHECK(ring.call(g.bytes(), ByteView(reply).first(6)) == VgpuVenusStatus::BadRequest);
  // A larger reply buffer replaces the reply blob.
  std::vector<uint8_t> image_reply(8192);
  VgpuVenusImageRegion region;
  region.width = region.height = region.depth = 1;
  region.layer_count = 1;
  uint8_t copy_cmd[160];
  VgpuVenusEncoder ci{ByteView(copy_cmd)};
  ci.copy_image_to_memory(1, 0, 2, 1, region, 5000);
  CHECK(ci.ok());
  CHECK(ring.call(ci.bytes(), ByteView(image_reply.data(), image_reply.size())) == VgpuVenusStatus::Ok);
  int32_t result = -1;
  std::vector<uint8_t> data(5000);
  uint64_t n = 0;
  CHECK(vgpu_venus_decode_copy_image_to_memory(ConstByteView(image_reply.data(), image_reply.size()), &result, ByteView(data.data(), data.size()), &n));
  CHECK(result == 0 && n == 5000 && data[0] == 0xA0 && data[1] == 0xA1);
  CHECK(!rig.h().fatal());
  CHECK(clean(rig));
}

void test_indirect() {
  Rig rig;
  CHECK(rig.open());
  VgpuVenusRing ring(rig.v());
  CHECK(ring.create(small_ring(4096, 4)) == VgpuVenusStatus::Ok);
  CHECK(ring.direct_limit() == 256);
  std::vector<uint8_t> pixels(1000);
  for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<uint8_t>(i * 7);
  VgpuVenusImageRegion region;
  region.width = 10;
  region.height = 25;
  region.depth = 1;
  region.layer_count = 1;
  const VgpuVenusMemoryToImageCopy copy{ConstByteView(pixels.data(), pixels.size()), region};
  std::vector<uint8_t> command(2048);
  VgpuVenusEncoder e{ByteView(command.data(), command.size())};
  e.copy_memory_to_image(1, 0, 2, 1, ArrayView<const VgpuVenusMemoryToImageCopy>(&copy, 1), 0);
  CHECK(e.ok() && e.size() > 256);
  const uint32_t resources_before = static_cast<uint32_t>(rig.fake.resources().size());
  uint32_t seqno = 0;
  CHECK(ring.submit(e.bytes(), &seqno) == VgpuVenusStatus::Ok);
  // Only vkExecuteCommandStreamsMESA went into the ring: 8 + 4 + 8 + 20 + 8 + 4 + 8 + 4 bytes.
  CHECK(seqno == 64);
  CHECK(rig.fake.resources().size() == resources_before + 1);
  CHECK(ring.pending_blobs() == 1 || ring.done(seqno));
  CHECK(ring.wait(seqno) == VgpuVenusStatus::Ok);
  CHECK(rig.h().indirect_streams() == 1);
  CHECK(rig.h().copies_to_image().size() == 1 && rig.h().copies_to_image()[0] == pixels);
  CHECK(ring.pending_blobs() == 0);
  CHECK(rig.fake.resources().size() == resources_before);   // the blob is gone once head passed it
  CHECK(clean(rig));
}

void test_ordering() {
  Rig rig;
  CHECK(rig.open());
  VgpuVenusRing ring(rig.v());
  CHECK(ring.create(small_ring()) == VgpuVenusStatus::Ok);
  // A hand-written wait for virtqueue seqno 2: the ring stalls on it.
  uint8_t buffer[64];
  VgpuVenusEncoder e{ByteView(buffer)};
  e.wait_virtqueue_seqno(2);
  uint32_t stalled = 0;
  CHECK(ring.submit(e.bytes(), &stalled) == VgpuVenusStatus::Ok);
  CHECK(ring.wait(stalled, 50'000) == VgpuVenusStatus::Timeout);
  // The roundtrip counter starts at 1: the first order_after_virtqueue does not release it, the second does.
  uint32_t first = 0, second = 0;
  CHECK(ring.order_after_virtqueue(&first) == VgpuVenusStatus::Ok);
  CHECK(rig.h().ring(ring.id())->virtqueue_seqno == 1);
  CHECK(ring.wait(stalled, 50'000) == VgpuVenusStatus::Timeout);
  CHECK(ring.order_after_virtqueue(&second) == VgpuVenusStatus::Ok);
  CHECK(rig.h().ring(ring.id())->virtqueue_seqno == 2);
  CHECK(ring.wait(second) == VgpuVenusStatus::Ok);
  // Step 8: a wait stream only while head has not passed the seqno.
  uint8_t stream[32];
  uint64_t bytes = 99;
  CHECK(ring.wait_stream(second, ByteView(stream), &bytes) == VgpuVenusStatus::Ok && bytes == 0);
  rig.h().running = false;
  uint32_t later = 0;
  CHECK(ring.submit(wait_idle(buffer, 1), &later) == VgpuVenusStatus::Ok);
  CHECK(ring.wait_stream(later, ByteView(stream), &bytes) == VgpuVenusStatus::Ok && bytes == 24);
  Bytes want;
  want.u32(253).u32(0).u64(ring.id()).u64(later);
  CHECK(same(ConstByteView(stream).first(bytes), want));
  rig.h().running = true;
  // Sent by SUBMIT_3D, the host waits for the ring.
  CHECK(rig.v().submit_stream(ConstByteView(stream).first(bytes), -1, nullptr) == VgpuVenusStatus::Ok);
  CHECK(ring.done(later) && !rig.h().fatal());
  // A wait for a seqno the ring never reaches is unsatisfiable: the host gives up on the context.
  VgpuVenusEncoder never{ByteView(stream)};
  never.wait_ring_seqno(ring.id(), later + 1000);
  CHECK(rig.v().submit_stream(never.bytes(), -1, nullptr) == VgpuVenusStatus::Ok);
  CHECK(rig.h().fatal());
  CHECK(clean(rig));
}

void test_queues() {
  Rig rig;
  CHECK(rig.open());
  VgpuVenusRing ring(rig.v());
  CHECK(ring.create(small_ring()) == VgpuVenusStatus::Ok);
  const uint32_t q = rig.v().bind_queue_ring();
  CHECK(q == 1 && rig.v().queue_ring_bound(1) && !rig.v().queue_ring_bound(0));
  uint8_t buffer[64];
  VgpuVenusEncoder e{ByteView(buffer)};
  e.command(wire::venus::kVkQueueSubmit);
  e.handle(9);   // queue
  e.u32(0);      // submitCount
  e.count(0);    // pSubmits
  e.handle(0);   // fence
  uint64_t fence = 0;
  CHECK(ring.submit_to_queue(e.bytes(), 2, &fence) == VgpuVenusStatus::BadRequest);   // ring 2 is not bound
  uint8_t other[64];
  CHECK(ring.submit_to_queue(wait_idle(other, 1), q, &fence) == VgpuVenusStatus::BadRequest);   // not a queue submission
  CHECK(ring.submit_to_queue(e.bytes(), q, &fence) == VgpuVenusStatus::Ok && fence != 0);
  const auto submits = rig.fake.submits();
  CHECK(submits.back().ring == q && submits.back().stream.size() == 24);
  uint32_t type = 0;
  uint64_t ring_id = 0, seqno = 0;
  memcpy(&type, submits.back().stream.data(), 4);
  memcpy(&ring_id, submits.back().stream.data() + 8, 8);
  memcpy(&seqno, submits.back().stream.data() + 16, 8);
  CHECK(type == wire::venus::kVkWaitRingSeqnoMESA && ring_id == ring.id() && seqno == ring.tail());
  CHECK(rig.v().wait_fence(fence, 1'000'000) == VgpuStatus::Ok);
  CHECK(ring.done(static_cast<uint32_t>(seqno)));
  CHECK(!rig.h().executed().empty() && rig.h().executed().back() == wire::venus::kVkQueueSubmit);
  // 63 queue rings, then none.
  uint32_t bound = 1;
  while (rig.v().bind_queue_ring() != 0) ++bound;
  CHECK(bound == 63);
  rig.v().release_queue_ring(5);
  CHECK(rig.v().bind_queue_ring() == 5);
  CHECK(clean(rig));
}

void test_extra_and_monitor() {
  {
    Rig rig;
    CHECK(rig.open());
    VgpuVenusRing ring(rig.v());
    CHECK(ring.create(small_ring()) == VgpuVenusStatus::Ok);
    CHECK(ring.write_extra(0, 0x5150) == VgpuVenusStatus::Ok);
    CHECK(ring.read_extra(0).has_value() && ring.read_extra(0).value() == 0x5150);
    CHECK(ring.write_extra(4, 1) == VgpuVenusStatus::BadRequest);
    CHECK(!ring.read_extra(2).has_value());
    CHECK(clean(rig));
  }
  {
    // Priority needs spec version 2.
    Rig rig(venus_capset(1, 1));
    CHECK(rig.open());
    VgpuVenusRing ring(rig.v());
    VgpuVenusRing::Params p = small_ring();
    p.has_priority = true;
    CHECK(ring.create(p) == VgpuVenusStatus::Unsupported);
  }
  {
    // A monitor that stops reporting: the wait gives up at the first warning point.
    Rig rig;
    CHECK(rig.open());
    VgpuVenusRing ring(rig.v());
    VgpuVenusRing::Params p = small_ring();
    p.monitor_period_us = 3'000'000;
    p.has_priority = true;
    p.priority = 1;
    CHECK(ring.create(p) == VgpuVenusStatus::Ok);
    const Host::Ring* hr = rig.h().ring(ring.id());
    CHECK(hr && hr->monitor_us == 3'000'000 && hr->has_priority && hr->priority == 1);
    uint8_t buffer[64];
    uint32_t seqno = 0;
    CHECK(ring.submit(wait_idle(buffer, 1), &seqno) == VgpuVenusStatus::Ok);
    CHECK(ring.wait(seqno) == VgpuVenusStatus::Ok);
    // A slow host that is alive: a timeout, not Lost.
    rig.h().running = false;
    CHECK(ring.submit(wait_idle(buffer, 2), &seqno) == VgpuVenusStatus::Ok);
    rig.time.at(1'000'000, [&] { rig.h().running = true; });
    CHECK(ring.wait(seqno, 60'000'000) == VgpuVenusStatus::Ok);
    rig.h().running = false;
    rig.h().monitor_dead = true;
    CHECK(ring.submit(wait_idle(buffer, 3), &seqno) == VgpuVenusStatus::Ok);
    const uint64_t before = rig.time.now_us();
    CHECK(ring.wait(seqno, 60'000'000) == VgpuVenusStatus::Lost);
    CHECK(rig.time.now_us() - before >= VgpuVenusRing::kWarningUs && rig.time.now_us() - before < 2 * VgpuVenusRing::kWarningUs);
    CHECK(clean(rig));
  }
}

void test_memory_blobs() {
  Rig rig(venus_capset(), Fake::kVirgl | Fake::kBlob | Fake::kContextInit | Fake::kBlobAlignment);
  rig.fake.blob_alignment = 0x10000;
  CHECK(rig.open());
  const uint64_t memory_id = rig.v().object_ids().next();
  // vkAllocateMemory(device 1, {sType 5, pNext NULL, size 0x3000, type 0}, NULL, &memory) as the blob's command stream.
  uint8_t stream[96];
  VgpuVenusEncoder e{ByteView(stream)};
  e.command(wire::venus::kVkAllocateMemory);
  e.handle(1);
  e.count(1);
  e.i32(5);
  e.chain_end();
  e.u64(0x3000);
  e.u32(0);
  e.null_pointer();
  e.count(1);
  e.handle(memory_id);
  CHECK(e.ok());
  VgpuVenusMemoryBlob blob;
  CHECK(rig.v().create_memory_blob(memory_id, e.bytes(), 0x3000, wire::kBlobFlagUseMappable | wire::kBlobFlagUseShareable, &blob) ==
        VgpuVenusStatus::Ok);
  CHECK(blob.size == 0x10000 && blob.memory_id == memory_id);
  const auto res = rig.fake.resources();
  const auto it = res.find(blob.resource);
  CHECK(it != res.end() && it->second.blob_mem == 2 && it->second.blob_id == memory_id && it->second.blob_flags == 3);
  const auto ctx = rig.fake.contexts().begin()->second;
  CHECK(std::find(ctx.attached.begin(), ctx.attached.end(), blob.resource) != ctx.attached.end());
  VgpuBlobMapping mapping;
  CHECK(rig.v().map_memory_blob(blob.resource, &mapping) == VgpuVenusStatus::Ok);
  CHECK(rig.v().memory_blob_count() == 1);
  // A memory ID the host never allocated: CREATE_BLOB refused.
  VgpuVenusMemoryBlob other;
  CHECK(rig.v().create_memory_blob(0x777, ConstByteView(), 0x1000, 0, &other) == VgpuVenusStatus::DeviceError);
  CHECK(rig.v().create_memory_blob(0, ConstByteView(), 0x1000, 0, &other) == VgpuVenusStatus::BadRequest);
  CHECK(rig.v().create_memory_blob(5, ConstByteView(), 0x1000, 8, &other) == VgpuVenusStatus::BadRequest);
  CHECK(rig.v().destroy_memory_blob(blob.resource) == VgpuVenusStatus::Ok);
  CHECK(rig.v().destroy_memory_blob(blob.resource) == VgpuVenusStatus::BadRequest);
  CHECK(rig.fake.resources().count(blob.resource) == 0);
  CHECK(clean(rig));
}

void test_close() {
  Rig rig;
  CHECK(rig.open());
  VgpuVenusRing a(rig.v());
  VgpuVenusRing b(rig.v());
  CHECK(a.create(small_ring()) == VgpuVenusStatus::Ok);
  CHECK(b.create(small_ring(8192)) == VgpuVenusStatus::Ok);
  CHECK(a.id() != b.id() && rig.h().ring_count() == 2);
  const size_t before = rig.fake.resources().size();
  CHECK(before >= 2);
  rig.v().close();
  CHECK(!a.created() && !b.created());
  CHECK(rig.h().ring_count() == 0);
  CHECK(rig.fake.resources().empty());
  CHECK(rig.fake.contexts().empty());
  // vkDestroyRingMESA went before the memory: two destroy commands on ring 0.
  uint32_t destroys = 0;
  for (uint32_t t : rig.h().submit_commands()) destroys += t == wire::venus::kVkDestroyRingMESA;
  CHECK(destroys == 2);
  CHECK(clean(rig));
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);   // (a sanitizer report ends the process: keep what was printed)
  test_table();
  test_primitives();
  test_mesa_commands();
  test_decoder();
  test_open();
  test_ring_create_and_submit();
  test_wrap();
  test_full_ring();
  test_idle_notify();
  test_fatal();
  test_fatal_seen_on_submit();
  test_replies();
  test_indirect();
  test_ordering();
  test_queues();
  test_extra_and_monitor();
  test_memory_blobs();
  test_close();
  if (g_failed) {
    printf("VgpuVenusTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VgpuVenusTest: all passed\n");
  return 0;
}
