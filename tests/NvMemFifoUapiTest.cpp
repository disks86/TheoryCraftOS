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

// The nouveau uAPI rules of docs/Hardware/Nvidia/MemoryAndFifo.md section 17: the ioctl request codes (hand-computed from table 17.1 and
// the Linux _IOC layout) with every single-bit flip of each, the structure copies, GETPARAM on a fake device, CHANNEL_ALLOC engine choice
// and reply, the VM_INIT client rules, GEM_NEW page size and kind choice on every MMU format with each refusal, GEM_INFO tile flags,
// CPU_PREP, syncs, the VM_BIND header, EXEC with its GPFIFO entries (extended base on Volta, the 2^40 limit before it, NO_PREFETCH) and
// SVM_BIND headers with every single-bit flip.
#include <vector>
#include "FakeNvMemFifoCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapi.hpp"

using namespace hardware::nv_memfifo;
using E = NvMemFifoErrno;

namespace {

class FakeDevice final : public INvMemFifoUapiDevice {
 public:
  uint16_t pci_vendor() const override { return 0x10de; }
  uint16_t pci_device() const override { return 0x1b80; }
  NvMemFifoBusType bus_type() const override { return bus; }
  uint64_t vram_for_buffers() const override { return 8ull << 30; }
  uint64_t gart_for_buffers() const override { return 512ull << 20; }
  uint64_t bar1_bytes() const override { return 256ull << 20; }
  uint64_t vram_in_use() const override { return used; }
  uint64_t gpu_time_ns() override { return time += 1000; }
  Optional<uint64_t> graph_units() override {
    if (!have_units) return {};
    return Optional<uint64_t>(0x0000'0014'0000'0006ull);
  }
  NvMemFifoBusType bus = NvMemFifoBusType::Pcie;
  uint64_t used = 0x1234000;
  uint64_t time = 5000;
  bool have_units = true;
};

void ioctls() {
  struct Expect { uint32_t nr; uint32_t code; };
  // _IOC(dir, 'd', 0x40 + nr, size): IOWR = 3, IOW = 1, IOR = 2.
  const Expect expect[] = {
      {0x00, 0xc0106440}, {0x02, 0xc0586442}, {0x03, 0x40046443}, {0x08, 0xc0106448}, {0x09, 0xc0406449}, {0x10, 0xc0106450},
      {0x11, 0xc0286451}, {0x12, 0xc0286452}, {0x13, 0x80306453}, {0x40, 0xc0306480}, {0x41, 0xc0406481}, {0x42, 0x40086482},
      {0x43, 0x40046483}, {0x44, 0xc0286484},
  };
  for (const Expect& e : expect) {
    const NvMemFifoIoctlInfo* info = nvmf_ioctl_info(e.nr);
    CHECK(info != nullptr && info->offered);
    if (info == nullptr) continue;
    CHECK(nvmf_ioctl_code(*info) == e.code);
    const NvMemFifoIoctlInfo* decoded = nullptr;
    CHECK(nvmf_ioctl_decode(e.code, &decoded) == E::Ok && decoded == info);
    // Every single-bit flip either names no offered ioctl or names exactly the ioctl whose code it now is.
    for (uint32_t bit = 0; bit < 32; ++bit) {
      const uint32_t flipped = e.code ^ (1u << bit);
      const NvMemFifoIoctlInfo* other = nullptr;
      const E r = nvmf_ioctl_decode(flipped, &other);
      if (r == E::Ok) {
        CHECK(other != nullptr && nvmf_ioctl_code(*other) == flipped && other != info);
      } else {
        CHECK(r == E::Einval && other == nullptr);
      }
    }
  }
  // Deprecated and internal ones are listed but not offered.
  for (uint32_t nr : {0x01u, 0x04u, 0x05u, 0x06u, 0x07u}) {
    const NvMemFifoIoctlInfo* info = nvmf_ioctl_info(nr);
    CHECK(info != nullptr && !info->offered);
  }
  CHECK(nvmf_ioctl_info(0x05)->size == 16);
  CHECK(nvmf_ioctl_info(0x14) == nullptr && nvmf_ioctl_info(0x45) == nullptr && nvmf_ioctl_info(0x0a) == nullptr);
  const NvMemFifoIoctlInfo* out = nullptr;
  CHECK(nvmf_ioctl_decode(0xc0106441, &out) == E::Einval);   // SETPARAM
  CHECK(nvmf_ioctl_decode(0xc0106447, &out) == E::Einval);   // NVIF
  CHECK(nvmf_ioctl_decode(0xc0106400, &out) == E::Einval);   // a DRM core number, not a driver one
  CHECK(nvmf_ioctl_decode(0xc0106540, &out) == E::Einval);   // another type
  CHECK(nvmf_ioctl_decode(0xc0186440, &out) == E::Einval);   // GETPARAM with another size
  CHECK(nvmf_ioctl_decode(0x80106440, &out) == E::Einval);   // GETPARAM read-only
  CHECK(kNvmfDrmEventNvif == 0x80000000u);
}

void copies() {
  NvMemFifoUapiGetParam p{};
  const uint8_t raw[16] = {14, 0, 0, 0, 0, 0, 0, 0, 0xef, 0xcd, 0xab, 0x89, 0x67, 0x45, 0x23, 0x01};
  CHECK(nvmf_uapi_load(ConstByteView(raw, 16), &p));
  CHECK(p.param == 14 && p.value == 0x0123456789abcdefull);
  CHECK(!nvmf_uapi_load(ConstByteView(raw, 15), &p));
  uint8_t back[16] = {};
  p.value = 0x1122;
  CHECK(nvmf_uapi_store(p, ByteView(back, 16)));
  CHECK(back[0] == 14 && back[8] == 0x22 && back[9] == 0x11 && back[15] == 0);
  CHECK(!nvmf_uapi_store(p, ByteView(back, 17)));
  // Arrays of structures: in bounds only, for every truncated size.
  std::vector<uint8_t> ops(3 * sizeof(NvMemFifoUapiVmBindOp), 0);
  ops[sizeof(NvMemFifoUapiVmBindOp) * 2] = 1;
  for (uint64_t size = 0; size <= ops.size(); ++size) {
    NvMemFifoUapiVmBindOp op{};
    const ConstByteView view(ops.data(), size);
    for (uint64_t i = 0; i < 4; ++i) {
      const bool ok = nvmf_uapi_element(view, i, &op);
      CHECK(ok == ((i + 1) * sizeof(NvMemFifoUapiVmBindOp) <= size));
      if (ok && i == 2) CHECK(op.op == 1);
    }
  }
}

void getparam() {
  FakeDevice dev;
  const NvMemFifoChip pascal = nvmftest::chip(0x134);
  uint64_t v = 0;
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamPciVendor, &v) == E::Ok && v == 0x10de);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamPciDevice, &v) == E::Ok && v == 0x1b80);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamBusType, &v) == E::Ok && v == 2);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamFbSize, &v) == E::Ok && v == (8ull << 30));
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamAgpSize, &v) == E::Ok && v == (512ull << 20));
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamChipsetId, &v) == E::Ok && v == 0x134);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamVmVramBase, &v) == E::Ok && v == 0);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamGraphUnits, &v) == E::Ok && v == 0x0000'0014'0000'0006ull);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamPtimerTime, &v) == E::Ok && v == 6000);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamPtimerTime, &v) == E::Ok && v == 7000);   // read when asked
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamHasBoUsage, &v) == E::Ok && v == 1);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamHasPageflip, &v) == E::Ok && v == 1);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamExecPushMax, &v) == E::Ok && v == 510);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamVramBarSize, &v) == E::Ok && v == (256ull << 20));
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamVramUsed, &v) == E::Ok && v == 0x1234000);
  dev.used = 0x2000;
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamVramUsed, &v) == E::Ok && v == 0x2000);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamHasVmaTilemode, &v) == E::Ok && v == 1);
  for (uint64_t unknown : {0ull, 1ull, 2ull, 6ull, 7ull, 10ull, 21ull, 0x100ull, ~0ull}) {
    v = 77;
    CHECK(nvmf_uapi_getparam(pascal, dev, unknown, &v) == E::Einval && v == 77);
  }
  dev.have_units = false;
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamGraphUnits, &v) == E::Einval);
  dev.bus = NvMemFifoBusType::Soc;
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamPciVendor, &v) == E::Ok && v == 0);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamPciDevice, &v) == E::Ok && v == 0);
  CHECK(nvmf_uapi_getparam(pascal, dev, kNvmfParamBusType, &v) == E::Ok && v == 3);
  CHECK(nvmf_uapi_getparam(nvmftest::chip(0x40), dev, kNvmfParamExecPushMax, &v) == E::Ok && v == 0);
  CHECK(nvmf_uapi_exec_push_max(nvmftest::chip(0x50)) == 510 && nvmf_uapi_exec_push_max(nvmftest::chip(0x04)) == 0);
}

