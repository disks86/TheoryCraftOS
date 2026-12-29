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

// Cross-domain contexts (VgpuCrossDomain, capset 5) of docs/Hardware/Virtual/VirtioGpu.HostProtocols.md section 1 against
// tests/FakeVgpuDevice.hpp with the host model tests/FakeVgpuCrossDomainHost.hpp: the capset checks, the context (capset 5, 2 rings), GUEST
// and shareable HOST3D rings attached before INIT, the three INIT layouts the host accepts (the unit sends 36 bytes), image requirements on
// ring 0 and blobs from their item, SEND with blobs, read pipes (predicted IDs) and virtio-fs items (consumed), WRITE, POLL on ring 1 and the
// RECEIVE/READ decoder (with a timed-out poll that stays outstanding), the remaining commands at the document's offsets, refusals reported as
// errors, large commands sent from a staging buffer, close, and the message decoder under truncated counts and bit flips. Offsets are typed
// here from the document's tables (and checked against the generated header).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuCrossDomainHost.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCrossDomain.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fake = FakeVgpuDevice;
using Host = FakeVgpuCrossDomainHost;
using S = VgpuCrossStatus;
constexpr uint64_t kWindow = 1024 * 1024;

std::vector<uint8_t> capset(uint32_t version, uint32_t channels, uint32_t shareable) {
  std::vector<uint8_t> c(20, 0);
  memcpy(&c[0], &version, 4);
  memcpy(&c[4], &channels, 4);
  memcpy(&c[16], &shareable, 4);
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
  Optional<VgpuCrossDomain> cross;
  Host host{fake};
  explicit Rig(std::vector<uint8_t> caps = capset(1, (1u << 1) | (1u << 0x11), 0),
               uint64_t features = Fake::kVirgl | Fake::kBlob | Fake::kContextInit, bool with_window = true) {
    fake.offered |= features;
    if (!caps.empty()) fake.capsets.push_back({5, 0, caps});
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
    capsets.emplace(device.value(), memory);
    cross.emplace(device.value(), capsets.value(), contexts.value(), blobs.value(), resources.value(), fake.mapper(), memory);
    return blobs.value().initialize();
  }
  VgpuCrossDomain& c() { return cross.value(); }
  // The stream of the last SUBMIT_3D.
  std::vector<uint8_t> last() {
    const std::vector<Fake::Submit> s = fake.submits();
    return s.empty() ? std::vector<uint8_t>() : s.back().stream;
  }
};

bool clean(Rig& rig) {
  bool ok = true;
  for (const std::string& s : rig.fake.violations()) {
    printf("  device model: %s\n", s.c_str());
    ok = false;
  }
  for (const std::string& s : rig.host.violations()) {
    printf("  host model: %s\n", s.c_str());
    ok = false;
  }
  return ok;
}

uint32_t rd32(const std::vector<uint8_t>& b, size_t at) { return Host::rd32(b, at); }

// ---------------------------------------------------------------- generated layout against the document

