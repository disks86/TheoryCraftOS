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

// NvTuringUapiClient (docs/Hardware/Nvidia/TuringAndLater.md 17, MemoryAndFifo.md 17) on NvTuringHost against the device model of
// tests/FakeNvTuringHost.hpp (TU104 and GA104 without GSP-RM): every ioctl through the request codes and user memory, GETPARAM against
// the registers it reads, buffers in VRAM (cleared by the copy engine, mapped through BAR1) and system memory, the VM_BIND client (VM_INIT,
// MAP/UNMAP/sparse through the client's own VER2 tables in VRAM, walked by the model's MMU, with the TLB invalidations), copy channels in
// the client's space, EXEC end to end (the model's copy engine copies from a system-memory buffer into a VRAM buffer through the client's
// page tables) with syncs and fences, the legacy client (kernel-chosen addresses, GEM_PUSHBUF with presumed placements and SYNC),
// CPU_PREP with readers and writers, recovery killing a channel (ENODEV, failed fences), the host stopping under the client, every
// allocation failure of CHANNEL_ALLOC and GEM_NEW with nothing left behind, and several threads on one client.
#include <string.h>
#include <atomic>
#include <map>
#include <thread>
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringUapi.hpp"

using namespace hardware::nv_turing;
using namespace nvturingtest;
namespace mf = hardware::nv_memfifo;
using E = mf::NvMemFifoErrno;
using F = NvTuringFifoStatus;
using hardware::driver::FenceStatus;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

struct Board {
  explicit Board(uint16_t chipset) : gpu(chipset), irq(gpu.bar0), tu(chip(chipset)) {
    CHECK(nv_turing_read_engines(tu, gpu.bar0, &engines) == NvTuringBringUpStatus::Ok);
    (void)irq.start(nullptr, nullptr, "nv-turing-uapi-test");
    // 7.3 topology (two GPCs of three TPCs, one PPC each, eight ROPs) and the USERMODE timer of 6.
    gpu.regs.define(0x409604).reset_value(2);
    gpu.regs.define(0x12006c).reset_value(8);
    for (uint32_t g = 0; g < 2; ++g) {
      gpu.regs.define(0x500000 + 0x8000 * g + 0x2608).reset_value(3);
      gpu.regs.define(0x500000 + 0x8000 * g + 0xc30).reset_value(7);
    }
    gpu.regs.define(0xbb0080).reset_value(0x89abcdefu);
    gpu.regs.define(0xbb0084).reset_value(0x12);
  }
  NvTuringHostSetup setup() {
    NvTuringHostSetup s;
    s.chip = &tu;
    s.bar0 = &gpu.bar0;
    s.bar2 = &gpu.bar2;
    s.bar1_bytes = FakeNvTuringHost::kBar1Bytes;
    s.bar2_bytes = FakeNvTuringHost::kBar2Bytes;
    s.time = &gpu.time;
    s.allocator = &gpu.arena;
    s.irq = &irq;
    s.engines = &engines;
    return s;
  }
  FakeNvTuringHost gpu;
  NvTuringIrq irq;
  const NvTuringChip& tu;
  NvTuringEngines engines;
};

// User memory: the address is the host pointer.
struct User final : INvTuringUserMemory {
  bool copy_in(uint64_t address, ByteView out) override {
    if (address == 0 || fail) return false;
    memcpy(out.data(), reinterpret_cast<const void*>(address), out.size());
    return true;
  }
  bool copy_out(uint64_t address, ConstByteView in) override {
    if (address == 0 || fail) return false;
    memcpy(reinterpret_cast<void*>(address), in.data(), in.size());
    return true;
  }
  bool fail = false;
};
template <class T>
uint64_t addr(const T* p) { return reinterpret_cast<uint64_t>(p); }

struct Syncs final : INvTuringUapiSyncs {
  bool exists(uint32_t handle) override { return handle >= 1 && handle <= 8; }
  E wait(mf::NvMemFifoSyncType type, uint32_t handle, uint64_t value) override {
    waits.push_back(handle);
    return handle == 8 ? E::Ebusy : E::Ok;
  }
  void signal(mf::NvMemFifoSyncType type, uint32_t handle, uint64_t value, const NvTuringUapiFence& fence) override {
    signalled[handle] = fence;
    timeline[handle] = type == mf::NvMemFifoSyncType::Timeline ? value : 0;
  }
  std::vector<uint32_t> waits;
  std::map<uint32_t, NvTuringUapiFence> signalled;
  std::map<uint32_t, uint64_t> timeline;
};

template <class T>
E call(NvTuringUapiClient& c, mf::NvMemFifoIoctl number, T& args, User& user, INvTuringUapiSyncs* syncs = nullptr) {
  const mf::NvMemFifoIoctlInfo* info = mf::nvmf_ioctl_info(static_cast<uint32_t>(number));
  return c.ioctl(mf::nvmf_ioctl_code(*info), ByteView(reinterpret_cast<uint8_t*>(&args), sizeof(T)), user, syncs);
}

constexpr uint32_t kNone = 0xffffffffu;

E gem_new(NvTuringUapiClient& c, User& u, uint32_t domain, uint64_t size, mf::NvMemFifoUapiGemInfo* info, uint32_t tile_flags = 0) {
  mf::NvMemFifoUapiGemNew a{};
  a.info.domain = domain;
  a.info.size = size;
  a.info.tile_flags = tile_flags;
  const E e = call(c, mf::NvMemFifoIoctl::GemNew, a, u);
  if (info != nullptr) *info = a.info;
  return e;
}

E channel(NvTuringUapiClient& c, User& u, uint32_t tt, mf::NvMemFifoUapiChannelAlloc* out) {
  mf::NvMemFifoUapiChannelAlloc a{};
  a.fb_ctxdma_handle = kNone;
  a.tt_ctxdma_handle = tt;
  const E e = call(c, mf::NvMemFifoIoctl::ChannelAlloc, a, u);
  if (out != nullptr) *out = a;
  return e;
}

