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

// Blob resources (VgpuBlobs, SET_SCANOUT_BLOB and RESOURCE_ASSIGN_UUID of VgpuResources) of docs/Hardware/Virtual/VirtioGpu.md sections 9,
// 10, 12, 15, 16 and 17 against tests/FakeVgpuDevice.hpp: every creation rule checked before sending, GUEST blobs, a Venus host-shared-
// memory blob (HOST3D, MAPPABLE, blob_id 0) written by the guest through its mapping and read back by the host, a HOST3D blob allocated by
// a context's stream first, the window allocator (alignment max(4096, blob_alignment), full window, release after UNMAP), the caching of
// map_info, UNMAP before UNREF, unanswered UNMAP and MAP keeping their range, CROSS_DEVICE UUIDs, SET_SCANOUT_BLOB's checks, GUEST blobs
// re-created after a reset, and the instance refusing to suspend while host objects exist.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuBlobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuRegistration.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fake = FakeVgpuDevice;
constexpr uint64_t kWindow = 256 * 1024;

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
  explicit Rig(uint64_t features = Fake::kVirgl | Fake::kBlob | Fake::kContextInit | Fake::kUuid, bool with_window = true) {
    fake.offered |= features;
    fake.capsets.push_back({4, 0, std::vector<uint8_t>(64)});
    if (with_window) {
      fake.shm_base = (reinterpret_cast<uint64_t>(window.data()) + 65535) & ~uint64_t{65535};
      fake.shm_length = kWindow;
    }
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
    return blobs.value().initialize();
  }
  VgpuBlobs& b() { return blobs.value(); }
  uint32_t id() { return device.value().resource_ids().allocate(); }
  uint32_t venus() {
    VgpuContextParams p;
    p.capset_id = 4;
    p.num_rings = 64;
    uint32_t ctx = 0;
    CHECK(contexts.value().create(p, &ctx) == VgpuStatus::Ok);
    return ctx;
  }
};

bool no_violations(Fake& fake) {
  const std::vector<std::string> v = fake.violations();
  for (const std::string& s : v) printf("  device model: %s\n", s.c_str());
  return v.empty();
}

