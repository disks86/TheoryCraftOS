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

// The DRM native-context transport (VgpuNativeContext) and the request layouts of msm, amdgpu, i915 and asahi (VgpuNativeRequests) of
// docs/Hardware/Virtual/VirtioGpu.md section 10 "DRM native contexts" and VirtioGpu.NativeContext.md, against tests/FakeVgpuDevice.hpp with
// the host model tests/FakeVgpuNativeHost.hpp: open (capset check, context with capset 6 and 64 rings, the control page and its checks,
// caching), batching into 0x4000-byte buffers on ring 0, the seqno counter shared by every request, response slots (rounded, pre-written,
// round robin with wrap, the slot a waiter reads kept), synchronous waits (fence then seqno; a refused request), oversize requests, BO
// creation through blob_id (order SUBMIT_3D, CREATE_BLOB, ATTACH), close, GPU submissions on their ring, async_error, every request layout
// at the companion's offsets (written here from the document's tables, not from the generated header), and the response decoders under
// truncation and bit flips.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "FakeVgpuNativeHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuNative.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fake = FakeVgpuDevice;
using Host = FakeVgpuNativeHost;
constexpr uint64_t kWindow = 1024 * 1024;

uint32_t rd32(ConstByteView v, uint32_t at) {
  uint32_t x = 0;
  memcpy(&x, v.data() + at, 4);
  return x;
}
uint64_t rd64(ConstByteView v, uint32_t at) {
  uint64_t x = 0;
  memcpy(&x, v.data() + at, 8);
  return x;
}

std::vector<uint8_t> drm_capset(uint32_t context_type) {
  std::vector<uint8_t> c(592, 0);
  c[0x10] = static_cast<uint8_t>(context_type);
  const uint64_t va_start = 0x100000000ull, va_size = 0x100000000ull;
  memcpy(&c[0x20], &va_start, 8);   // u.msm.va_start
  memcpy(&c[0x28], &va_size, 8);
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
  Optional<VgpuNativeContext> native;
  Optional<Host> host;
  explicit Rig(Host::Driver driver = Host::msm(), uint32_t capset_type = 1, uint64_t features = Fake::kVirgl | Fake::kBlob | Fake::kContextInit,
               bool with_window = true) {
    fake.offered |= features;
    fake.capsets.push_back({6, 0, drm_capset(capset_type)});
    if (with_window) {
      fake.shm_base = (reinterpret_cast<uint64_t>(window.data()) + 65535) & ~uint64_t{65535};
      fake.shm_length = kWindow;
    }
    host.emplace(fake, driver);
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
    native.emplace(device.value(), capsets.value(), contexts.value(), blobs.value(), resources.value(), fake.mapper(), memory);
    return blobs.value().initialize();
  }
  VgpuNativeContext& n() { return native.value(); }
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

// ---------------------------------------------------------------- open

void test_open() {
  {
    Rig rig(Host::msm(), 1, Fake::kVirgl | Fake::kBlob);   // no CONTEXT_INIT
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Unsupported);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0);
  }
  {
    Rig rig(Host::msm(), 1, Fake::kVirgl | Fake::kBlob | Fake::kContextInit, false);   // no host-visible window
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Unsupported);
  }
  {
    Rig rig(Host::amdgpu(), 2);   // the capset names amdgpu: not msm's device
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::OtherDriver);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0);
    CHECK(rig.n().open(VgpuNativeDriver::Amdgpu, StringView("t")) == VgpuNativeStatus::Ok);
  }
  {
    Rig rig;
    rig.fake.capsets.clear();   // no capset 6
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Unsupported);
  }
  {
    Rig rig;
    rig.fake.offered |= Fake::kBlobAlignment;
    rig.fake.blob_alignment = 65536;
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("mesa")) == VgpuNativeStatus::Ok);
    CHECK(rig.n().is_open());
    CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("again")) == VgpuNativeStatus::BadRequest);
    const uint32_t ctx = rig.n().context_id();
    const auto contexts = rig.fake.contexts();
    CHECK(contexts.size() == 1 && contexts.count(ctx) && contexts.at(ctx).capset == 6 && contexts.at(ctx).name == "mesa");
    CHECK(rig.contexts.value().rings(ctx) == 64);
    // The control page: HOST3D, exactly MAPPABLE, blob_id 0, 0x4000 rounded up to blob_alignment, attached, mapped cached.
    const auto res = rig.fake.resources();
    const uint32_t page = rig.n().shared_resource();
    CHECK(res.count(page) && res.at(page).blob_mem == 2 && res.at(page).blob_flags == 1 && res.at(page).blob_id == 0 && res.at(page).blob_size == 65536);
    CHECK(res.at(page).mapped);
    CHECK(std::find(contexts.at(ctx).attached.begin(), contexts.at(ctx).attached.end(), page) != contexts.at(ctx).attached.end());
    CHECK(rig.h().shmem_resource() == page);
    CHECK(rig.fake.last_window_map == Fake::MapKind::Cached);
    CHECK(rig.n().rsp_mem_offset() == 16);
    // Driver fields exist only below rsp_mem_offset: msm_shmem's async_error (8) and global_faults (12), nothing at 16.
    CHECK(rig.n().shared_u32(8).has_value() && rig.n().shared_u32(12).has_value() && !rig.n().shared_u32(16).has_value());
    CHECK(!rig.n().shared_u64(12).has_value() && rig.n().shared_u64(8).has_value());
    CHECK(!rig.n().lost());
    rig.n().close();
    CHECK(!rig.n().is_open());
    CHECK(rig.fake.contexts().empty() && rig.fake.resources().empty());
    // UNMAP_BLOB before the UNREF of the page (section 9).
    const std::vector<uint32_t> types = rig.fake.command_types();
    int unmap = -1, unref = -1;
    for (size_t i = 0; i < types.size(); ++i) {
      if (types[i] == wire::kCmdResourceUnmapBlob) unmap = static_cast<int>(i);
      if (types[i] == wire::kCmdResourceUnref) unref = static_cast<int>(i);
    }
    CHECK(unmap >= 0 && unref > unmap);
    CHECK(clean(rig));
  }
  {
    Rig rig;
    rig.fake.refuse_cached_map = true;   // the host wants it cached and the kernel cannot: refused, nothing left behind
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Unsupported);
    CHECK(rig.fake.contexts().empty() && rig.fake.resources().empty());
  }
  {
    Rig rig;
    rig.fake.map_info = 2;   // UNCACHED
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Ok);
    CHECK(rig.fake.last_window_map == Fake::MapKind::Uncached);
  }
  for (const uint32_t bad : {2u, 0x3FF8u, 18u}) {   // below vdrm_shmem, no room for a response, misaligned
    Rig rig;
    rig.h().rsp_mem_offset_override = bad;
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::BadHost);
    CHECK(rig.fake.contexts().empty() && rig.fake.resources().empty());
  }
  {
    Rig rig;
    rig.h().refuse_shmem = true;
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::DeviceError);
    CHECK(rig.n().device_status() == VgpuStatus::DeviceError);
    CHECK(rig.fake.contexts().empty() && rig.fake.resources().empty());
  }
}

