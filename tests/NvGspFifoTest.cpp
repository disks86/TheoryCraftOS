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

// Channels and engines through GSP-RM (GspRm.md 10.6, 10.7, 11): the device-info table over several pages with SW and unknown engines
// skipped and the GB20x graphics copy engines dropped, channel parameters of both versions byte by byte, the allocate/bind/schedule
// sequence with a failure at each step, the doorbell token, falcon context sizes, engine objects, the GR context plan, the first (golden)
// and a later promote with the buffers each allocates, maps and initialises, the golden-context and scrubber channels as RPC sequences
// and memory traffic, GR units and ZCULL, and out of memory at every allocation with nothing left behind.
#include <stdio.h>
#include <string.h>
#include "FakeNvGspRmRig.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFifo.hpp"

using namespace hardware::nv_gsp;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using S = NvGspRpcStatus;
constexpr uint32_t kDeviceInfo = 0x20801112, kBind = 0xa06f0104, kSchedule = 0xa06f0103, kPromote = 0x2080012b, kGrPlan = 0x20800a32,
                   kMethodBuffer = 0x20802a08, kScrubberWar = 0x20800a46, kZcull = 0x20801206;

struct ClientRig {
  RmRig rig;
  NvGspRmClient client{rig.rpc};
  explicit ClientRig(NvGspVersion v = NvGspVersion::R535) : rig(v) {
    CHECK(rig.up());
    CHECK(client.create(1, StringView("fifo")).ok());
    rig.rm.clear_logs();
  }
};

struct Entry {
  uint32_t desc, rm_type, runlist, fault, instance, pri, engine_id, chram;
  const char* name;
};

void put_entry(Bytes& page, uint32_t index, const Entry& e) {
  const size_t at = 0xc + index * 0x64;
  wr32(page, at + 0 * 4, e.desc);
  wr32(page, at + 2 * 4, e.rm_type);
  wr32(page, at + 3 * 4, e.runlist);
  wr32(page, at + 4 * 4, e.fault);
  wr32(page, at + 10 * 4, e.instance);
  wr32(page, at + 11 * 4, e.pri);
  wr32(page, at + 13 * 4, e.engine_id);
  wr32(page, at + 14 * 4, e.chram);
  memcpy(page.data() + at + 0x54, e.name, strlen(e.name));
}

// A device-info table answered in pages of `per_page` entries.
void serve_device_info(RmObjectModel& rm, std::vector<Entry> entries, uint32_t per_page) {
  rm.controls[kDeviceInfo] = [entries, per_page](Bytes& p) {
    const uint32_t base = rd32(p, 0);
    std::fill(p.begin(), p.end(), 0);
    wr32(p, 0, base);
    uint32_t n = 0;
    for (uint32_t i = base; i < entries.size() && n < per_page; ++i, ++n) put_entry(p, n, entries[i]);
    wr32(p, 4, n);
    p[8] = base + n < entries.size();
  };
}