void test_rules() {
  {
    Rig rig(Fake::kVirgl);   // no RESOURCE_BLOB
    CHECK(rig.start());
    VgpuBlobDesc d;
    d.id = rig.id();
    d.mem = wire::kBlobMemHost3d;
    d.size = 4096;
    CHECK(rig.b().create(d) == VgpuStatus::BadRequest);
    CHECK(rig.fake.count(wire::kCmdResourceCreateBlob) == 0);
  }
  Rig rig;
  rig.fake.offered |= Fake::kBlobAlignment;
  rig.fake.blob_alignment = 16384;
  CHECK(rig.start());
  CHECK(rig.b().alignment() == 16384);
  const uint32_t ctx = rig.venus();
  driver::DmaBuffer pages;
  CHECK(pages.allocate(rig.memory, 32768));
  const VgpuMemoryEntry entries[1] = {{pages.bus(), 32768}};
  VgpuBlobDesc good;
  good.id = rig.id();
  good.mem = wire::kBlobMemGuest;
  good.size = 32768;
  good.entries = ArrayView<const VgpuMemoryEntry>(entries, 1);
  auto refused = [&](void (*change)(VgpuBlobDesc&)) {
    VgpuBlobDesc d = good;
    change(d);
    return rig.b().create(d) == VgpuStatus::BadRequest;
  };
  CHECK(refused([](VgpuBlobDesc& d) { d.id = 0; }));
  CHECK(refused([](VgpuBlobDesc& d) { d.size = 0; }));
  CHECK(refused([](VgpuBlobDesc& d) { d.mem = 0; }));
  CHECK(refused([](VgpuBlobDesc& d) { d.mem = 4; }));                       // GUEST_VRAM of downstream kernels (section 16): not upstream
  CHECK(refused([](VgpuBlobDesc& d) { d.flags = 8; }));
  CHECK(refused([](VgpuBlobDesc& d) { d.size = 16384 + 4096; }));           // not a multiple of blob_alignment
  CHECK(refused([](VgpuBlobDesc& d) { d.blob_id = 5; }));                   // GUEST blobs have blob_id 0
  CHECK(refused([](VgpuBlobDesc& d) { d.size = 49152; }));                  // entries cover less than the size
  CHECK(refused([](VgpuBlobDesc& d) { d.mem = wire::kBlobMemHost3d; }));    // HOST3D with entries
  CHECK(refused([](VgpuBlobDesc& d) { d.mem = wire::kBlobMemHost3d; d.entries = ArrayView<const VgpuMemoryEntry>(); }));   // no context
  CHECK(refused([](VgpuBlobDesc& d) { d.mem = wire::kBlobMemHost3dGuest; d.ctx = 99; }));   // a context that does not exist
  CHECK(rig.fake.count(wire::kCmdResourceCreateBlob) == 0);
  CHECK(rig.b().count() == 0);
  {
    Rig plain(Fake::kBlob);   // RESOURCE_BLOB without VIRGL: only GUEST blobs; CROSS_DEVICE without RESOURCE_UUID refused
    CHECK(plain.start());
    driver::DmaBuffer p2;
    CHECK(p2.allocate(plain.memory, 4096));
    const VgpuMemoryEntry e2[1] = {{p2.bus(), 4096}};
    VgpuBlobDesc d;
    d.id = plain.id();
    d.mem = wire::kBlobMemGuest;
    d.size = 4096;
    d.flags = wire::kBlobFlagUseCrossDevice;
    d.entries = ArrayView<const VgpuMemoryEntry>(e2, 1);
    CHECK(plain.b().create(d) == VgpuStatus::BadRequest);
    d.flags = wire::kBlobFlagUseShareable;
    CHECK(plain.b().create(d) == VgpuStatus::Ok);
    VgpuBlobDesc h;
    h.id = plain.id();
    h.mem = wire::kBlobMemHost3d;
    h.ctx = 1;
    h.size = 4096;
    CHECK(plain.b().create(h) == VgpuStatus::BadRequest);
  }
  (void)ctx;
}

void test_guest_blob() {
  Rig rig;
  CHECK(rig.start());
  driver::DmaBuffer pages;
  CHECK(pages.allocate(rig.memory, 3 * 4096));
  for (uint64_t i = 0; i < pages.size(); ++i) pages.view()[i] = static_cast<uint8_t>(i ^ 0x5A);
  // Three single-page entries out of order (section 9: any order, any length).
  const VgpuMemoryEntry entries[3] = {{pages.bus() + 8192, 4096}, {pages.bus(), 4096}, {pages.bus() + 4096, 4096}};
  VgpuBlobDesc d;
  d.id = rig.id();
  d.mem = wire::kBlobMemGuest;
  d.flags = wire::kBlobFlagUseShareable;
  d.size = 3 * 4096;
  d.entries = ArrayView<const VgpuMemoryEntry>(entries, 3);
  CHECK(rig.b().create(d) == VgpuStatus::Ok);
  CHECK(rig.b().exists(d.id) && rig.b().count() == 1 && rig.b().host_blob_count() == 0);
  const std::vector<std::vector<uint8_t>> raw = rig.fake.raw(wire::kCmdResourceCreateBlob);
  CHECK(raw.size() == 1 && raw[0].size() == 56 + 3 * 16);
  std::map<uint32_t, Fake::Resource> res = rig.fake.resources();
  CHECK(res.count(d.id) && res[d.id].blob_mem == 1 && res[d.id].blob_flags == 2 && res[d.id].blob_size == 3 * 4096);
  CHECK(rig.fake.commands().back().ctx == 0);   // a GUEST blob needs no context
  CHECK(rig.fake.host_blob_byte(d.id, 0) == static_cast<uint8_t>(8192 ^ 0x5A));
  CHECK(rig.fake.host_blob_byte(d.id, 4096) == 0x5A);
  VgpuBlobMapping m;
  CHECK(rig.b().map(d.id, &m) == VgpuStatus::BadRequest);   // GUEST blobs are not mapped through the window
  CHECK(rig.b().destroy(d.id) == VgpuStatus::Ok);
  CHECK(rig.fake.resources().count(d.id) == 0 && !rig.b().exists(d.id));
  CHECK(rig.b().destroy(d.id) == VgpuStatus::BadRequest);
  // Many entries: the table goes in a DMA buffer chained after the command.
  driver::DmaBuffer many;
  CHECK(many.allocate(rig.memory, 40 * 4096));
  std::vector<VgpuMemoryEntry> list;
  for (uint32_t i = 0; i < 40; ++i) list.push_back({many.bus() + uint64_t{i} * 4096, 4096});
  VgpuBlobDesc big = d;
  big.id = rig.id();
  big.size = 40 * 4096;
  big.entries = ArrayView<const VgpuMemoryEntry>(list.data(), list.size());
  CHECK(rig.b().create(big) == VgpuStatus::Ok);
  CHECK(rig.fake.resources()[big.id].backing.size() == 40);
  CHECK(no_violations(rig.fake));
}

