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

// The ABI16 interface (NV30NV40.md section 17) on a whole modelled board: the ioctl codes, GETPARAM, channels with their notifier,
// objects, buffers, and GEM_PUSHBUF executed by the push-buffer model, with relocations, presumed offsets, fences and an M2MF copy that
// user space programs itself.
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeNv30Board.hpp"
#include "FakeNv30Vbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Abi16.hpp"

using namespace hardware::nv_nv30;
namespace mf = hardware::nv_memfifo;
using nv30test::Board;
using E = Nv30Errno;

namespace {

constexpr uint32_t kFb = 0xbeef0201, kTt = 0xbeef0202;

// The test process's memory: user addresses are host pointers. An address of 1 is "not mapped".
class UserMemory final : public INv30UserMemory {
 public:
  bool copy_in(uint64_t address, ByteView out) override {
    if (address == 1) return false;
    memcpy(out.data(), reinterpret_cast<const void*>(address), out.size());
    return true;
  }
  bool copy_out(uint64_t address, ConstByteView in) override {
    if (address == 1) return false;
    memcpy(reinterpret_cast<void*>(address), in.data(), in.size());
    return true;
  }
};

template <class T>
uint64_t address_of(const T* p) {
  return reinterpret_cast<uint64_t>(p);
}

mf::NvMemFifoUapiChannelAlloc channel_args(uint32_t fb = kFb, uint32_t tt = kTt) {
  mf::NvMemFifoUapiChannelAlloc a{};
  a.fb_ctxdma_handle = fb;
  a.tt_ctxdma_handle = tt;
  return a;
}

mf::NvMemFifoUapiGemNew gem_args(uint32_t domain, uint64_t size, uint32_t tile_mode = 0, uint32_t tile_flags = 0) {
  mf::NvMemFifoUapiGemNew a{};
  a.info.domain = domain;
  a.info.size = size;
  a.info.tile_mode = tile_mode;
  a.info.tile_flags = tile_flags;
  return a;
}

// Writes words into a GART buffer through its mapping.
void put_words(Nv30Abi16Client& client, const mf::NvMemFifoUapiGemInfo& info, uint64_t at, const std::vector<uint32_t>& words) {
  const Optional<Nv30MapTarget> t = client.map_target(info.map_handle);
  CHECK(t.has_value() && !t.value().vram && t.value().pages.size() >= at + words.size() * 4);
  if (!t.has_value()) return;
  memcpy(t.value().pages.data() + at, words.data(), words.size() * 4);
}

uint32_t get_word(Nv30Abi16Client& client, const mf::NvMemFifoUapiGemInfo& info, uint64_t at) {
  const Optional<Nv30MapTarget> t = client.map_target(info.map_handle);
  uint32_t w = 0;
  if (t.has_value() && !t.value().vram) memcpy(&w, t.value().pages.data() + at, 4);
  return w;
}

void codes() {
  using I = mf::NvMemFifoIoctl;
  // Section 17's structures: GROBJ_ALLOC {s32, u32, s32} written, NOTIFIEROBJ_ALLOC read/write, GPUOBJ_FREE {s32, u32} written.
  CHECK(nv30_abi16_code(I::GrObjAlloc) == 0x400c6444u);
  CHECK(nv30_abi16_code(I::NotifierObjAlloc) == 0xc0106445u);
  CHECK(nv30_abi16_code(I::GpuObjFree) == 0x40086446u);
  CHECK(nv30_abi16_code(I::GetParam) == 0xc0106440u);
  CHECK(nv30_abi16_code(I::SetParam) == 0);
  for (const I n : {I::GetParam, I::ChannelAlloc, I::ChannelFree, I::GrObjAlloc, I::NotifierObjAlloc, I::GpuObjFree, I::GemNew,
                    I::GemPushbuf, I::GemCpuPrep, I::GemCpuFini, I::GemInfo}) {
    I back = I::SetParam;
    uint32_t size = 0;
    CHECK(nv30_abi16_decode(nv30_abi16_code(n), &back, &size) == E::Ok && back == n && size == ((nv30_abi16_code(n) >> 16) & 0x3fff));
  }
  I back = I::GetParam;
  uint32_t size = 0;
  CHECK(nv30_abi16_decode(0x400c6444u ^ (1u << 31), &back, &size) == E::Einval);   // the wrong direction
  CHECK(nv30_abi16_decode(0x40106444u, &back, &size) == E::Einval);                 // the wrong size
  CHECK(nv30_abi16_decode(0x40086446u & ~0xff00u, &back, &size) == E::Einval);      // not a DRM ioctl
}

void params_and_channels(uint8_t chipset, uint16_t device_id, bool pcie) {
  Board b(chipset);
  const uint64_t heap = b.arena.live_heap_allocations();
  Nv30Device device(b.arena);
  Nv30DeviceConfig config = b.config(device_id);
  config.pcie = pcie;
  CHECK(device.start(config) == Nv30Status::Ok);
  {
    Nv30Abi16Client client(device, b.arena);
    UserMemory user;
    mf::NvMemFifoUapiGetParam p{mf::kNvmfParamChipsetId, 0};
    CHECK(client.getparam(p) == E::Ok && p.value == chipset);
    p = {mf::kNvmfParamPciVendor, 0};
    CHECK(client.getparam(p) == E::Ok && p.value == 0x10de);
    p = {mf::kNvmfParamPciDevice, 0};
    CHECK(client.getparam(p) == E::Ok && p.value == device_id);
    p = {mf::kNvmfParamBusType, 0};
    CHECK(client.getparam(p) == E::Ok && p.value == (pcie ? 2u : 1u));
    p = {mf::kNvmfParamGraphUnits, 0};
    CHECK(client.getparam(p) == E::Ok && p.value == 0x0300);
    p = {mf::kNvmfParamFbSize, 0};
    CHECK(client.getparam(p) == E::Ok && p.value == device.buffers()->vram_bytes());
    p = {mf::kNvmfParamAgpSize, 0};
    CHECK(client.getparam(p) == E::Ok && p.value == device.gart()->aperture_bytes());
    p = {mf::kNvmfParamHasPageflip, 7};
    CHECK(client.getparam(p) == E::Ok && p.value == 0);
    p = {mf::kNvmfParamExecPushMax, 7};
    CHECK(client.getparam(p) == E::Ok && p.value == 0);
    p = {1000, 0};
    CHECK(client.getparam(p) == E::Einval);
    // The same through ioctl().
    mf::NvMemFifoUapiGetParam q{mf::kNvmfParamChipsetId, 0};
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GetParam), bytes_of(q), user) == E::Ok && q.value == chipset);
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GetParam), bytes_of(q).first(8), user) == E::Einval);
    mf::NvMemFifoUapiVmInit vm{};
    const mf::NvMemFifoIoctlInfo* vm_info = mf::nvmf_ioctl_info(static_cast<uint32_t>(mf::NvMemFifoIoctl::VmInit));
    CHECK(client.ioctl(mf::nvmf_ioctl_code(*vm_info), bytes_of(vm), user) == E::Enosys);

    // CHANNEL_ALLOC refuses ~0, zero and equal handles.
    mf::NvMemFifoUapiChannelAlloc bad = channel_args(~0u, kTt);
    CHECK(client.channel_alloc(bad) == E::Einval);
    bad = channel_args(kFb, kFb);
    CHECK(client.channel_alloc(bad) == E::Einval);
    bad = channel_args(0, kTt);
    CHECK(client.channel_alloc(bad) == E::Einval);
    CHECK(client.channels() == 0 && client.buffers() == 0);

    mf::NvMemFifoUapiChannelAlloc a = channel_args();
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::ChannelAlloc), bytes_of(a), user) == E::Ok);
    CHECK(a.channel == 1 && a.pushbuf_domains == mf::kNvmfDomainGart && a.notifier_handle != 0 && a.nr_subchan == 0);
    CHECK(client.channels() == 1 && client.buffers() == 1);
    // The channel's DMA objects under the client's handles; nothing else in it.
    CHECK(device.objects()->lookup(1, kFb).has_value() && device.objects()->lookup(1, kTt).has_value());
    CHECK(!device.objects()->lookup(1, kNv30HandleM2mf).has_value());
    // The notifier is not the client's to close.
    CHECK(client.gem_close(a.notifier_handle) == E::Enoent);
    mf::NvMemFifoUapiGemInfo ninfo{};
    ninfo.handle = a.notifier_handle;
    CHECK(client.gem_info(ninfo) == E::Ok && ninfo.domain == mf::kNvmfDomainGart && ninfo.size == 4096);

    // A second channel takes the next id. A suspend is refused while channels exist.
    mf::NvMemFifoUapiChannelAlloc a2 = channel_args();
    CHECK(client.channel_alloc(a2) == E::Ok && a2.channel == 2);
    CHECK(device.suspend() == Nv30Status::Busy && device.running());

    // GROBJ_ALLOC: the 3D class of the chip, M2MF; a taken handle, an unknown class, a bad channel.
    const uint32_t class_3d = device.chip().row.class_3d;
    Nv30Abi16GrobjAlloc g{a.channel, 0xd0000001u, static_cast<int32_t>(class_3d)};
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GrObjAlloc), bytes_of(g), user) == E::Ok);
    CHECK(device.objects()->lookup(1, 0xd0000001u).has_value());
    CHECK(client.grobj_alloc(g) == E::Eexist);
    g.handle = kFb;   // the channel's own DMA object
    CHECK(client.grobj_alloc(g) == E::Eexist);
    g = {a.channel, 0xd0000002u, 0x1234};
    CHECK(client.grobj_alloc(g) == E::Einval);
    g = {a.channel, 0xd0000002u, chipset < 0x40 ? 0x3062 : 0x0362};   // the other family's 2D surfaces
    CHECK(client.grobj_alloc(g) == E::Einval);
    g = {9, 0xd0000002u, 0x39};
    CHECK(client.grobj_alloc(g) == E::Enoent);
    g = {a.channel, 0xd0000002u, 0x39};
    CHECK(client.grobj_alloc(g) == E::Ok);
    // The same handle in another channel is another object.
    g.channel = a2.channel;
    CHECK(client.grobj_alloc(g) == E::Ok);
    // MPEG: only on chips with PMPEG.
    g = {a.channel, 0xd0000003u, static_cast<int32_t>(kNv30MpegClass)};
    CHECK(client.grobj_alloc(g) == (device.mpeg() != nullptr ? E::Ok : E::Einval));

    // NOTIFIEROBJ_ALLOC carves the notifier page: first fit, 16-byte aligned; the first at offset 0 (the fence notifier's rule).
    mf::NvMemFifoUapiNotifierObjAlloc n{static_cast<uint32_t>(a.channel), 0xd1000001u, 32, 99};
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::NotifierObjAlloc), bytes_of(n), user) == E::Ok && n.offset == 0);
    mf::NvMemFifoUapiNotifierObjAlloc n2{static_cast<uint32_t>(a.channel), 0xd1000002u, 4096 - 128, 0};
    CHECK(client.notifierobj_alloc(n2) == E::Ok && n2.offset == 32);
    mf::NvMemFifoUapiNotifierObjAlloc n3{static_cast<uint32_t>(a.channel), 0xd1000003u, 100, 0};
    CHECK(client.notifierobj_alloc(n3) == E::Enomem);
    n3.size = 90;   // rounds to 96: fits the 96 bytes left at the end
    CHECK(client.notifierobj_alloc(n3) == E::Ok && n3.offset == 4096 - 96);
    mf::NvMemFifoUapiNotifierObjAlloc n4{static_cast<uint32_t>(a.channel), 0xd1000001u, 16, 0};
    CHECK(client.notifierobj_alloc(n4) == E::Eexist);
    n4.size = 0;
    n4.handle = 0xd1000004u;
    CHECK(client.notifierobj_alloc(n4) == E::Einval);
    // GPUOBJ_FREE frees the range for the next one.
    Nv30Abi16GpuobjFree f{a.channel, 0xd1000001u};
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GpuObjFree), bytes_of(f), user) == E::Ok);
    CHECK(!device.objects()->lookup(1, 0xd1000001u).has_value());
    CHECK(client.gpuobj_free(f) == E::Enoent);
    n4.size = 16;
    CHECK(client.notifierobj_alloc(n4) == E::Ok && n4.offset == 0);

    // CHANNEL_FREE: its objects go, its id is free again.
    mf::NvMemFifoUapiChannelFree cf{a2.channel};
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::ChannelFree), bytes_of(cf), user) == E::Ok);
    CHECK(client.channel_free(cf) == E::Enoent);
    CHECK(!device.objects()->lookup(2, 0xd0000002u).has_value() && device.objects()->lookup(1, 0xd0000002u).has_value());
    mf::NvMemFifoUapiChannelAlloc a3 = channel_args();
    CHECK(client.channel_alloc(a3) == E::Ok && a3.channel == 2);
    CHECK(b.pusher.errors.empty());
  }
  // Closing the client released every channel, object and buffer: the device suspends again.
  CHECK(device.objects()->lookup(1, kFb).has_value() == false);
  CHECK(device.buffers()->count() == 0);
  CHECK(device.suspend() == Nv30Status::Ok);
  device.stop();
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == 0);
}