void test_layout() {
  using namespace wire::cross_domain;
  CHECK(Capset::kBytes == 20 && Capset::kUseShareableRingBlob == 0x10);
  CHECK(kCmdInit == 1 && kCmdGetImageRequirements == 2 && kCmdPoll == 3 && kCmdSend == 4 && kCmdReceive == 5 && kCmdRead == 6 &&
        kCmdWrite == 7 && kCmdCreateAtomicMemorySentinel == 8 && kCmdAssignSocketUuid == 13);
  CHECK(kChannelWayland == 1 && kChannelPipewire == 0x10 && kChannelX11 == 0x11 && kChannelDbusSystem == 0x13 &&
        kChannelInternalSocket == 0xffffffffu);
  CHECK(kIdVirtgpuBlob == 1 && kIdReadPipe == 3 && kIdVirtioFsBlob == 6 && kIdSocket == 7);
  CHECK(kMaxIdentifiers == 28 && kFirstReadPipe == 0x80000001u && kMaxMessageBytes == 4096 && kSentinelFirst == 0x40000000u &&
        kSentinelLast == 0x7fffffffu && kFirstHostItem == 2);
  CHECK(Header::kCmd == 0 && Header::kRingIdx == 1 && Header::kCmdSize == 2 && Header::kCmdSizeBytes == 2 && Header::kBytes == 8);
  CHECK(Init::kBytes == 36 && Init::kQueryRingId == 8 && Init::kChannelRingId == 0x0c && Init::kChannelType == 0x10 &&
        Init::kInternalSocketUuid == 0x14);
  CHECK(ImageRequirements::kBytes == 64 && ImageRequirements::kModifier == 0x20 && ImageRequirements::kSize == 0x28 &&
        ImageRequirements::kBlobId == 0x30 && ImageRequirements::kMapInfo == 0x34 && ImageRequirements::kPhysicalDeviceIdx == 0x3c);
  CHECK(SendReceive::kBytes == 352 && SendReceive::kNumIdentifiers == 8 && SendReceive::kOpaqueDataSize == 0x0c &&
        SendReceive::kIdentifiers == 0x10 && SendReceive::kIdentifierTypes == 0x80 && SendReceive::kIdentifierSizes == 0xf0);
  CHECK(WriteRead::kBytes == 24 && WriteRead::kIdentifier == 8 && WriteRead::kHangUp == 0x0c && WriteRead::kOpaqueDataSize == 0x10);
  CHECK(CreateAtomicMemorySentinel::kBytes == 32 && CreateAtomicMemorySentinel::kFsId == 8 && CreateAtomicMemorySentinel::kHandle == 0x10 &&
        CreateAtomicMemorySentinel::kId == 0x18);
  CHECK(AssignSocketUuid::kSocketUuid == 8 && AssignSocketUuid::kId == 0x18 && SignalAtomicMemorySentinel::kBytes == 16);
  CHECK(kAllocScanout == 1 && kAllocRendering == 4 && kAllocLinear == 16 && kAllocTexturing == 32 && kAllocSwWriteOften == 0x800);
}

// ---------------------------------------------------------------- capset

void test_capset() {
  VgpuCrossCapset c;
  const std::vector<uint8_t> raw = capset(1, 0x6, 1);
  CHECK(c.parse(ConstByteView(raw.data(), raw.size())));
  CHECK(c.version == 1 && c.supported_channels == 6 && c.use_shareable_ring_blob == 1);
  CHECK(c.channel(1) && c.channel(2) && !c.channel(0x11) && c.channel(0) && c.channel(0xffffffffu) && !c.channel(40));
  for (size_t n = 0; n < 20; ++n) CHECK(!c.parse(ConstByteView(raw.data(), n)));
}

// ---------------------------------------------------------------- open

void test_open_refusals() {
  {
    Rig rig(capset(1, 2, 0), Fake::kVirgl | Fake::kBlob);   // no CONTEXT_INIT
    CHECK(rig.start());
    CHECK(rig.c().open(1, StringView("t")) == S::Unsupported);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0);
  }
  {
    Rig rig{std::vector<uint8_t>()};   // no capset 5
    CHECK(rig.start());
    CHECK(rig.c().open(1, StringView("t")) == S::Unsupported);
  }
  {
    Rig rig(capset(0, 2, 0));   // version 0
    CHECK(rig.start());
    CHECK(rig.c().open(1, StringView("t")) == S::Unsupported);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0);
  }
  {
    Rig rig(std::vector<uint8_t>(12, 1));   // a short capset
    CHECK(rig.start());
    CHECK(rig.c().open(1, StringView("t")) == S::BadHost);
  }
  {
    Rig rig(capset(1, 2, 0));   // Wayland only
    CHECK(rig.start());
    CHECK(rig.c().open(wire::cross_domain::kChannelX11, StringView("t")) == S::NoChannel);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0);
    const uint8_t uuid[16] = {1};
    CHECK(rig.c().open(wire::cross_domain::kChannelInternalSocket, StringView("t")) == S::BadRequest);   // needs the UUID
    CHECK(rig.c().open(1, StringView("t"), uuid) == S::BadRequest);                                      // only for INTERNAL_SOCKET
  }
  {
    // The host has no socket for the channel although the capset said so: INIT is refused, everything is undone.
    Rig rig;
    rig.host.channels = 0;
    CHECK(rig.start());
    CHECK(rig.c().open(1, StringView("t")) == S::DeviceError);
    CHECK(!rig.c().is_open());
    CHECK(rig.fake.contexts().empty());
    CHECK(rig.fake.count(wire::kCmdResourceUnref) == 2);
    CHECK(rig.host.refusals().size() == 1);
    CHECK(clean(rig));
  }
}

