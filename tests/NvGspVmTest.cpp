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

// Memory management through GSP-RM (GspRm.md 9): VA-space objects of both kinds, SET/UNSET_PAGE_DIRECTORY and
// COPY_SERVER_RESERVED_PDES byte by byte, UPDATE_BAR_PDE set and clear, the BAR2 flush, usable VRAM and the RM-reserved size, ALLOC_MEMORY
// page lists, and the MMU fault buffers: the replayable registration and the shadow non-replayable queue, drained as GSP-RM would fill it
// (packets written into the pages, putIdx moved, wrap-around), with a corrupt putIdx, refused registrations and out of memory.
#include <stdio.h>
#include <string.h>
#include "FakeNvGspRmRig.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspVm.hpp"

using namespace hardware::nv_gsp;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using S = NvGspRpcStatus;

struct ClientRig {
  RmRig rig;
  NvGspRmClient client{rig.rpc};
  explicit ClientRig(NvGspVersion v = NvGspVersion::R535) : rig(v) {
    CHECK(rig.up());
    CHECK(client.create(1, StringView("vm")).ok());
    rig.rm.clear_logs();
  }
};

void test_vaspace() {
  ClientRig r;
  CHECK(nv_gsp_alloc_vaspace(r.client, 0x90f10000, true).ok());
  CHECK(nv_gsp_alloc_vaspace(r.client, 0x90f10001, false).ok());
  CHECK(r.rig.rm.allocs.size() == 2);
  if (r.rig.rm.allocs.size() == 2) {
    const RmAlloc& a = r.rig.rm.allocs[0];
    CHECK(a.parent == 0xde1d0000 && a.object == 0x90f10000 && a.class_id == 0x90f1 && a.params.size() == 0x30);
    CHECK(rd32(a.params, 0) == 0 && rd32(a.params, 4) == 8);
    CHECK(rd32(r.rig.rm.allocs[1].params, 4) == 0);
  }
  CHECK(r.client.tracks(0x90f10000));

  // SET_PAGE_DIRECTORY on the device.
  NvGspPageDirectory dir;
  dir.address = 0x12345000;
  dir.entries = 4;
  dir.aperture = NvGspAperture::SysmemNoncoherent;
  CHECK(nv_gsp_set_page_directory(r.client, 0x90f10000, dir).ok());
  const RmControl* k = r.rig.rm.last_control(0x801813);
  CHECK(k != nullptr && k->object == 0xde1d0000 && k->params.size() == 0x20);
  if (k) {
    CHECK_EQ(rd64(k->params, 0), 0x12345000);
    CHECK_EQ(rd32(k->params, 8), 4);
    CHECK_EQ(rd32(k->params, 0xc), 2);
    CHECK_EQ(rd32(k->params, 0x10), 0x90f10000);
    CHECK(rd32(k->params, 0x14) == 0 && rd32(k->params, 0x18) == 0 && rd32(k->params, 0x1c) == 0);
  }
  dir.aperture = NvGspAperture::Vidmem;
  CHECK(nv_gsp_set_page_directory(r.client, 0x90f10000, dir).ok());
  CHECK(rd32(r.rig.rm.last_control(0x801813)->params, 0xc) == 0);
  dir.entries = 0;
  CHECK(nv_gsp_set_page_directory(r.client, 0x90f10000, dir).status == S::InvalidArgument);
  dir.entries = 1;
  dir.aperture = static_cast<NvGspAperture>(3);
  CHECK(nv_gsp_set_page_directory(r.client, 0x90f10000, dir).status == S::InvalidArgument);
  CHECK(nv_gsp_unset_page_directory(r.client, 0x90f10000).ok());
  k = r.rig.rm.last_control(0x801814);
  CHECK(k != nullptr && k->object == 0xde1d0000 && k->params.size() == 8 && rd32(k->params, 0) == 0x90f10000 && rd32(k->params, 4) == 0);

  // COPY_SERVER_RESERVED_PDES on the VA space.
  const NvGspPdeLevel levels[] = {{0x1000000, 0x20, 47}, {0x1001000, 0x1000, 38}, {0x1002000, 0x1000, 29}};
  CHECK(nv_gsp_copy_server_reserved_pdes(r.client, 0x90f10001, ArrayView<const NvGspPdeLevel>(levels, 3)).ok());
  k = r.rig.rm.last_control(0x90f10106);
  CHECK(k != nullptr && k->object == 0x90f10001 && k->params.size() == 0xb8);
  if (k) {
    CHECK_EQ(rd64(k->params, 0x08), 0x20000000);
    CHECK_EQ(rd64(k->params, 0x10), 0x100000000ull);
    CHECK_EQ(rd64(k->params, 0x18), 0x11fffffffull);
    CHECK_EQ(rd32(k->params, 0x20), 3);
    for (uint32_t i = 0; i < 3; ++i) {
      const size_t at = 0x28 + i * 24;
      CHECK(rd64(k->params, at) == levels[i].address && rd64(k->params, at + 8) == levels[i].size && rd32(k->params, at + 16) == 1 &&
            rd32(k->params, at + 20) == levels[i].page_shift);
    }
    CHECK(rd64(k->params, 0x28 + 3 * 24) == 0);
  }
  CHECK(nv_gsp_copy_server_reserved_pdes(r.client, 0x90f10001, ArrayView<const NvGspPdeLevel>()).status == S::InvalidArgument);
  NvGspPdeLevel seven[7] = {};
  for (NvGspPdeLevel& l : seven) l = {0x1000, 8, 12};
  CHECK(nv_gsp_copy_server_reserved_pdes(r.client, 0x90f10001, ArrayView<const NvGspPdeLevel>(seven, 7)).status == S::InvalidArgument);
  CHECK(nv_gsp_copy_server_reserved_pdes(r.client, 0x90f10001, ArrayView<const NvGspPdeLevel>(seven, 6)).ok());
  seven[2].size = 0;
  CHECK(nv_gsp_copy_server_reserved_pdes(r.client, 0x90f10001, ArrayView<const NvGspPdeLevel>(seven, 6)).status == S::InvalidArgument);
  // RM refusing.
  r.rig.rm.control_status[0x90f10106] = 0x1f;
  CHECK(nv_gsp_copy_server_reserved_pdes(r.client, 0x90f10001, ArrayView<const NvGspPdeLevel>(levels, 3)).status == S::RmInvalid);
  r.rig.rm.alloc_status[0x90f1] = 0x51;
  CHECK(nv_gsp_alloc_vaspace(r.client, 0x90f10002, true).status == S::RmNoMemory);
  CHECK(!r.client.tracks(0x90f10002));
}

