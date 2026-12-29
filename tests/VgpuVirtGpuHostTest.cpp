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

// The DRM uAPI's device side (VgpuVirtGpuHost: graphics::virtgpu::IVirtGpuHost) of docs/Hardware/Virtual/VirtioGpu.md section 17 against
// tests/FakeVgpuDevice.hpp: the GETPARAM answers for each feature set, GET_CAPS (min(size, max_size), versions, the cache), contexts of
// each context type with the CONTEXT_INIT rules and the 64-byte name, RESOURCE_CREATE with and without VIRGL (the 2D-only rules),
// attachments to every context and the detach before UNREF, transfers fenced without waiting (the readback invalidated when done, the 2D
// path, from-host refused without VIRGL), blobs (GUEST with pages, HOST3D MAPPABLE mapped and unmapped, the default retire path), SUBMIT_3D
// inline, empty and from submission buffers (all 32 busy, a stream never answered), error answers completing fences, timeouts, allocation
// failures, device reset, and the instance offering the host through vgpu_parts().
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirtGpuHost.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;
using graphics::virtgpu::Box;
using graphics::virtgpu::GuestRun;
using graphics::virtgpu::IVirtGpuHost;
using graphics::virtgpu::Resource3d;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fake = FakeVgpuDevice;
constexpr uint64_t kWindow = 256 * 1024;
constexpr uint64_t kAll = Fake::kVirgl | Fake::kBlob | Fake::kContextInit | Fake::kUuid;

struct Rig {
  DmaArena memory;
  Fake fake{memory};
  FakeDriverTime time;
  FakeInterruptLines lines;
  VgpuMmioTransport mmio{fake.mmio()};
  std::vector<uint8_t> window = std::vector<uint8_t>(kWindow + 65536);
  Optional<VgpuDevice> device;
  Optional<VgpuCapsets> capsets;
  Optional<VgpuResources> render;
  Optional<VgpuContexts> contexts;
  Optional<VgpuBlobs> blobs;
  Optional<VgpuVirtGpuHost> host;
  explicit Rig(uint64_t features = kAll, bool with_window = true) {
    fake.offered |= features;
    std::vector<uint8_t> virgl2(96);
    for (size_t i = 0; i < virgl2.size(); ++i) virgl2[i] = static_cast<uint8_t>(i + 1);
    fake.capsets.push_back({2, 2, virgl2});
    fake.capsets.push_back({4, 0, std::vector<uint8_t>(64, 0x44)});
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
    capsets.emplace(device.value(), memory);
    render.emplace(device.value().control(), memory, &device.value().resource_ids());
    contexts.emplace(device.value(), memory);
    blobs.emplace(device.value(), render.value(), contexts.value(), memory);
    if (!blobs.value().initialize()) return false;
    host.emplace(device.value(), capsets.value(), &contexts.value(), &blobs.value(), memory);
    return true;
  }
  VgpuVirtGpuHost& h() { return host.value(); }
};

bool no_violations(Fake& fake) {
  const std::vector<std::string> v = fake.violations();
  for (const std::string& s : v) printf("  device model: %s\n", s.c_str());
  return v.empty();
}

ConstByteView text(const char* s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s), strlen(s)); }

Resource3d texture(uint32_t width, uint32_t height) {
  Resource3d d;
  d.target = 2;
  d.format = 1;
  d.bind = 2;
  d.width = width;
  d.height = height;
  d.depth = 1;
  d.array_size = 1;
  return d;
}