void test_device_info() {
  ClientRig r;
  const std::vector<Entry> table = {
      {0x1000, 0x01, 0, 0x40, 0, 0x2000, 0, 0x2400, "GR0"},
      {0x2000, 0x09, 0, 0x41, 0, 0x2000, 1, 0x2400, "CE0"},   // a graphics copy engine on the GR runlist
      {0x2001, 0x0a, 1, 0x42, 1, 0x3000, 0, 0x3400, "CE1"},
      {0x3000, 0x2c, 2, 0x43, 0, 0x4000, 0, 0x4400, "SW"},    // SW (535): skipped
      {0x4000, 0x1d, 3, 0x44, 0, 0x5000, 0, 0x5400, "NVDEC0"},
      {0x5000, 0x77, 4, 0x45, 0, 0x6000, 0, 0x6400, "?"},     // unknown: skipped
      {0x6000, 0x1e, 3, 0x46, 1, 0x5000, 1, 0x5400, "NVDEC1\x01"},
  };
  serve_device_info(r.rig.rm, table, 3);
  NvGspDeviceInfo info;
  NvGspDeviceInfoResult res = nv_gsp_get_device_info(r.rig.rpc, r.client.client(), r.client.subdevice(), 0, &info);
  CHECK(res.ok());
  CHECK_EQ(r.rig.rm.count("control 0x20801112"), 3);
  CHECK(rd32(r.rig.rm.calls[0].params, 0) == 0 && rd32(r.rig.rm.calls[1].params, 0) == 3 && rd32(r.rig.rm.calls[2].params, 0) == 6);
  CHECK(r.rig.rm.calls[0].params.size() == 0xc8c && r.rig.rm.calls[0].object == r.client.subdevice());
  CHECK(info.engine_count == 5 && info.skipped_sw == 1 && info.skipped_unknown == 1 && info.skipped_grce == 0);
  CHECK(info.runlist_count == 3);
  const NvGspEngine* gr = info.find(0x01);
  CHECK(gr && gr->engine_desc == 0x1000 && gr->runlist == 0 && gr->mmu_fault_id == 0x40 && strcmp(gr->name, "GR0") == 0 &&
        gr->id.kind == NvGspEngineKind::Graphics);
  const NvGspEngine* dec1 = info.find(0x14);
  CHECK(dec1 && dec1->instance == 1 && dec1->runlist_engine_id == 1 && strcmp(dec1->name, "NVDEC1?") == 0 && dec1->id.kind == NvGspEngineKind::Nvdec);
  const NvGspRunlist* rl0 = info.runlist(0);
  CHECK(rl0 && rl0->has_gr && rl0->engines == 0x3 && rl0->pri_base == 0x2000 && rl0->chram_pri_base == 0x2400);
  const NvGspRunlist* rl3 = info.runlist(3);
  CHECK(rl3 && !rl3->has_gr && rl3->engines == ((1u << 3) | (1u << 4)));
  CHECK(info.runlist(2) == nullptr && info.find(0x22) == nullptr);

  // GB20x: CE1 has its GRCE bit but its runlist has no GR engine: dropped (and its runlist with it); CE0 stays (GR runlist).
  NvGspDeviceInfo gb;
  res = nv_gsp_get_device_info(r.rig.rpc, r.client.client(), r.client.subdevice(), 0x3, &gb);
  CHECK(res.ok() && gb.engine_count == 4 && gb.skipped_grce == 1 && gb.find(0x0a) == nullptr && gb.find(0x09) != nullptr);
  CHECK(gb.runlist_count == 2 && gb.runlist(1) == nullptr);
  const NvGspRunlist* gb3 = gb.runlist(3);
  CHECK(gb3 && gb3->engines == ((1u << 2) | (1u << 3)) && gb.engines[2].nv2080_type == 0x13);

  // Failures: RM refusing, more without progress, a count above 32, too many pages.
  r.rig.rm.control_status[kDeviceInfo] = 0x1f;
  CHECK(nv_gsp_get_device_info(r.rig.rpc, 1, 2, 0, &info).status == NvGspDeviceInfoStatus::Rpc);
  r.rig.rm.control_status.clear();
  r.rig.rm.controls[kDeviceInfo] = [](Bytes& p) {
    wr32(p, 4, 0);
    p[8] = 1;
  };
  CHECK(nv_gsp_get_device_info(r.rig.rpc, 1, 2, 0, &info).status == NvGspDeviceInfoStatus::BadReply);
  r.rig.rm.controls[kDeviceInfo] = [](Bytes& p) { wr32(p, 4, 33); };
  CHECK(nv_gsp_get_device_info(r.rig.rpc, 1, 2, 0, &info).status == NvGspDeviceInfoStatus::BadReply);
  r.rig.rm.controls[kDeviceInfo] = [](Bytes& p) {
    wr32(p, 4, 1);
    p[8] = 1;
    wr32(p, 0xc + 8, 0x2c);   // SW, skipped: the table never ends
  };
  CHECK(nv_gsp_get_device_info(r.rig.rpc, 1, 2, 0, &info).status == NvGspDeviceInfoStatus::TooMany);
  // More engines than fit: 65 COPY engines on 65 runlists.
  r.rig.rm.controls[kDeviceInfo] = [](Bytes& p) {
    const uint32_t base = rd32(p, 0);
    wr32(p, 4, 32);
    p[8] = 1;
    for (uint32_t i = 0; i < 32; ++i) wr32(p, 0xc + i * 0x64 + 8, 0x09), wr32(p, 0xc + i * 0x64 + 12, (base + i) % 8);
  };
  CHECK(nv_gsp_get_device_info(r.rig.rpc, 1, 2, 0, &info).status == NvGspDeviceInfoStatus::TooMany);
  // Truncated page.
  uint32_t entries = 0;
  bool more = false;
  Bytes page(0xc8c, 0);
  NvGspDeviceInfo direct;
  CHECK(nv_gsp_parse_device_info_page(NvGspVersion::R535, ConstByteView(page.data(), page.size()), &direct, &entries, &more) && entries == 0);
  CHECK(!nv_gsp_parse_device_info_page(NvGspVersion::R535, ConstByteView(page.data(), page.size() - 1), &direct, &entries, &more));
  // 570: SW is 0x2d, and 0x2c is NVJPEG? no: translate through the 570 table.
  wr32(page, 4, 1);
  wr32(page, 0xc + 8, 0x2d);
  NvGspDeviceInfo v570;
  CHECK(nv_gsp_parse_device_info_page(NvGspVersion::R570, ConstByteView(page.data(), page.size()), &v570, &entries, &more) && v570.skipped_sw == 1);

  // GRCE mask register.
  RegisterModel bar0("bar0", 16u << 20);
  bar0.poke(0x1040d8, 0xfffff405);
  CHECK_EQ(nv_gsp_grce_mask(*nv_gsp_chip_by_id(0x1b2), bar0), 0x005);
  CHECK_EQ(nv_gsp_grce_mask(*nv_gsp_chip_by_id(0x162), bar0), 0);
  bar0.set_dead(true);
  CHECK_EQ(nv_gsp_grce_mask(*nv_gsp_chip_by_id(0x1b2), bar0), 0);
}

NvGspChannelConfig channel_config(uint32_t chid, bool privileged) {
  NvGspChannelConfig c;
  c.chid = chid;
  c.runlist = 3;
  c.runqueue = 1;
  c.privileged = privileged;
  c.gpfifo_va = 0x2000000000ull;
  c.gpfifo_bytes = 0x10000;
  c.vaspace = 0x90f10000;
  c.engine_type = 0x09;
  c.inst_address = 0x10000000;
  c.inst_size = 0x1000;
  c.userd_address = 0x10001000;
  c.userd_size = 0x200;
  c.mthdbuf_address = 0x10002000;
  c.mthdbuf_size = 0x3000;
  return c;
}