// Section 18 item 9: a Venus host-shared-memory blob (blob_id 0) is written by the guest through its mapping and read back by the host.
void test_venus_shared_memory() {
  Rig rig;
  rig.fake.offered |= Fake::kBlobAlignment;
  rig.fake.blob_alignment = 16384;
  CHECK(rig.start());
  const uint32_t ctx = rig.venus();
  VgpuBlobDesc d;
  d.id = rig.id();
  d.ctx = ctx;
  d.mem = wire::kBlobMemHost3d;
  d.flags = wire::kBlobFlagUseMappable;
  d.size = 65536;
  CHECK(rig.b().create(d) == VgpuStatus::Ok);
  CHECK(rig.fake.commands().back().ctx == ctx);
  CHECK(rig.b().host_blob_count() == 1);
  VgpuBlobMapping m;
  CHECK(rig.b().map(d.id, &m) == VgpuStatus::Ok);
  CHECK(m.physical == rig.fake.shm_base && m.bytes == 65536 && m.caching == VgpuCaching::Cached && m.map_info == 1);
  CHECK(rig.b().mapped(d.id));
  // The guest writes through the mapping; the host sees it.
  uint8_t* mapped = reinterpret_cast<uint8_t*>(m.physical);
  for (uint32_t i = 0; i < 65536; i += 4099) mapped[i] = static_cast<uint8_t>(i >> 3);
  for (uint32_t i = 0; i < 65536; i += 4099) CHECK(rig.fake.host_blob_byte(d.id, i) == static_cast<uint8_t>(i >> 3));
  CHECK(rig.b().map(d.id, &m) == VgpuStatus::BadRequest);   // mapped already
  // A second blob of 16 KiB goes right after the first (at a 16 KiB boundary).
  VgpuBlobDesc e = d;
  e.id = rig.id();
  e.size = 16384;
  CHECK(rig.b().create(e) == VgpuStatus::Ok);
  VgpuBlobMapping m2;
  CHECK(rig.b().map(e.id, &m2) == VgpuStatus::Ok);
  CHECK(m2.physical == rig.fake.shm_base + 65536 && (m2.physical - rig.fake.shm_base) % 16384 == 0);
  // UNMAP_BLOB keeps the data with the host and frees the range: the next map gets it again.
  CHECK(rig.b().unmap(d.id) == VgpuStatus::Ok);
  CHECK(!rig.b().mapped(d.id));
  CHECK(rig.fake.host_blob_byte(d.id, 4099) == static_cast<uint8_t>(4099 >> 3));
  CHECK(rig.b().map(d.id, &m) == VgpuStatus::Ok && m.physical == rig.fake.shm_base);
  // Destroying a mapped blob sends UNMAP_BLOB, then RESOURCE_UNREF (section 9 step 5).
  CHECK(rig.b().destroy(d.id) == VgpuStatus::Ok);
  const std::vector<uint32_t> types = rig.fake.command_types();
  CHECK(types.size() >= 2 && types[types.size() - 2] == wire::kCmdResourceUnmapBlob && types.back() == wire::kCmdResourceUnref);
  CHECK(rig.b().destroy(e.id) == VgpuStatus::Ok);
  CHECK(rig.b().count() == 0);
  CHECK(no_violations(rig.fake));   // (the model flags an UNREF of a mapped blob)
}