// GETPARAM (section 17) for each feature set, and GET_CAPS.
void test_params_and_caps() {
  {
    Rig rig;
    CHECK(rig.start());
    IVirtGpuHost& h = rig.h();
    CHECK(h.has_3d() && h.has_blob() && h.has_host_visible() && h.has_context_init() && h.has_resource_uuid());
    CHECK(h.capset_mask() == ((1ull << 2) | (1ull << 4)));
    CHECK(h.max_submit_bytes() == 4u << 20);
    uint32_t version = 0, size = 0;
    CHECK(h.capset_info(2, &version, &size) && version == 2 && size == 96);
    CHECK(h.capset_info(4, &version, &size) && version == 0 && size == 64);
    CHECK(!h.capset_info(9, &version, &size));
    // min(size, max_size) bytes; a version above max_version and an unknown ID give nothing; fetched once (cached).
    uint8_t out[128] = {};
    CHECK(h.read_capset(2, 2, ByteView(out, sizeof(out))) == 96 && out[0] == 1 && out[95] == 96 && out[96] == 0);
    CHECK(h.read_capset(2, 1, ByteView(out, 10)) == 10);
    CHECK(h.read_capset(2, 3, ByteView(out, sizeof(out))) == 0);
    CHECK(h.read_capset(7, 0, ByteView(out, sizeof(out))) == 0);
    CHECK(h.read_capset(2, 2, ByteView()) == 0);
    CHECK(rig.fake.count(wire::kCmdGetCapset) == 2);   // (versions 2 and 1: one fetch each)
  }
  {
    Rig rig(Fake::kVirgl | Fake::kBlob | Fake::kContextInit, false);   // no window, no UUIDs
    CHECK(rig.start());
    CHECK(rig.h().has_3d() && rig.h().has_blob() && !rig.h().has_host_visible() && !rig.h().has_resource_uuid());
    uint32_t alignment = 7;
    CHECK(!rig.h().blob_alignment(&alignment) && alignment == 7);   // GETPARAM 9 without BLOB_ALIGNMENT: ENOENT, nothing written
  }
  {
    Rig rig(kAll | Fake::kBlobAlignment);
    rig.fake.blob_alignment = 65536;
    CHECK(rig.start());
    uint32_t alignment = 0;
    CHECK(rig.h().blob_alignment(&alignment) && alignment == 65536);
  }
  {
    Rig rig(0, false);   // a 2D device
    CHECK(rig.start());
    IVirtGpuHost& h = rig.h();
    CHECK(!h.has_3d() && !h.has_blob() && !h.has_host_visible() && !h.has_context_init() && !h.has_resource_uuid());
    CHECK(h.create_context(0, text("x")) == 0);
    CHECK(h.submit(1, text("abcd"), ~0u) == 0);
    CHECK(h.create_blob(0, wire::kBlobMemGuest, 0, 0, 4096, ArrayView<const GuestRun>()) == 0);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0 && rig.fake.count(wire::kCmdResourceCreateBlob) == 0);
  }
}