E bind(NvTuringUapiClient& c, User& u, ArrayView<const mf::NvMemFifoUapiVmBindOp> ops, INvTuringUapiSyncs* syncs = nullptr,
       const mf::NvMemFifoUapiSync* sig = nullptr) {
  mf::NvMemFifoUapiVmBind a{};
  a.op_count = static_cast<uint32_t>(ops.size());
  a.op_ptr = addr(ops.data());
  if (sig != nullptr) {
    a.flags = mf::kNvmfVmBindRunAsync;
    a.sig_count = 1;
    a.sig_ptr = addr(sig);
  }
  return call(c, mf::NvMemFifoIoctl::VmBind, a, u, syncs);
}

mf::NvMemFifoUapiVmBindOp map_op(uint32_t handle, uint64_t va, uint64_t range, uint64_t offset = 0) {
  mf::NvMemFifoUapiVmBindOp op{};
  op.op = mf::kNvmfVmBindOpMap;
  op.handle = handle;
  op.addr = va;
  op.bo_offset = offset;
  op.range = range;
  return op;
}

// The physical address the client's tables give `va` (the model's MMU walk from the space's root).
bool walk(Board& b, const NvTuringUapiClient& c, uint64_t va, FakeNvTuringHost::Physical* out) {
  const Optional<mf::NvMemFifoPdb> pdb = c.space()->pdb();
  if (!pdb.has_value()) return false;
  const uint32_t lo = uint32_t(pdb.value().address) | (1u << 10) | (1u << 11);
  return b.gpu.translate(lo, uint32_t(pdb.value().address >> 32), va, out);
}

// The push buffer of a linear copy (11.8 step 5) at the start of a system-memory buffer's CPU view; its size in bytes.
uint32_t write_copy(NvTuringHost& host, ByteView pages, uint64_t src, uint64_t dst, uint64_t bytes) {
  ArrayView<uint32_t> words(reinterpret_cast<uint32_t*>(pages.data()), 256);
  mf::NvMemFifoPushWriter push(host.fifo().memfifo_chip(), words);
  CHECK(nv_turing_copy_buffer(push, host.chip().classes.copy, src, dst, bytes));
  return static_cast<uint32_t>(push.size() * 4);
}

E exec(NvTuringUapiClient& c, User& u, uint32_t ch, uint64_t va, uint32_t len, Syncs* syncs = nullptr, const mf::NvMemFifoUapiSync* sig = nullptr,
       const mf::NvMemFifoUapiSync* wait = nullptr, uint32_t flags = 0) {
  mf::NvMemFifoUapiExecPush p{va, len, flags};
  mf::NvMemFifoUapiExec a{};
  a.channel = ch;
  a.push_count = 1;
  a.push_ptr = addr(&p);
  if (sig != nullptr) a.sig_count = 1, a.sig_ptr = addr(sig);
  if (wait != nullptr) a.wait_count = 1, a.wait_ptr = addr(wait);
  return call(c, mf::NvMemFifoIoctl::Exec, a, u, syncs);
}

uint64_t ram_word(const FakeNvTuringHost::Physical& p, uint64_t offset) {
  uint32_t v = 0;
  memcpy(&v, hardware::driver::dma_pointer(p.address + offset), 4);
  return v;
}

constexpr uint64_t kKernelStart = uint64_t{1} << 39;
constexpr uint64_t kKernelBytes = uint64_t{1} << 30;
constexpr uint64_t kSrcVa = 0x10000000, kDstVa = 0x20000000;

// ---- GETPARAM and the ioctl table ----

void getparam(uint16_t chipset) {
  Board b(chipset);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  NvTuringUapiClient c(host, b.gpu.arena, NvTuringUapiDeviceInfo{0x10de, 0x1e84, uint64_t{4} << 30});
  User u;
  mf::NvMemFifoUapiGetParam p{mf::kNvmfParamChipsetId, 0};
  CHECK(call(c, mf::NvMemFifoIoctl::GetParam, p, u) == E::Enodev);   // not opened
  CHECK(c.open() == E::Ok && c.open() == E::Einval);
  auto get = [&](uint64_t param, uint64_t* value) {
    mf::NvMemFifoUapiGetParam a{param, 0};
    const E e = call(c, mf::NvMemFifoIoctl::GetParam, a, u);
    *value = a.value;
    return e;
  };
  uint64_t v = 0;
  CHECK(get(mf::kNvmfParamPciVendor, &v) == E::Ok && v == 0x10de);
  CHECK(get(mf::kNvmfParamPciDevice, &v) == E::Ok && v == 0x1e84);
  CHECK(get(mf::kNvmfParamBusType, &v) == E::Ok && v == 2);
  CHECK(get(mf::kNvmfParamChipsetId, &v) == E::Ok && v == chipset);
  CHECK(get(mf::kNvmfParamFbSize, &v) == E::Ok && v > (uint64_t{7} << 30) && v <= (uint64_t{8} << 30));
  CHECK(get(mf::kNvmfParamAgpSize, &v) == E::Ok && v == (uint64_t{4} << 30));
  CHECK(get(mf::kNvmfParamGraphUnits, &v) == E::Ok && v == (2u | (6u << 8) | (uint64_t{8} << 32)));
  CHECK(get(mf::kNvmfParamPtimerTime, &v) == E::Ok && v == 0x1289abcdefull);
  CHECK(get(mf::kNvmfParamExecPushMax, &v) == E::Ok && v == 510);
  CHECK(get(mf::kNvmfParamVramBarSize, &v) == E::Ok && v == FakeNvTuringHost::kBar1Bytes);
  CHECK(get(mf::kNvmfParamVramUsed, &v) == E::Ok && v == host.instmem().counts().bytes);
  CHECK(get(mf::kNvmfParamHasPageflip, &v) == E::Ok && v == 1);
  CHECK(get(mf::kNvmfParamVmVramBase, &v) == E::Ok && v == 0);
  CHECK(get(99, &v) == E::Einval);
  // A request code of another type, a size that differs, deprecated and unsupported ioctls.
  CHECK(c.ioctl(0x1234, ByteView(reinterpret_cast<uint8_t*>(&p), sizeof(p)), u, nullptr) == E::Einval);
  const mf::NvMemFifoIoctlInfo* info = mf::nvmf_ioctl_info(0x00);
  CHECK(c.ioctl(mf::nvmf_ioctl_code(*info), ByteView(reinterpret_cast<uint8_t*>(&p), 8), u, nullptr) == E::Einval);
  mf::NvMemFifoUapiZcullInfo z{};
  CHECK(call(c, mf::NvMemFifoIoctl::GetZcullInfo, z, u) == E::Enodev);
  mf::NvMemFifoUapiSvmInit svm{};
  CHECK(call(c, mf::NvMemFifoIoctl::SvmInit, svm, u) == E::Enosys);
  mf::NvMemFifoUapiSvmBind sb{};
  CHECK(call(c, mf::NvMemFifoIoctl::SvmBind, sb, u) == E::Enosys);
  // Topology registers that do not read: GRAPH_UNITS refused, as 17's GETPARAM rule says.
  b.gpu.regs.poke(0x409604, 0);
  NvTuringUapiClient d(host, b.gpu.arena, NvTuringUapiDeviceInfo{});
  CHECK(d.open() == E::Ok);
  mf::NvMemFifoUapiGetParam g{mf::kNvmfParamGraphUnits, 0};
  CHECK(d.getparam(g) == E::Einval);
}