// ---------------------------------------------------------------- requests

void test_sync_request() {
  Rig rig;
  rig.h().response_sizes = std::vector<uint32_t>(12, 0);
  rig.h().response_sizes[wire::native::kMsmCcmdWaitFence] = 8;
  rig.h().handler = [](const Host::Request& r, std::vector<uint8_t>* response) {
    if (r.cmd == wire::native::kMsmCcmdWaitFence) {
      const int32_t ret = -110;   // ETIMEDOUT: the host never blocks (section 10)
      memcpy(response->data(), &ret, 4);
    }
    return true;
  };
  CHECK(rig.start());
  CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Ok);
  VgpuNativeRequest nop(rig.memory);
  CHECK(vgpu_native::msm_nop(nop));
  CHECK(rig.n().enqueue(nop) == VgpuNativeStatus::Ok);
  CHECK(rig.h().submits_seen() == 0);   // buffered
  VgpuNativeRequest wait(rig.memory);
  CHECK(vgpu_native::msm_wait_fence(wait, 3, 77));
  CHECK(wait.response_bytes() == 8);
  uint8_t response[16] = {};
  uint32_t copied = 0;
  CHECK(rig.n().execute(wait, ByteView(response, sizeof(response)), &copied) == VgpuNativeStatus::Ok);
  CHECK(copied == 8);
  vgpu_native::VgpuNativeReply reply;
  CHECK(vgpu_native::decode_ret(ConstByteView(response, copied), &reply) && reply.ret == -110);
  // One SUBMIT_3D on ring 0 with both requests, numbered 1 and 2.
  CHECK(rig.h().submits_seen() == 1);
  const auto processed = rig.h().processed();
  CHECK(processed.size() == 2 && processed[0].seqno == 1 && processed[1].seqno == 2 && processed[1].cmd == wire::native::kMsmCcmdWaitFence);
  CHECK(processed[1].ring == 0);
  CHECK(rd32(ConstByteView(processed[1].bytes.data(), processed[1].bytes.size()), 0x10) == 3);
  CHECK(rd32(ConstByteView(processed[1].bytes.data(), processed[1].bytes.size()), 0x14) == 77);
  CHECK(rig.n().host_seqno() == 2 && rig.n().last_seqno() == 2);
  const auto submits = rig.fake.submits();
  CHECK(submits.size() == 1 && (submits[0].flags & 1) != 0 && (submits[0].flags & 2) != 0 && submits[0].ring == 0);   // fenced, on ring 0
  CHECK(clean(rig));
}

void test_batching_and_wrap() {
  Rig rig;
  rig.h().response_sizes = std::vector<uint32_t>(12, 0);
  rig.h().response_sizes[wire::native::kMsmCcmdSubmitqueueQuery] = 12 + 3000;
  rig.h().handler = [](const Host::Request& r, std::vector<uint8_t>* response) {
    if (r.cmd == wire::native::kMsmCcmdSubmitqueueQuery) {
      const uint32_t out_len = 3000;
      memcpy(response->data() + 4, &out_len, 4);
      (*response)[8] = static_cast<uint8_t>(r.seqno);   // first payload byte: which request this answers
    }
    return true;
  };
  CHECK(rig.start());
  CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Ok);
  // 1000 async requests of 32 bytes: the buffer is sent whenever the next one would not fit (0x4000 / 32 = 512 per buffer).
  for (uint32_t i = 0; i < 1000; ++i) {
    VgpuNativeRequest r(rig.memory);
    CHECK(vgpu_native::msm_gem_set_iova(r, 100 + i, 0x1000ull * i));
    CHECK(r.length() == 32);
    CHECK(rig.n().enqueue(r) == VgpuNativeStatus::Ok);
  }
  CHECK(rig.h().submits_seen() == 1);   // 512 sent, 488 waiting
  uint64_t fence = 0;
  CHECK(rig.n().flush(&fence) == VgpuNativeStatus::Ok && fence != 0);
  CHECK(rig.n().wait(fence, 5'000'000) == VgpuStatus::Ok);
  CHECK(rig.h().submits_seen() == 2);
  const auto sizes = rig.h().stream_sizes();
  CHECK(sizes.size() == 2 && sizes[0] == 0x4000 && sizes[1] == 488 * 32);
  CHECK(rig.h().processed().size() == 1000 && rig.h().seqno() == 1000);
  uint64_t none = 1;
  CHECK(rig.n().flush(&none) == VgpuNativeStatus::Ok && none == 0);   // nothing buffered: nothing sent
  // Responses of 3012 bytes (3016 rounded): the area [16, 0x4000) holds five; the sixth wraps to 0 (5 x 3016 + 3016 >= 16368).
  std::vector<uint32_t> offsets;
  for (uint32_t i = 0; i < 8; ++i) {
    VgpuNativeRequest q(rig.memory);
    CHECK(vgpu_native::msm_submitqueue_query(q, 1, 2, 3000));
    CHECK(q.response_bytes() == 3016);
    std::vector<uint8_t> out(3016);
    uint32_t copied = 0;
    CHECK(rig.n().execute(q, ByteView(out.data(), out.size()), &copied) == VgpuNativeStatus::Ok);
    offsets.push_back(q.rsp_off());
    vgpu_native::VgpuMsmQueueReply reply;
    CHECK(vgpu_native::decode_msm_submitqueue_query(ConstByteView(out.data(), copied), &reply));
    CHECK(reply.ret == 0 && reply.out_len == 3000 && reply.payload.size() == 3000 && reply.payload[0] == static_cast<uint8_t>(q.seqno()));
  }
  CHECK(offsets[0] == 0 && offsets[1] == 3016 && offsets[4] == 4 * 3016 && offsets[5] == 0 && offsets[6] == 3016);
  CHECK(clean(rig));
}