void test_open_guest_rings() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.c().open(wire::cross_domain::kChannelWayland, StringView("wl")) == S::Ok);
  CHECK(rig.c().is_open() && !rig.c().shareable_rings());
  CHECK(rig.host.initialized());
  CHECK(rig.host.init_bytes() == 36);
  CHECK(rig.host.query_ring() == rig.c().query_ring() && rig.host.channel_ring() == rig.c().channel_ring());
  CHECK(rig.c().query_ring() != 0 && rig.c().channel_ring() != 0 && rig.c().query_ring() != rig.c().channel_ring());
  CHECK(rig.host.channel_type() == 1);
  const auto contexts = rig.fake.contexts();
  CHECK(contexts.size() == 1);
  if (!contexts.empty()) {
    CHECK(contexts.begin()->second.capset == 5);
    CHECK(contexts.begin()->second.attached.size() == 2);
  }
  // The INIT: header {cmd 1, ring 0, size 36}, both rings, the channel type, no UUID.
  const std::vector<uint8_t> init = rig.last();
  CHECK(init.size() == 36);
  if (init.size() == 36) {
    CHECK(init[0] == 1 && init[1] == 0 && init[2] == 36 && init[3] == 0 && rd32(init, 4) == 0);
    CHECK(rd32(init, 8) == rig.c().query_ring() && rd32(init, 12) == rig.c().channel_ring() && rd32(init, 16) == 1);
    for (size_t i = 20; i < 36; ++i) CHECK(init[i] == 0);
  }
  CHECK(rig.fake.submits().back().ring == 0);
  CHECK(rig.c().open(1, StringView("again")) == S::BadRequest);
  rig.c().close();
  CHECK(!rig.c().is_open());
  CHECK(rig.fake.contexts().empty());
  CHECK(rig.fake.count(wire::kCmdResourceUnref) == 2);
  CHECK(clean(rig));
}

void test_open_no_channel_and_uuid() {
  {
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.c().open(wire::cross_domain::kChannelNone, StringView("q")) == S::Ok);
    CHECK(rig.c().channel_ring() == 0);
    const std::vector<uint8_t> init = rig.last();
    CHECK(init.size() == 36 && rd32(init, 12) == 0 && rd32(init, 16) == 0);
    CHECK(rig.c().poll() == S::BadRequest);   // no channel
    const uint8_t data[1] = {1};
    CHECK(rig.c().send(ConstByteView(data, 1), ArrayView<VgpuCrossIdentifier>()) == S::BadRequest);
    CHECK(clean(rig));
  }
  {
    Rig rig;
    CHECK(rig.start());
    uint8_t uuid[16];
    for (uint8_t i = 0; i < 16; ++i) uuid[i] = static_cast<uint8_t>(0xa0 + i);
    CHECK(rig.c().open(wire::cross_domain::kChannelInternalSocket, StringView("s"), uuid) == S::Ok);
    const std::vector<uint8_t> init = rig.last();
    CHECK(init.size() == 36 && rd32(init, 16) == 0xffffffffu);
    if (init.size() == 36) CHECK(memcmp(&init[20], uuid, 16) == 0);
    CHECK(clean(rig));
  }
}

void test_open_shareable_rings() {
  {
    Rig rig(capset(1, 2, 1));
    CHECK(rig.start());
    CHECK(rig.c().open(1, StringView("wl")) == S::Ok);
    CHECK(rig.c().shareable_rings());
    CHECK(rig.fake.count(wire::kCmdResourceMapBlob) == 2);
    CHECK(rig.fake.last_window_map == Fake::MapKind::Cached);
    // Image requirements and messages work through the shared memory.
    VgpuCrossImageRequirements r;
    CHECK(rig.c().image_requirements(64, 32, 0x34325258, 0, &r) == S::Ok);
    CHECK(r.blob_id == 2 && r.size == 64 * 4 * 32 && r.strides[0] == 256);
    rig.host.queue(Host::read(0x80000001u, false, {1, 2, 3}));
    VgpuCrossMessage m(rig.memory);
    CHECK(rig.c().receive(1000, &m) == S::Ok);
    CHECK(m.command == 6 && m.identifier == 0x80000001u && m.data.size() == 3);
    rig.c().close();
    CHECK(rig.fake.count(wire::kCmdResourceUnmapBlob) == 2);
    CHECK(clean(rig));
  }
  {
    // use_shareable_ring_blob without a host-visible window: GUEST rings.
    Rig rig(capset(1, 2, 1), Fake::kVirgl | Fake::kBlob | Fake::kContextInit, false);
    CHECK(rig.start());
    CHECK(rig.c().open(1, StringView("wl")) == S::Ok);
    CHECK(!rig.c().shareable_rings());
    CHECK(rig.fake.count(wire::kCmdResourceMapBlob) == 0);
    CHECK(clean(rig));
  }
}