// ---- The VM_BIND client end to end ----

void vm_bind_session(Board& b, NvTuringHost& host) {
  {
    NvTuringUapiClient c(host, b.gpu.arena, NvTuringUapiDeviceInfo{});
    User u;
    Syncs syncs;
    CHECK(c.open() == E::Ok);
    mf::NvMemFifoUapiVmInit vi{kKernelStart, kKernelBytes};
    // A range above 2^47 is refused and leaves the client undecided.
    mf::NvMemFifoUapiVmInit bad{uint64_t{1} << 47, 0x1000};
    CHECK(call(c, mf::NvMemFifoIoctl::VmInit, bad, u) == E::Einval);
    CHECK(call(c, mf::NvMemFifoIoctl::VmInit, vi, u) == E::Ok && c.client().vm_bind_enabled());
    CHECK(call(c, mf::NvMemFifoIoctl::VmInit, vi, u) == E::Enosys);

    // Buffers: VRAM (64 KiB pages, cleared), system memory (4 KiB pages). No kernel address in VM_BIND mode.
    mf::NvMemFifoUapiGemInfo src{}, dst{}, info{};
    const uint32_t launches = b.gpu.ce_launches();
    CHECK(gem_new(c, u, mf::kNvmfDomainVram, 0x10000, &dst) == E::Ok && dst.handle != 0 && dst.domain == mf::kNvmfDomainVram);
    CHECK(dst.offset == 0 && dst.size == 0x10000 && dst.map_handle >= kNvTuringUapiMapHandleBase);
    CHECK(b.gpu.ce_launches() == launches + 1);   // the clear
    CHECK(gem_new(c, u, mf::kNvmfDomainGart, 0x3000, &src) == E::Ok && src.domain == mf::kNvmfDomainGart && src.size == 0x3000);
    CHECK(gem_new(c, u, 0, 0x1000, &info) == E::Einval);
    CHECK(gem_new(c, u, mf::kNvmfDomainVram, 0, &info) == E::Einval);
    mf::NvMemFifoUapiGemInfo gi{};
    gi.handle = dst.handle;
    CHECK(call(c, mf::NvMemFifoIoctl::GemInfo, gi, u) == E::Ok && gi.size == dst.size && gi.map_handle == dst.map_handle && gi.domain == dst.domain);
    gi.handle = 777;
    CHECK(call(c, mf::NvMemFifoIoctl::GemInfo, gi, u) == E::Enoent);

    // mmap: system memory directly, VRAM through BAR1 (the BAR1 tables point at the buffer).
    const Optional<NvTuringMapTarget> st = c.map_target(src.map_handle);
    CHECK(st.has_value() && !st.value().vram && st.value().pages.size() == 0x3000);
    const Optional<NvTuringMapTarget> vt = c.map_target(dst.map_handle);
    CHECK(vt.has_value() && vt.value().vram && vt.value().bytes == 0x10000);
    CHECK(!c.map_target(dst.map_handle + 1).has_value() && !c.map_target(12).has_value());

    // Channels: copy only on this path.
    mf::NvMemFifoUapiChannelAlloc ca{};
    CHECK(channel(c, u, 0x01, &ca) == E::Einval);    // GR: no golden context without GSP-RM
    CHECK(channel(c, u, 0x300, &ca) == E::Einval);   // NVDEC: GSP-RM only
    CHECK(channel(c, u, 0x05, &ca) == E::Enosys);
    CHECK(channel(c, u, 0x30, &ca) == E::Ok && ca.channel >= 0 && ca.nr_subchan == 0 && ca.notifier_handle != 0);
    CHECK(ca.pushbuf_domains == (mf::kNvmfDomainVram | mf::kNvmfDomainGart));
    const uint32_t ch = static_cast<uint32_t>(ca.channel);
    const NvTuringHostChannel* hc = c.host_channel(ch);
    CHECK(hc != nullptr && hc->channel.gpfifo_entries() == kNvTuringUserGpfifoEntries);
    // 10.2: the user channel's instance block points at the client's tables, not the kernel's.
    CHECK((b.gpu.vram32(hc->instance.address + 0x200) & 0xfffff000u) == uint32_t(c.space()->pdb().value().address));
    // The ring, push buffer and fence sit in the client's kernel range; the notifier too (17.3).
    CHECK(hc->gpfifo_va >= kKernelStart && hc->fence_va < kKernelStart + kKernelBytes);
    gi.handle = ca.notifier_handle;
    CHECK(call(c, mf::NvMemFifoIoctl::GemInfo, gi, u) == E::Ok && gi.domain == mf::kNvmfDomainGart && gi.size == kNvTuringNotifierBytes);
    FakeNvTuringHost::Physical p;
    CHECK(walk(b, c, hc->gpfifo_va, &p) && p.system);
    // The notifier cannot be closed by the client; its handle goes with the channel.
    CHECK(c.gem_close(ca.notifier_handle) == E::Enoent);

    // VM_BIND: both buffers mapped; the model's MMU reaches them through the client's tables.
    const uint32_t tlb = b.gpu.tlb_invalidates.load();
    const mf::NvMemFifoUapiVmBindOp ops[] = {map_op(src.handle, kSrcVa, 0x3000), map_op(dst.handle, kDstVa, 0x10000)};
    CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(ops, 2)) == E::Ok);
    CHECK(b.gpu.tlb_invalidates.load() == tlb + 1);   // one invalidation for the whole call
    CHECK(walk(b, c, kSrcVa + 0x2004, &p) && p.system && p.address == addr(st.value().pages.data()) + 0x2004);
    CHECK(walk(b, c, kDstVa + 0x8000, &p) && !p.system);
    const uint64_t dst_vram = p.address - 0x8000;
    // The clear: the copy engine wrote zeros over whatever the VRAM held.
    for (uint64_t off = 0; off < 0x10000; off += 0x1000) CHECK(b.gpu.vram32(dst_vram + off) == 0);
    // Refusals: the kernel range, misalignment, a range past the buffer, an unknown handle, syncs without RUN_ASYNC.
    const mf::NvMemFifoUapiVmBindOp kernel_op = map_op(src.handle, kKernelStart, 0x1000);
    CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(&kernel_op, 1)) == E::Einval);
    const mf::NvMemFifoUapiVmBindOp odd = map_op(src.handle, 0x30000800, 0x1000);
    CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(&odd, 1)) == E::Einval);
    const mf::NvMemFifoUapiVmBindOp past = map_op(src.handle, 0x30000000, 0x4000);
    CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(&past, 1)) == E::Einval);
    const mf::NvMemFifoUapiVmBindOp unknown = map_op(999, 0x30000000, 0x1000);
    CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(&unknown, 1)) == E::Enoent);
    // RUN_ASYNC with a signal: the signal gets a fence that is already done; an unknown syncobj refuses the call with nothing done.
    const mf::NvMemFifoUapiVmBindOp more = map_op(src.handle, 0x30000000, 0x1000);
    mf::NvMemFifoUapiSync sig{0, 3, 0};
    CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(&more, 1), &syncs, &sig) == E::Ok);
    CHECK(syncs.signalled.count(3) == 1 && c.fence_status(syncs.signalled[3]) == FenceStatus::Done);
    mf::NvMemFifoUapiSync nosuch{0, 42, 0};
    const mf::NvMemFifoUapiVmBindOp other = map_op(src.handle, 0x31000000, 0x1000);
    CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(&other, 1), &syncs, &nosuch) == E::Enoent);
    CHECK(!walk(b, c, 0x31000000, &p));
    // A sparse region reads as mapped-sparse; UNMAP SPARSE takes it away.
    mf::NvMemFifoUapiVmBindOp sparse{};
    sparse.op = mf::kNvmfVmBindOpMap;
    sparse.flags = mf::kNvmfVmBindSparse;
    sparse.addr = 0x40000000;
    sparse.range = 0x200000;
    CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(&sparse, 1)) == E::Ok && c.space()->sparse_count() == 1);
    sparse.op = mf::kNvmfVmBindOpUnmap;
    CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(&sparse, 1)) == E::Ok && c.space()->sparse_count() == 0);

    // EXEC: a copy of 256 bytes from the system-memory buffer into the VRAM buffer, signalling syncobj 1.
    ByteView pages = st.value().pages;
    for (uint32_t i = 0; i < 256; ++i) pages[0x1000 + i] = uint8_t(i ^ 0x5a);
    const uint32_t len = write_copy(host, pages, kSrcVa + 0x1000, kDstVa + 0x100, 256);
    mf::NvMemFifoUapiSync s1{0, 1, 0};
    mf::NvMemFifoUapiSync w2{1, 2, 5};   // a timeline wait, met at once
    const uint32_t faults = b.gpu.ce_faults();
    syncs.waits.clear();
    CHECK(exec(c, u, ch, kSrcVa, len, &syncs, &s1, &w2) == E::Ok);
    CHECK(syncs.waits.size() == 1 && syncs.waits[0] == 2);
    const NvTuringUapiFence f1 = syncs.signalled[1];
    CHECK(f1.channel != kNvTuringUapiNoChannel && f1.sequence == 1);
    CHECK(c.wait_fence(f1, 1000) == FenceStatus::Done);
    CHECK(b.gpu.ce_faults() == faults);
    bool copied = true;
    for (uint32_t i = 0; i < 256; i += 4) {
      const uint32_t want = uint32_t(uint8_t(i ^ 0x5a)) | uint32_t(uint8_t((i + 1) ^ 0x5a)) << 8 | uint32_t(uint8_t((i + 2) ^ 0x5a)) << 16 |
                            uint32_t(uint8_t((i + 3) ^ 0x5a)) << 24;
      copied &= b.gpu.vram32(dst_vram + 0x100 + i) == want;
    }
    CHECK(copied && b.gpu.vram32(dst_vram + 0x200) == 0);
    // The kernel's fence ran after the push, in the client's space: the slot holds the sequence.
    CHECK(walk(b, c, hc->fence_va, &p) && ram_word(p, 0) == 1);

    // CPU_PREP: a stuck engine keeps a mapped buffer busy (NOWAIT: EBUSY; waiting gives up after 30 s); then idle.
    b.gpu.hold = true;
    CHECK(exec(c, u, ch, kSrcVa, len) == E::Ok);
    mf::NvMemFifoUapiCpuPrep prep{dst.handle, mf::kNvmfCpuPrepNoWait};
    CHECK(call(c, mf::NvMemFifoIoctl::GemCpuPrep, prep, u) == E::Ebusy);
    prep.flags = 0;
    const uint64_t t0 = b.gpu.time.now_us();
    CHECK(call(c, mf::NvMemFifoIoctl::GemCpuPrep, prep, u) == E::Ebusy && b.gpu.time.now_us() - t0 >= kNvTuringUapiCpuPrepWaitUs);
    // An unmapped buffer nothing used is not busy.
    mf::NvMemFifoUapiGemInfo idle{};
    CHECK(gem_new(c, u, mf::kNvmfDomainGart, 0x1000, &idle) == E::Ok);
    mf::NvMemFifoUapiCpuPrep idle_prep{idle.handle, mf::kNvmfCpuPrepNoWait | mf::kNvmfCpuPrepWrite};
    CHECK(call(c, mf::NvMemFifoIoctl::GemCpuPrep, idle_prep, u) == E::Ok);
    // Closing a busy mapped buffer keeps its memory until the mapping and the work are gone.
    const uint64_t objects = c.objects();
    CHECK(c.gem_close(dst.handle) == E::Ok && c.objects() == objects && c.buffers() == objects - 1);
    mf::NvMemFifoUapiVmBindOp unmap{};
    unmap.op = mf::kNvmfVmBindOpUnmap;
    unmap.addr = kDstVa;
    unmap.range = 0x10000;
    CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(&unmap, 1)) == E::Ok && !walk(b, c, kDstVa, &p));
    CHECK(c.objects() == objects);   // the submitted work may still use it
    b.gpu.hold = false;
    CHECK(exec(c, u, ch, kSrcVa, len) == E::Ok);   // the doorbell runs everything held
    prep.handle = src.handle;
    CHECK(call(c, mf::NvMemFifoIoctl::GemCpuPrep, prep, u) == E::Ok);
    mf::NvMemFifoUapiCpuFini fini{src.handle};
    CHECK(call(c, mf::NvMemFifoIoctl::GemCpuFini, fini, u) == E::Ok);
    CHECK(c.gem_close(idle.handle) == E::Ok);   // retires the closed buffer too
    CHECK(c.objects() == objects - 2);

    // EXEC refusals in the document's order, none of them submitting anything.
    const uint32_t run = b.gpu.entries_run();
    CHECK(exec(c, u, 4000, kSrcVa, len) == E::Enoent);
    CHECK(exec(c, u, ch, kSrcVa, len, nullptr, nullptr, nullptr, 2) == E::Einval);
    CHECK(exec(c, u, ch, kSrcVa, 0x800000) == E::Einval);
    CHECK(exec(c, u, ch, kSrcVa + 2, len) == E::Einval);
    mf::NvMemFifoUapiSync bad_sync{0x10, 1, 0};
    CHECK(exec(c, u, ch, kSrcVa, len, &syncs, &bad_sync) == E::Einval);
    mf::NvMemFifoUapiSync unknown_sync{0, 9, 0};
    CHECK(exec(c, u, ch, kSrcVa, len, &syncs, &unknown_sync) == E::Enoent);
    CHECK(exec(c, u, ch, kSrcVa, len, nullptr, &s1) == E::Enoent);   // no syncobj table
    mf::NvMemFifoUapiSync failing{0, 8, 0};
    CHECK(exec(c, u, ch, kSrcVa, len, &syncs, nullptr, &failing) == E::Ebusy);   // a wait that gave up
    mf::NvMemFifoUapiExec many{};
    many.channel = ch;
    many.push_count = 511;
    CHECK(call(c, mf::NvMemFifoIoctl::Exec, many, u) == E::Einval);
    u.fail = true;
    CHECK(exec(c, u, ch, kSrcVa, len) == E::Efault);
    u.fail = false;
    CHECK(b.gpu.entries_run() == run);
    // An EXEC of no pushes signals the channel's last fence.
    mf::NvMemFifoUapiExec none{};
    none.channel = ch;
    none.sig_count = 1;
    none.sig_ptr = addr(&s1);
    CHECK(call(c, mf::NvMemFifoIoctl::Exec, none, u, &syncs) == E::Ok && c.fence_status(syncs.signalled[1]) == FenceStatus::Done);

    // GEM_PUSHBUF belongs to legacy clients.
    mf::NvMemFifoUapiGemPushbuf pb{};
    pb.channel = ch;
    CHECK(call(c, mf::NvMemFifoIoctl::GemPushbuf, pb, u) == E::Enosys);

    // Recovery: a fault on the channel's instance block kills it (10.9): EXEC answers ENODEV, its unfinished fences fail.
    b.gpu.hold = true;
    CHECK(exec(c, u, ch, kSrcVa, len, &syncs, &s1) == E::Ok);
    const NvTuringUapiFence pending = syncs.signalled[1];
    CHECK(c.fence_status(pending) == FenceStatus::TimedOut && c.wait_fence(pending, 100) == FenceStatus::TimedOut);
    CHECK(b.gpu.inject_fault(hc->instance.address, 0, 0x22, 2));
    b.irq.poll();
    b.gpu.hold = false;
    CHECK(hc->channel.killed());
    CHECK(exec(c, u, ch, kSrcVa, len) == E::Enodev);
    CHECK(c.fence_status(pending) == FenceStatus::Failed);
    mf::NvMemFifoUapiChannelFree cf{ca.channel};
    CHECK(call(c, mf::NvMemFifoIoctl::ChannelFree, cf, u) == E::Ok && c.channels() == 0);
    CHECK(call(c, mf::NvMemFifoIoctl::ChannelFree, cf, u) == E::Enoent);
    CHECK(exec(c, u, ch, kSrcVa, len) == E::Enoent);
    CHECK(c.fence_status(pending) == FenceStatus::Done);   // a freed channel's fences count as done
    // A new channel works again, in a new generation of the slot.
    CHECK(channel(c, u, 0x30, &ca) == E::Ok);
    CHECK(exec(c, u, static_cast<uint32_t>(ca.channel), kSrcVa, len, &syncs, &s1) == E::Ok);
    CHECK(c.wait_fence(syncs.signalled[1], 1000) == FenceStatus::Done && syncs.signalled[1].generation != pending.generation);
    // Every channel slot of the client, then ENOSPC.
    std::vector<int32_t> ids;
    for (uint32_t i = 1; i < kNvTuringUapiChannels; ++i) {
      CHECK(channel(c, u, 0x30, &ca) == E::Ok);
      ids.push_back(ca.channel);
    }
    CHECK(channel(c, u, 0x30, &ca) == E::Enospc);
    for (int32_t id : ids) {
      mf::NvMemFifoUapiChannelFree f{id};
      CHECK(c.channel_free(f) == E::Ok);
    }
  }
}