void test_channel_params() {
  DmaArena arena;
  ByteBuffer out(arena);
  for (NvGspVersion v : {NvGspVersion::R535, NvGspVersion::R570}) {
    CHECK(nv_gsp_channel_params(v, channel_config(19, true), &out));
    const ConstByteView p = out.view();
    CHECK_EQ(p.size(), v == NvGspVersion::R535 ? 0x168 : 0x170);
    CHECK_EQ(get64(p, 0x08), 0x2000000000ull);
    CHECK_EQ(get32(p, 0x10), 0x2000);
    // runqueue 1, privileged, USERD index 19 % 8 = 3, page 19 / 8 = 2, page fixed.
    CHECK_EQ(get32(p, 0x14), (1u << 4) | (1u << 5) | (3u << 8) | (2u << 12) | (1u << 21));
    CHECK_EQ(get32(p, 0x1c), 0x90f10000);
    CHECK_EQ(get32(p, 0x80), 0x09);
    CHECK(get64(p, 0x90) == 0x10000000 && get64(p, 0x98) == 0x1000 && get32(p, 0xa0) == 2 && get32(p, 0xa4) == 1);
    CHECK(get64(p, 0xa8) == 0x10001000 && get64(p, 0xb0) == 0x200 && get32(p, 0xb8) == 2 && get32(p, 0xbc) == 1);
    CHECK(get64(p, 0xc0) == 0x10000000 && get64(p, 0xc8) == 0x200 && get32(p, 0xd0) == 2 && get32(p, 0xd4) == 1);
    CHECK(get64(p, 0xd8) == 0x10002000 && get64(p, 0xe0) == 0x3000 && get32(p, 0xe8) == 1 && get32(p, 0xec) == 0);
    CHECK_EQ(get32(p, 0xf4), 1u | (1u << 2) | (1u << 4));
    // Everything else zero: handles, error notifiers, process IDs, encryption.
    uint32_t nonzero = 0;
    for (uint64_t at = 0; at < p.size(); ++at) {
      const bool known = (at >= 0x08 && at < 0x18) || (at >= 0x1c && at < 0x20) || (at >= 0x80 && at < 0x84) || (at >= 0x90 && at < 0xf0) || (at >= 0xf4 && at < 0xf8);
      nonzero += !known && p[at] != 0;
    }
    CHECK_EQ(nonzero, 0);
    CHECK(nv_gsp_channel_params(v, channel_config(8, false), &out));
    CHECK_EQ(get32(out.view(), 0x14), (1u << 4) | (0u << 8) | (1u << 12) | (1u << 21));
    CHECK_EQ(get32(out.view(), 0xf4), 0u | (1u << 2) | (1u << 4));
  }
  // 570 channel IDs start at 1; invalid configurations.
  CHECK(!nv_gsp_channel_params(NvGspVersion::R570, channel_config(0, true), &out) && out.size() == 0);
  CHECK(nv_gsp_channel_params(NvGspVersion::R535, channel_config(0, true), &out));
  CHECK(!nv_gsp_channel_params(NvGspVersion::R535, channel_config(2048, true), &out));
  NvGspChannelConfig c = channel_config(1, true);
  c.gpfifo_bytes = 12;
  CHECK(!nv_gsp_channel_params(NvGspVersion::R535, c, &out));
  c = channel_config(1, true);
  c.runqueue = 2;
  CHECK(!nv_gsp_channel_params(NvGspVersion::R535, c, &out));
  c = channel_config(1, true);
  c.mthdbuf_size = 0;
  CHECK(!nv_gsp_channel_params(NvGspVersion::R535, c, &out));
  c = channel_config(1, true);
  c.vaspace = 0;
  CHECK(!nv_gsp_channel_params(NvGspVersion::R535, c, &out));
  c = channel_config(1, true);
  c.gpfifo_bytes = 0;
  CHECK(!nv_gsp_channel_params(NvGspVersion::R535, c, &out));
  ByteBuffer fresh(arena);
  arena.fail_after(0);
  CHECK(!nv_gsp_channel_params(NvGspVersion::R535, channel_config(1, true), &fresh));
  arena.clear_failures();
  // Doorbell tokens.
  CHECK_EQ(nv_gsp_doorbell_token(NvGspFamily::Ad10x, 3, 0x45), 0x30045);
  CHECK_EQ(nv_gsp_doorbell_token(NvGspFamily::Gb20x, 3, 0x45), 0x40030045);
  CHECK_EQ(nv_gsp_first_chid(NvGspVersion::R535), 0);
  CHECK_EQ(nv_gsp_first_chid(NvGspVersion::R570), 1);
}

void test_alloc_channel() {
  ClientRig r;
  NvGspChannelResult res = nv_gsp_alloc_channel(r.client, NvGspFamily::Ad10x, channel_config(5, false));
  CHECK(res.ok() && res.handle == 0xf1f00005 && res.doorbell_token == 0x30005);
  CHECK(r.rig.rm.order == (std::vector<std::string>{"alloc 0xf1f00005", "control 0xa06f0104", "control 0xa06f0103"}));
  CHECK(r.rig.rm.allocs.size() == 1 && r.rig.rm.allocs[0].parent == r.client.device() && r.rig.rm.allocs[0].class_id == 0xc56f &&
        r.rig.rm.allocs[0].params.size() == 0x168);
  const RmControl* bind = r.rig.rm.last_control(kBind);
  CHECK(bind && bind->object == 0xf1f00005 && bind->params.size() == 4 && rd32(bind->params, 0) == 0x09);
  const RmControl* sched = r.rig.rm.last_control(kSchedule);
  CHECK(sched && sched->object == 0xf1f00005 && sched->params.size() == 2 && sched->params[0] == 1 && sched->params[1] == 0);
  CHECK(r.client.tracks(0xf1f00005));
  NvGspChannelConfig named = channel_config(6, false);
  named.handle = 0xabc;
  CHECK(nv_gsp_alloc_channel(r.client, NvGspFamily::Gb20x, named).handle == 0xabc);
  CHECK(r.rig.rm.find_alloc(0xabc)->class_id == 0xca6f);

  // A failure at each step; a channel that was created is freed.
  const uint32_t step_cmd[] = {0, kBind, kSchedule};
  const NvGspChannelStep steps[] = {NvGspChannelStep::Alloc, NvGspChannelStep::Bind, NvGspChannelStep::Schedule};
  for (uint32_t i = 0; i < 3; ++i) {
    r.rig.rm.clear_logs();
    r.rig.rm.alloc_status.clear();
    r.rig.rm.control_status.clear();
    if (i == 0) r.rig.rm.alloc_status[0xc56f] = 0x1f;
    else r.rig.rm.control_status[step_cmd[i]] = 0x1f;
    res = nv_gsp_alloc_channel(r.client, NvGspFamily::Ad10x, channel_config(10 + i, false));
    CHECK(!res.ok() && res.failed == steps[i] && res.rm.status == S::RmInvalid && res.handle == 0);
    CHECK_EQ(r.rig.rm.count("free"), i == 0 ? 0 : 1);
    CHECK(!r.client.tracks(0xf1f00000 | (10 + i)));
  }
  r.rig.rm.clear_logs();
  res = nv_gsp_alloc_channel(r.client, NvGspFamily::Ad10x, channel_config(4096, false));
  CHECK(res.failed == NvGspChannelStep::Params && r.rig.rm.order.empty());

  // Method buffer size.
  r.rig.rm.control_status.clear();
  r.rig.rm.controls[kMethodBuffer] = [](Bytes& p) { wr32(p, 0, 0x3000); };
  uint32_t bytes = 0;
  CHECK(nv_gsp_method_buffer_size(r.client, &bytes).ok() && bytes == 0x3000);
  CHECK(r.rig.rm.last_control(kMethodBuffer)->object == r.client.subdevice());
  r.rig.rm.control_status[kMethodBuffer] = 0x1f;
  bytes = 7;
  CHECK(!nv_gsp_method_buffer_size(r.client, &bytes).ok() && bytes == 7);
}