void test_host3d_allocation_and_caching() {
  Rig rig;
  CHECK(rig.start());
  const uint32_t ctx = rig.venus();
  // The context's stream allocates blob_id 7 (the model's allocation command, assumption 14), then CREATE_BLOB names it.
  const uint32_t alloc[3] = {0xB10B, 7, 0};
  VgpuStatus status;
  const uint64_t fence = rig.contexts.value().submit(ctx, ConstByteView(reinterpret_cast<const uint8_t*>(alloc), sizeof(alloc)), 0, &status);
  CHECK(fence != 0 && rig.contexts.value().wait(fence, 1'000'000) == VgpuStatus::Ok);
  VgpuBlobDesc d;
  d.id = rig.id();
  d.ctx = ctx;
  d.mem = wire::kBlobMemHost3d;
  d.flags = wire::kBlobFlagUseMappable;
  d.blob_id = 7;
  d.size = 8192;
  CHECK(rig.b().create(d) == VgpuStatus::Ok);
  VgpuBlobDesc missing = d;
  missing.id = rig.id();
  missing.blob_id = 8;   // never allocated: the device refuses, the record goes
  CHECK(rig.b().create(missing) == VgpuStatus::DeviceError);
  CHECK(!rig.b().exists(missing.id));
  // map_info's low four bits choose the caching; NONE is mapped cached (section 9).
  const struct { uint32_t info; VgpuCaching caching; } cases[] = {
      {0, VgpuCaching::Cached}, {1, VgpuCaching::Cached}, {2, VgpuCaching::Uncached}, {3, VgpuCaching::WriteCombined}, {0x33, VgpuCaching::WriteCombined}};
  for (const auto& c : cases) {
    rig.fake.map_info = c.info;
    VgpuBlobMapping m;
    CHECK(rig.b().map(d.id, &m) == VgpuStatus::Ok);
    CHECK(m.caching == c.caching && m.map_info == c.info);
    CHECK(rig.b().unmap(d.id) == VgpuStatus::Ok);
  }
  // Not MAPPABLE: no map.
  const uint32_t alloc9[3] = {0xB10B, 9, 0};
  (void)rig.contexts.value().wait(rig.contexts.value().submit(ctx, ConstByteView(reinterpret_cast<const uint8_t*>(alloc9), sizeof(alloc9)), 0, &status), 1'000'000);
  VgpuBlobDesc plain = d;
  plain.id = rig.id();
  plain.blob_id = 9;
  plain.flags = 0;
  CHECK(rig.b().create(plain) == VgpuStatus::Ok);
  VgpuBlobMapping m;
  CHECK(rig.b().map(plain.id, &m) == VgpuStatus::BadRequest);
  // The renderer cannot map it: the device's ERR_UNSPEC, and the range is free again.
  rig.fake.refuse_map = true;
  CHECK(rig.b().map(d.id, &m) == VgpuStatus::DeviceError);
  CHECK(!rig.b().mapped(d.id));
  rig.fake.refuse_map = false;
  rig.fake.map_info = 1;
  CHECK(rig.b().map(d.id, &m) == VgpuStatus::Ok && m.physical == rig.fake.shm_base);
  CHECK(no_violations(rig.fake));
}