void vm_bind_client(uint16_t chipset) {
  Board b(chipset);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  vm_bind_session(b, host);
  // The client's file closed: every channel, buffer and table is given back. The host keeps its clearing channel and the kernel page
  // tables its mappings grew, so a second client of the same work leaves exactly as much behind as the first.
  CHECK(host.channels() == 1);
  const NvTuringInstmemCounts after = host.instmem().counts();
  const uint64_t live = b.gpu.arena.live_device_allocations();
  vm_bind_session(b, host);
  CHECK(host.channels() == 1 && b.gpu.arena.live_device_allocations() == live);
  CHECK(host.instmem().counts().tables == after.tables && host.instmem().counts().objects == after.objects);
  CHECK(host.instmem().counts().bytes == after.bytes);
}

// ---- The legacy client ----

void legacy_client() {
  Board b(0x164);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  NvTuringUapiClient c(host, b.gpu.arena, NvTuringUapiDeviceInfo{0x10de, 0x1e84, uint64_t{1} << 30});
  User u;
  CHECK(c.open() == E::Ok);
  mf::NvMemFifoUapiGemInfo push{}, dst{}, big{};
  CHECK(gem_new(c, u, mf::kNvmfDomainGart, 0x2000, &push) == E::Ok);
  CHECK(!c.client().vm_bind_enabled() && c.client().mode() == mf::NvMemFifoUapiClient::Mode::Legacy);
  // 17.3: the kernel chose the addresses; the client's tables map them.
  CHECK(push.offset >= kNvTuringLegacyVaStart && push.offset < kNvTuringLegacyVaEnd);
  CHECK(gem_new(c, u, mf::kNvmfDomainVram, 0x10000, &dst) == E::Ok && dst.offset != 0 && (dst.offset & 0xffff) == 0);
  CHECK(gem_new(c, u, mf::kNvmfDomainVram | mf::kNvmfDomainGart, 0x200000, &big) == E::Ok && big.domain == mf::kNvmfDomainVram);
  FakeNvTuringHost::Physical p;
  CHECK(walk(b, c, push.offset, &p) && p.system);
  CHECK(walk(b, c, dst.offset + 0x1234, &p) && !p.system);
  const uint64_t dst_vram = p.address - 0x1234;
  // VM_INIT after the first buffer, VM_BIND and EXEC: ENOSYS for good.
  mf::NvMemFifoUapiVmInit vi{kKernelStart, kKernelBytes};
  CHECK(call(c, mf::NvMemFifoIoctl::VmInit, vi, u) == E::Enosys);
  const mf::NvMemFifoUapiVmBindOp op = map_op(push.handle, kSrcVa, 0x1000);
  CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(&op, 1)) == E::Enosys);
  mf::NvMemFifoUapiChannelAlloc ca{};
  CHECK(channel(c, u, 0x30, &ca) == E::Ok);
  CHECK(exec(c, u, static_cast<uint32_t>(ca.channel), push.offset, 8) == E::Enosys);

  // GEM_PUSHBUF: a copy from the push buffer's second page into the VRAM buffer; the presumed placement of the push buffer is right,
  // the VRAM buffer's is not, so it is updated and copied back.
  const Optional<NvTuringMapTarget> view = c.map_target(push.map_handle);
  CHECK(view.has_value());
  ByteView pages = view.value().pages;
  for (uint32_t i = 0; i < 64; ++i) pages[0x1000 + i] = uint8_t(0xc0 + i);
  const uint32_t len = write_copy(host, pages, push.offset + 0x1000, dst.offset, 64);
  mf::NvMemFifoUapiPushbufBo bos[2] = {};
  bos[0].handle = push.handle;
  bos[0].read_domains = mf::kNvmfDomainGart;
  bos[0].valid_domains = mf::kNvmfDomainGart;
  bos[0].presumed = mf::NvMemFifoUapiPresumed{1, mf::kNvmfDomainGart, push.offset};
  bos[1].handle = dst.handle;
  bos[1].write_domains = mf::kNvmfDomainVram;
  bos[1].valid_domains = mf::kNvmfDomainVram;
  bos[1].presumed = mf::NvMemFifoUapiPresumed{0, 0, 0};
  mf::NvMemFifoUapiPushbufPush pushes[1] = {{0, 0, 0, len}};
  mf::NvMemFifoUapiGemPushbuf pb{};
  pb.channel = static_cast<uint32_t>(ca.channel);
  pb.nr_buffers = 2;
  pb.buffers = addr(bos);
  pb.nr_push = 1;
  pb.push = addr(pushes);
  pb.vram_available = mf::kNvmfPushbufSync;
  CHECK(call(c, mf::NvMemFifoIoctl::GemPushbuf, pb, u) == E::Ok);
  CHECK(pb.suffix0 == 0 && pb.suffix1 == 0 && pb.gart_available == (uint64_t{1} << 30));
  CHECK(bos[1].presumed.valid == 0 && bos[1].presumed.domain == mf::kNvmfDomainVram && bos[1].presumed.offset == dst.offset);
  CHECK(b.gpu.vram32(dst_vram) == 0xc3c2c1c0u && b.gpu.vram32(dst_vram + 60) == 0xfffefdfcu);

  // Readers and writers: while the engine is stuck, the written buffer is busy for any CPU access, the read one only for CPU writes.
  b.gpu.hold = true;
  pb.vram_available = 0;
  CHECK(call(c, mf::NvMemFifoIoctl::GemPushbuf, pb, u) == E::Ok);
  mf::NvMemFifoUapiCpuPrep prep{dst.handle, mf::kNvmfCpuPrepNoWait};
  CHECK(call(c, mf::NvMemFifoIoctl::GemCpuPrep, prep, u) == E::Ebusy);
  prep.handle = push.handle;
  CHECK(call(c, mf::NvMemFifoIoctl::GemCpuPrep, prep, u) == E::Ok);
  prep.flags |= mf::kNvmfCpuPrepWrite;
  CHECK(call(c, mf::NvMemFifoIoctl::GemCpuPrep, prep, u) == E::Ebusy);
  // A closed buffer the GPU still writes keeps its memory until the work is done.
  const uint64_t objects = c.objects();
  CHECK(c.gem_close(dst.handle) == E::Ok && c.objects() == objects);
  b.gpu.hold = false;
  pushes[0].length = len;
  bos[1].handle = big.handle;
  bos[1].presumed = mf::NvMemFifoUapiPresumed{1, mf::kNvmfDomainVram, big.offset};
  pb.vram_available = mf::kNvmfPushbufSync;
  CHECK(call(c, mf::NvMemFifoIoctl::GemPushbuf, pb, u) == E::Ok);   // runs both, SYNC
  CHECK(c.gem_close(big.handle) == E::Ok && c.objects() == objects - 2);
  // A buffer whose fixed place is not allowed (no migration), an unknown handle, an unknown channel.
  bos[1].handle = push.handle;
  CHECK(call(c, mf::NvMemFifoIoctl::GemPushbuf, pb, u) == E::Einval);   // listed twice
  mf::NvMemFifoUapiGemInfo other{};
  CHECK(gem_new(c, u, mf::kNvmfDomainGart, 0x1000, &other) == E::Ok);
  bos[1].handle = other.handle;
  bos[1].valid_domains = mf::kNvmfDomainVram;
  bos[1].write_domains = mf::kNvmfDomainVram;
  CHECK(call(c, mf::NvMemFifoIoctl::GemPushbuf, pb, u) == E::Einval);
  bos[1].handle = 555;
  CHECK(call(c, mf::NvMemFifoIoctl::GemPushbuf, pb, u) == E::Enoent);
  pb.channel = 3000;
  bos[1].handle = other.handle;
  bos[1].valid_domains = mf::kNvmfDomainGart;
  CHECK(call(c, mf::NvMemFifoIoctl::GemPushbuf, pb, u) == E::Enoent);
  pb.nr_push = mf::kNvmfPushbufMaxPush + 1;
  CHECK(call(c, mf::NvMemFifoIoctl::GemPushbuf, pb, u) == E::Einval);
}