void buffers_and_pushbuf(uint8_t chipset, uint16_t device_id, bool pcie) {
  Board b(chipset);
  Nv30Device device(b.arena);
  Nv30DeviceConfig config = b.config(device_id);
  config.pcie = pcie;
  CHECK(device.start(config) == Nv30Status::Ok);
  {
    Nv30Abi16Client client(device, b.arena);
    UserMemory user;
    // GEM_NEW: rounding, the domain it lands in, bad requests.
    mf::NvMemFifoUapiGemNew bad = gem_args(0, 4096);
    CHECK(client.gem_new(bad) == E::Einval);
    bad = gem_args(mf::kNvmfDomainVram, 0);
    CHECK(client.gem_new(bad) == E::Einval);
    bad = gem_args(mf::kNvmfDomainVram, 4096, 0, 0x100);
    CHECK(client.gem_new(bad) == E::Einval);
    bad = gem_args(mf::kNvmfDomainVram, 4096);
    bad.align = 3000;
    CHECK(client.gem_new(bad) == E::Einval);
    bad = gem_args(mf::kNvmfDomainVram, 1ull << 33);
    CHECK(client.gem_new(bad) == E::Einval);

    mf::NvMemFifoUapiGemNew dst = gem_args(mf::kNvmfDomainVram | mf::kNvmfDomainMappable, 5000);
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GemNew), bytes_of(dst), user) == E::Ok);
    CHECK(dst.info.handle != 0 && dst.info.size == 8192 && dst.info.domain == mf::kNvmfDomainVram && dst.info.map_handle != 0);
    mf::NvMemFifoUapiGemNew src = gem_args(mf::kNvmfDomainGart, 4096);
    CHECK(client.gem_new(src) == E::Ok && src.info.domain == mf::kNvmfDomainGart);
    mf::NvMemFifoUapiGemNew push = gem_args(mf::kNvmfDomainGart | mf::kNvmfDomainCpu, 4096);
    CHECK(client.gem_new(push) == E::Ok && push.info.domain == mf::kNvmfDomainGart);
    mf::NvMemFifoUapiGemNew vram_push = gem_args(mf::kNvmfDomainVram, 4096);
    CHECK(client.gem_new(vram_push) == E::Ok);
    // A tiled depth buffer: a tile region while in VRAM.
    const uint32_t pitch = nv30_tile_pitch(device.chip(), 1024);
    mf::NvMemFifoUapiGemNew zeta = gem_args(mf::kNvmfDomainVram, 64 * 1024, pitch, 0x4 | 0x2);
    CHECK(client.gem_new(zeta) == E::Ok && zeta.info.tile_mode == pitch && zeta.info.tile_flags == 0x6);
    mf::NvMemFifoUapiGemInfo info{};
    info.handle = zeta.info.handle;
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GemInfo), bytes_of(info), user) == E::Ok);
    CHECK(info.offset == zeta.info.offset && info.size == zeta.info.size && info.tile_flags == 0x6);
    info.handle = 12345;
    CHECK(client.gem_info(info) == E::Enoent);
    // A VRAM buffer maps to its BAR1 range, a GART one to its pages.
    const Optional<Nv30MapTarget> vt = client.map_target(dst.info.map_handle);
    CHECK(vt.has_value() && vt.value().vram && vt.value().vram_offset == dst.info.offset && vt.value().bytes == 8192);
    CHECK(!client.map_target(dst.info.map_handle + 1).has_value() && !client.map_target(uint64_t{999} << 32).has_value());

    mf::NvMemFifoUapiChannelAlloc ch = channel_args();
    CHECK(client.channel_alloc(ch) == E::Ok);
    Nv30Abi16GrobjAlloc m2mf{ch.channel, 0x80000039u, 0x39};
    CHECK(client.grobj_alloc(m2mf) == E::Ok);

    // The source bytes.
    std::vector<uint32_t> source(1024);
    for (uint32_t i = 0; i < 1024; ++i) source[i] = 0x5a000000u + i * 7;
    put_words(client, src.info, 0, source);
    mf::NvMemFifoUapiCpuFini fini{src.info.handle};
    CHECK(client.gem_cpu_fini(fini) == E::Ok);

    // The push: bind M2MF on subchannel 2, the DMA objects by the channel's handles, then OFFSET_IN ... BUFFER_NOTIFY; the two offsets
    // are relocations (words 6 and 7), the push ends with RETURN.
    std::vector<uint32_t> words = {
        mf::nvmf_nv04_increasing(2, 0x0000, 1), 0x80000039u,
        mf::nvmf_nv04_increasing(2, 0x0184, 2), kTt, kFb,
        mf::nvmf_nv04_increasing(2, 0x030c, 8), 0xdead0000u, 0xdead0001u, 4096, 4096, 4096, 1, 0x101, 0,
        mf::kNvmfReturn,
    };
    put_words(client, push.info, 0, words);
    mf::NvMemFifoUapiPushbufBo bos[3] = {};
    bos[0].handle = push.info.handle;
    bos[0].read_domains = mf::kNvmfDomainGart;
    bos[0].valid_domains = mf::kNvmfDomainGart;
    bos[1].handle = src.info.handle;
    bos[1].read_domains = mf::kNvmfDomainGart;
    bos[1].valid_domains = mf::kNvmfDomainGart;
    bos[2].handle = dst.info.handle;
    bos[2].write_domains = mf::kNvmfDomainVram;
    bos[2].valid_domains = mf::kNvmfDomainVram | mf::kNvmfDomainGart;
    mf::NvMemFifoUapiPushbufReloc relocs[2] = {};
    relocs[0] = {0, 6 * 4, 1, mf::kNvmfRelocLow, 0, 0, 0};
    relocs[1] = {0, 7 * 4, 2, mf::kNvmfRelocLow, 0, 0, 0};
    mf::NvMemFifoUapiPushbufPush pushes[1] = {{0, 0, 0, words.size() * 4}};
    mf::NvMemFifoUapiGemPushbuf pb{};
    pb.channel = static_cast<uint32_t>(ch.channel);
    pb.nr_buffers = 3;
    pb.buffers = address_of(bos);
    pb.nr_relocs = 2;
    pb.relocs = address_of(relocs);
    pb.nr_push = 1;
    pb.push = address_of(pushes);
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GemPushbuf), bytes_of(pb), user) == E::Ok);
    CHECK(b.pusher.errors.empty());
    if (!b.pusher.errors.empty()) printf("pusher: %s\n", b.pusher.errors.front().c_str());
    CHECK(pb.suffix0 == mf::kNvmfReturn && pb.suffix1 == 0 && pb.vram_available != 0 && pb.gart_available != 0);
    // The presumed placements came back, and the relocations hold the offsets.
    CHECK(bos[1].presumed.domain == mf::kNvmfDomainGart && bos[1].presumed.offset == src.info.offset);
    CHECK(bos[2].presumed.domain == mf::kNvmfDomainVram && bos[2].presumed.offset == dst.info.offset);
    CHECK(get_word(client, push.info, 6 * 4) == src.info.offset && get_word(client, push.info, 7 * 4) == dst.info.offset);
    // The copy ran: the VRAM buffer holds the source bytes.
    bool same = true;
    for (uint32_t i = 0; i < 4096; i += 4) {
      const uint32_t w = b.pusher.vram8(dst.info.offset + i) | b.pusher.vram8(dst.info.offset + i + 1) << 8 |
                         b.pusher.vram8(dst.info.offset + i + 2) << 16 | uint32_t{b.pusher.vram8(dst.info.offset + i + 3)} << 24;
      same = same && w == source[i / 4];
    }
    CHECK(same && b.pusher.copies == 1);
    CHECK(b.pusher.ref(static_cast<uint32_t>(ch.channel)) == 1);
    mf::NvMemFifoUapiCpuPrep prep{dst.info.handle, mf::kNvmfCpuPrepNoWait};
    CHECK(client.gem_cpu_prep(prep) == E::Ok && client.in_flight() == 0);

    // Again with the presumed offsets valid: no relocation is written. The destination word is set to the second half of the VRAM
    // buffer to see it: the copy lands there.
    for (auto& bo : bos) bo.presumed.valid = 1;
    const uint32_t second_half = static_cast<uint32_t>(dst.info.offset) + 4096;
    put_words(client, push.info, 7 * 4, {second_half});
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GemPushbuf), bytes_of(pb), user) == E::Ok);
    CHECK(client.presumed_updated() == 0 && get_word(client, push.info, 7 * 4) == second_half);
    CHECK(b.pusher.errors.empty() && b.pusher.copies == 2);
    for (const auto& e : b.pusher.errors) printf("pusher: %s\n", e.c_str());
    CHECK(b.pusher.vram8(second_half + 4) == (source[1] & 0xff));

    // A hung GPU: the fence stays out, the buffers stay busy and pinned.
    b.pusher.frozen = true;
    for (auto& bo : bos) bo.presumed.valid = 0;
    CHECK(client.gem_pushbuf(pb, ArrayView<mf::NvMemFifoUapiPushbufBo>(bos), ArrayView<const mf::NvMemFifoUapiPushbufReloc>(relocs),
                             ArrayView<const mf::NvMemFifoUapiPushbufPush>(pushes)) == E::Ok);
    CHECK(client.in_flight() == 3);
    CHECK(client.gem_cpu_prep(prep) == E::Ebusy);
    // Closing a busy handle: it goes at once, the buffer when the GPU is done.
    CHECK(client.gem_close(src.info.handle) == E::Ok && client.gem_close(src.info.handle) == E::Enoent);
    const uint64_t live = device.buffers()->count();
    b.pusher.frozen = false;
    b.pusher.run_all();
    prep.flags = 0;
    CHECK(client.gem_cpu_prep(prep) == E::Ok && client.in_flight() == 0 && device.buffers()->count() == live - 1);

    // SYNC: waited for before the answer.
    pb.vram_available = mf::kNvmfPushbufSync;
    bos[1].handle = zeta.info.handle;   // the closed source replaced by another buffer; the copy now reads the push buffer itself
    bos[1].valid_domains = mf::kNvmfDomainVram;
    relocs[0].bo_index = 0;
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GemPushbuf), bytes_of(pb), user) == E::Ok && client.in_flight() == 0);

    // Refused submissions change nothing: a push in a VRAM-only buffer (CALL reaches the GART only), an unknown handle, a bad channel,
    // arrays that cannot be read.
    const uint32_t ref = b.pusher.ref(static_cast<uint32_t>(ch.channel));
    mf::NvMemFifoUapiPushbufBo vbo[1] = {};
    vbo[0].handle = vram_push.info.handle;
    vbo[0].valid_domains = mf::kNvmfDomainVram;
    vbo[0].read_domains = mf::kNvmfDomainVram;
    mf::NvMemFifoUapiPushbufPush vpush[1] = {{0, 0, 0, 16}};
    mf::NvMemFifoUapiGemPushbuf vpb{};
    vpb.channel = static_cast<uint32_t>(ch.channel);
    vpb.nr_buffers = 1;
    vpb.buffers = address_of(vbo);
    vpb.nr_push = 1;
    vpb.push = address_of(vpush);
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GemPushbuf), bytes_of(vpb), user) == E::Einval);
    vbo[0].handle = 777;
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GemPushbuf), bytes_of(vpb), user) == E::Enoent);
    vpb.channel = 9;
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GemPushbuf), bytes_of(vpb), user) == E::Enoent);
    vpb.channel = static_cast<uint32_t>(ch.channel);
    vpb.buffers = 1;
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GemPushbuf), bytes_of(vpb), user) == E::Efault);
    vpb.nr_buffers = 1025;
    CHECK(client.ioctl(nv30_abi16_code(mf::NvMemFifoIoctl::GemPushbuf), bytes_of(vpb), user) == E::Einval);
    CHECK(b.pusher.ref(static_cast<uint32_t>(ch.channel)) == ref && client.in_flight() == 0);
    CHECK(b.pusher.errors.empty());
  }
  CHECK(device.buffers()->count() == 0 && device.buffers()->vram_used() == 0);
  device.stop();
  CHECK(b.arena.live_device_allocations() == 0);
}