void test_bar() {
  for (NvGspVersion v : {NvGspVersion::R535, NvGspVersion::R570}) {
    RmRig rig(v);
    CHECK(rig.up());
    CHECK(nv_gsp_update_bar_pde(rig.rpc, kBarTypeBar2, 0xabcdef0000000003ull) == S::Ok);
    CHECK(rig.rm.others.size() == 1);
    if (rig.rm.others.size() == 1) {
      const RmOther& o = rig.rm.others[0];
      CHECK_EQ(o.function, 70);
      CHECK(o.sequence != 0);
      CHECK(o.payload.size() == 24 && rd32(o.payload, 0) == 1 && rd32(o.payload, 4) == 0 && rd64(o.payload, 8) == 0xabcdef0000000003ull &&
            rd64(o.payload, 16) == 47);
    }
    CHECK(nv_gsp_update_bar_pde(rig.rpc, kBarTypeBar2, 0) == S::Ok);
    CHECK(rig.rm.others.size() == 2 && rd64(rig.rm.others[1].payload, 8) == 0);
    CHECK(nv_gsp_update_bar_pde(rig.rpc, kBarTypeBar1, 5, 40) == S::Ok);
    CHECK(rd32(rig.rm.others[2].payload, 0) == 0 && rd64(rig.rm.others[2].payload, 16) == 40);
    CHECK(nv_gsp_update_bar_pde(rig.rpc, 2, 0) == S::InvalidArgument);
    CHECK(nv_gsp_update_bar_pde(rig.rpc, 1, 0, 64) == S::InvalidArgument);
    rig.rm.rpc_result[70] = 0x1f;
    CHECK(nv_gsp_update_bar_pde(rig.rpc, kBarTypeBar2, 1) == S::Transport);
    rig.rm.no_reply.insert(70);
    CHECK(nv_gsp_update_bar_pde(rig.rpc, kBarTypeBar2, 1) == S::Timeout);
  }
  RegisterModel bar2("bar2", 1u << 20);
  nv_gsp_bar2_flush(bar2, 0x100);
  CHECK(bar2.read_count(0x100) == 1 && bar2.writes().empty());
}