// ---------------------------------------------------------------- images

void test_image_requirements() {
  Rig rig;
  CHECK(rig.start());
  VgpuCrossImageRequirements r;
  CHECK(rig.c().image_requirements(64, 64, 0, 0, &r) == S::NotOpen);
  CHECK(rig.c().open(1, StringView("wl")) == S::Ok);
  CHECK(rig.c().image_requirements(0, 64, 0, 0, &r) == S::BadRequest);
  const uint32_t flags = wire::cross_domain::kAllocScanout | wire::cross_domain::kAllocRendering;
  CHECK(rig.c().image_requirements(100, 20, 0x34325258, flags, &r) == S::Ok);
  const std::vector<uint8_t> q = rig.last();
  CHECK(q.size() == 24);
  if (q.size() == 24) {
    CHECK(q[0] == 2 && q[1] == 0 && q[2] == 24);
    CHECK(rd32(q, 8) == 100 && rd32(q, 12) == 20 && rd32(q, 16) == 0x34325258 && rd32(q, 20) == 5);
  }
  CHECK(rig.fake.submits().back().ring == 0);
  CHECK(r.blob_id == 2 && r.size == 8000 && r.strides[0] == 400 && r.map_info == 1 && r.memory_idx == -1);
  // A blob from the item: HOST3D, the context, blob_id = the item, size rounded to blob_alignment, attached.
  uint32_t id = 0;
  CHECK(rig.c().create_blob(r, wire::kBlobFlagUseMappable | wire::kBlobFlagUseShareable, &id) == S::Ok);
  CHECK(id != 0 && rig.c().blob_count() == 1);
  const auto contexts = rig.fake.contexts();
  if (!contexts.empty()) CHECK(contexts.begin()->second.attached.size() == 3);
  // One item serves many blobs.
  uint32_t id2 = 0;
  CHECK(rig.c().create_blob(r, wire::kBlobFlagUseMappable, &id2) == S::Ok);
  CHECK(rig.c().destroy_blob(id2) == S::Ok);
  CHECK(rig.c().destroy_blob(id2) == S::BadRequest);
  CHECK(rig.c().destroy_blob(rig.c().query_ring()) == S::BadRequest);   // not a blob of create_blob
  // A second request gets the next item.
  CHECK(rig.c().image_requirements(8, 8, 0x34325258, 0, &r) == S::Ok && r.blob_id == 3);
  // Answers the protocol does not allow.
  const auto bad_answer = [&](uint32_t blob_id, uint64_t size, uint32_t map_info) {
    std::vector<uint8_t> a(64, 0);
    memcpy(&a[0x28], &size, 8);
    memcpy(&a[0x30], &blob_id, 4);
    memcpy(&a[0x34], &map_info, 4);
    rig.host.answer = a;
    VgpuCrossImageRequirements out;
    out.blob_id = 77;
    const S s = rig.c().image_requirements(8, 8, 0x34325258, 0, &out);
    rig.host.answer.clear();
    return s == S::BadHost && out.blob_id == 77;
  };
  CHECK(bad_answer(1, 256, 1));        // item IDs start at 2
  CHECK(bad_answer(0, 256, 1));
  CHECK(bad_answer(5, 0, 1));          // no size
  CHECK(bad_answer(5, 256, 4));        // unknown caching
  CHECK(bad_answer(5, 256, 0x100));    // unknown bits
  {
    std::vector<uint8_t> a(64, 0);
    const uint64_t size = 4096;
    const uint32_t blob = 9, map = 0x23;   // WC, read+write access bits
    memcpy(&a[0x28], &size, 8);
    memcpy(&a[0x30], &blob, 4);
    memcpy(&a[0x34], &map, 4);
    rig.host.answer = a;
    CHECK(rig.c().image_requirements(8, 8, 0x34325258, 0, &r) == S::Ok && r.blob_id == 9 && r.map_info == 0x23);
    rig.host.answer.clear();
  }
  // A refused request.
  rig.host.refuse_next = true;
  CHECK(rig.c().image_requirements(8, 8, 0x34325258, 0, &r) == S::DeviceError);
  CHECK(rig.c().device_status() == VgpuStatus::DeviceError);
  // Bad blob requests.
  VgpuCrossIdentifier item{wire::cross_domain::kIdReadPipe, 5, 4096};
  CHECK(rig.c().create_received_blob(item, 0, &id) == S::BadRequest);
  VgpuCrossImageRequirements zero;
  CHECK(rig.c().create_blob(zero, 0, &id) == S::BadRequest);
  rig.c().close();
  CHECK(rig.fake.contexts().empty());
  CHECK(clean(rig));
}