void test_oversize_and_dma() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Ok);
  VgpuNativeRequest a(rig.memory);
  CHECK(vgpu_native::msm_nop(a));
  CHECK(rig.n().enqueue(a) == VgpuNativeStatus::Ok);
  std::vector<uint8_t> data(20001);
  for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i * 7);
  VgpuNativeRequest up(rig.memory);
  CHECK(vgpu_native::msm_gem_upload(up, 9, 64, ConstByteView(data.data(), data.size())));
  CHECK(up.length() == 32 + 20004);   // padded to 4
  CHECK(rig.n().enqueue(up) == VgpuNativeStatus::Ok);   // larger than the buffer: the nop first, then the upload alone
  VgpuNativeRequest b(rig.memory);
  CHECK(vgpu_native::msm_nop(b));
  CHECK(rig.n().enqueue(b) == VgpuNativeStatus::Ok);
  uint64_t fence = 0;
  CHECK(rig.n().flush(&fence) == VgpuNativeStatus::Ok);
  CHECK(rig.n().wait(fence, 5'000'000) == VgpuStatus::Ok);
  const auto processed = rig.h().processed();
  CHECK(processed.size() == 3 && processed[1].cmd == wire::native::kMsmCcmdGemUpload && processed[1].len == 20036);
  CHECK(processed.size() == 3 && memcmp(processed[1].bytes.data() + 32, data.data(), data.size()) == 0 && processed[1].bytes[32 + 20001] == 0);
  CHECK(rd32(ConstByteView(processed[1].bytes.data(), 32), 0x1c) == 20001);   // len: the data, without the padding
  const auto sizes = rig.h().stream_sizes();
  CHECK(sizes.size() == 3 && sizes[0] == 16 && sizes[1] == 20036 && sizes[2] == 16);
  // A buffer larger than the request slot goes from the staging DMA buffers: fill 4096+ bytes and flush twice.
  for (int round = 0; round < 3; ++round) {
    for (uint32_t i = 0; i < 300; ++i) {
      VgpuNativeRequest r(rig.memory);
      CHECK(vgpu_native::msm_nop(r));
      CHECK(rig.n().enqueue(r) == VgpuNativeStatus::Ok);
    }
    CHECK(rig.n().flush(&fence) == VgpuNativeStatus::Ok);
  }
  CHECK(rig.n().wait(fence, 5'000'000) == VgpuStatus::Ok);
  CHECK(rig.h().processed().size() == 903 && rig.h().seqno() == 903);
  CHECK(clean(rig));
}

void test_request_failed() {
  Rig rig;
  rig.h().response_sizes = std::vector<uint32_t>(12, 0);
  rig.h().response_sizes[wire::native::kMsmCcmdGemCpuPrep] = 8;
  bool refuse = true;
  rig.h().handler = [&](const Host::Request& r, std::vector<uint8_t>*) { return !(refuse && r.cmd == wire::native::kMsmCcmdGemCpuPrep); };
  CHECK(rig.start());
  CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Ok);
  VgpuNativeRequest prep(rig.memory);
  CHECK(vgpu_native::msm_gem_cpu_prep(prep, 5, 1));
  uint8_t out[8] = {};
  const uint64_t before = rig.time.now_us();
  CHECK(rig.n().execute(prep, ByteView(out, sizeof(out))) == VgpuNativeStatus::RequestFailed);
  CHECK(rig.time.now_us() - before >= VgpuNativeContext::kWaitUs);
  refuse = false;
  // The next request is numbered after the refused one; the host's seqno jumps past it.
  VgpuNativeRequest again(rig.memory);
  CHECK(vgpu_native::msm_gem_cpu_prep(again, 5, 1));
  CHECK(rig.n().execute(again, ByteView(out, sizeof(out))) == VgpuNativeStatus::Ok);
  CHECK(again.seqno() == 2 && rig.n().host_seqno() == 2);
  // Requests the transport refuses before sending.
  VgpuNativeRequest unbuilt(rig.memory);
  CHECK(rig.n().enqueue(unbuilt) == VgpuNativeStatus::BadRequest);
  VgpuNativeRequest odd(rig.memory);
  CHECK(odd.begin(wire::native::kMsmCcmdNop, 16, 0) && odd.finish(4));
  odd.put32(4, 20);   // a len that is not the request's
  CHECK(rig.n().enqueue(odd) == VgpuNativeStatus::BadRequest);
  VgpuNativeRequest unknown(rig.memory);
  CHECK(unknown.begin(wire::native::kMsmCcmdLast, 16, 0) && unknown.finish(4));   // cmd at the driver's count (check 3)
  CHECK(rig.n().enqueue(unknown) == VgpuNativeStatus::BadRequest);
  VgpuNativeRequest huge(rig.memory);
  CHECK(vgpu_native::msm_submitqueue_query(huge, 0, 0, 0x4000));   // a response larger than the area
  CHECK(rig.n().execute(huge, ByteView(out, sizeof(out))) == VgpuNativeStatus::BadRequest);
  VgpuNativeRequest sub(rig.memory);
  CHECK(vgpu_native::msm_gem_submit(sub, 0, 1, 0, 0, 1, ConstByteView()));
  CHECK(rig.n().enqueue(sub) == VgpuNativeStatus::BadRequest);       // submissions go alone
  CHECK(rig.n().execute(sub, ByteView()) == VgpuNativeStatus::BadRequest);
  CHECK(clean(rig));
  rig.n().close();
  VgpuNativeRequest late(rig.memory);
  CHECK(vgpu_native::msm_nop(late));
  CHECK(rig.n().enqueue(late) == VgpuNativeStatus::NotOpen);
}