void test_vram_layout() {
  NvGspStaticInfo info;
  info.region_count = 3;
  info.regions[0] = {0, 0x7fffffff, 0, 0, false, false, false};          // usable
  info.regions[1] = {0x80000000, 0x8fffffff, 0x1000, 0, false, false, false};   // reserved
  info.regions[2] = {0x90000000, 0x9fffffff, 0, 0, false, false, true};  // protected
  NvGspVramLayout l;
  CHECK(nv_gsp_vram_layout(info, 0xa0000000, &l));
  CHECK(l.usable_bytes == 0x80000000 && l.usable_end == 0x80000000 && l.rm_reserved == 0x20000000);
  CHECK(!nv_gsp_vram_layout(info, 0x7fff0000, &l));   // a usable region past the non-WPR heap
  info.regions[2].protected_region = false;
  CHECK(nv_gsp_vram_layout(info, 0xa0000000, &l) && l.usable_bytes == 0x90000000 && l.usable_end == 0xa0000000 && l.rm_reserved == 0);
  info.regions[0].limit = 0;
  info.regions[0].base = 0x10;
  CHECK(!nv_gsp_vram_layout(info, 0xa0000000, &l));   // limit below base
  NvGspStaticInfo none;
  CHECK(!nv_gsp_vram_layout(none, 0x1000, &l));
}

void test_alloc_memory() {
  CHECK_EQ(nv_gsp_sysmem_list_flags(), 0x40000010u);
  CHECK_EQ(nv_gsp_vidmem_list_flags(), 0x40000200u);
  DmaArena list_arena;
  List<uint64_t> pages(list_arena);
  CHECK(nv_gsp_contiguous_pages(0x100000, 0x3000, &pages) && pages.count() == 3 && pages[2] == 0x102000);
  CHECK(!nv_gsp_contiguous_pages(0x100800, 0x3000, &pages));
  CHECK(!nv_gsp_contiguous_pages(0x100000, 0x3001, &pages));
  CHECK(!nv_gsp_contiguous_pages(0x100000, 0, &pages));
  CHECK(!nv_gsp_contiguous_pages(0x100000, 0x10000ull * 4096, &pages));
  CHECK(!nv_gsp_contiguous_pages(~0xfffull, 0x2000, &pages));

  RmRig rig;
  CHECK(rig.up());
  const uint64_t scattered[] = {0x5000, 0x9000, 0x2000};
  NvGspMemoryList list;
  list.class_id = kMemoryListSystem;
  list.flags = nv_gsp_sysmem_list_flags();
  list.length = 3 * 4096;
  list.pages = ArrayView<const uint64_t>(scattered, 3);
  CHECK(nv_gsp_alloc_memory(rig.rpc, 0xc1d00001, 0xde1d0000, 0xcaf00003, list) == S::Ok);
  CHECK(rig.rm.others.size() == 1);
  if (rig.rm.others.size() == 1) {
    const Bytes& p = rig.rm.others[0].payload;
    CHECK_EQ(rig.rm.others[0].function, 4);
    CHECK_EQ(p.size(), 0x38 + 3 * 8);
    CHECK(rd32(p, 0) == 0xc1d00001 && rd32(p, 4) == 0xde1d0000 && rd32(p, 8) == 0xcaf00003 && rd32(p, 0xc) == 0x81);
    CHECK(rd32(p, 0x10) == 0x40000010 && rd32(p, 0x14) == 0 && rd32(p, 0x18) == 0 && rd64(p, 0x20) == 0x3000 && rd32(p, 0x28) == 3);
    CHECK_EQ(rd32(p, 0x30), 3u << 16);
    CHECK(rd64(p, 0x38) == 5 && rd64(p, 0x40) == 9 && rd64(p, 0x48) == 2);
  }
  CHECK(nv_gsp_contiguous_pages(0x80000000, 0x2000, &pages));
  list.class_id = kMemoryListFbmem;
  list.flags = nv_gsp_vidmem_list_flags();
  list.format = kVramListFormat;
  list.length = 0x2000;
  list.pages = pages.view();
  CHECK(nv_gsp_alloc_memory(rig.rpc, 1, 2, 0xcaf00004, list) == S::Ok);
  CHECK(rd32(rig.rm.others[1].payload, 0x18) == 6 && rd64(rig.rm.others[1].payload, 0x38) == 0x80000 && rd64(rig.rm.others[1].payload, 0x40) == 0x80001);
  // Invalid lists send nothing.
  const size_t sent = rig.rm.others.size();
  list.length = 0x3000;
  CHECK(nv_gsp_alloc_memory(rig.rpc, 1, 2, 3, list) == S::InvalidArgument);
  list.pages = ArrayView<const uint64_t>();
  list.length = 0;
  CHECK(nv_gsp_alloc_memory(rig.rpc, 1, 2, 3, list) == S::InvalidArgument);
  const uint64_t odd[] = {0x1000, 0x2800};
  list.pages = ArrayView<const uint64_t>(odd, 2);
  list.length = 0x2000;
  CHECK(nv_gsp_alloc_memory(rig.rpc, 1, 2, 3, list) == S::InvalidArgument);
  std::vector<uint64_t> many(0x10000, 0x1000);
  list.pages = ArrayView<const uint64_t>(many.data(), many.size());
  list.length = many.size() * 4096;
  CHECK(nv_gsp_alloc_memory(rig.rpc, 1, 2, 3, list) == S::InvalidArgument);
  CHECK_EQ(rig.rm.others.size(), sent);
  // The largest list (0xffff pages) is carried (in continuation records).
  many.resize(0xffff);
  list.pages = ArrayView<const uint64_t>(many.data(), many.size());
  list.length = many.size() * 4096;
  const NvGspRpcStatus big = nv_gsp_alloc_memory(rig.rpc, 1, 2, 3, list);
  CHECK(big == S::Ok);
  if (big != S::Ok || rig.rm.others.size() != sent + 1) printf("  big: status %u, %zu records\n", unsigned(big), rig.rm.others.size() - sent);
  CHECK(rig.rm.others.size() == sent + 1 && rig.rm.others.back().payload.size() == 0x38 + 0xffff * 8 &&
        rd32(rig.rm.others.back().payload, 0x30) == 0xffffu << 16);
  // A refused list, and no reply.
  list.pages = ArrayView<const uint64_t>(scattered, 3);
  list.length = 0x3000;
  rig.rm.rpc_result[4] = 0x1f;
  CHECK(nv_gsp_alloc_memory(rig.rpc, 1, 2, 3, list) == S::Transport);
  rig.rm.no_reply.insert(4);
  CHECK(nv_gsp_alloc_memory(rig.rpc, 1, 2, 3, list) == S::Timeout);
}