void test_window_limits() {
  {
    Rig rig(Fake::kVirgl | Fake::kBlob | Fake::kContextInit, false);   // no host-visible window
    CHECK(rig.start());
    CHECK(!rig.b().has_window());
    const uint32_t ctx = rig.venus();
    VgpuBlobDesc d;
    d.id = rig.id();
    d.ctx = ctx;
    d.mem = wire::kBlobMemHost3d;
    d.flags = wire::kBlobFlagUseMappable;
    d.size = 4096;
    CHECK(rig.b().create(d) == VgpuStatus::Ok);
    VgpuBlobMapping m;
    CHECK(rig.b().map(d.id, &m) == VgpuStatus::BadRequest);
  }
  Rig rig;
  CHECK(rig.start());
  const uint32_t ctx = rig.venus();
  auto blob = [&](uint64_t size) {
    VgpuBlobDesc d;
    d.id = rig.id();
    d.ctx = ctx;
    d.mem = wire::kBlobMemHost3d;
    d.flags = wire::kBlobFlagUseMappable;
    d.size = size;
    CHECK(rig.b().create(d) == VgpuStatus::Ok);
    return d.id;
  };
  const uint32_t a = blob(kWindow - 4096), b = blob(8192), c = blob(4096);
  VgpuBlobMapping m;
  CHECK(rig.b().map(a, &m) == VgpuStatus::Ok);
  CHECK(rig.b().map(b, &m) == VgpuStatus::OutOfMemory);   // the window is full: nothing sent
  CHECK(rig.fake.count(wire::kCmdResourceMapBlob) == 1);
  CHECK(rig.b().map(c, &m) == VgpuStatus::Ok && m.physical == rig.fake.shm_base + kWindow - 4096);
  // An UNMAP that is never answered: the range stays reserved (the host may still map it there).
  rig.fake.drop_types = {wire::kCmdResourceUnmapBlob};
  CHECK(rig.b().unmap(c) == VgpuStatus::Timeout);
  rig.fake.drop_types.clear();
  CHECK(rig.b().unmap(a) == VgpuStatus::Ok);
  CHECK(rig.b().map(b, &m) == VgpuStatus::Ok && m.physical == rig.fake.shm_base);
  // A MAP that is never answered: its range stays reserved too.
  const uint32_t d = blob(4096);
  rig.fake.drop_types = {wire::kCmdResourceMapBlob};
  CHECK(rig.b().map(d, &m) == VgpuStatus::Timeout);
  rig.fake.drop_types.clear();
  CHECK(!rig.b().mapped(d));
  CHECK(rig.b().map(d, &m) == VgpuStatus::Ok && m.physical == rig.fake.shm_base + 3 * 4096);
  // After a device reset the window starts empty again.
  rig.b().device_reset(false);
  CHECK(rig.b().count() == 0);
}