// Contexts (section 10, 17 CONTEXT_INIT): the context type, the capset mask, the name of at most 64 bytes, the rings.
void test_contexts() {
  {
    Rig rig;
    CHECK(rig.start());
    IVirtGpuHost& h = rig.h();
    const uint32_t virgl = h.create_context(0, text("glxgears"));
    const uint32_t venus = h.create_context(4, text("vkcube"));
    CHECK(virgl != 0 && venus != 0 && virgl != venus);
    CHECK(h.create_context(9, text("none")) == 0);    // a type the device did not report: nothing sent
    CHECK(h.create_context(64, text("none")) == 0);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 2);
    std::string long_name(100, 'n');
    const uint32_t named = h.create_context(0, ConstByteView(reinterpret_cast<const uint8_t*>(long_name.data()), long_name.size()));
    CHECK(named != 0);
    std::map<uint32_t, Fake::Context> ctx = rig.fake.contexts();
    CHECK(ctx[virgl].capset == 0 && ctx[virgl].name == "glxgears");
    CHECK(ctx[venus].capset == 4 && ctx[venus].name == "vkcube");
    CHECK(ctx[named].name == std::string(64, 'n'));
    // Rings 0..63 on the wire with FLAG_INFO_RING_IDX; 64 refused.
    const uint64_t f = h.submit(venus, text("ring"), 63);
    CHECK(f != 0 && h.wait_fence(f, 1'000'000));
    std::vector<Fake::Submit> subs = rig.fake.submits();
    CHECK(!subs.empty() && subs.back().ring == 63 && subs.back().flags == 3 && subs.back().fence == f);
    CHECK(h.submit(venus, text("ring"), 64) == 0);
    CHECK(h.submit(99, text("none"), ~0u) == 0);
    h.destroy_context(venus);
    CHECK(rig.fake.contexts().count(venus) == 0);
    CHECK(h.submit(venus, text("gone"), ~0u) == 0);
    h.destroy_context(venus);   // (twice: nothing sent)
    CHECK(rig.fake.count(wire::kCmdCtxDestroy) == 1);
    CHECK(no_violations(rig.fake));
  }
  {
    Rig rig(Fake::kVirgl | Fake::kBlob);   // no CONTEXT_INIT: only virgl contexts, no rings
    CHECK(rig.start());
    IVirtGpuHost& h = rig.h();
    CHECK(h.create_context(4, text("vk")) == 0);
    const uint32_t ctx = h.create_context(0, text("gl"));
    CHECK(ctx != 0);
    CHECK(h.submit(ctx, text("abcd"), 0) == 0);
    const uint64_t f = h.submit(ctx, text("abcd"), ~0u);
    CHECK(f != 0 && h.wait_fence(f, 1'000'000));
    CHECK(rig.fake.submits().back().flags == 1);
  }
}