void channel_alloc() {
  using En = NvMemFifoUapiEngine;
  const uint32_t all = (1u << kNvmfUapiEngineCount) - 1;
  const NvMemFifoChip kepler = nvmftest::chip(0xe4);
  En e = En::Ce;
  struct Pick { uint32_t tt; En engine; };
  for (const Pick p : {Pick{0x01, En::Gr}, Pick{0x02, En::Mspdec}, Pick{0x04, En::Msppp}, Pick{0x08, En::Msvld}, Pick{0x30, En::Ce},
                       Pick{0x300, En::Nvdec}}) {
    CHECK(nvmf_uapi_channel_engine(kepler, ~0u, p.tt, all, &e) == E::Ok && e == p.engine);
    CHECK(nvmf_uapi_channel_engine(kepler, ~0u, p.tt, all & ~nvmf_uapi_engine_bit(p.engine), &e) == E::Einval);
  }
  for (uint32_t tt : {0u, 0x10u, 0x20u, 0x03u, 0x100u, 0x200u, ~0u}) CHECK(nvmf_uapi_channel_engine(kepler, ~0u, tt, all, &e) == E::Enosys);
  CHECK(nvmf_uapi_channel_engine(kepler, 0xbeef0000, 0xbeef0001, all, &e) == E::Ok && e == En::Gr);
  CHECK(nvmf_uapi_channel_engine(kepler, 0xbeef0000, ~0u, all, &e) == E::Einval);
  CHECK(nvmf_uapi_channel_engine(kepler, 0xbeef0000, 0xbeef0001, all & ~1u, &e) == E::Einval);
  const NvMemFifoChip fermi = nvmftest::chip(0xc0);
  CHECK(nvmf_uapi_channel_engine(fermi, ~0u, 0x01, all, &e) == E::Einval);   // the engine selector is Kepler and later
  CHECK(nvmf_uapi_channel_engine(fermi, 1, ~0u, all, &e) == E::Einval);
  CHECK(nvmf_uapi_channel_engine(fermi, 1, 2, nvmf_uapi_engine_bit(En::Gr), &e) == E::Ok && e == En::Gr);

  NvMemFifoUapiChannelAlloc out{};
  out.fb_ctxdma_handle = 0xbeef0000;
  for (NvMemFifoUapiSubchannel& s : out.subchan) s = {0xffffffff, 0xffffffff};
  NvMemFifoUapiChannelReply reply;
  reply.channel = 3;
  reply.notifier_handle = 0x77;
  reply.software_handle = 0x0001'2345;
  reply.ring_domain = kNvmfDomainGart;
  CHECK(nvmf_uapi_channel_reply(nvmftest::chip(0x04), reply, &out) == E::Ok);
  CHECK(out.channel == 3 && out.pushbuf_domains == kNvmfDomainGart && out.notifier_handle == 0x77 && out.nr_subchan == 2);
  CHECK(out.subchan[0].handle == 0 && out.subchan[0].grclass == 0 && out.subchan[1].handle == 0x12345 && out.subchan[1].grclass == 0x506e);
  CHECK(out.subchan[2].handle == 0 && out.subchan[7].grclass == 0 && out.fb_ctxdma_handle == 0xbeef0000);
  CHECK(nvmf_uapi_channel_reply(nvmftest::chip(0x10), reply, &out) == E::Ok && out.nr_subchan == 0 && out.subchan[1].grclass == 0);
  reply.ring_domain = kNvmfDomainVram | kNvmfDomainGart;
  CHECK(nvmf_uapi_channel_reply(nvmftest::chip(0x40), reply, &out) == E::Einval);
  reply.ring_domain = 0;
  CHECK(nvmf_uapi_channel_reply(nvmftest::chip(0x50), reply, &out) == E::Ok && out.pushbuf_domains == (kNvmfDomainVram | kNvmfDomainGart));
  reply.channel = 0;   // NV50-GT21x cannot use channel 0
  CHECK(nvmf_uapi_channel_reply(nvmftest::chip(0x50), reply, &out) == E::Einval);
  reply.channel = 0x10000;
  CHECK(nvmf_uapi_channel_reply(nvmftest::chip(0xc0), reply, &out) == E::Einval);
}