// ---- The host stops under the client; allocation failures ----

void host_stops() {
  Board b(0x174);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  NvTuringUapiClient c(host, b.gpu.arena, NvTuringUapiDeviceInfo{});
  User u;
  CHECK(c.open() == E::Ok);
  mf::NvMemFifoUapiVmInit vi{kKernelStart, kKernelBytes};
  CHECK(call(c, mf::NvMemFifoIoctl::VmInit, vi, u) == E::Ok);
  mf::NvMemFifoUapiGemInfo g{};
  CHECK(gem_new(c, u, mf::kNvmfDomainVram, 0x10000, &g) == E::Ok);
  mf::NvMemFifoUapiChannelAlloc ca{};
  CHECK(channel(c, u, 0x30, &ca) == E::Ok);
  const Optional<NvTuringMapTarget> vt = c.map_target(g.map_handle);
  CHECK(vt.has_value() && vt.value().vram);
  CHECK(host.suspend() == F::Ok);   // the client is told first
  CHECK(c.lost() && c.objects() == 0 && c.channels() == 0 && c.space() == nullptr);
  mf::NvMemFifoUapiGetParam p{mf::kNvmfParamChipsetId, 0};
  CHECK(call(c, mf::NvMemFifoIoctl::GetParam, p, u) == E::Enodev);
  CHECK(gem_new(c, u, mf::kNvmfDomainGart, 0x1000, &g) == E::Enodev);
  CHECK(!c.map_target(g.map_handle).has_value());
  CHECK(b.gpu.arena.live_device_allocations() == 1);   // only the host's flush page
  // A client on a host that is not running cannot open.
  NvTuringUapiClient late(host, b.gpu.arena, NvTuringUapiDeviceInfo{});
  CHECK(late.open() == E::Enodev);
}