// RESOURCE_CREATE with VIRGL, attachments, transfers both ways, UNREF after the detaches.
void test_resources_3d() {
  Rig rig;
  CHECK(rig.start());
  IVirtGpuHost& h = rig.h();
  const uint32_t ctx = h.create_context(0, text("a"));
  const uint32_t other = h.create_context(0, text("b"));
  driver::DmaBuffer backing;
  CHECK(backing.allocate(rig.memory, 4096));
  const GuestRun run{backing.bus(), 4096};
  const uint32_t id = h.create_resource_3d(ctx, texture(16, 8), ArrayView<const GuestRun>(&run, 1));
  CHECK(id != 0);
  std::vector<Fake::Command> cmds = rig.fake.commands();
  CHECK(cmds.size() >= 3 && cmds[cmds.size() - 3].type == wire::kCmdResourceCreate3d && cmds[cmds.size() - 2].type == wire::kCmdResourceAttachBacking &&
        cmds.back().type == wire::kCmdCtxAttachResource && cmds.back().ctx == ctx);
  std::map<uint32_t, Fake::Resource> res = rig.fake.resources();
  CHECK(res.count(id) && res[id].is_3d && res[id].width == 16 && res[id].height == 8 && res[id].backing.size() == 1);
  CHECK(rig.fake.contexts()[ctx].attached == std::vector<uint32_t>{id});
  // A transfer to the host: fenced, not waited for; the host copy has the backing once the fence is done.
  for (uint32_t i = 0; i < 512; ++i) backing.view()[i] = static_cast<uint8_t>(i * 5);
  const uint64_t up = h.transfer(ctx, id, true, Box{0, 0, 0, 16, 8, 1}, 0, 0, 0, 0);
  CHECK(up != 0 && h.wait_fence(up, 1'000'000));
  CHECK(rig.fake.commands().back().type == wire::kCmdTransferToHost3d && (rig.fake.commands().back().flags & 1));
  std::vector<uint8_t> host = rig.fake.host_copy(id);
  CHECK(host.size() == 512 && host[0] == 0 && host[100] == static_cast<uint8_t>(500) && host[511] == static_cast<uint8_t>(511 * 5));
  // Back from the host: the readback is remembered until its fence is seen done.
  for (size_t i = 0; i < host.size(); ++i) host[i] = static_cast<uint8_t>(0xFF - i);
  rig.fake.set_host_copy(id, host);
  rig.fake.auto_answer = false;
  const uint64_t down = h.transfer(ctx, id, false, Box{0, 0, 0, 16, 8, 1}, 0, 0, 64, 0);
  CHECK(down != 0 && !h.fence_signaled(down) && rig.h().pending_readbacks() == 1);
  rig.fake.answer_pending();
  CHECK(h.fence_signaled(down) && rig.h().pending_readbacks() == 0);
  rig.fake.auto_answer = true;
  CHECK(backing.view()[0] == 0xFF && backing.view()[511] == static_cast<uint8_t>(0xFF - 511));
  // Rules: an unknown resource, an empty box, a context that does not exist; no command goes out.
  const uint32_t sent = static_cast<uint32_t>(rig.fake.commands().size());
  CHECK(h.transfer(ctx, 4242, true, Box{0, 0, 0, 1, 1, 1}, 0, 0, 0, 0) == 0);
  CHECK(h.transfer(ctx, id, true, Box{0, 0, 0, 0, 1, 1}, 0, 0, 0, 0) == 0);
  CHECK(h.transfer(77, id, true, Box{0, 0, 0, 1, 1, 1}, 0, 0, 0, 0) == 0);
  CHECK(h.create_resource_3d(77, texture(4, 4), ArrayView<const GuestRun>(&run, 1)) == 0);
  CHECK(h.create_resource_3d(ctx, texture(4, 4), ArrayView<const GuestRun>()) == 0);
  const GuestRun empty{backing.bus(), 0};
  CHECK(h.create_resource_3d(ctx, texture(4, 4), ArrayView<const GuestRun>(&empty, 1)) == 0);
  Resource3d bad = texture(4, 4);
  bad.target = 9;
  CHECK(h.create_resource_3d(ctx, bad, ArrayView<const GuestRun>(&run, 1)) == 0);
  CHECK(h.attach_resource(ctx, 4242) == false);
  CHECK(rig.fake.commands().size() == sent);
  CHECK(rig.h().resource_count() == 1);
  // A resource opened by a second context (PRIME import) is attached there too; UNREF detaches it from both first.
  CHECK(h.attach_resource(other, id));
  CHECK(h.attach_resource(other, id));   // (again: one attachment)
  CHECK(rig.h().attachment_count() == 2);
  CHECK(h.unref_resource(id));
  const std::vector<uint32_t> types = rig.fake.command_types();
  CHECK(types.size() >= 3 && types[types.size() - 3] == wire::kCmdCtxDetachResource && types[types.size() - 2] == wire::kCmdCtxDetachResource &&
        types.back() == wire::kCmdResourceUnref);
  CHECK(rig.fake.contexts()[ctx].attached.empty() && rig.fake.contexts()[other].attached.empty());
  CHECK(rig.fake.resources().count(id) == 0 && rig.h().resource_count() == 0 && rig.h().attachment_count() == 0);
  CHECK(!h.unref_resource(id));
  // A destroyed context takes its attachments with it: the later UNREF sends no DETACH.
  const uint32_t second = h.create_resource_3d(other, texture(4, 4), ArrayView<const GuestRun>(&run, 1));
  CHECK(second != 0);
  h.destroy_context(other);
  CHECK(rig.h().attachment_count() == 0);
  const uint32_t detaches = rig.fake.count(wire::kCmdCtxDetachResource);
  CHECK(h.unref_resource(second) && rig.fake.count(wire::kCmdCtxDetachResource) == detaches);
  // An UNREF that is never answered: false, the record goes (the Session cannot use the resource again).
  const uint32_t third = h.create_resource_3d(ctx, texture(4, 4), ArrayView<const GuestRun>(&run, 1));
  rig.fake.drop_types = {wire::kCmdResourceUnref};
  CHECK(third != 0 && !h.unref_resource(third) && rig.h().resource_count() == 0);
  rig.fake.drop_types.clear();
  // The device refuses the attach to the context: the resource is taken away again.
  rig.fake.drop_types = {wire::kCmdCtxAttachResource};
  CHECK(h.create_resource_3d(ctx, texture(4, 4), ArrayView<const GuestRun>(&run, 1)) == 0);
  rig.fake.drop_types.clear();
  CHECK(rig.h().resource_count() == 0);
  CHECK(no_violations(rig.fake));
}