void test_falcon_and_objects() {
  for (NvGspVersion v : {NvGspVersion::R535, NvGspVersion::R570}) {
    ClientRig r(v);
    const uint32_t cmd = v == NvGspVersion::R535 ? 0x20800a42 : 0x208001b0;
    r.rig.rm.controls[cmd] = [](Bytes& p) {
      wr32(p, 0, 3);
      wr32(p, 4 + 0 * 0x14, 0x2000), wr32(p, 4 + 0 * 0x14 + 8, 0x4000);
      wr32(p, 4 + 1 * 0x14, 0x4000), wr32(p, 4 + 1 * 0x14 + 8, 0x9000);
      wr32(p, 4 + 2 * 0x14, 0x7777), wr32(p, 4 + 2 * 0x14 + 8, 0x1);
    };
    NvGspDeviceInfo info;
    info.engine_count = 2;
    info.engines[0].engine_desc = 0x2000;
    info.engines[1].engine_desc = 0x4000;
    CHECK(nv_gsp_get_falcon_context_sizes(r.rig.rpc, {0xc1e00002, 0x5d1d0002}, &info).ok());
    CHECK(info.engines[0].context_size == 0x4000 && info.engines[1].context_size == 0x9000);
    const RmControl* k = r.rig.rm.last_control(cmd);
    CHECK(k && k->client == 0xc1e00002 && k->object == 0x5d1d0002 && k->params.size() == 0x504);
    r.rig.rm.controls[cmd] = [](Bytes& p) { wr32(p, 0, 65); };
    CHECK(nv_gsp_get_falcon_context_sizes(r.rig.rpc, {1, 2}, &info).status == S::BadReply);
    r.rig.rm.control_status[cmd] = 0x1f;
    CHECK(nv_gsp_get_falcon_context_sizes(r.rig.rpc, {1, 2}, &info).status == S::RmInvalid);

    // A falcon engine's context.
    CHECK(nv_gsp_promote_engine_context(r.client, 0xf1f00003, 3, 0x13, 0x2000100000ull, 0x9000).ok());
    k = r.rig.rm.last_control(kPromote);
    CHECK(k && k->object == r.client.subdevice() && k->params.size() == 0x230);
    if (k) {
      CHECK(rd32(k->params, 0) == 0x13 && rd32(k->params, 4) == r.client.client() && rd32(k->params, 8) == 3 && rd32(k->params, 0xc) == r.client.client() &&
            rd32(k->params, 0x10) == 0xf1f00003 && rd32(k->params, 0x14) == 0 && rd64(k->params, 0x18) == 0x2000100000ull &&
            rd64(k->params, 0x20) == 0x9000 && rd32(k->params, 0x28) == 0);
    }
    CHECK(nv_gsp_promote_engine_context(r.client, 1, 1, 0x13, 0, 0).status == S::InvalidArgument);

    // Engine objects.
    CHECK(nv_gsp_alloc_engine_object(r.client, NvGspFamily::Ad10x, 0xf1f00003, 0x50000001, 0x13).ok());
    const RmAlloc* a = r.rig.rm.find_alloc(0x50000001);
    CHECK(a && a->parent == 0xf1f00003 && a->class_id == 0xc9b0 && a->params.size() == 12 && rd32(a->params, 8) == 0);
    CHECK(nv_gsp_alloc_engine_object(r.client, NvGspFamily::Ad10x, 0xf1f00003, 0x50000002, 0x0a).ok());
    a = r.rig.rm.find_alloc(0x50000002);
    CHECK(a && a->class_id == 0xc7b5 && a->params.size() == 8 && rd32(a->params, 4) == 0x0a);
    CHECK(nv_gsp_alloc_engine_object(r.client, NvGspFamily::Ga100, 0xf1f00003, 0x50000003, 0x1b).status == S::InvalidArgument);   // no NVENC
    CHECK(nv_gsp_alloc_engine_object(r.client, NvGspFamily::Ad10x, 0xf1f00003, 0x50000004, 0x22).status == S::InvalidArgument);   // SW
  }
}