// ---------------------------------------------------------------- send / write

void test_send() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.c().open(1, StringView("wl")) == S::Ok);
  VgpuCrossImageRequirements r;
  uint32_t blob = 0;
  CHECK(rig.c().image_requirements(16, 16, 0x34325258, 0, &r) == S::Ok);
  CHECK(rig.c().create_blob(r, wire::kBlobFlagUseShareable, &blob) == S::Ok);
  const uint8_t data[5] = {'h', 'e', 'l', 'l', 'o'};
  VgpuCrossIdentifier ids[3] = {{wire::cross_domain::kIdVirtgpuBlob, blob, 0},
                                {wire::cross_domain::kIdReadPipe, 0, 0},
                                {wire::cross_domain::kIdReadPipe, 0, 0}};
  CHECK(rig.c().send(ConstByteView(data, 5), ArrayView<VgpuCrossIdentifier>(ids, 3)) == S::Ok);
  CHECK(ids[1].id == 0x80000001u && ids[2].id == 0x80000002u && rig.c().last_read_pipe() == 0x80000002u);
  CHECK(rig.host.read_pipes() == 0x80000002u);
  const std::vector<uint8_t> m = rig.last();
  CHECK(m.size() == 357);
  if (m.size() == 357) {
    CHECK(m[0] == 4 && m[1] == 0 && (m[2] | (m[3] << 8)) == 357);
    CHECK(rd32(m, 8) == 3 && rd32(m, 12) == 5);
    CHECK(rd32(m, 0x10) == blob && rd32(m, 0x14) == 0x80000001u && rd32(m, 0x18) == 0x80000002u && rd32(m, 0x1c) == 0);
    CHECK(rd32(m, 0x80) == 1 && rd32(m, 0x84) == 3 && rd32(m, 0x88) == 3);
    CHECK(rd32(m, 0xf0) == 0);
    CHECK(memcmp(&m[352], data, 5) == 0);
  }
  // Identifiers the unit refuses before sending.
  const size_t before = rig.fake.submits().size();
  VgpuCrossIdentifier bad[1] = {{wire::cross_domain::kIdVirtgpuBlob, 999, 0}};
  CHECK(rig.c().send(ConstByteView(data, 5), ArrayView<VgpuCrossIdentifier>(bad, 1)) == S::BadRequest);
  bad[0] = {wire::cross_domain::kIdEvent, 1, 0};
  CHECK(rig.c().send(ConstByteView(data, 5), ArrayView<VgpuCrossIdentifier>(bad, 1)) == S::BadRequest);
  bad[0] = {wire::cross_domain::kIdVirtioFsBlob, 7, 0};   // not imported
  CHECK(rig.c().send(ConstByteView(data, 5), ArrayView<VgpuCrossIdentifier>(bad, 1)) == S::BadRequest);
  VgpuCrossIdentifier many[29];
  for (VgpuCrossIdentifier& i : many) i = {wire::cross_domain::kIdReadPipe, 0, 0};
  CHECK(rig.c().send(ConstByteView(data, 5), ArrayView<VgpuCrossIdentifier>(many, 29)) == S::BadRequest);
  CHECK(rig.fake.submits().size() == before);
  CHECK(rig.c().last_read_pipe() == 0x80000002u);
  // 28 identifiers are allowed.
  CHECK(rig.c().send(ConstByteView(data, 5), ArrayView<VgpuCrossIdentifier>(many, 28)) == S::Ok);
  CHECK(many[27].id == 0x80000002u + 28 && rig.host.read_pipes() == rig.c().last_read_pipe());
  // A virtio-fs item: imported, sent once (consumed).
  CHECK(rig.c().import_virtiofs_handle(0x1122334455667788ull, 0x99, 40) == S::Ok);
  CHECK(rig.c().import_virtiofs_handle(1, 2, 40) == S::BadRequest);   // the same item twice
  VgpuCrossIdentifier fs[1] = {{wire::cross_domain::kIdVirtioFsBlob, 40, 0}};
  CHECK(rig.c().send(ConstByteView(), ArrayView<VgpuCrossIdentifier>(fs, 1)) == S::Ok);
  CHECK(rig.c().send(ConstByteView(), ArrayView<VgpuCrossIdentifier>(fs, 1)) == S::BadRequest);
  // A refused SEND consumes nothing: the read-pipe counter stays.
  const uint32_t pipes = rig.c().last_read_pipe();
  rig.host.refuse_next = true;
  VgpuCrossIdentifier pipe[1] = {{wire::cross_domain::kIdReadPipe, 0, 0}};
  CHECK(rig.c().send(ConstByteView(data, 5), ArrayView<VgpuCrossIdentifier>(pipe, 1)) == S::DeviceError);
  CHECK(rig.c().last_read_pipe() == pipes && pipe[0].id == 0);
  // A large message travels from the staging buffer (above the inline limit), whole.
  std::vector<uint8_t> big(20000);
  for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<uint8_t>(i * 7);
  CHECK(rig.c().send(ConstByteView(big.data(), big.size()), ArrayView<VgpuCrossIdentifier>()) == S::Ok);
  const std::vector<uint8_t> l = rig.last();
  CHECK(l.size() == 352 + big.size());
  if (l.size() == 352 + big.size()) {
    CHECK(size_t(l[2] | (l[3] << 8)) == 352 + big.size());
    CHECK(memcmp(&l[352], big.data(), big.size()) == 0);
  }
  // Beyond the 16-bit cmd_size.
  std::vector<uint8_t> huge(65536 - 352);
  CHECK(rig.c().send(ConstByteView(huge.data(), huge.size()), ArrayView<VgpuCrossIdentifier>()) == S::BadRequest);
  CHECK(rig.c().send(ConstByteView(huge.data(), huge.size() - 1), ArrayView<VgpuCrossIdentifier>()) == S::Ok);
  CHECK(clean(rig));
}