void test_uuid_and_scanout_blob() {
  Rig rig;
  CHECK(rig.start());
  driver::DmaBuffer pages;
  CHECK(pages.allocate(rig.memory, 64 * 256));
  const VgpuMemoryEntry entries[1] = {{pages.bus(), 64 * 256}};
  VgpuBlobDesc d;
  d.id = rig.id();
  d.mem = wire::kBlobMemGuest;
  d.flags = wire::kBlobFlagUseShareable | wire::kBlobFlagUseCrossDevice;
  d.size = 64 * 256;
  d.entries = ArrayView<const VgpuMemoryEntry>(entries, 1);
  CHECK(rig.b().create(d) == VgpuStatus::Ok);
  CHECK(rig.fake.command_types().back() == wire::kCmdResourceAssignUuid);   // at creation (section 9)
  uint8_t uuid[16] = {};
  CHECK(rig.b().uuid(d.id, uuid) == VgpuStatus::Ok);
  const std::vector<uint8_t> expected = rig.fake.last_uuid();
  CHECK(expected.size() == 16 && memcmp(uuid, expected.data(), 16) == 0);
  // The device fails ASSIGN_UUID: the blob is destroyed again.
  rig.fake.uuid_error = true;
  VgpuBlobDesc e = d;
  e.id = rig.id();
  CHECK(rig.b().create(e) == VgpuStatus::DeviceError);
  CHECK(!rig.b().exists(e.id) && rig.fake.resources().count(e.id) == 0);
  rig.fake.uuid_error = false;
  // SET_SCANOUT_BLOB of the 64x64 XRGB8888 blob, stride 256.
  VgpuResources::ScanoutBlob s;
  s.scanout = 0;
  s.id = d.id;
  s.rect = {0, 0, 64, 64};
  s.width = 64;
  s.height = 64;
  s.format = wire::kFormatB8g8r8x8Unorm;
  s.strides[0] = 256;
  s.blob_bytes = d.size;
  const uint32_t sent = rig.fake.count(wire::kCmdSetScanoutBlob);
  VgpuResources::ScanoutBlob bad = s;
  bad.strides[0] = 252;   // below width x 4
  CHECK(rig.resources.value().set_scanout_blob(bad) == VgpuStatus::BadRequest);
  bad = s;
  bad.offsets[0] = 4;     // plane 0 beyond the blob
  CHECK(rig.resources.value().set_scanout_blob(bad) == VgpuStatus::BadRequest);
  bad = s;
  bad.rect = {0, 0, 8, 8};
  CHECK(rig.resources.value().set_scanout_blob(bad) == VgpuStatus::BadRequest);
  bad = s;
  bad.format = 99;
  CHECK(rig.resources.value().set_scanout_blob(bad) == VgpuStatus::BadRequest);
  bad = s;
  bad.strides[0] = 0x8000'0000u;
  CHECK(rig.resources.value().set_scanout_blob(bad) == VgpuStatus::BadRequest);
  CHECK(rig.fake.count(wire::kCmdSetScanoutBlob) == sent);
  CHECK(rig.resources.value().set_scanout_blob(s) == VgpuStatus::Ok);
  CHECK(rig.fake.scanout_resource(0) == d.id && rig.resources.value().shown(0) == d.id);
  const std::vector<std::vector<uint8_t>> raw = rig.fake.raw(wire::kCmdSetScanoutBlob);
  CHECK(!raw.empty() && raw.back().size() == 96);
  // A blob flush must meet the scanout that shows it.
  CHECK(rig.resources.value().flush(d.id, {0, 0, 64, 64}) == VgpuStatus::Ok);
  // Destroy: the scanout is turned off first, so the model never sees an UNREF of a shown resource.
  CHECK(rig.b().destroy(d.id) == VgpuStatus::Ok);
  CHECK(rig.fake.scanout_resource(0) == 0 && rig.fake.unrefs_while_shown() == 0);
  CHECK(no_violations(rig.fake));
}

// Section 15: after a reset (suspend) the GUEST blobs come back with their IDs and entries; their UUIDs are asked for again.
void test_restore() {
  Rig rig;
  CHECK(rig.start());
  driver::DmaBuffer pages;
  CHECK(pages.allocate(rig.memory, 8192));
  pages.view()[100] = 0x42;
  const VgpuMemoryEntry entries[2] = {{pages.bus() + 4096, 4096}, {pages.bus(), 4096}};
  VgpuBlobDesc d;
  d.id = rig.id();
  d.mem = wire::kBlobMemGuest;
  d.flags = wire::kBlobFlagUseShareable | wire::kBlobFlagUseCrossDevice;
  d.size = 8192;
  d.entries = ArrayView<const VgpuMemoryEntry>(entries, 2);
  CHECK(rig.b().create(d) == VgpuStatus::Ok);
  VgpuBlobDesc plain = d;
  plain.id = rig.id();
  plain.flags = 0;
  CHECK(rig.b().create(plain) == VgpuStatus::Ok);
  CHECK(rig.device.value().suspend());
  rig.b().device_reset(true);
  CHECK(rig.fake.resources().empty());
  CHECK(rig.device.value().resume());
  CHECK(rig.b().initialize());
  CHECK(rig.b().restore() == VgpuStatus::Ok);
  std::map<uint32_t, Fake::Resource> res = rig.fake.resources();
  CHECK(res.count(d.id) && res.count(plain.id));
  CHECK(res[d.id].backing.size() == 2 && res[d.id].backing[0].first == pages.bus() + 4096);
  CHECK(rig.fake.host_blob_byte(d.id, 4096 + 100) == 0x42);
  uint8_t uuid[16];
  CHECK(rig.b().uuid(d.id, uuid) == VgpuStatus::Ok);
  CHECK(rig.b().uuid(plain.id, uuid) == VgpuStatus::BadRequest);
  // A restore the device refuses drops that blob and reports the failure.
  CHECK(rig.device.value().suspend());
  rig.b().device_reset(true);
  CHECK(rig.device.value().resume());
  rig.fake.drop_types = {};
  rig.fake.uuid_error = true;
  CHECK(rig.b().restore() == VgpuStatus::DeviceError);
  CHECK(!rig.b().exists(d.id) && rig.b().exists(plain.id));
  CHECK(rig.fake.resources().count(d.id) == 0);   // unreferenced again: nothing the unit forgot is left on the host
  CHECK(no_violations(rig.fake));
}