// RESOURCE_CREATE and TRANSFER_TO_HOST without VIRGL (section 17): target 2 only, the rest at most 1, RESOURCE_CREATE_2D.
void test_resources_2d() {
  Rig rig(0, false);
  CHECK(rig.start());
  IVirtGpuHost& h = rig.h();
  driver::DmaBuffer backing;
  CHECK(backing.allocate(rig.memory, 4096));
  const GuestRun run{backing.bus(), 4096};
  const auto refused = [&](void (*change)(Resource3d&)) {
    Resource3d d = texture(16, 16);
    change(d);
    return h.create_resource_3d(0, d, ArrayView<const GuestRun>(&run, 1)) == 0;
  };
  CHECK(refused([](Resource3d& d) { d.target = 3; }));
  CHECK(refused([](Resource3d& d) { d.depth = 2; }));
  CHECK(refused([](Resource3d& d) { d.samples = 2; }));
  CHECK(refused([](Resource3d& d) { d.last_level = 2; }));
  CHECK(refused([](Resource3d& d) { d.array_size = 2; }));
  CHECK(refused([](Resource3d& d) { d.format = 999; }));
  CHECK(rig.fake.count(wire::kCmdResourceCreate2d) == 0 && rig.fake.count(wire::kCmdResourceCreate3d) == 0);
  Resource3d d = texture(16, 16);
  d.last_level = 1;   // (at most 1, as Linux checks)
  const uint32_t id = h.create_resource_3d(0, d, ArrayView<const GuestRun>(&run, 1));
  CHECK(id != 0 && rig.fake.count(wire::kCmdResourceCreate2d) == 1 && rig.fake.count(wire::kCmdCtxAttachResource) == 0);
  ByteView pixels = backing.view();
  for (uint32_t i = 0; i < 1024; ++i) pixels[i] = static_cast<uint8_t>(i ^ 0x3C);
  const uint64_t f = h.transfer(0, id, true, Box{0, 0, 0, 16, 16, 1}, 0, 0, 0, 0);
  CHECK(f != 0 && h.wait_fence(f, 1'000'000));
  CHECK(rig.fake.commands().back().type == wire::kCmdTransferToHost2d && (rig.fake.commands().back().flags & 1));
  uint32_t expected = 0;
  memcpy(&expected, &pixels[(3 * 16 + 5) * 4], 4);
  CHECK(rig.fake.host_pixel(id, 5, 3) == expected);
  CHECK(h.transfer(0, id, false, Box{0, 0, 0, 16, 16, 1}, 0, 0, 0, 0) == 0);   // no way back without VIRGL
  CHECK(h.transfer(0, id, true, Box{0, 0, 1, 16, 16, 1}, 0, 0, 0, 0) == 0);    // a 2D resource has no z
  CHECK(h.transfer(0, id, true, Box{0, 0, 0, 16, 16, 1}, 1, 0, 0, 0) == 0);    // nor levels
  CHECK(h.unref_resource(id) && rig.fake.resources().count(id) == 0);
  CHECK(no_violations(rig.fake));
}