void test_write_and_remaining() {
  Rig rig;
  CHECK(rig.start());
  const uint8_t data[3] = {7, 8, 9};
  CHECK(rig.c().write(5, ConstByteView(data, 3), false) == S::NotOpen);
  CHECK(rig.c().open(1, StringView("wl")) == S::Ok);
  CHECK(rig.c().write(0x80000001u, ConstByteView(data, 3), true) == S::Ok);
  std::vector<uint8_t> w = rig.last();
  CHECK(w.size() == 27);
  if (w.size() == 27) {
    CHECK(w[0] == 7 && w[1] == 0 && w[2] == 27);
    CHECK(rd32(w, 8) == 0x80000001u && rd32(w, 12) == 1 && rd32(w, 16) == 3 && rd32(w, 20) == 0);
    CHECK(w[24] == 7 && w[26] == 9);
  }
  CHECK(rig.c().write(3, ConstByteView(), false) == S::Ok);
  w = rig.last();
  CHECK(w.size() == 24 && rd32(w, 12) == 0 && rd32(w, 16) == 0);
  // Sentinels: IDs from 0x40000000 to 0x7fffffff only.
  CHECK(rig.c().create_sentinel(0xaabbccdd00112233ull, 0x4455, 0x40000000u) == S::Ok);
  w = rig.last();
  CHECK(w.size() == 32 && w[0] == 8);
  if (w.size() == 32) {
    CHECK(Host::rd64(w, 8) == 0xaabbccdd00112233ull && Host::rd64(w, 16) == 0x4455 && rd32(w, 0x18) == 0x40000000u && rd32(w, 0x1c) == 0);
  }
  CHECK(rig.c().signal_sentinel(0x7fffffffu) == S::Ok);
  w = rig.last();
  CHECK(w.size() == 16 && w[0] == 9 && rd32(w, 8) == 0x7fffffffu && rd32(w, 12) == 0);
  CHECK(rig.c().destroy_sentinel(0x40000001u) == S::Ok);
  CHECK(rig.last().size() == 16 && rig.last()[0] == 10);
  const size_t before = rig.fake.submits().size();
  CHECK(rig.c().create_sentinel(0, 0, 0x3fffffffu) == S::BadRequest);
  CHECK(rig.c().signal_sentinel(0x80000000u) == S::BadRequest);
  CHECK(rig.c().destroy_sentinel(5) == S::BadRequest);
  CHECK(rig.fake.submits().size() == before);
  CHECK(rig.c().read_create_event(12) == S::Ok);
  w = rig.last();
  CHECK(w.size() == 16 && w[0] == 11 && rd32(w, 8) == 12);
  CHECK(rig.c().import_virtiofs_handle(0x10, 0x20, 30) == S::Ok);
  w = rig.last();
  CHECK(w.size() == 32 && w[0] == 12 && Host::rd64(w, 8) == 0x10 && Host::rd64(w, 16) == 0x20 && rd32(w, 0x18) == 30);
  uint8_t uuid[16];
  for (uint8_t i = 0; i < 16; ++i) uuid[i] = static_cast<uint8_t>(i + 1);
  CHECK(rig.c().assign_socket_uuid(uuid, 77) == S::Ok);
  w = rig.last();
  CHECK(w.size() == 32 && w[0] == 13 && rd32(w, 0x18) == 77);
  if (w.size() == 32) CHECK(memcmp(&w[8], uuid, 16) == 0);
  for (const Fake::Submit& s : rig.fake.submits()) CHECK((s.flags & 1) != 0 && s.ring == 0);   // fenced on the query ring
  CHECK(clean(rig));
}