void allocation_failures() {
  Board b(0x164);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  NvTuringUapiClient c(host, b.gpu.arena, NvTuringUapiDeviceInfo{});
  User u;
  CHECK(c.open() == E::Ok);
  mf::NvMemFifoUapiVmInit vi{kKernelStart, kKernelBytes};
  CHECK(call(c, mf::NvMemFifoIoctl::VmInit, vi, u) == E::Ok);
  // The first VRAM buffer makes the host's clearing channel: done once before counting.
  mf::NvMemFifoUapiGemInfo g{};
  CHECK(gem_new(c, u, mf::kNvmfDomainVram, 0x10000, &g) == E::Ok && c.gem_close(g.handle) == E::Ok);
  const uint64_t live = b.gpu.arena.live_device_allocations();
  const NvTuringInstmemCounts mem = host.instmem().counts();
  bool succeeded = false;
  for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
    b.gpu.arena.fail_after(n);
    mf::NvMemFifoUapiChannelAlloc ca{};
    const E e = channel(c, u, 0x30, &ca);
    b.gpu.arena.clear_failures();
    if (e == E::Ok) {
      succeeded = true;
      mf::NvMemFifoUapiChannelFree f{ca.channel};
      CHECK(c.channel_free(f) == E::Ok);
    } else {
      CHECK(e == E::Enomem);
    }
    CHECK(c.channels() == 0 && b.gpu.arena.live_device_allocations() == live);
    CHECK(host.instmem().counts().objects == mem.objects && host.channels() == 1);
  }
  CHECK(succeeded);
  succeeded = false;
  for (uint32_t n = 0; n < 32 && !succeeded; ++n) {
    b.gpu.arena.fail_after(n);
    const E e = gem_new(c, u, mf::kNvmfDomainGart, 0x3000, &g);
    b.gpu.arena.clear_failures();
    if (e == E::Ok) {
      succeeded = true;
      CHECK(c.gem_close(g.handle) == E::Ok);
    } else {
      CHECK(e == E::Enomem && c.buffers() == 0);
    }
    CHECK(c.objects() == 0 && b.gpu.arena.live_device_allocations() == live);
  }
  CHECK(succeeded);
  // VRAM that cannot be cleared (the copy engine's channel is stuck): the buffer is refused and its VRAM given back.
  b.gpu.hold = true;
  CHECK(gem_new(c, u, mf::kNvmfDomainVram, 0x10000, &g) == E::Enodev && c.objects() == 0);
  b.gpu.hold = false;
  CHECK(host.instmem().counts().objects == mem.objects);
}