// ---------------------------------------------------------------- BOs and submissions

void test_bos() {
  Rig rig;
  rig.fake.offered |= Fake::kBlobAlignment;
  rig.fake.blob_alignment = 16384;
  CHECK(rig.start());
  CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Ok);
  VgpuNativeRequest name(rig.memory);
  const char text[] = "abcde";
  CHECK(vgpu_native::msm_gem_set_name(name, 7, ConstByteView(reinterpret_cast<const uint8_t*>(text), 5)));
  CHECK(rig.n().enqueue(name) == VgpuNativeStatus::Ok);   // buffered: must reach the host before the BO's request
  rig.fake.clear_accesses();
  const size_t commands_before = rig.fake.command_types().size();
  const uint32_t blob_id = rig.n().next_blob_id();
  CHECK(blob_id == 1);
  VgpuNativeRequest gem(rig.memory);
  CHECK(vgpu_native::msm_gem_new(gem, 0x100000000ull, 20000, 0x1, blob_id));
  VgpuNativeBo bo;
  CHECK(rig.n().create_bo(gem, 20000, wire::kBlobFlagUseMappable, &bo) == VgpuNativeStatus::Ok);
  CHECK(bo.resource != 0 && bo.blob_id == 1 && bo.size == 32768);   // rounded up to blob_alignment
  // Order: the buffered request (SUBMIT_3D), the BO's request (SUBMIT_3D), CREATE_BLOB, CTX_ATTACH_RESOURCE.
  const std::vector<uint32_t> types = rig.fake.command_types();
  CHECK(types.size() == commands_before + 4);
  CHECK(types.size() >= 4 && types[types.size() - 4] == wire::kCmdSubmit3d && types[types.size() - 3] == wire::kCmdSubmit3d &&
        types[types.size() - 2] == wire::kCmdResourceCreateBlob && types[types.size() - 1] == wire::kCmdCtxAttachResource);
  const auto processed = rig.h().processed();
  CHECK(processed.size() == 2 && processed[0].cmd == wire::native::kMsmCcmdGemSetName && processed[1].cmd == wire::native::kMsmCcmdGemNew);
  CHECK(processed.size() == 2 && processed[1].seqno == 2);
  const auto res = rig.fake.resources();
  CHECK(res.count(bo.resource) && res.at(bo.resource).blob_mem == 2 && res.at(bo.resource).blob_id == 1 && res.at(bo.resource).blob_flags == 1);
  CHECK(rig.n().bo_count() == 1);
  VgpuBlobMapping mapping;
  CHECK(rig.n().map_bo(bo.resource, &mapping) == VgpuNativeStatus::Ok && mapping.bytes == 32768);
  CHECK(rig.n().map_bo(bo.resource + 100, &mapping) == VgpuNativeStatus::BadRequest);
  // A BO whose request the host does not know: CREATE_BLOB names a blob_id nothing allocated (ERR_INVALID_PARAMETER).
  VgpuNativeRequest stray(rig.memory);
  CHECK(stray.begin(wire::native::kMsmCcmdNop, 16, 0) && stray.finish(4));
  stray.set_blob_id(99);
  VgpuNativeBo none;
  CHECK(rig.n().create_bo(stray, 4096, 0, &none) == VgpuNativeStatus::DeviceError);
  CHECK(rig.n().bo_count() == 1);
  VgpuNativeRequest nameless(rig.memory);
  CHECK(vgpu_native::msm_nop(nameless));
  CHECK(rig.n().create_bo(nameless, 4096, 0, &none) == VgpuNativeStatus::BadRequest);   // no blob_id
  // Close: buffered requests first, then DETACH, then UNMAP and UNREF.
  VgpuNativeRequest last(rig.memory);
  CHECK(vgpu_native::msm_nop(last));
  CHECK(rig.n().enqueue(last) == VgpuNativeStatus::Ok);
  const size_t before_close = rig.fake.command_types().size();
  CHECK(rig.n().close_bo(bo.resource) == VgpuNativeStatus::Ok);
  const std::vector<uint32_t> after = rig.fake.command_types();
  CHECK(after.size() == before_close + 4 && after[before_close] == wire::kCmdSubmit3d && after[before_close + 1] == wire::kCmdCtxDetachResource &&
        after[before_close + 2] == wire::kCmdResourceUnmapBlob && after[before_close + 3] == wire::kCmdResourceUnref);
  CHECK(rig.n().close_bo(bo.resource) == VgpuNativeStatus::BadRequest);
  CHECK(rig.n().bo_count() == 0 && !rig.fake.resources().count(bo.resource));
  // BOs left open are destroyed by close().
  VgpuNativeRequest g2(rig.memory);
  CHECK(vgpu_native::msm_gem_new(g2, 0x100010000ull, 4096, 0, rig.n().next_blob_id()));
  CHECK(rig.n().create_bo(g2, 4096, 0, &bo) == VgpuNativeStatus::Ok);
  rig.n().close();
  CHECK(rig.fake.resources().empty() && rig.fake.contexts().empty());
  CHECK(clean(rig));
}