void client() {
  {
    NvMemFifoUapiClient c(nvmftest::chip(0x134));
    CHECK(c.mode() == NvMemFifoUapiClient::Mode::Undecided && !c.vm_bind_enabled());
    CHECK(c.vm_init({0x7f'0000'0000ull, 0x1'0000'0000ull}) == E::Ok);
    CHECK(c.vm_bind_enabled() && c.kernel_start() == 0x7f'0000'0000ull && c.kernel_end() == 0x80'0000'0000ull);
    CHECK(c.vm_init({0, 0x1000}) == E::Enosys);   // once
    c.channel_created();
    CHECK(c.vm_bind_enabled());
    CHECK(c.va_end() == (1ull << 47));
    CHECK(c.user_range(0, 0x1000) && c.user_range(0x7e'ffff'f000ull, 0x1000));
    CHECK(!c.user_range(0x7e'ffff'f000ull, 0x2000) && !c.user_range(0x7f'8000'0000ull, 0x1000));
    CHECK(c.user_range(0x80'0000'0000ull, 0x1000) && c.user_range((1ull << 47) - 0x1000, 0x1000));
    CHECK(!c.user_range((1ull << 47) - 0x1000, 0x2000) && !c.user_range(0x1000, 0) && !c.user_range(~0ull - 0xfff, 0x2000));
  }
  {
    NvMemFifoUapiClient c(nvmftest::chip(0x134));
    c.buffer_created();
    CHECK(c.mode() == NvMemFifoUapiClient::Mode::Legacy);
    CHECK(c.vm_init({0, 0x1000}) == E::Enosys);
    c.channel_created();
    CHECK(!c.vm_bind_enabled());
  }
  {
    NvMemFifoUapiClient c(nvmftest::chip(0x134));
    c.channel_created();
    CHECK(c.vm_init({0, 0x1000}) == E::Enosys && c.mode() == NvMemFifoUapiClient::Mode::Legacy);
  }
  {
    NvMemFifoUapiClient c(nvmftest::chip(0x134));
    CHECK(c.vm_init({~0ull - 0xfff, 0x2000}) == E::Einval);                       // overflows
    CHECK(c.vm_init({(1ull << 47) - 0x1000, 0x2000}) == E::Einval);              // ends above 2^47
    CHECK(c.mode() == NvMemFifoUapiClient::Mode::Undecided);
    CHECK(c.vm_init({(1ull << 47) - 0x1000, 0x1000}) == E::Ok);
  }
  {
    NvMemFifoUapiClient c(nvmftest::chip(0xc0));                                  // 40-bit VA
    CHECK(c.va_end() == (1ull << 40));
    CHECK(c.vm_init({(1ull << 40) - 0x1000, 0x2000}) == E::Einval);
    CHECK(c.vm_init({0, 0}) == E::Ok && c.user_range(0, 0x1000));
  }
  {
    NvMemFifoUapiClient c(nvmftest::chip(0x40));
    CHECK(c.vm_init({0, 0x1000}) == E::Enosys);
  }
}