// ---------------------------------------------------------------- receive

void test_receive() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.c().open(1, StringView("wl")) == S::Ok);
  rig.host.queue(Host::receive({2, 3}, {1, 5}, {8192, 0}, {'a', 'b', 'c', 'd'}));
  VgpuCrossMessage m(rig.memory);
  CHECK(rig.c().receive(1000, &m) == S::Ok);
  const std::vector<uint8_t> poll = rig.last();
  CHECK(poll.size() == 8 && poll[0] == 3 && poll[1] == 1 && poll[2] == 8);
  CHECK(rig.fake.submits().back().ring == 1 && (rig.fake.submits().back().flags & 1) != 0);
  CHECK(m.command == 5 && m.identifier_count == 2 && m.data.size() == 4);
  CHECK(m.identifiers[0].id == 2 && m.identifiers[0].type == 1 && m.identifiers[0].size == 8192);
  CHECK(m.identifiers[1].id == 3 && m.identifiers[1].type == 5);
  CHECK(m.data.size() == 4 && m.data.view()[0] == 'a' && m.data.view()[3] == 'd');
  CHECK(!rig.c().poll_outstanding());
  // A received descriptor becomes a blob (the item is an allocation the host made).
  // (The fake host's items come from GET_IMAGE_REQUIREMENTS; register one so the device model accepts the blob_id.)
  VgpuCrossImageRequirements r;
  CHECK(rig.c().image_requirements(16, 16, 0x34325258, 0, &r) == S::Ok);
  uint32_t blob = 0;
  VgpuCrossIdentifier item{wire::cross_domain::kIdVirtgpuBlob, r.blob_id, 8192};
  CHECK(rig.c().create_received_blob(item, wire::kBlobFlagUseMappable, &blob) == S::Ok && blob != 0);
  // READ with hang-up; the full 4096-byte message.
  std::vector<uint8_t> payload(4096 - 24, 0x5a);
  rig.host.queue(Host::read(0x80000001u, true, payload));
  CHECK(rig.c().receive(1000, &m) == S::Ok);
  CHECK(m.command == 6 && m.identifier == 0x80000001u && m.hang_up && m.data.size() == payload.size());
  // No message yet: the poll stays outstanding and the next receive takes it without a second POLL.
  rig.fake.auto_answer = false;
  CHECK(rig.c().receive(2000, &m) == S::NotReady);
  CHECK(rig.c().poll_outstanding());
  CHECK(rig.c().poll() == S::Ok);   // nothing new: one poll at a time
  rig.host.queue(Host::read(0x80000002u, false, {1}));
  rig.fake.answer_pending();   // (the held POLL reaches the host model now)
  const uint32_t polls = rig.host.count(3);
  rig.fake.auto_answer = true;
  CHECK(rig.c().receive(1000, &m) == S::Ok);
  CHECK(rig.host.count(3) == polls);
  CHECK(m.command == 6 && m.identifier == 0x80000002u && !m.hang_up && m.data.size() == 1);
  CHECK(clean(rig));
}