void test_submit() {
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Ok);
  VgpuNativeRequest nop(rig.memory);
  CHECK(vgpu_native::msm_nop(nop));
  CHECK(rig.n().enqueue(nop) == VgpuNativeStatus::Ok);
  std::vector<uint8_t> entries(2 * 16 + 1 * 32, 0x5A);   // two submit-BO entries and one submit-command entry (uAPI sizes)
  VgpuNativeRequest sub(rig.memory);
  CHECK(vgpu_native::msm_gem_submit(sub, 0x3, 2, 2, 1, 41, ConstByteView(entries.data(), entries.size())));
  CHECK(sub.is_submit() && sub.length() == 36 + 64);
  uint64_t fence = 0;
  CHECK(rig.n().submit(sub, 64, &fence) == VgpuNativeStatus::BadRequest);   // rings 0..63
  CHECK(rig.n().submit(nop, 3, &fence) == VgpuNativeStatus::BadRequest);    // not a submission
  CHECK(rig.n().submit(sub, 3, &fence) == VgpuNativeStatus::Ok && fence != 0);
  CHECK(rig.n().wait(fence, 5'000'000) == VgpuStatus::Ok);
  const auto submits = rig.fake.submits();
  CHECK(submits.size() == 2 && submits[0].ring == 0 && submits[1].ring == 3 && (submits[1].flags & 2) != 0);   // the nop first, then ring 3
  const auto processed = rig.h().processed();
  CHECK(processed.size() == 2 && processed[1].cmd == wire::native::kMsmCcmdGemSubmit && processed[1].seqno == 2 && processed[1].ring == 3);
  const ConstByteView b(processed[1].bytes.data(), processed[1].bytes.size());
  CHECK(rd32(b, 0x10) == 3 && rd32(b, 0x14) == 2 && rd32(b, 0x18) == 2 && rd32(b, 0x1c) == 1 && rd32(b, 0x20) == 41 && b[0x24] == 0x5A);
  CHECK(clean(rig));
}

void test_lost_and_i915() {
  {
    Rig rig;
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::Msm, StringView("t")) == VgpuNativeStatus::Ok);
    CHECK(!rig.n().lost());
    rig.h().poke32(8, 1);   // async_error: a failed asynchronous submission
    CHECK(rig.n().lost());
  }
  {
    Rig rig(Host::i915(), 3);
    rig.h().response_sizes = std::vector<uint32_t>(12, 0);
    rig.h().response_sizes[wire::native::kI915CcmdGetparam] = 16;
    rig.h().handler = [](const Host::Request& r, std::vector<uint8_t>* response) {
      if (r.cmd == wire::native::kI915CcmdGetparam) {
        const uint32_t value = 0x1234;
        memcpy(response->data() + 8, &value, 4);   // {len, pad, ret, value}
      }
      return true;
    };
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::I915, StringView("t")) == VgpuNativeStatus::Ok);
    rig.h().poke32(8, 7);   // banned_ctx_mask, not an error counter
    CHECK(!rig.n().lost());
    VgpuNativeRequest gp(rig.memory);
    CHECK(vgpu_native::i915_getparam(gp, 4));
    uint8_t out[16] = {};
    uint32_t copied = 0;
    CHECK(rig.n().execute(gp, ByteView(out, sizeof(out)), &copied) == VgpuNativeStatus::Ok && copied == 16);
    vgpu_native::VgpuI915Reply reply;
    CHECK(vgpu_native::decode_i915_value(ConstByteView(out, copied), &reply) && reply.ret == 0 && reply.value == 0x1234);
    // EXECBUFFER2_V2 and _V3 have no documented layout: refused even when built by hand.
    VgpuNativeRequest v2(rig.memory);
    CHECK(v2.begin(wire::native::kI915CcmdGemExecbuffer2V2, 48, 0) && v2.finish(4));
    v2.mark_submit();
    uint64_t fence = 0;
    CHECK(rig.n().submit(v2, 1, &fence) == VgpuNativeStatus::BadRequest);
    CHECK(clean(rig));
  }
  {
    Rig rig(Host::amdgpu(), 2);
    rig.h().response_sizes = std::vector<uint32_t>(11, 0);
    rig.h().response_sizes[wire::native::kAmdgpuCcmdCreateCtx] = 16;
    rig.h().response_sizes[wire::native::kAmdgpuCcmdCsSubmit] = 8;
    rig.h().handler = [](const Host::Request& r, std::vector<uint8_t>* response) {
      if (r.cmd == wire::native::kAmdgpuCcmdCreateCtx) {
        const uint32_t id = 5;
        memcpy(response->data() + 4, &id, 4);
      }
      return true;
    };
    CHECK(rig.start());
    CHECK(rig.n().open(VgpuNativeDriver::Amdgpu, StringView("t")) == VgpuNativeStatus::Ok);
    CHECK(rig.n().rsp_mem_offset() == 88);
    CHECK(rig.n().shared_u64(0x10).has_value());   // gtt.heap_size of amdvgpu_shmem
    VgpuNativeRequest cc(rig.memory);
    CHECK(vgpu_native::amdgpu_create_ctx(cc, 0));
    uint8_t out[16] = {};
    uint32_t copied = 0;
    CHECK(rig.n().execute(cc, ByteView(out, sizeof(out)), &copied) == VgpuNativeStatus::Ok);
    vgpu_native::VgpuAmdgpuValueReply reply;
    CHECK(vgpu_native::decode_amdgpu_value(ConstByteView(out, copied), &reply) && reply.value == 5);
    // CS_SUBMIT carries a response slot (the host always writes {len, ret}): rsp_off is a multiple of 8.
    std::vector<uint8_t> chunks(2 * 8 + 24, 0);
    VgpuNativeRequest cs(rig.memory);
    CHECK(vgpu_native::amdgpu_cs_submit(cs, 5, 1, 2, ConstByteView(chunks.data(), chunks.size())));
    CHECK((cs.length() & 7u) == 0 && cs.response_bytes() == 8);
    uint64_t fence = 0;
    CHECK(rig.n().submit(cs, 2, &fence) == VgpuNativeStatus::Ok);
    CHECK(rig.n().wait(fence, 5'000'000) == VgpuStatus::Ok);
    const auto processed = rig.h().processed();
    CHECK(processed.size() == 2 && (processed[1].rsp_off & 7u) == 0 && processed[1].rsp_off != processed[0].rsp_off);
    VgpuNativeRequest gem(rig.memory);
    CHECK(vgpu_native::amdgpu_gem_new(gem, rig.n().next_blob_id(), 8192, 4096, 2, 0));
    VgpuNativeBo bo;
    CHECK(rig.n().create_bo(gem, 8192, 0, &bo) == VgpuNativeStatus::Ok);
    CHECK(clean(rig));
  }
}