NvMemFifoUapiGemNew gem(uint32_t domain, uint64_t size, uint32_t tile_flags = 0, uint32_t align = 0) {
  NvMemFifoUapiGemNew g{};
  g.info.domain = domain;
  g.info.size = size;
  g.info.tile_flags = tile_flags;
  g.info.tile_mode = 0x10;
  g.align = align;
  return g;
}

void gem_new() {
  constexpr uint32_t V = kNvmfDomainVram;
  constexpr uint32_t G = kNvmfDomainGart;
  NvMemFifoUapiBufferLayout l;
  // GF100 with 128 KiB big pages.
  const NvMemFifoChip fermi = nvmftest::chip(0xc0);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x100000), 0, true, &l) == E::Ok && l.page_shift == 17 && l.size == 0x100000 && l.align == 0x20000);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x100001), 0, true, &l) == E::Ok && l.page_shift == 17 && l.size == 0x120000);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x1ffff), 0, true, &l) == E::Ok && l.page_shift == 12 && l.size == 0x20000);   // smaller than a big page
  CHECK(nvmf_uapi_gem_new(fermi, gem(G, 0x100000), 0, true, &l) == E::Ok && l.page_shift == 12);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V | G, 0x100000), 0, true, &l) == E::Ok && l.page_shift == 12);
  CHECK(nvmf_uapi_gem_new(fermi, gem(kNvmfDomainCpu, 0x100000), 0, true, &l) == E::Ok && l.page_shift == 12);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x100000), 0x10000, true, &l) == E::Ok && l.page_shift == 16);   // the instance chose 64 KiB
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x100000, 0, 0x400000), 0, true, &l) == E::Ok && l.align == 0x400000);
  // Kinds: 0x17 is compressed, falling back to 0x11.
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x100000, 0x1700), 0, true, &l) == E::Ok && l.kind == 0x17 && l.compressed && l.page_shift == 17);
  CHECK(nvmf_uapi_tile_flags(fermi, l) == 0x1700);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x100000, 0x1700), 0, false, &l) == E::Ok && l.kind == 0x11 && !l.compressed);
  CHECK(l.requested_kind == 0x17 && nvmf_uapi_tile_flags(fermi, l) == 0x1100);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x8000, 0x1700), 0, true, &l) == E::Ok && l.kind == 0x11 && !l.compressed && l.page_shift == 12);
  CHECK(nvmf_uapi_gem_new(fermi, gem(G, 0x100000, 0x1700), 0, true, &l) == E::Ok && l.kind == 0x11 && !l.compressed);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x100000, 0x0600), 0, true, &l) == E::Einval);    // 0x06: invalid kind
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x100000, 0x11008), 0, true, &l) == E::Einval);   // bit 16 is not a GF100 field
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x100000, 0x1108), 0, true, &l) == E::Ok && l.noncontig && nvmf_uapi_tile_flags(fermi, l) == 0x1108);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x100000, 0x1101), 0, true, &l) == E::Einval);
  // Refusals.
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0), 0, true, &l) == E::Einval);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V | 0x40, 0x1000), 0, true, &l) == E::Einval);
  CHECK(nvmf_uapi_gem_new(fermi, gem(kNvmfDomainMappable | kNvmfDomainCoherent, 0x1000), 0, true, &l) == E::Einval);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x1000, 0, 0x3000), 0, true, &l) == E::Einval);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, ~0ull - 5), 0, true, &l) == E::Einval);
  CHECK(nvmf_uapi_gem_new(fermi, gem(V | kNvmfDomainMappable | kNvmfDomainNoShare, 0x1000), 0, true, &l) == E::Ok &&
        l.domains == (V | kNvmfDomainMappable | kNvmfDomainNoShare));

  // GP100 VER2: 2 MiB, 64 KiB, 4 KiB.
  const NvMemFifoChip pascal = nvmftest::chip(0x134);
  CHECK(nvmf_uapi_gem_new(pascal, gem(V, 0x400000), 0, true, &l) == E::Ok && l.page_shift == 21);
  CHECK(nvmf_uapi_gem_new(pascal, gem(V, 0x1fffff), 0, true, &l) == E::Ok && l.page_shift == 16 && l.size == 0x200000);
  CHECK(nvmf_uapi_gem_new(pascal, gem(V, 0xffff), 0, true, &l) == E::Ok && l.page_shift == 12 && l.size == 0x10000);
  CHECK(nvmf_uapi_gem_new(pascal, gem(V, 0x400000, 0x1700), 0, true, &l) == E::Ok && l.compressed && l.page_shift == 21);
  CHECK(nvmf_uapi_gem_new(pascal, gem(V, 0x400000, 0x2a00), 0, true, &l) == E::Ok && l.kind == 0x2a && !l.compressed);   // GM200+ kind
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x400000, 0x2a00), 0, true, &l) == E::Einval);                                   // not on GF100
  // TU102+ 16-kind table: 0x08 compressed (falls back to 0x06), 0x07 invalid, bits 12-15 make it invalid too.
  const NvMemFifoChip turing = nvmftest::chip(0x164);
  CHECK(nvmf_uapi_gem_new(turing, gem(V, 0x400000, 0x0800), 0, false, &l) == E::Ok && l.kind == 0x06);
  CHECK(nvmf_uapi_gem_new(turing, gem(V, 0x400000, 0x0700), 0, true, &l) == E::Einval);
  CHECK(nvmf_uapi_gem_new(turing, gem(V, 0x400000, 0x1000), 0, true, &l) == E::Einval);

  // NV50: kind [14:8], compression [17:16]; compression needs VRAM, 64 KiB pages and tags, or it is refused.
  const NvMemFifoChip g84 = nvmftest::chip(0x84);
  CHECK(nvmf_uapi_gem_new(g84, gem(V, 0x100000, 0x17000), 0, true, &l) == E::Ok && l.page_shift == 16 && l.compressed && l.nv50_comp == 1);
  CHECK(nvmf_uapi_tile_flags(g84, l) == 0x17000);
  CHECK(nvmf_uapi_gem_new(g84, gem(V, 0x100000, 0x27000), 0, true, &l) == E::Ok && l.nv50_comp == 2);
  CHECK(nvmf_uapi_gem_new(g84, gem(V, 0x100000, 0x37000), 0, true, &l) == E::Einval);
  CHECK(nvmf_uapi_gem_new(g84, gem(V, 0x100000, 0x17000), 0, false, &l) == E::Einval);
  CHECK(nvmf_uapi_gem_new(g84, gem(G, 0x100000, 0x17000), 0, true, &l) == E::Einval);
  CHECK(nvmf_uapi_gem_new(g84, gem(V, 0x8000, 0x17000), 0, true, &l) == E::Einval);
  CHECK(nvmf_uapi_gem_new(g84, gem(V, 0x100000, 0x7000), 0, true, &l) == E::Ok && l.page_shift == 16 && !l.compressed && l.kind == 0x70);
  CHECK(nvmf_uapi_gem_new(g84, gem(V, 0x100000, 0x0100), 0, true, &l) == E::Einval);    // NV50 kind 0x01 is invalid
  CHECK(nvmf_uapi_gem_new(g84, gem(V, 0x100000, 0x8000), 0, true, &l) == E::Einval);    // bit 15 is outside [14:8]
  CHECK(nvmf_uapi_gem_new(g84, gem(G, 0x100000, 0x7000), 0, true, &l) == E::Ok && l.page_shift == 12);
  // MCP79: 64 KiB pages, never compressed.
  const NvMemFifoChip mcp79 = nvmftest::chip(0xac);
  CHECK(nvmf_uapi_gem_new(mcp79, gem(V, 0x100000), 0, true, &l) == E::Ok && l.page_shift == 16);
  CHECK(nvmf_uapi_gem_new(mcp79, gem(V, 0x100000, 0x17000), 0, true, &l) == E::Einval);

  // GK20A: no VRAM; VRAM requests take host-capable big pages.
  const NvMemFifoChip gk20a = nvmftest::chip(0xea);
  CHECK(nvmf_uapi_gem_new(gk20a, gem(V, 0x100000), 0, true, &l) == E::Ok && l.page_shift == 17);
  CHECK(nvmf_uapi_gem_new(gk20a, gem(G, 0x100000), 0, true, &l) == E::Ok && l.page_shift == 17);
  CHECK(nvmf_uapi_gem_new(gk20a, gem(V, 0x100000, 0x1700), 0, true, &l) == E::Ok && !l.compressed && l.kind == 0x11);

  // NV04-NV4x: tiling flags [2:0] and NONCONTIG only; 4 KiB.
  const NvMemFifoChip nv40 = nvmftest::chip(0x40);
  CHECK(nvmf_uapi_gem_new(nv40, gem(V, 0x100000, 0x7), 0, true, &l) == E::Ok && l.page_shift == 12 && l.legacy_tiling == 7);
  CHECK(nvmf_uapi_tile_flags(nv40, l) == 0x7);
  CHECK(nvmf_uapi_gem_new(nv40, gem(V, 0x100000, 0xf), 0, true, &l) == E::Ok && nvmf_uapi_tile_flags(nv40, l) == 0xf);
  CHECK(nvmf_uapi_gem_new(nv40, gem(V, 0x100000, 0x100), 0, true, &l) == E::Einval);

  NvMemFifoUapiGemInfo info{};
  CHECK(nvmf_uapi_gem_new(fermi, gem(V, 0x100000, 0x1708), 0, true, &l) == E::Ok);
  nvmf_uapi_gem_info(fermi, 9, V, l, 0x2000'0000, 0x1'0000'0000ull, &info);
  CHECK(info.handle == 9 && info.domain == V && info.size == 0x100000 && info.offset == 0x2000'0000 && info.map_handle == 0x1'0000'0000ull);
  CHECK(info.tile_mode == 0x10 && info.tile_flags == 0x1708);
}

void cpu_prep_and_syncs() {
  NvMemFifoUapiCpuWait w = nvmf_uapi_cpu_prep({1, 0});
  CHECK(!w.no_wait && !w.for_write && nvmf_uapi_cpu_prep_result(w, false) == E::Ok);
  w = nvmf_uapi_cpu_prep({1, kNvmfCpuPrepNoWait | kNvmfCpuPrepWrite | 0x2});
  CHECK(w.no_wait && w.for_write);
  CHECK(nvmf_uapi_cpu_prep_result(w, true) == E::Ebusy && nvmf_uapi_cpu_prep_result(w, false) == E::Ok);
  w = nvmf_uapi_cpu_prep({1, kNvmfCpuPrepWrite});
  CHECK(nvmf_uapi_cpu_prep_result(w, true) == E::Ok);   // the caller waited

  NvMemFifoSyncType t = NvMemFifoSyncType::Binary;
  CHECK(nvmf_uapi_check_sync({1, 5, 0}, &t) == E::Ok && t == NvMemFifoSyncType::Timeline);
  CHECK(nvmf_uapi_check_sync({0, 5, 9}, &t) == E::Ok && t == NvMemFifoSyncType::Binary);
  for (uint32_t bad : {2u, 3u, 0xfu, 0x10u, 0x80000000u}) CHECK(nvmf_uapi_check_sync({bad, 5, 0}, &t) == E::Einval);

  NvMemFifoUapiClient legacy(nvmftest::chip(0x134));
  legacy.buffer_created();
  CHECK(nvmf_uapi_check_vm_bind(legacy, {1, 0, 0, 0, 0, 0, 0}) == E::Enosys);
  NvMemFifoUapiClient c(nvmftest::chip(0x134));
  CHECK(c.vm_init({0x7f'0000'0000ull, 0x1000'0000}) == E::Ok);
  CHECK(nvmf_uapi_check_vm_bind(c, {1, 0, 0, 0, 0, 0, 0}) == E::Ok);
  CHECK(nvmf_uapi_check_vm_bind(c, {1, 0, 1, 0, 0, 0, 0}) == E::Einval);
  CHECK(nvmf_uapi_check_vm_bind(c, {1, 0, 0, 1, 0, 0, 0}) == E::Einval);
  CHECK(nvmf_uapi_check_vm_bind(c, {1, kNvmfVmBindRunAsync, 2, 1, 0, 0, 0}) == E::Ok);
  CHECK(nvmf_uapi_check_vm_bind(c, {1, 2, 0, 0, 0, 0, 0}) == E::Einval);
}

void exec() {
  using CS = NvMemFifoUapiChannelState;
  const NvMemFifoChip pascal = nvmftest::chip(0x134);
  NvMemFifoUapiClient c(pascal);
  CHECK(c.vm_init({0x7f'0000'0000ull, 0x1000'0000}) == E::Ok);
  std::vector<NvMemFifoGpEntry> entries(NvMemFifoUapiGpBuilder::worst_case(510));
  const ArrayView<NvMemFifoGpEntry> out(entries.data(), entries.size());
  uint64_t n = 99;
  NvMemFifoUapiExecPush pushes[3] = {{0x10'0000, 0x100, 0}, {0x20'0000, 0x40, kNvmfExecNoPrefetch}, {0xff'ffff'f000ull, 0x1000, 0}};
  NvMemFifoUapiExec args{7, 3, 0, 0, 0, 0, 0};
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, args, ArrayView<const NvMemFifoUapiExecPush>(pushes, 3), out, &n) == E::Ok && n == 3);
  CHECK(entries[0].address == 0x10'0000 && entries[0].length_words == 0x40 && !entries[0].sync);
  CHECK(entries[1].address == 0x20'0000 && entries[1].length_words == 0x10 && entries[1].sync);
  CHECK(entries[2].address == 0xff'ffff'f000ull && entries[2].length_words == 0x400);
  for (uint64_t i = 0; i < n; ++i) {
    uint32_t w0 = 0, w1 = 0;
    NvMemFifoGpEntry back;
    CHECK(nvmf_encode_gp_entry(pascal, entries[i], &w0, &w1) == NvMemFifoGpError::None);
    CHECK(nvmf_decode_gp_entry(pascal, w0, w1, &back) == NvMemFifoGpError::None && back.address == entries[i].address &&
          back.length_words == entries[i].length_words && back.sync == entries[i].sync);
  }
  // The document's error order.
  NvMemFifoUapiClient legacy(pascal);
  legacy.channel_created();
  const ArrayView<const NvMemFifoUapiExecPush> three(pushes, 3);
  CHECK(nvmf_uapi_exec(pascal, legacy, CS::Alive, args, three, out, &n) == E::Enosys && n == 0);
  CHECK(nvmf_uapi_exec(nvmftest::chip(0x40), c, CS::Alive, args, three, out, &n) == E::Enosys);
  CHECK(nvmf_uapi_exec(pascal, c, CS::Unknown, args, three, out, &n) == E::Enoent);
  CHECK(nvmf_uapi_exec(pascal, c, CS::Killed, args, three, out, &n) == E::Enodev);
  NvMemFifoUapiExec too_many = args;
  too_many.push_count = 511;
  std::vector<NvMemFifoUapiExecPush> many(511, NvMemFifoUapiExecPush{0x1000, 4, 0});
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, too_many, ArrayView<const NvMemFifoUapiExecPush>(many.data(), 511), out, &n) == E::Einval);
  too_many.push_count = 510;
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, too_many, ArrayView<const NvMemFifoUapiExecPush>(many.data(), 510), out, &n) == E::Ok && n == 510);
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, args, ArrayView<const NvMemFifoUapiExecPush>(pushes, 2), out, &n) == E::Einval);   // count
  NvMemFifoUapiExecPush bad[1] = {{0x1000, 0x800000, 0}};
  NvMemFifoUapiExec one{7, 1, 0, 0, 0, 0, 0};
  const ArrayView<const NvMemFifoUapiExecPush> bad_view(bad, 1);
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, one, bad_view, out, &n) == E::Einval);   // longer than 0x7fffff
  bad[0] = {0x1000, 0x7ffffc, 0};
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, one, bad_view, out, &n) == E::Ok && n == 1);
  bad[0] = {0x1000, 0x10, 2};
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, one, bad_view, out, &n) == E::Einval);   // unknown flag
  bad[0] = {0x1000, 0, 0};
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, one, bad_view, out, &n) == E::Einval);   // empty: would be a control entry
  bad[0] = {0x1002, 0x10, 0};
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, one, bad_view, out, &n) == E::Einval);
  bad[0] = {0x1000, 0x12, 0};
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, one, bad_view, out, &n) == E::Einval);
  bad[0] = {0x100'0000'0000ull, 0x10, 0};
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, one, bad_view, out, &n) == E::Einval);   // above 2^40 before Volta
  bad[0] = {0xff'ffff'fff0ull, 0x20, 0};
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, one, bad_view, out, &n) == E::Einval);   // crosses 2^40
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, NvMemFifoUapiExec{7, 0, 0, 0, 0, 0, 0}, ArrayView<const NvMemFifoUapiExecPush>(), out, &n) ==
            E::Ok &&
        n == 0);   // syncs only
  // Room for the entries.
  CHECK(nvmf_uapi_exec(pascal, c, CS::Alive, args, three, ArrayView<NvMemFifoGpEntry>(entries.data(), 2), &n) == E::Enospc);

  // Volta: addresses above 2^40 through SET_PB_SEGMENT_EXTENDED_BASE, and the base set back to 0 at the end.
  const NvMemFifoChip volta = nvmftest::chip(0x140);
  NvMemFifoUapiClient cv(volta);
  CHECK(cv.vm_init({0, 0x1000'0000}) == E::Ok);
  NvMemFifoUapiExecPush high[3] = {{(0x123ull << 40) | 0x4567'8000, 0x100, 0}, {(0x123ull << 40) | 0x1000, 0x10, 0}, {0x4000, 0x10, 0}};
  CHECK(nvmf_uapi_exec(volta, cv, CS::Alive, args, ArrayView<const NvMemFifoUapiExecPush>(high, 3), out, &n) == E::Ok && n == 5);
  CHECK(entries[0].length_words == 0 && entries[0].control_opcode == 4 && entries[0].extended_base == 0x123);
  CHECK(entries[1].address == 0x4567'8000 && entries[1].length_words == 0x40);
  CHECK(entries[2].address == 0x1000 && entries[2].length_words == 4);
  CHECK(entries[3].control_opcode == 4 && entries[3].extended_base == 0 && entries[4].address == 0x4000);
  NvMemFifoUapiExecPush last_high[1] = {{0x2'0000'0000'0000ull, 0x10, 0}};
  CHECK(nvmf_uapi_exec(volta, cv, CS::Alive, one, ArrayView<const NvMemFifoUapiExecPush>(last_high, 1), out, &n) == E::Ok && n == 3);
  CHECK(entries[0].extended_base == 0x200 && entries[2].control_opcode == 4 && entries[2].extended_base == 0);
  last_high[0] = {1ull << 57, 0x10, 0};
  CHECK(nvmf_uapi_exec(volta, cv, CS::Alive, one, ArrayView<const NvMemFifoUapiExecPush>(last_high, 1), out, &n) == E::Einval);

  // NV50: the class has no NO_PREFETCH bit.
  const NvMemFifoChip g84 = nvmftest::chip(0x84);
  NvMemFifoUapiClient c50(g84);
  CHECK(c50.vm_init({0, 0x1000'0000}) == E::Ok);
  NvMemFifoUapiExecPush np[1] = {{0x10'0000, 0x100, kNvmfExecNoPrefetch}};
  CHECK(nvmf_uapi_exec(g84, c50, CS::Alive, one, ArrayView<const NvMemFifoUapiExecPush>(np, 1), out, &n) == E::Ok && n == 1 && !entries[0].sync);
}

void svm() {
  NvMemFifoUapiSvmCommand cmd;
  NvMemFifoUapiSvmBind b{};
  b.header = (uint64_t{kNvmfSvmTargetVram} << 16) | (5u << 8);
  b.va_start = 0x10000;
  b.va_end = 0x20000;
  CHECK(nvmf_uapi_check_svm_bind(b, 4096, &cmd) == E::Ok && cmd.command == 0 && cmd.priority == 5 && cmd.target == kNvmfSvmTargetVram);
  CHECK(nvmf_uapi_check_svm_bind(b, 4095, &cmd) == E::Einval);
  // Every single-bit flip of the header and the range words is refused, except in the priority byte.
  const uint64_t words[3] = {b.header, b.va_start, b.va_end};
  for (uint32_t w = 0; w < 3; ++w) {
    for (uint32_t bit = 0; bit < 64; ++bit) {
      NvMemFifoUapiSvmBind f = b;
      uint64_t* field = w == 0 ? &f.header : w == 1 ? &f.va_start : &f.va_end;
      *field = words[w] ^ (uint64_t{1} << bit);
      const E r = nvmf_uapi_check_svm_bind(f, 4096, &cmd);
      bool ok = false;
      if (w == 0) ok = bit >= 8 && bit < 16;
      if (w == 1) ok = bit >= 12 && f.va_start < f.va_end;
      if (w == 2) ok = bit >= 12 && f.va_start < f.va_end;
      CHECK((r == E::Ok) == ok);
    }
  }
  b.reserved0 = 1;
  CHECK(nvmf_uapi_check_svm_bind(b, 4096, &cmd) == E::Einval);
  b.reserved0 = 0;
  b.reserved1 = 1;
  CHECK(nvmf_uapi_check_svm_bind(b, 4096, &cmd) == E::Einval);
  b.reserved1 = 0;
  b.va_end = b.va_start;
  CHECK(nvmf_uapi_check_svm_bind(b, 4096, &cmd) == E::Einval);
  CHECK(nvmf_errno_name(E::Enosys)[0] == 'E' && nvmf_errno_name(E::Ok)[0] == 'o');
}

}  // namespace

int main() {
  ioctls();
  copies();
  getparam();
  channel_alloc();
  client();
  gem_new();
  cpu_prep_and_syncs();
  exec();
  svm();
  return nvmftest::report("NvMemFifoUapiTest");
}