// GR context buffers, as RM reports them (property engine IDs of 11.1).
void serve_gr_plan(RmObjectModel& rm) {
  rm.controls[kGrPlan] = [](Bytes& p) {
    wr32(p, 0x00 * 8, 0x30000);    // MAIN
    wr32(p, 0x10 * 8, 0x8000);     // PATCH
    wr32(p, 0x11 * 8, 0x300000);   // BUNDLE_CB
    wr32(p, 0x0d * 8, 0x80000);    // PAGEPOOL
    wr32(p, 0x13 * 8, 0x30000);    // ATTRIBUTE_CB
    wr32(p, 0x17 * 8, 0x1000);     // FECS_EVENT
    wr32(p, 0x18 * 8, 0x3000);     // PRIV_ACCESS_MAP (RTV_CB_GLOBAL absent)
    wr32(p, 0x200 * 8 / 8, 0xdead);   // a later element: not used
  };
}

void test_gr_plan() {
  CHECK_EQ(nv_gsp_gr_page_size(0x1000), 0x1000);
  CHECK_EQ(nv_gsp_gr_page_size(0xffff), 0x1000);
  CHECK_EQ(nv_gsp_gr_page_size(0x10000), 0x10000);
  CHECK_EQ(nv_gsp_gr_page_size(0x200000), 0x200000);
  CHECK_EQ(nv_gsp_gr_page_size(0x10000000), 0x200000);
  for (NvGspVersion v : {NvGspVersion::R535, NvGspVersion::R570}) {
    ClientRig r(v);
    serve_gr_plan(r.rig.rm);
    NvGspGrContextPlan plan;
    CHECK(nv_gsp_get_gr_context_plan(r.rig.rpc, {7, 8}, &plan).ok());
    const RmControl* k = r.rig.rm.last_control(kGrPlan);
    CHECK(k && k->client == 7 && k->object == 8 && k->params.size() == (v == NvGspVersion::R535 ? 0x640u : 0x680u));
    const NvGspGrBufferPlan& main = plan.buffers[0];
    CHECK(main.size == 0x30000 + 0x40000 && main.page_size == 0x10000 && main.alignment == 0x10000 && main.promote_id == 0 && !main.global &&
          main.initialise);
    const NvGspGrBufferPlan& patch = plan.buffers[1];
    CHECK(patch.size == 0x8000 && patch.page_size == 0x1000 && patch.promote_id == 2 && patch.initialise && !patch.global);
    CHECK(plan.buffers[2].size == 0x300000 && plan.buffers[2].page_size == 0x200000 && plan.buffers[2].global && plan.buffers[2].promote_id == 3);
    CHECK(plan.buffers[3].promote_id == 4 && plan.buffers[3].size == 0x80000);
    CHECK(plan.buffers[4].size == 0x30000 && plan.buffers[4].alignment == 0x40000 && plan.buffers[4].promote_id == 5);
    CHECK(plan.buffers[5].size == 0);   // RTV_CB_GLOBAL not present
    CHECK(plan.buffers[6].promote_id == 9 && plan.buffers[6].initialise && plan.buffers[6].global);
    CHECK(plan.buffers[7].promote_id == 10 && plan.buffers[7].read_only && plan.buffers[7].size == 0x3000);
    CHECK(plan.buffers[8].promote_id == 11 && plan.buffers[8].read_only && plan.buffers[8].size == 0x3000);
    r.rig.rm.control_status[kGrPlan] = 0x1f;
    CHECK(nv_gsp_get_gr_context_plan(r.rig.rpc, {7, 8}, &plan).status == S::RmInvalid);
  }
  Bytes short_reply(0xc7, 0);
  NvGspGrContextPlan plan;
  CHECK(!nv_gsp_parse_gr_context_plan(NvGspVersion::R535, ConstByteView(short_reply.data(), short_reply.size()), &plan));
  short_reply.resize(0xc8);
  CHECK(nv_gsp_parse_gr_context_plan(NvGspVersion::R535, ConstByteView(short_reply.data(), short_reply.size()), &plan));
  CHECK(!nv_gsp_parse_gr_context_plan(NvGspVersion::R570, ConstByteView(short_reply.data(), short_reply.size()), &plan));
}

NvGspGrContextPlan make_plan(ClientRig& r) {
  serve_gr_plan(r.rig.rm);
  NvGspGrContextPlan plan;
  CHECK(nv_gsp_get_gr_context_plan(r.rig.rpc, {7, 8}, &plan).ok());
  r.rig.rm.clear_logs();
  return plan;
}