// ---------------------------------------------------------------- layouts (offsets from the companion's tables)

ConstByteView bytes(const VgpuNativeRequest& r) { return r.bytes(); }

void test_layouts() {
  DmaArena memory;
  VgpuNativeRequest r(memory);
  auto header_ok = [&](uint32_t cmd, uint32_t len) { return rd32(bytes(r), 0) == cmd && rd32(bytes(r), 4) == len && r.length() == len; };
  // msm
  CHECK(vgpu_native::msm_nop(r) && header_ok(1, 16) && r.response_bytes() == 0);
  const uint8_t arg[6] = {1, 2, 3, 4, 5, 6};
  CHECK(vgpu_native::msm_ioctl_simple(r, 0xC0186442, ConstByteView(arg, 6), 24) && header_ok(2, 28) && rd32(bytes(r), 0x10) == 0xC0186442);
  CHECK(r.response_bytes() == 32 && bytes(r)[0x14] == 1 && bytes(r)[0x19] == 6 && bytes(r)[0x1a] == 0);
  CHECK(vgpu_native::msm_gem_new(r, 0x123456789ull, 0x2000, 7, 3) && header_ok(3, 40) && rd64(bytes(r), 0x10) == 0x123456789ull &&
        rd64(bytes(r), 0x18) == 0x2000 && rd32(bytes(r), 0x20) == 7 && rd32(bytes(r), 0x24) == 3 && r.blob_id() == 3);
  CHECK(!vgpu_native::msm_gem_new(r, 0, 0x2000, 0, 0));   // blob_id 0 is the control page's
  CHECK(vgpu_native::msm_gem_set_iova(r, 9, 0xABC000) && header_ok(4, 32) && rd64(bytes(r), 0x10) == 0xABC000 && rd32(bytes(r), 0x18) == 9);
  CHECK(vgpu_native::msm_gem_cpu_prep(r, 9, 2) && header_ok(5, 24) && rd32(bytes(r), 0x10) == 9 && rd32(bytes(r), 0x14) == 2 && r.response_bytes() == 8);
  CHECK(vgpu_native::msm_submitqueue_query(r, 4, 5, 6) && header_ok(9, 28) && rd32(bytes(r), 0x18) == 6 && r.response_bytes() == 24);
  CHECK(vgpu_native::msm_wait_fence(r, 4, 8) && header_ok(10, 24) && rd32(bytes(r), 0x14) == 8);
  const uint8_t comm[3] = {'a', 'b', 'c'}, cmdline[4] = {'x', ' ', '-', 'y'};
  CHECK(vgpu_native::msm_set_debuginfo(r, ConstByteView(comm, 3), ConstByteView(cmdline, 4)) && header_ok(11, 36));
  CHECK(rd32(bytes(r), 0x10) == 4 && rd32(bytes(r), 0x14) == 5 && bytes(r)[0x18] == 'a' && bytes(r)[0x1b] == 0 && bytes(r)[0x1c] == 'x' &&
        bytes(r)[0x20] == 0);
  // amdgpu: every len a multiple of 8
  uint8_t info[32] = {};
  info[0] = 0x11;
  CHECK(vgpu_native::amdgpu_query_info(r, ConstByteView(info, 32), 100) && header_ok(1, 48) && bytes(r)[0x10] == 0x11 && r.response_bytes() == 112);
  CHECK(!vgpu_native::amdgpu_query_info(r, ConstByteView(info, 31), 100));
  CHECK(vgpu_native::amdgpu_gem_new(r, 0x100000002ull, 4096, 65536, 4, 0x80) && header_ok(2, 56) && rd64(bytes(r), 0x10) == 0x100000002ull &&
        rd64(bytes(r), 0x18) == 4096 && rd64(bytes(r), 0x20) == 65536 && rd32(bytes(r), 0x28) == 4 && rd64(bytes(r), 0x30) == 0x80);
  CHECK(vgpu_native::amdgpu_bo_va_op(r, 3, 1, 0x400000, 0x1000, 0xE, true, 0x20) && header_ok(3, 64) && rd64(bytes(r), 0x10) == 0x400000 &&
        rd64(bytes(r), 0x18) == 0x1000 && rd64(bytes(r), 0x20) == 0xE && rd64(bytes(r), 0x28) == 1 && rd64(bytes(r), 0x30) == 0x20 &&
        rd32(bytes(r), 0x38) == 3 && rd32(bytes(r), 0x3c) == 1 && r.response_bytes() == 8);
  std::vector<uint8_t> chunks(8 * 3 + 4, 0);
  CHECK(vgpu_native::amdgpu_cs_submit(r, 2, 7, 3, ConstByteView(chunks.data(), chunks.size())) && header_ok(4, 64) && rd32(bytes(r), 0x10) == 2 &&
        rd32(bytes(r), 0x14) == 3 && rd32(bytes(r), 0x1c) == 7);
  CHECK(!vgpu_native::amdgpu_cs_submit(r, 2, 7, 129, ConstByteView(std::vector<uint8_t>(129 * 8).data(), 129 * 8)));   // at most 128 chunks
  CHECK(!vgpu_native::amdgpu_cs_submit(r, 2, 7, 4, ConstByteView(chunks.data(), chunks.size())));                      // descriptors missing
  const uint8_t meta[8] = {9, 9, 9, 9, 8, 8, 8, 8};
  CHECK(vgpu_native::amdgpu_set_metadata(r, 4, 1, 2, ConstByteView(meta, 8)) && header_ok(5, 48) && rd32(bytes(r), 0x20) == 4 &&
        rd32(bytes(r), 0x24) == 8 && bytes(r)[0x28] == 9);
  CHECK(vgpu_native::amdgpu_bo_query_info(r, 4) && header_ok(6, 24) && r.response_bytes() == 320);
  CHECK(vgpu_native::amdgpu_create_ctx(r, -512) && header_ok(7, 24) && rd32(bytes(r), 0x10) == static_cast<uint32_t>(-512) && rd32(bytes(r), 0x14) == 0);
  CHECK(vgpu_native::amdgpu_destroy_ctx(r, 6) && header_ok(7, 24) && rd32(bytes(r), 0x10) == 6 && rd32(bytes(r), 0x14) == 1);
  CHECK(vgpu_native::amdgpu_reserve_vmid(r, true) && header_ok(8, 24) && rd64(bytes(r), 0x10) == 1);
  CHECK(vgpu_native::amdgpu_set_pstate(r, 1, 2, 3) && header_ok(9, 32) && rd32(bytes(r), 0x18) == 3 && r.response_bytes() == 16);
  CHECK(vgpu_native::amdgpu_cs_query_fence_status(r, 1, 2, 3, 4, 5, 6, 7) && header_ok(10, 56) && rd32(bytes(r), 0x1c) == 4 &&
        rd64(bytes(r), 0x20) == 5 && rd64(bytes(r), 0x28) == 6 && rd64(bytes(r), 0x30) == 7);
  // i915
  CHECK(vgpu_native::i915_ioctl_simple(r, 0x4008646D, ConstByteView(arg, 6), 0) && header_ok(1, 32) && bytes(r)[0x18] == 1 && r.response_bytes() == 8);
  CHECK(vgpu_native::i915_getparam(r, 4) && header_ok(2, 24) && rd32(bytes(r), 0x10) == 4 && r.response_bytes() == 16);
  CHECK(vgpu_native::i915_queryparam(r, 1, 100, 0) && header_ok(3, 32) && rd32(bytes(r), 0x14) == 100 && r.response_bytes() == 120);
  CHECK(vgpu_native::i915_gem_create(r, 8192, 11) && header_ok(4, 32) && rd64(bytes(r), 0x10) == 8192 && rd32(bytes(r), 0x18) == 11);
  uint8_t ext[16] = {};
  CHECK(vgpu_native::i915_gem_create_ext(r, 4096, 12, 1, ConstByteView(ext, 16)) && header_ok(5, 56) && rd32(bytes(r), 0x1c) == 1 &&
        rd32(bytes(r), 0x20) == 16);
  CHECK(vgpu_native::i915_gem_context_create(r, 2, ConstByteView(ext, 16)) && header_ok(6, 40) && rd32(bytes(r), 0x14) == 16 && r.response_bytes() == 16);
  CHECK(vgpu_native::i915_gem_execbuffer2(r, 0x40, 3, 2, 0, 4096, 0, ConstByteView(ext, 16)) && header_ok(7, 64) && rd64(bytes(r), 0x10) == 0x40 &&
        rd64(bytes(r), 0x18) == 3 && rd32(bytes(r), 0x20) == 2 && rd32(bytes(r), 0x28) == 4096 && r.is_submit());
  CHECK(vgpu_native::i915_gem_set_mmap_mode(r, 5, 2) && header_ok(8, 24) && rd32(bytes(r), 0x14) == 2);
  CHECK(vgpu_native::i915_gem_busy(r, 5) && header_ok(9, 24) && r.response_bytes() == 16);
  // asahi
  CHECK(vgpu_native::asahi_nop(r) && header_ok(1, 16));
  CHECK(vgpu_native::asahi_ioctl_simple(r, 1, ConstByteView(arg, 6), 4) && header_ok(2, 28) && r.response_bytes() == 16);
  uint8_t gp[24] = {};
  CHECK(vgpu_native::asahi_get_params(r, ConstByteView(gp, 24), 512) && header_ok(3, 40) && r.response_bytes() == 520);
  CHECK(vgpu_native::asahi_gem_new(r, 1, 2, 3, 4, 0x4000, 0x8000) && header_ok(4, 48) && rd32(bytes(r), 0x18) == 3 && rd32(bytes(r), 0x1c) == 4 &&
        rd64(bytes(r), 0x20) == 0x4000 && rd64(bytes(r), 0x28) == 0x8000);
  std::vector<uint8_t> binds(2 * 40, 1);
  CHECK(vgpu_native::asahi_vm_bind(r, 1, 40, 2, ConstByteView(binds.data(), binds.size())) && header_ok(5, 108) && rd32(bytes(r), 0x18) == 2);
  CHECK(!vgpu_native::asahi_vm_bind(r, 1, 40, 3, ConstByteView(binds.data(), binds.size())));
  uint8_t bind[40] = {};
  CHECK(vgpu_native::asahi_gem_bind_object(r, ConstByteView(bind, 40)) && header_ok(7, 56) && r.response_bytes() == 16);
  const vgpu_native::VgpuAsahiExtres extres[2] = {{3, 1}, {4, 3}};
  const uint8_t cmdbuf[10] = {7, 7, 7, 7, 7, 7, 7, 7, 7, 7};
  CHECK(vgpu_native::asahi_submit(r, 0, 2, ConstByteView(cmdbuf, 10), ArrayView<const vgpu_native::VgpuAsahiExtres>(extres, 2)) && header_ok(6, 32 + 12 + 16));
  CHECK(rd32(bytes(r), 0x18) == 10 && rd32(bytes(r), 0x1c) == 2 && bytes(r)[0x29] == 7 && bytes(r)[0x2a] == 0 && rd32(bytes(r), 0x2c) == 3 &&
        rd32(bytes(r), 0x30) == 1 && rd32(bytes(r), 0x34) == 4 && rd32(bytes(r), 0x38) == 3);
  const vgpu_native::VgpuAsahiExtres bad[1] = {{3, 4}};
  CHECK(!vgpu_native::asahi_submit(r, 0, 2, ConstByteView(cmdbuf, 10), ArrayView<const vgpu_native::VgpuAsahiExtres>(bad, 1)));
  // Driver facts.
  VgpuNativeDriverInfo i;
  CHECK(vgpu_native_driver_info(2, &i) && i.request_alignment == 8 && i.shared_bytes == 88 && i.command_count == 11);
  CHECK(vgpu_native_driver_info(3, &i) && i.async_error_offset == -1);
  CHECK(!vgpu_native_driver_info(5, &i) && !vgpu_native_driver_info(6, &i) && !vgpu_native_driver_info(0, &i));
}