// The host writes a message the protocol does not allow: refused, never read beyond the ring.
void test_receive_bad_messages() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.c().open(1, StringView("wl")) == S::Ok);
  VgpuCrossMessage m(rig.memory);
  const auto bad = [&](std::vector<uint8_t> message) {
    rig.host.queue(std::move(message));
    return rig.c().receive(1000, &m) == S::BadHost;
  };
  std::vector<uint8_t> r = Host::receive({2}, {1}, {0}, {1, 2});
  std::vector<uint8_t> x = r;
  x[8] = 29;   // too many identifiers
  CHECK(bad(x));
  x = r;
  const uint32_t too_much = 4096 - 352 + 1;
  memcpy(&x[12], &too_much, 4);
  CHECK(bad(x));
  x = r;
  x[0x80] = 0;   // type 0
  CHECK(bad(x));
  x = r;
  x[0x80] = 8;
  CHECK(bad(x));
  x = r;
  x[2] = 100;   // cmd_size smaller than the message
  x[3] = 0;
  CHECK(bad(x));
  x = r;
  x[0] = 4;   // SEND is not a host message
  CHECK(bad(x));
  std::vector<uint8_t> rd = Host::read(5, false, {1});
  x = rd;
  x[12] = 2;   // hang_up must be 0 or 1
  CHECK(bad(x));
  x = rd;
  const uint32_t read_too_much = 4096 - 24 + 1;
  memcpy(&x[16], &read_too_much, 4);
  CHECK(bad(x));
  // Every single-bit flip of a valid RECEIVE: decoded or refused, never beyond its limits.
  const std::vector<uint8_t> good = Host::receive({2, 3, 4}, {1, 3, 5}, {4096, 0, 0}, {9, 8, 7, 6, 5, 4, 3, 2});
  uint32_t decoded = 0;
  for (size_t bit = 0; bit < good.size() * 8; bit += 3) {
    std::vector<uint8_t> f = good;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    rig.host.queue(f);
    const S s = rig.c().receive(1000, &m);
    CHECK(s == S::Ok || s == S::BadHost);
    if (s == S::Ok) {
      ++decoded;
      CHECK(m.identifier_count <= 28 && m.data.size() <= 4096 - 352);
    }
  }
  CHECK(decoded > 0);
  CHECK(clean(rig));
}

void test_teardown_and_errors() {
  {
    // close() destroys the blobs the context made, then the rings, then the context.
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.c().open(1, StringView("wl")) == S::Ok);
    VgpuCrossImageRequirements r;
    CHECK(rig.c().image_requirements(16, 16, 0x34325258, 0, &r) == S::Ok);
    uint32_t a = 0, b = 0;
    CHECK(rig.c().create_blob(r, 0, &a) == S::Ok && rig.c().create_blob(r, 0, &b) == S::Ok);
    rig.c().close();
    CHECK(rig.fake.count(wire::kCmdResourceUnref) == 4);
    CHECK(rig.fake.count(wire::kCmdCtxDestroy) == 1);
    CHECK(rig.c().blob_count() == 0);
    // Open again on the same object.
    CHECK(rig.c().open(1, StringView("wl")) == S::Ok);
    CHECK(clean(rig));
  }
  {
    // A device that never answers: the INIT fence times out and everything is undone.
    Rig rig;
    CHECK(rig.start());
    rig.fake.drop_types = {wire::kCmdSubmit3d};
    CHECK(rig.c().open(1, StringView("wl")) == S::Timeout);
    CHECK(!rig.c().is_open());
  }
  {
    // A host that refuses the ring blobs.
    Rig rig(capset(1, 2, 1));
    rig.fake.on_blob_created = [](uint32_t, uint32_t, const Fake::Resource&) { return false; };
    CHECK(rig.start());
    CHECK(rig.c().open(1, StringView("wl")) == S::DeviceError);
    CHECK(rig.fake.contexts().empty());
  }
  CHECK(StringView(vgpu_cross_status_name(S::NotReady)).size() > 0);
}

}  // namespace

int main() {
  test_layout();
  test_capset();
  test_open_refusals();
  test_open_guest_rings();
  test_open_no_channel_and_uuid();
  test_open_shareable_rings();
  test_image_requirements();
  test_send();
  test_write_and_remaining();
  test_receive();
  test_receive_bad_messages();
  test_teardown_and_errors();
  if (g_failed) {
    printf("VgpuCrossDomainTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("VgpuCrossDomainTest: all passed\n");
  return 0;
}