void test_promote() {
  ClientRig r;
  NvGspGrContext gr(make_plan(r));
  FakeGpuMemory mem;
  NvGspGrChannelBuffers first;
  CHECK(gr.promote(r.client, mem, 0xf1f00000, 0, 0x90f10000, &first).ok());
  CHECK(gr.has_globals());
  const RmControl* k = r.rig.rm.last_control(kPromote);
  CHECK(k != nullptr);
  if (k) {
    const Bytes& p = k->params;
    CHECK(rd32(p, 0) == 1 && rd32(p, 8) == 0 && rd32(p, 0x10) == 0xf1f00000 && rd32(p, 0x28) == 8);
    // Entries in plan order: MAIN, PATCH, BUNDLE, PAGEPOOL, ATTRIB, FECS, PRIV, UNRESTRICTED.
    const uint16_t ids[] = {0, 2, 3, 4, 5, 9, 10, 11};
    for (uint32_t i = 0; i < 8; ++i) {
      const size_t at = 0x30 + i * 0x20;
      CHECK_EQ(p[at + 0x1c] | (p[at + 0x1d] << 8), ids[i]);
      const bool init = ids[i] == 0 || ids[i] == 2 || ids[i] == 9 || ids[i] == 10 || ids[i] == 11;
      const bool nonmapped = ids[i] >= 10;
      CHECK_EQ(p[at + 0x1e], init);
      CHECK_EQ(p[at + 0x1f], nonmapped);
      CHECK((rd64(p, at + 8) != 0) == !nonmapped);
      CHECK((rd64(p, at) != 0) == init && (rd32(p, at + 0x18) == 4) == init && (rd64(p, at + 0x10) != 0) == init);
    }
    CHECK(rd64(p, 0x30 + 8 * 0x20) == 0);
  }
  CHECK_EQ(mem.vram.size(), 8);
  CHECK_EQ(mem.mappings.size(), 6);
  for (const FakeGpuMemory::Mapping& m : mem.mappings) CHECK(m.vaspace == 0x90f10000 && !m.read_only && m.va % m.alignment == 0);
  CHECK(first.entries[0].owned && first.entries[1].owned && !first.entries[2].owned && first.entries[2].mapped && !first.entries[7].mapped);

  // A later channel: only MAIN and PATCH are allocated; the globals mapped into its VA space; the restricted map once, unmapped, read-only.
  mem.log.clear();
  NvGspGrChannelBuffers later;
  CHECK(gr.promote(r.client, mem, 0xf1f00007, 7, 0x90f10007, &later).ok());
  k = r.rig.rm.last_control(kPromote);
  CHECK(k && rd32(k->params, 0x28) == 7 && rd32(k->params, 8) == 7);
  CHECK_EQ(mem.vram.size(), 10);
  CHECK_EQ(mem.mappings.size(), 6 + 7);
  if (k) {
    for (uint32_t i = 0; i < 7; ++i) {
      const size_t at = 0x30 + i * 0x20;
      const uint16_t id = k->params[at + 0x1c];
      CHECK_EQ(k->params[at + 0x1f], 0);
      CHECK_EQ(k->params[at + 0x1e], id == 0 || id == 2);
      CHECK(rd64(k->params, at + 8) != 0);
    }
  }
  CHECK(mem.mappings.back().read_only && mem.mappings.back().vaspace == 0x90f10007);
  gr.release_channel(mem, &later);
  CHECK_EQ(mem.vram.size(), 8);
  CHECK_EQ(mem.mappings.size(), 6);

  // A refused promote gives everything of that channel back; the globals stay.
  r.rig.rm.control_status[kPromote] = 0x1f;
  CHECK(gr.promote(r.client, mem, 0xf1f00008, 8, 0x90f10008, &later).status == S::RmInvalid);
  CHECK(mem.vram.size() == 8 && mem.mappings.size() == 6 && gr.has_globals());
  r.rig.rm.control_status.clear();
  gr.release_channel(mem, &first);
  gr.release_globals(mem);
  CHECK(mem.vram.empty() && mem.mappings.empty() && mem.errors.empty() && !gr.has_globals());

  // A refused first promote leaves no globals.
  r.rig.rm.control_status[kPromote] = 0x1f;
  CHECK(gr.promote(r.client, mem, 0xf1f00000, 0, 0x90f10000, &first).status == S::RmInvalid);
  CHECK(mem.vram.empty() && mem.mappings.empty() && !gr.has_globals());
  r.rig.rm.control_status.clear();
  // Out of VRAM or VA at every step.
  for (int n = 0; n < 9; ++n) {
    mem.fail_vram_after = n;
    const NvGspRmResult res = gr.promote(r.client, mem, 0xf1f00000, 0, 0x90f10000, &first);
    mem.fail_vram_after = -1;
    if (res.ok()) {
      gr.release_channel(mem, &first);
      gr.release_globals(mem);
    } else {
      CHECK(res.status == S::OutOfMemory && !gr.has_globals());
    }
    CHECK(mem.vram.empty() && mem.mappings.empty());
  }
  for (int n = 0; n < 7; ++n) {
    mem.fail_map_after = n;
    const NvGspRmResult res = gr.promote(r.client, mem, 0xf1f00000, 0, 0x90f10000, &first);
    mem.fail_map_after = -1;
    CHECK(res.status == S::OutOfMemory || (n == 6 && res.ok()));
    if (res.ok()) {
      gr.release_channel(mem, &first);
      gr.release_globals(mem);
    }
    CHECK(mem.vram.empty() && mem.mappings.empty());
  }
  CHECK(mem.errors.empty());
  // A later promote before the golden one.
  NvGspGrContextPlan empty;
  NvGspGrContext none(empty);
  CHECK(none.promote(r.client, mem, 1, 1, 1, &first).status == S::InvalidArgument);
}