void test_gmmu_info() {
  RmRig rig;
  CHECK(rig.up());
  rig.rm.controls[kCtrlGmmuGetStaticInfo] = [](Bytes& p) {
    wr32(p, 0, 0x20000);
    wr32(p, 4, 0);
    wr32(p, 8, 0x10000);
    wr32(p, 12, 0x40);
  };
  NvGspGmmuStaticInfo info;
  CHECK(nv_gsp_gmmu_static_info(rig.rpc, 0xc1e00002, 0x5d1d0002, &info).ok());
  CHECK(info.replayable_size == 0x20000 && info.replayable_metadata_size == 0 && info.non_replayable_size == 0x10000 &&
        info.non_replayable_metadata_size == 0x40);
  const RmControl* k = rig.rm.last_control(kCtrlGmmuGetStaticInfo);
  CHECK(k && k->client == 0xc1e00002 && k->object == 0x5d1d0002 && k->params.size() == 16);
  rig.rm.control_status[kCtrlGmmuGetStaticInfo] = 0x56;
  CHECK(nv_gsp_gmmu_static_info(rig.rpc, 1, 2, &info).status == S::RmInvalid);
}

void test_replayable() {
  RmRig rig;
  CHECK(rig.up());
  const NvGspInternal internal{0xc1e00002, 0x5d1d0002};
  const uint64_t base = rig.arena.live_device_allocations();
  NvGspReplayableFaultBuffer buffer(rig.arena);
  CHECK(buffer.setup(rig.rpc, internal, 257 * 4096, 0, 0).status == S::InvalidArgument);
  CHECK(buffer.setup(rig.rpc, internal, 0, 0, 0).status == S::InvalidArgument);
  CHECK(buffer.setup(rig.rpc, internal, 3 * 4096 + 100, 0xc1d00001, 0xc3690000).ok());
  CHECK(buffer.registered() && buffer.memory().page_count() == 4);
  const RmControl* k = rig.rm.last_control(kCtrlGmmuRegisterFaultBuffer);
  CHECK(k && k->client == internal.client && k->object == internal.subdevice && k->params.size() == 0x810);
  if (k) {
    CHECK(rd32(k->params, 0) == 0xc1d00001 && rd32(k->params, 4) == 0xc3690000 && rd32(k->params, 8) == 3 * 4096 + 100);
    for (uint32_t i = 0; i < 4; ++i) CHECK_EQ(rd64(k->params, 0x10 + i * 8), buffer.memory().page_address(i));
    CHECK_EQ(rd64(k->params, 0x10 + 4 * 8), 0);
  }
  CHECK(buffer.setup(rig.rpc, internal, 4096, 0, 0).status == S::InvalidArgument);   // already registered
  // Unregister refused: the memory stays.
  rig.rm.control_status[kCtrlGmmuUnregisterFaultBuffer] = 0x1f;
  CHECK(buffer.teardown(rig.rpc, internal).status == S::RmInvalid);
  CHECK(buffer.registered() && rig.arena.live_device_allocations() > base);
  rig.rm.control_status.clear();
  CHECK(buffer.teardown(rig.rpc, internal).ok());
  k = rig.rm.last_control(kCtrlGmmuUnregisterFaultBuffer);
  CHECK(k && k->params.empty());
  CHECK(!buffer.registered());
  CHECK_EQ(rig.arena.live_device_allocations(), base);
  CHECK(buffer.teardown(rig.rpc, internal).ok());
  // Registration refused: nothing stays.
  rig.rm.control_status[kCtrlGmmuRegisterFaultBuffer] = 0x1f;
  CHECK(buffer.setup(rig.rpc, internal, 4096, 0, 0).status == S::RmInvalid);
  CHECK(!buffer.registered());
  CHECK_EQ(rig.arena.live_device_allocations(), base);
}