// The instance: a 3D context or a host blob makes suspend fail (they cannot be re-created); GUEST blobs survive it.
void test_instance_suspend() {
  DmaArena memory;
  Fake gpu{memory};
  gpu.offered |= Fake::kVirgl | Fake::kBlob | Fake::kContextInit;
  gpu.capsets.push_back({4, 0, std::vector<uint8_t>(64)});
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakePlatformBus bus;
  FakePlatformBus::Device node = FakePlatformBus::make("virtio_mmio@a000000", "virtio,mmio");
  FakePlatformBus::add_range(node, "reg", Fake::kMmioBase, Fake::kMmioBytes);
  bus.add(node);
  driver::DriverServices services;
  services.allocator = &memory;
  services.time = &time;
  services.interrupts = &lines;
  services.register_spaces = &gpu.spaces();
  services.platform = &bus;
  driver::DriverRegistry registry;
  register_virtio_gpu(registry);
  driver::DriverHost host(registry, services);
  (void)host.start_platform_devices(bus);
  CHECK(host.count() == 1);
  driver::IDriverInstance* instance = host.instance(0);
  VgpuParts parts;
  CHECK(instance && vgpu_parts(*instance, &parts));
  if (!instance || !parts.contexts || !parts.blobs) {
    CHECK(false);
    return;
  }
  uint32_t ctx = 0;
  CHECK(parts.contexts->create(VgpuContextParams(), &ctx) == VgpuStatus::Ok);
  CHECK(!instance->suspend());
  CHECK(strcmp(instance->status(), "suspend refused: 3D contexts or host blobs cannot be re-created") == 0);
  CHECK(gpu.status() == 15);   // still running
  CHECK(parts.contexts->destroy(ctx) == VgpuStatus::Ok);
  driver::DmaBuffer pages;
  CHECK(pages.allocate(memory, 4096));
  const VgpuMemoryEntry entries[1] = {{pages.bus(), 4096}};
  VgpuBlobDesc d;
  d.id = parts.device->resource_ids().allocate();
  d.mem = wire::kBlobMemGuest;
  d.size = 4096;
  d.entries = ArrayView<const VgpuMemoryEntry>(entries, 1);
  CHECK(parts.blobs->create(d) == VgpuStatus::Ok);
  CHECK(instance->suspend());
  CHECK(instance->resume());
  CHECK(strcmp(instance->status(), "running") == 0);
  CHECK(gpu.resources().count(d.id) == 1);   // re-created
  host.stop_all();
  CHECK(memory.live_device_allocations() == 1);   // only the test's own pages
}

}  // namespace

int main() {
  test_rules();
  test_guest_blob();
  test_venus_shared_memory();
  test_host3d_allocation_and_caching();
  test_window_limits();
  test_uuid_and_scanout_blob();
  test_restore();
  test_instance_suspend();
  if (g_failed) {
    printf("VgpuBlobsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuBlobsTest: all passed\n");
  return 0;
}