// Blobs (sections 9, 17): GUEST with pages, HOST3D MAPPABLE mapped into the window, unmapped, the default retire.
void test_blobs() {
  Rig rig;
  CHECK(rig.start());
  IVirtGpuHost& h = rig.h();
  const uint32_t venus = h.create_context(4, text("vk"));
  driver::DmaBuffer pages;
  CHECK(pages.allocate(rig.memory, 8192));
  const GuestRun run{pages.bus(), 8192};
  const uint32_t guest = h.create_blob(venus, wire::kBlobMemGuest, wire::kBlobFlagUseShareable, 0, 8192, ArrayView<const GuestRun>(&run, 1));
  CHECK(guest != 0);
  std::map<uint32_t, Fake::Resource> res = rig.fake.resources();
  CHECK(res.count(guest) && res[guest].blob_mem == 1 && res[guest].blob_size == 8192);
  CHECK(rig.fake.contexts()[venus].attached == std::vector<uint32_t>{guest});
  uint64_t physical = 0;
  uint32_t info = 0;
  CHECK(!h.map_blob(venus, guest, 8192, &physical, &info));   // GUEST blobs are not in the window
  CHECK(h.create_blob(venus, wire::kBlobMemGuest, 0, 5, 8192, ArrayView<const GuestRun>(&run, 1)) == 0);   // blob_id must be 0
  CHECK(h.create_blob(venus, wire::kBlobMemGuest, 8, 0, 8192, ArrayView<const GuestRun>(&run, 1)) == 0);   // unknown flag
  // Venus host shared memory: HOST3D, MAPPABLE, blob_id 0.
  const uint32_t shared = h.create_blob(venus, wire::kBlobMemHost3d, wire::kBlobFlagUseMappable, 0, 65536, ArrayView<const GuestRun>());
  CHECK(shared != 0 && rig.fake.contexts()[venus].attached.size() == 2);
  CHECK(!h.map_blob(venus, shared, 65536 + 4096, &physical, &info));   // more than the blob: mapped and unmapped again
  CHECK(!rig.blobs.value().mapped(shared) && rig.fake.count(wire::kCmdResourceUnmapBlob) == 1);
  CHECK(h.map_blob(venus, shared, 65536, &physical, &info) && physical == rig.fake.shm_base && info == 1);
  reinterpret_cast<uint8_t*>(physical)[123] = 0x77;
  CHECK(rig.fake.host_blob_byte(shared, 123) == 0x77);
  CHECK(!h.unmap_blob(venus, shared, physical + 4096));   // not where it is mapped
  CHECK(h.unmap_blob(venus, shared, physical) && !rig.blobs.value().mapped(shared));
  CHECK(!h.unmap_blob(venus, shared, physical));          // not mapped any more
  // The default retire path: the fence waited for, UNMAP_BLOB, then the detach and UNREF.
  CHECK(h.map_blob(venus, shared, 65536, &physical, &info));
  const uint64_t f = h.submit(venus, text("last"), ~0u);
  h.retire_mapped_blob(venus, shared, physical, 65536, f, 1'000'000);
  CHECK(h.fence_signaled(f) && rig.fake.resources().count(shared) == 0 && !rig.blobs.value().exists(shared));
  const std::vector<uint32_t> types = rig.fake.command_types();
  CHECK(types.size() >= 3 && types[types.size() - 3] == wire::kCmdResourceUnmapBlob && types[types.size() - 2] == wire::kCmdCtxDetachResource &&
        types.back() == wire::kCmdResourceUnref);
  CHECK(h.unref_resource(guest) && rig.fake.contexts()[venus].attached.empty());
  CHECK(rig.h().resource_count() == 0);
  // A blob the device refuses (a blob_id no stream allocated): nothing kept.
  CHECK(h.create_blob(venus, wire::kBlobMemHost3d, wire::kBlobFlagUseMappable, 99, 4096, ArrayView<const GuestRun>()) == 0);
  CHECK(rig.h().resource_count() == 0);
  CHECK(no_violations(rig.fake));
}