// ---------------------------------------------------------------- decoders: truncation and bit flips

void test_decoders() {
  // An amdgpu BO_QUERY_INFO response of 320 bytes.
  std::vector<uint8_t> rsp(320, 0);
  const uint32_t len = 320, size_metadata = 12;
  memcpy(&rsp[0], &len, 4);
  const int32_t ret = -22;
  memcpy(&rsp[4], &ret, 4);
  const uint64_t alloc = 0x10000;
  memcpy(&rsp[8], &alloc, 8);
  memcpy(&rsp[0x38], &size_metadata, 4);
  rsp[0x3c] = 0xEE;
  vgpu_native::VgpuAmdgpuBoInfo info;
  CHECK(vgpu_native::decode_amdgpu_bo_query_info(ConstByteView(rsp.data(), rsp.size()), &info));
  CHECK(info.ret == -22 && info.alloc_size == 0x10000 && info.size_metadata == 12 && info.umd_metadata.size() == 12 && info.umd_metadata[0] == 0xEE);
  for (size_t n = 0; n < rsp.size(); ++n) CHECK(!vgpu_native::decode_amdgpu_bo_query_info(ConstByteView(rsp.data(), n), &info));
  // Bit flips anywhere: the decoders never read outside the response and never hand out a payload beyond it.
  const std::vector<uint8_t> base = rsp;
  for (size_t bit = 0; bit < base.size() * 8; ++bit) {
    std::vector<uint8_t> f = base;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const ConstByteView v(f.data(), f.size());
    if (vgpu_native::decode_amdgpu_bo_query_info(v, &info)) CHECK(info.umd_metadata.size() <= 256 && info.size_metadata <= 256);
    vgpu_native::VgpuNativeReply reply;
    if (vgpu_native::decode_ret(v, &reply)) CHECK(reply.payload.data() >= f.data() + 8 && reply.payload.data() + reply.payload.size() <= f.data() + f.size());
    vgpu_native::VgpuMsmQueueReply q;
    if (vgpu_native::decode_msm_submitqueue_query(v, &q)) CHECK(q.payload.data() + q.payload.size() <= f.data() + f.size());
    vgpu_native::VgpuI915Reply i;
    if (vgpu_native::decode_i915_queryparam(v, &i)) CHECK(i.payload.data() + i.payload.size() <= f.data() + f.size());
  }
  // A len larger than what was copied is bounded by the copy; a len below the structure is refused.
  std::vector<uint8_t> small = {16, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0};   // {len 16, pad, ret 0, length 3} but only 12 bytes
  vgpu_native::VgpuI915Reply i;
  CHECK(!vgpu_native::decode_i915_queryparam(ConstByteView(small.data(), small.size()), &i));
  std::vector<uint8_t> q = {20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 1, 2, 3, 4};   // length -1: no data
  CHECK(vgpu_native::decode_i915_queryparam(ConstByteView(q.data(), q.size()), &i) && i.payload.size() == 0 && static_cast<int32_t>(i.value) == -1);
  std::vector<uint8_t> two = {4, 0, 0, 0, 1, 0, 0, 0};   // len 4 < 8
  vgpu_native::VgpuNativeReply r;
  CHECK(!vgpu_native::decode_ret(ConstByteView(two.data(), two.size()), &r));
  two[0] = 200;   // len beyond the copy: bounded
  CHECK(vgpu_native::decode_ret(ConstByteView(two.data(), two.size()), &r) && r.ret == 1 && r.payload.size() == 0);
}

}  // namespace

int main() {
  test_open();
  test_sync_request();
  test_batching_and_wrap();
  test_oversize_and_dma();
  test_request_failed();
  test_bos();
  test_submit();
  test_lost_and_i915();
  test_layouts();
  test_decoders();
  if (g_failed) {
    printf("VgpuNativeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VgpuNativeTest: all passed\n");
  return 0;
}