void test_golden(NvGspVersion v) {
  ClientRig r(v);
  NvGspGrContext gr(make_plan(r));
  FakeGpuMemory mem;
  NvGspGoldenConfig config;
  config.method_buffer_bytes = 0x3000;
  CHECK(nv_gsp_golden_context(r.client, NvGspFamily::Ad10x, gr, mem, config).ok());
  CHECK(gr.has_globals());
  const std::vector<std::string> expected = {"alloc 0x90f10000", "control 0x90f10106", "alloc 0xf1f00000", "control 0xa06f0104", "control 0xa06f0103",
                                             "control 0x2080012b", "alloc 0x97000000", "free 0x97000000", "free 0xf1f00000", "free 0x90f10000"};
  CHECK(r.rig.rm.order == expected);
  const RmAlloc* channel = r.rig.rm.find_alloc(0xf1f00000);
  CHECK(channel != nullptr);
  if (channel) {
    const Bytes& p = channel->params;
    const uint32_t chid = v == NvGspVersion::R535 ? 0 : 1;
    CHECK_EQ(rd32(p, 0x14) & (1u << 5), 1u << 5);   // privileged
    CHECK_EQ((rd32(p, 0x14) >> 8) & 7, chid);
    CHECK(rd64(p, 0x08) == 0 && rd32(p, 0x10) == 512 && rd32(p, 0x1c) == 0x90f10000 && rd32(p, 0x80) == 1);
    const uint64_t inst = rd64(p, 0x90);
    CHECK(rd64(p, 0x98) == 0x1000 && rd64(p, 0xa8) == inst + 0x1000 && rd64(p, 0xb0) == 0x200 && rd64(p, 0xd8) == inst + 0x2000 &&
          rd64(p, 0xe0) == 0x3000);
    const RmControl* promote = r.rig.rm.last_control(kPromote);
    CHECK(promote && rd32(promote->params, 8) == chid && rd32(promote->params, 0x28) == 8);
  }
  CHECK(r.rig.rm.find_alloc(0x97000000)->class_id == 0xc997 && r.rig.rm.find_alloc(0x97000000)->parent == 0xf1f00000);
  const RmControl* pdes = r.rig.rm.last_control(0x90f10106);
  CHECK(pdes && rd32(pdes->params, 0x20) == 3);
  // What stays: the globals only; the window was released.
  CHECK_EQ(mem.vram.size(), 6);
  CHECK(mem.windows.empty() && mem.errors.empty());
  CHECK(!r.client.tracks(0xf1f00000) && !r.client.tracks(0x90f10000));
  CHECK(nv_gsp_golden_context(r.client, NvGspFamily::Ad10x, gr, mem, config).status == S::InvalidArgument);   // only once
  gr.release_globals(mem);
  CHECK(mem.vram.empty());
  // Configuration and failures at each RPC: nothing left behind.
  config.method_buffer_bytes = 0;
  CHECK(nv_gsp_golden_context(r.client, NvGspFamily::Ad10x, gr, mem, config).status == S::InvalidArgument);
  config.method_buffer_bytes = 0x20000;
  CHECK(nv_gsp_golden_context(r.client, NvGspFamily::Ad10x, gr, mem, config).status == S::InvalidArgument);
  config.method_buffer_bytes = 0x3000;
  const auto fail_at = [&](const char* what, const std::function<void()>& arm) {
    r.rig.rm.alloc_status.clear();
    r.rig.rm.control_status.clear();
    r.rig.rm.clear_logs();
    arm();
    const NvGspRmResult res = nv_gsp_golden_context(r.client, NvGspFamily::Ad10x, gr, mem, config);
    CHECK(!res.ok());
    if (res.ok()) printf("  golden failure at %s not reported\n", what);
    CHECK(!gr.has_globals() && mem.vram.empty() && mem.mappings.empty() && mem.windows.empty() && mem.errors.empty());
    CHECK(r.client.tracked_objects() == 2);   // device and subdevice
    r.rig.rm.alloc_status.clear();
    r.rig.rm.control_status.clear();
  };
  fail_at("vaspace", [&] { r.rig.rm.alloc_status[0x90f1] = 0x1f; });
  fail_at("pdes", [&] { r.rig.rm.control_status[0x90f10106] = 0x1f; });
  fail_at("channel", [&] { r.rig.rm.alloc_status[0xc56f] = 0x1f; });
  fail_at("bind", [&] { r.rig.rm.control_status[kBind] = 0x1f; });
  fail_at("promote", [&] { r.rig.rm.control_status[kPromote] = 0x1f; });
  fail_at("3d", [&] { r.rig.rm.alloc_status[0xc997] = 0x1f; });
  fail_at("window", [&] { mem.fail_window = true; });
  mem.fail_window = false;
  fail_at("inst", [&] { mem.fail_vram_after = 0; });
  mem.fail_vram_after = -1;
  // A refused free during teardown is reported, the golden context stays.
  r.rig.rm.free_status[0x97000000] = 0x1f;
  CHECK(nv_gsp_golden_context(r.client, NvGspFamily::Ad10x, gr, mem, config).status == S::RmInvalid);
  CHECK(gr.has_globals());
  r.rig.rm.free_status.clear();
  gr.release_globals(mem);
}