// GSP-RM's side of the shadow queue: write packets at putIdx and move it.
struct ShadowWriter {
  NvGspShadowFaultQueue& queue;
  uint8_t* header() const { return reinterpret_cast<uint8_t*>(queue.header_address()); }
  uint64_t get() const {
    uint64_t v;
    memcpy(&v, header() + 0x40, 8);
    return v;
  }
  uint64_t put() const {
    uint64_t v;
    memcpy(&v, header() + 0x80, 8);
    return v;
  }
  void set_put(uint64_t v) { memcpy(header() + 0x80, &v, 8); }
  bool post(uint8_t tag) {
    const uint64_t p = put();
    const uint64_t next = (p + 1) % queue.capacity();
    if (next == get()) return false;   // full: one slot stays empty
    const uint64_t at = p * 32;
    uint8_t* page = reinterpret_cast<uint8_t*>(queue.memory().page_address(at / 4096));
    memset(page + at % 4096, tag, 32);
    set_put(next);
    return true;
  }
};

void test_shadow() {
  RmRig rig;
  CHECK(rig.up());
  const NvGspInternal internal{0xc1e00002, 0x5d1d0002};
  const uint64_t base = rig.arena.live_device_allocations();
  NvGspShadowFaultQueue queue(rig.arena);
  uint32_t seen = 0;
  CHECK(queue.drain([&](ConstByteView) { ++seen; }) == NvGspShadowFaultQueue::Drain::NotRegistered);
  CHECK(queue.setup(rig.rpc, internal, 3001 * 4096, 0).status == S::InvalidArgument);
  CHECK(queue.setup(rig.rpc, internal, 32, 0).status == S::InvalidArgument);
  CHECK(queue.setup(rig.rpc, internal, 4096, 0, 2).status == S::InvalidArgument);
  CHECK(queue.setup(rig.rpc, internal, 8 * 32 + 4096, 0x40).ok());   // two pages of buffer, plus metadata
  CHECK(queue.registered() && queue.capacity() == (8 * 32 + 4096) / 32);
  // The header.
  const uint8_t* h = reinterpret_cast<const uint8_t*>(queue.header_address());
  uint64_t v;
  memcpy(&v, h + 0x00, 8);
  CHECK_EQ(v, queue.capacity());
  memcpy(&v, h + 0x18, 8);
  CHECK_EQ(v, 32);
  memcpy(&v, h + 0x40, 8);
  CHECK_EQ(v, 0);
  memcpy(&v, h + 0x80, 8);
  CHECK_EQ(v, 0);
  // The registration.
  const RmControl* k = rig.rm.last_control(kCtrlGmmuRegisterShadowFaultBuffer);
  CHECK(k && k->params.size() == 0x5de0);
  if (k) {
    CHECK_EQ(rd64(k->params, 0), queue.header_address());
    CHECK_EQ(rd32(k->params, 8), 8 * 32 + 4096);
    CHECK_EQ(rd32(k->params, 0xc), 0x40);
    CHECK_EQ(queue.memory().page_count(), 2);
    CHECK(rd64(k->params, 0x10) == queue.memory().page_address(0) && rd64(k->params, 0x18) == queue.memory().page_address(1) && rd64(k->params, 0x20) == 0);
    CHECK(rd32(k->params, 0x5dd0) == 0 && rd64(k->params, 0x5dd8) == 0);
  }
  // Drain: in order, getIdx follows, and it wraps around the capacity.
  ShadowWriter gsp{queue};
  std::vector<uint8_t> tags;
  const auto sink = [&](ConstByteView p) {
    CHECK(p.size() == 32);
    tags.push_back(p[0]);
    bool same = true;
    for (uint8_t b : p) same &= b == p[0];
    CHECK(same);
  };
  CHECK(queue.drain(sink) == NvGspShadowFaultQueue::Drain::Ok && tags.empty());
  uint8_t tag = 1;
  for (uint32_t round = 0; round < 5; ++round) {
    tags.clear();
    std::vector<uint8_t> posted;
    for (uint32_t i = 0; i < 100 && gsp.post(tag); ++i) posted.push_back(tag++);
    CHECK(queue.drain(sink) == NvGspShadowFaultQueue::Drain::Ok);
    CHECK(tags == posted);
    CHECK_EQ(gsp.get(), gsp.put());
  }
  CHECK(queue.drained() > 3 * queue.capacity());
  // A corrupt putIdx: reported, nothing consumed.
  const uint64_t get = gsp.get();
  gsp.set_put(queue.capacity());
  tags.clear();
  CHECK(queue.drain(sink) == NvGspShadowFaultQueue::Drain::Corrupt);
  CHECK(tags.empty() && gsp.get() == get);
  gsp.set_put(get);
  // Teardown with the type; a refusal keeps the memory.
  rig.rm.control_status[kCtrlGmmuUnregisterShadowFaultBuffer] = 0x1f;
  CHECK(queue.teardown(rig.rpc, internal).status == S::RmInvalid);
  CHECK(queue.registered());
  rig.rm.control_status.clear();
  CHECK(queue.teardown(rig.rpc, internal).ok());
  k = rig.rm.last_control(kCtrlGmmuUnregisterShadowFaultBuffer);
  CHECK(k && k->params.size() == 4 && rd32(k->params, 0) == 0);
  CHECK_EQ(rig.arena.live_device_allocations(), base);
  // The replayable type, and a refused registration.
  CHECK(queue.setup(rig.rpc, internal, 4096, 0, kShadowTypeReplayable).ok());
  CHECK(rd32(rig.rm.last_control(kCtrlGmmuRegisterShadowFaultBuffer)->params, 0x5dd0) == 1);
  CHECK(queue.teardown(rig.rpc, internal).ok());
  CHECK(rd32(rig.rm.last_control(kCtrlGmmuUnregisterShadowFaultBuffer)->params, 0) == 1);
  rig.rm.control_status[kCtrlGmmuRegisterShadowFaultBuffer] = 0x1f;
  CHECK(queue.setup(rig.rpc, internal, 4096, 0).status == S::RmInvalid);
  CHECK(!queue.registered());
  CHECK_EQ(rig.arena.live_device_allocations(), base);
}

void test_out_of_memory() {
  for (uint32_t n = 0; n < 12; ++n) {
    RmRig rig;
    CHECK(rig.up());
    const NvGspInternal internal{1, 2};
    const uint64_t base = rig.arena.live_device_allocations();
    NvGspShadowFaultQueue queue(rig.arena);
    NvGspReplayableFaultBuffer buffer(rig.arena);
    rig.arena.fail_after(n);
    const NvGspRmResult a = queue.setup(rig.rpc, internal, 4096, 0);
    const NvGspRmResult b = buffer.setup(rig.rpc, internal, 8192, 0, 0);
    rig.arena.clear_failures();
    CHECK(a.ok() || a.status == S::OutOfMemory);
    CHECK(b.ok() || b.status == S::OutOfMemory);
    CHECK(queue.teardown(rig.rpc, internal).ok());
    CHECK(buffer.teardown(rig.rpc, internal).ok());
    CHECK_EQ(rig.arena.live_device_allocations(), base);
  }
}

}  // namespace

int main() {
  test_vaspace();
  test_bar();
  test_vram_layout();
  test_alloc_memory();
  test_gmmu_info();
  test_replayable();
  test_shadow();
  test_out_of_memory();
  if (g_failed == 0) printf("NvGspVmTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