// Every allocation failing in turn: each call fails cleanly and the client closes without leaks.
void out_of_memory() {
  Board b(0x35);
  Nv30Device device(b.arena);
  CHECK(device.start(b.config(0x0330)) == Nv30Status::Ok);
  {
    // Once, so that the containers that keep their blocks (the buffer manager's) have them before counting.
    Nv30Abi16Client client(device, b.arena);
    mf::NvMemFifoUapiChannelAlloc a = channel_args();
    CHECK(client.channel_alloc(a) == E::Ok);
  }
  const uint64_t heap = b.arena.live_heap_allocations();
  const uint64_t dma = b.arena.live_device_allocations();
  for (int n = 0; n < 40; ++n) {
    {
      Nv30Abi16Client client(device, b.arena);
      b.arena.fail_after(n, false);
      mf::NvMemFifoUapiChannelAlloc a = channel_args();
      const E ca = client.channel_alloc(a);
      mf::NvMemFifoUapiGemNew g = gem_args(mf::kNvmfDomainGart, 4096);
      const E gn = client.gem_new(g);
      b.arena.clear_failures();
      CHECK(ca == E::Ok || ca == E::Enomem);
      CHECK(gn == E::Ok || gn == E::Enomem);
      CHECK(client.channels() == (ca == E::Ok ? 1u : 0u));
    }
    CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == dma && device.buffers()->count() == 0);
    if (b.arena.live_heap_allocations() != heap || b.arena.live_device_allocations() != dma)
      printf("n=%d heap %llu/%llu dma %llu/%llu buffers %llu\n", n, (unsigned long long)b.arena.live_heap_allocations(),
             (unsigned long long)heap, (unsigned long long)b.arena.live_device_allocations(), (unsigned long long)dma,
             (unsigned long long)device.buffers()->count());
  }
  device.stop();
}