void test_scrubber() {
  CHECK(nv_gsp_needs_scrubber_channel(*nv_gsp_chip_by_id(0x162), NvGspVersion::R570));
  CHECK(nv_gsp_needs_scrubber_channel(*nv_gsp_chip_by_id(0x166), NvGspVersion::R570));
  CHECK(!nv_gsp_needs_scrubber_channel(*nv_gsp_chip_by_id(0x162), NvGspVersion::R535));
  CHECK(!nv_gsp_needs_scrubber_channel(*nv_gsp_chip_by_id(0x1b2), NvGspVersion::R570));
  ClientRig r(NvGspVersion::R570);
  NvGspGrContext gr(make_plan(r));
  FakeGpuMemory mem;
  NvGspScrubberChannel scrub;
  CHECK(scrub.init(r.client, NvGspFamily::Tu10x, gr, mem, 2, 0x3000).status == S::InvalidArgument);   // before the golden context
  NvGspGoldenConfig config;
  config.method_buffer_bytes = 0x3000;
  CHECK(nv_gsp_golden_context(r.client, NvGspFamily::Tu10x, gr, mem, config).ok());
  r.rig.rm.clear_logs();
  const size_t globals = mem.vram.size();
  CHECK(scrub.init(r.client, NvGspFamily::Tu10x, gr, mem, 0, 0x3000).status == S::InvalidArgument);   // 570: chid 0 is not usable
  CHECK(scrub.init(r.client, NvGspFamily::Tu10x, gr, mem, 2, 0x3000).ok());
  CHECK(scrub.active());
  CHECK(r.rig.rm.order == (std::vector<std::string>{"alloc 0xdada0042", "control 0x90f10106", "alloc 0xdada0045", "control 0xa06f0104",
                                                     "control 0xa06f0103", "control 0x2080012b", "alloc 0xdada0046", "control 0x20800a46"}));
  const RmAlloc* channel = r.rig.rm.find_alloc(0xdada0045);
  CHECK(channel && (rd32(channel->params, 0x14) & (1u << 5)) == 0 && rd32(channel->params, 0xf4) == ((1u << 2) | (1u << 4)) && channel->class_id == 0xc46f);
  const RmControl* war = r.rig.rm.last_control(kScrubberWar);
  CHECK(war && war->object == r.client.subdevice() && war->params.size() == 1 && war->params[0] == 0);
  const RmControl* promote = r.rig.rm.last_control(kPromote);
  CHECK(promote && rd32(promote->params, 0x28) == 7 && rd32(promote->params, 8) == 2);
  CHECK(r.rig.rm.find_alloc(0xdada0046)->class_id == 0xc597);
  CHECK(scrub.init(r.client, NvGspFamily::Tu10x, gr, mem, 3, 0x3000).status == S::InvalidArgument);   // already active
  r.rig.rm.clear_logs();
  CHECK(scrub.fini(r.client, gr, mem).ok());
  CHECK(r.rig.rm.order == (std::vector<std::string>{"control 0x20800a46", "free 0xdada0046", "free 0xdada0045", "free 0xdada0042"}));
  war = r.rig.rm.last_control(kScrubberWar);
  CHECK(war && war->params[0] == 1);
  CHECK(!scrub.active() && mem.vram.size() == globals && mem.windows.empty() && mem.errors.empty());
  CHECK(scrub.fini(r.client, gr, mem).ok());
  // The workaround refused: everything is taken down again.
  r.rig.rm.control_status[kScrubberWar] = 0x1f;
  CHECK(scrub.init(r.client, NvGspFamily::Tu10x, gr, mem, 2, 0x3000).status == S::RmInvalid);
  CHECK(!scrub.active() && mem.vram.size() == globals && mem.windows.empty() && !r.client.tracks(0xdada0045));
  r.rig.rm.control_status.clear();
  // A refused teardown is reported, and the rest still freed.
  CHECK(scrub.init(r.client, NvGspFamily::Tu10x, gr, mem, 2, 0x3000).ok());
  r.rig.rm.control_status[kScrubberWar] = 0x1f;
  CHECK(scrub.fini(r.client, gr, mem).status == S::RmInvalid);
  CHECK(!scrub.active() && mem.vram.size() == globals && mem.errors.empty());
  gr.release_globals(mem);
  CHECK(mem.vram.empty());
}

void test_gr_info() {
  NvGspStaticInfo info;
  info.gpc_mask = 0b1011;
  info.tpc_mask[0] = 0xf;
  info.tpc_mask[1] = 0x3;
  info.tpc_mask[2] = 0xff;   // GPC 2 is not present: not counted
  info.tpc_mask[3] = 0x1;
  CHECK_EQ(nv_gsp_gr_units(info), (7u << 8) | 3u);
  NvGspStaticInfo none;
  CHECK_EQ(nv_gsp_gr_units(none), 0);

  ClientRig r535(NvGspVersion::R535);
  NvGspZcullInfo z;
  CHECK(nv_gsp_get_zcull_info(r535.client, &z).status == S::NotInVersion);
  CHECK(r535.rig.rm.order.empty());
  ClientRig r(NvGspVersion::R570);
  r.rig.rm.controls[kZcull] = [](Bytes& p) {
    for (uint32_t i = 0; i < 10; ++i) wr32(p, i * 4, 0x100 + i);
  };
  CHECK(nv_gsp_get_zcull_info(r.client, &z).ok());
  CHECK(z.width_align == 0x100 && z.height_align == 0x101 && z.pixel_squares_by_aliquots == 0x102 && z.aliquot_total == 0x103 &&
        z.region_byte_multiplier == 0x104 && z.region_header_size == 0x105 && z.subregion_header_size == 0x106 && z.subregion_count == 0x107 &&
        z.subregion_width_align == 0x108 && z.subregion_height_align == 0x109);
  const RmControl* k = r.rig.rm.last_control(kZcull);
  CHECK(k && k->object == r.client.subdevice() && k->params.size() == 0x28);
  r.rig.rm.control_status[kZcull] = 0x1f;
  CHECK(nv_gsp_get_zcull_info(r.client, &z).status == S::RmInvalid);
}

void test_out_of_memory() {
  for (uint32_t n = 0; n < 30; ++n) {
    ClientRig r;
    NvGspGrContext gr(make_plan(r));
    FakeGpuMemory mem;
    const uint64_t device = r.rig.arena.live_device_allocations();
    r.rig.arena.fail_after(n);
    NvGspGoldenConfig config;
    config.method_buffer_bytes = 0x3000;
    const NvGspRmResult res = nv_gsp_golden_context(r.client, NvGspFamily::Ad10x, gr, mem, config);
    NvGspDeviceInfo info;
    serve_device_info(r.rig.rm, {{0x1000, 0x01, 0, 0, 0, 0, 0, 0, "GR0"}}, 1);
    const NvGspDeviceInfoResult di = nv_gsp_get_device_info(r.rig.rpc, 1, 2, 0, &info);
    r.rig.arena.clear_failures();
    CHECK(res.ok() || res.status == S::OutOfMemory);
    CHECK(di.ok() || di.rm.status == S::OutOfMemory);
    gr.release_globals(mem);
    CHECK(mem.vram.empty() && mem.mappings.empty() && mem.windows.empty() && mem.errors.empty());
    CHECK_EQ(r.rig.arena.live_device_allocations(), device);
  }
}

}  // namespace

int main() {
  test_device_info();
  test_channel_params();
  test_alloc_channel();
  test_falcon_and_objects();
  test_gr_plan();
  test_promote();
  test_golden(NvGspVersion::R535);
  test_golden(NvGspVersion::R570);
  test_scrubber();
  test_gr_info();
  test_out_of_memory();
  if (g_failed == 0) printf("NvGspFifoTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