// ---- Several threads on one client ----

void threads() {
  Board b(0x164);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  NvTuringUapiClient c(host, b.gpu.arena, NvTuringUapiDeviceInfo{});
  User u;
  Syncs syncs;
  CHECK(c.open() == E::Ok);
  mf::NvMemFifoUapiVmInit vi{kKernelStart, kKernelBytes};
  CHECK(call(c, mf::NvMemFifoIoctl::VmInit, vi, u) == E::Ok);
  mf::NvMemFifoUapiGemInfo src{}, dst{};
  CHECK(gem_new(c, u, mf::kNvmfDomainGart, 0x2000, &src) == E::Ok && gem_new(c, u, mf::kNvmfDomainVram, 0x10000, &dst) == E::Ok);
  const mf::NvMemFifoUapiVmBindOp ops[] = {map_op(src.handle, kSrcVa, 0x2000), map_op(dst.handle, kDstVa, 0x10000)};
  CHECK(bind(c, u, ArrayView<const mf::NvMemFifoUapiVmBindOp>(ops, 2)) == E::Ok);
  const Optional<NvTuringMapTarget> st = c.map_target(src.map_handle);
  const uint32_t len = write_copy(host, st.value().pages, kSrcVa + 0x1000, kDstVa, 128);
  mf::NvMemFifoUapiChannelAlloc a{}, bch{};
  CHECK(channel(c, u, 0x30, &a) == E::Ok && channel(c, u, 0x30, &bch) == E::Ok);
  std::atomic<int> failures{0};
  auto submitter = [&](uint32_t ch) {
    User mine;
    for (uint32_t i = 0; i < 100; ++i) {
      mf::NvMemFifoUapiExecPush p{kSrcVa, len, 0};
      mf::NvMemFifoUapiExec e{};
      e.channel = ch;
      e.push_count = 1;
      e.push_ptr = addr(&p);
      NvTuringUapiFence fence;
      if (c.exec(e, ArrayView<const mf::NvMemFifoUapiExecPush>(&p, 1), ArrayView<const mf::NvMemFifoUapiSync>(),
                 ArrayView<const mf::NvMemFifoUapiSync>(), nullptr, &fence) != E::Ok ||
          c.wait_fence(fence, 1'000'000) != FenceStatus::Done) {
        ++failures;
      }
    }
  };
  auto allocator = [&]() {
    User mine;
    for (uint32_t i = 0; i < 50; ++i) {
      mf::NvMemFifoUapiGemInfo g{};
      if (gem_new(c, mine, mf::kNvmfDomainGart, 0x1000, &g) != E::Ok) {
        ++failures;
        continue;
      }
      mf::NvMemFifoUapiCpuPrep prep{dst.handle, 0};
      if (c.gem_cpu_prep(prep) != E::Ok || c.gem_close(g.handle) != E::Ok) ++failures;
    }
  };
  std::thread t1(submitter, static_cast<uint32_t>(a.channel)), t2(submitter, static_cast<uint32_t>(bch.channel)), t3(allocator);
  t1.join();
  t2.join();
  t3.join();
  CHECK(failures.load() == 0);
  CHECK(c.buffers() == 4);   // the two buffers and the two channels' notifiers
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  getparam(0x164);
  getparam(0x174);
  vm_bind_client(0x164);
  vm_bind_client(0x174);
  legacy_client();
  host_stops();
  allocation_failures();
  threads();
  return nvturingtest::report("NvTuringUapiTest");
}