// Two clients on two threads beside a third doing suspend/resume cycles (contract 7.3 concurrency): the device lock serializes every
// client call with the power path, so each call sees the device running or suspended, never half torn down; buffers survive the cycles.
void clients_on_threads() {
  Board b(0x35);
  b.put(nv30test::Nv30VbiosImage().rom);   // the resume re-POSTs from it
  Nv30Device device(b.arena);
  CHECK(device.start(b.config(0x0330)) == Nv30Status::Ok);
  std::atomic<uint32_t> wrong{0}, created{0}, refused{0}, cycles_done{0};
  std::atomic<bool> stop{false};
  auto client_loop = [&](uint32_t seed) {
    Nv30Abi16Client client(device, b.arena);
    for (uint32_t i = 0; i < 200; ++i) {
      mf::NvMemFifoUapiGetParam p{mf::kNvmfParamChipsetId, 0};
      const E gp = client.getparam(p);
      if (gp == E::Ok && p.value != 0x35) ++wrong;
      mf::NvMemFifoUapiGemNew g = gem_args(mf::kNvmfDomainGart, 4096u * (1u + (i + seed) % 4u));
      if (client.gem_new(g) != E::Ok) continue;   // refused while suspended
      ++created;
      mf::NvMemFifoUapiGemInfo info{};
      info.handle = g.info.handle;
      // The buffer stays the client's across a suspend: its handle, domain and size hold.
      // The buffer stays the client's across a suspend: while suspended GEM_INFO answers ENODEV, else its size and domain hold.
      const E gi = client.gem_info(info);
      if (gi == E::Enodev) ++refused;
      if (gi != E::Enodev && (gi != E::Ok || info.size != g.info.size || info.domain != mf::kNvmfDomainGart)) {
        printf("clients_on_threads: gem_info %d size %llu domain %u\n", static_cast<int>(gi), (unsigned long long)info.size, info.domain);
        ++wrong;
      }
      const E gc = client.gem_close(g.info.handle);
      if (gc != E::Ok) {
        printf("clients_on_threads: gem_close %d\n", static_cast<int>(gc));
        ++wrong;
      }
    }
    if (client.buffers() != 0) {
      printf("clients_on_threads: %llu buffers left\n", static_cast<unsigned long long>(client.buffers()));
      ++wrong;
    }
  };
  std::thread power([&] {
    uint32_t cycles = 0;
    while (!stop.load() && cycles < 20) {
      const Nv30Status s = device.suspend();
      if (s == Nv30Status::Ok) {
        const Nv30Status r = device.resume();
        if (r != Nv30Status::Ok) {
          printf("clients_on_threads: resume %d after %u cycles\n", static_cast<int>(r), cycles);
          ++wrong;
        }
        ++cycles;
        ++cycles_done;
      } else if (s != Nv30Status::Busy) {
        printf("clients_on_threads: suspend %d\n", static_cast<int>(s));
        ++wrong;
      }
      std::this_thread::yield();
    }
  });
  std::thread a(client_loop, 0), c(client_loop, 1);
  a.join();
  c.join();
  stop.store(true);
  power.join();
  CHECK(wrong.load() == 0);
  CHECK(created.load() > 0 && cycles_done.load() > 0);
  const Nv30Status last = device.resume();
  CHECK(last == Nv30Status::Ok);   // running at the end
  CHECK(device.buffers() != nullptr && device.buffers()->count() == 0);
  // A buffer closed, and a client closed, while the device is suspended leave nothing behind in the manager.
  {
    Nv30Abi16Client one(device, b.arena);
    Nv30Abi16Client two(device, b.arena);
    mf::NvMemFifoUapiGemNew g1 = gem_args(mf::kNvmfDomainGart, 8192), g2 = gem_args(mf::kNvmfDomainVram, 8192);
    CHECK(one.gem_new(g1) == E::Ok && two.gem_new(g2) == E::Ok && device.buffers()->count() == 2);
    CHECK(device.suspend() == Nv30Status::Ok);
    CHECK(one.gem_close(g1.info.handle) == E::Ok && one.buffers() == 0);
    CHECK(one.gem_close(g1.info.handle) == E::Enoent);
    CHECK(device.kept_buffers() != nullptr && device.kept_buffers()->count() == 1);
  }
  CHECK(device.kept_buffers()->count() == 0);
  CHECK(device.resume() == Nv30Status::Ok && device.buffers()->count() == 0);
  if (wrong.load() != 0 || last != Nv30Status::Ok || device.buffers() == nullptr)
    printf("clients_on_threads: wrong %u created %u resume %d buffers %p count %llu\n", wrong.load(), created.load(), static_cast<int>(last),
           static_cast<void*>(device.buffers()), device.buffers() ? (unsigned long long)device.buffers()->count() : 0ull);
  device.stop();
  CHECK(b.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  codes();
  params_and_channels(0x35, 0x0330, false);
  params_and_channels(0x43, 0x0140, true);
  buffers_and_pushbuf(0x35, 0x0330, false);
  buffers_and_pushbuf(0x43, 0x0140, true);
  out_of_memory();
  clients_on_threads();
  return nv30test::report("Nv30Abi16Test");
}