// SUBMIT_3D: inline, empty, through submission buffers; every buffer busy; error answers; a stream never answered.
void test_submit() {
  Rig rig;
  CHECK(rig.start());
  IVirtGpuHost& h = rig.h();
  const uint32_t ctx = h.create_context(4, text("vk"));
  const uint64_t empty = h.submit(ctx, ConstByteView(), ~0u);
  CHECK(empty != 0 && h.wait_fence(empty, 1'000'000));
  CHECK(rig.fake.submits().back().stream.empty() && rig.fake.submits().back().fence == empty);
  std::vector<uint8_t> big(100 * 1024);
  for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<uint8_t>(i * 13);
  const uint64_t f = h.submit(ctx, ConstByteView(big.data(), big.size()), 2);
  CHECK(f != 0 && h.wait_fence(f, 1'000'000));
  CHECK(rig.fake.submits().back().stream == big && rig.fake.submits().back().ring == 2);
  CHECK(rig.h().buffers_in_flight() == 0);
  std::vector<uint8_t> huge((4u << 20) + 4);
  CHECK(h.submit(ctx, ConstByteView(huge.data(), huge.size()), ~0u) == 0);
  // Every submission buffer holds a stream the device has not answered: the next waits for the oldest, then gives up after 5 s.
  rig.fake.auto_answer = false;
  std::vector<uint64_t> fences;
  for (uint32_t i = 0; i < VgpuVirtGpuHost::kSubmitBuffers; ++i) {
    big[0] = static_cast<uint8_t>(i);
    fences.push_back(h.submit(ctx, ConstByteView(big.data(), big.size()), ~0u));
  }
  bool all = true;
  for (uint64_t x : fences) all &= x != 0;
  CHECK(all && rig.h().buffers_in_flight() == VgpuVirtGpuHost::kSubmitBuffers);
  const uint64_t before = rig.time.now_us();
  CHECK(h.submit(ctx, ConstByteView(big.data(), big.size()), ~0u) == 0);
  CHECK(rig.time.now_us() - before >= VgpuVirtGpuHost::kBufferWaitUs);
  CHECK(!h.fence_signaled(fences[0]) && !h.wait_fence(fences[0], 1000));
  rig.fake.answer_pending();
  rig.fake.auto_answer = true;
  CHECK(h.fence_signaled(fences.back()) && rig.h().buffers_in_flight() == 0);
  const std::vector<Fake::Submit> subs = rig.fake.submits();
  CHECK(subs.size() >= VgpuVirtGpuHost::kSubmitBuffers && subs[subs.size() - 1].stream[0] == VgpuVirtGpuHost::kSubmitBuffers - 1);
  // An error answer completes the fence (crosvm refusing a stream).
  rig.fake.on_submit = [&](uint32_t, uint32_t, const Fake::Submit&, std::vector<uint64_t>&) { rig.fake.refuse_this_submit = true; };
  const uint64_t refused = h.submit(ctx, text("bad!"), ~0u);
  CHECK(refused != 0 && h.wait_fence(refused, 1'000'000) && h.fence_signaled(refused));
  rig.fake.on_submit = nullptr;
  // A large stream that is never answered keeps its buffer until the device is reset.
  rig.fake.drop_types = {wire::kCmdSubmit3d};
  const uint64_t lost = h.submit(ctx, ConstByteView(big.data(), big.size()), ~0u);
  CHECK(lost != 0 && !h.wait_fence(lost, 100'000) && rig.h().buffers_in_flight() == 1);
  rig.fake.drop_types.clear();
  rig.h().device_reset(false);
  CHECK(rig.h().buffers_in_flight() == 0);
  CHECK(no_violations(rig.fake));
}

// Allocation failures: every step either succeeds or leaves nothing on the host and no record.
void test_out_of_memory() {
  Rig rig;
  CHECK(rig.start());
  IVirtGpuHost& h = rig.h();
  const uint32_t ctx = h.create_context(0, text("a"));
  driver::DmaBuffer backing;
  CHECK(backing.allocate(rig.memory, 4096));
  const GuestRun run{backing.bus(), 4096};
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 8; ++n) {
    const size_t host_before = rig.fake.resources().size();
    rig.memory.fail_after(n);
    const uint32_t id = h.create_resource_3d(ctx, texture(8, 8), ArrayView<const GuestRun>(&run, 1));
    rig.memory.clear_failures();
    if (id == 0) {
      ++failures;
      CHECK(rig.fake.resources().size() == host_before && rig.h().resource_count() == 0);
    } else {
      CHECK(h.unref_resource(id));
    }
  }
  CHECK(failures > 0);
  std::vector<uint8_t> big(64 * 1024, 1);
  rig.memory.fail_after(0, true);
  CHECK(h.submit(ctx, ConstByteView(big.data(), big.size()), ~0u) == 0);
  rig.memory.clear_failures();
  CHECK(rig.fake.count(wire::kCmdSubmit3d) == 0);
  const uint64_t f = h.submit(ctx, ConstByteView(big.data(), big.size()), ~0u);
  CHECK(f != 0 && h.wait_fence(f, 1'000'000));
  CHECK(no_violations(rig.fake));
}

// Device reset (stop, suspend): records dropped, GUEST blobs kept when asked.
void test_reset() {
  Rig rig;
  CHECK(rig.start());
  IVirtGpuHost& h = rig.h();
  const uint32_t ctx = h.create_context(0, text("a"));
  driver::DmaBuffer pages;
  CHECK(pages.allocate(rig.memory, 8192));
  const GuestRun run{pages.bus(), 4096};
  const GuestRun second{pages.bus() + 4096, 4096};
  CHECK(h.create_resource_3d(ctx, texture(8, 8), ArrayView<const GuestRun>(&run, 1)) != 0);
  CHECK(h.create_blob(ctx, wire::kBlobMemGuest, 0, 0, 4096, ArrayView<const GuestRun>(&second, 1)) != 0);
  CHECK(rig.h().resource_count() == 2 && rig.h().attachment_count() == 2);
  rig.h().device_reset(true);
  CHECK(rig.h().resource_count() == 1 && rig.h().attachment_count() == 0);
  rig.h().device_reset(false);
  CHECK(rig.h().resource_count() == 0);
}

// The instance offers the host (vgpu_parts) with VIRGL or RESOURCE_BLOB, and frees everything on stop.
void test_instance() {
  for (const bool with_3d : {true, false}) {
    DmaArena memory;
    Fake gpu{memory};
    if (with_3d) gpu.offered |= Fake::kVirgl | Fake::kBlob | Fake::kContextInit;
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
    if (!with_3d) {
      CHECK(parts.virtgpu_host == nullptr);
      host.stop_all();
      continue;
    }
    CHECK(parts.virtgpu_host != nullptr);
    if (!parts.virtgpu_host) continue;
    IVirtGpuHost& h = *parts.virtgpu_host;
    CHECK(h.has_3d() && h.capset_mask() == (1ull << 4));
    const uint32_t ctx = h.create_context(4, text("vk"));
    CHECK(ctx != 0);
    std::vector<uint8_t> big(64 * 1024, 7);
    const uint64_t f = h.submit(ctx, ConstByteView(big.data(), big.size()), 1);
    CHECK(f != 0 && h.wait_fence(f, 1'000'000));
    CHECK(!instance->suspend());   // (a context exists: section 15)
    h.destroy_context(ctx);
    host.stop_all();
    CHECK(memory.live_device_allocations() == 0);
  }
}

}  // namespace

int main() {
  test_params_and_caps();
  test_contexts();
  test_resources_3d();
  test_resources_2d();
  test_blobs();
  test_submit();
  test_out_of_memory();
  test_reset();
  test_instance();
  if (g_failed) {
    printf("VgpuVirtGpuHostTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuVirtGpuHostTest: all passed\n");
  return 0;
}
