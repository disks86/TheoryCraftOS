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

// RM objects (GspRm.md 13, 14.3, 17.1, 17.2) and the generated tables of 10.6 and GspRm.ControlCalls.md: the per-family classes against
// the document's tables, the RM-to-NV2080 engine translation of both versions, the control-call table and its 535.113.01 numbers, the
// engine-object parameters byte by byte, the client/device/subdevice allocation of both versions over the real RPC engine, object tracking
// and teardown order, event objects (allocation, enabling, routing of POST_EVENT, hotplug and DP IRQ data) with every failure and
// truncation, and out of memory at every allocation.
#include <stdio.h>
#include <string.h>
#include "FakeNvGspRmRig.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspObjects.hpp"

using namespace hardware::nv_gsp;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using S = NvGspRpcStatus;
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

void test_classes() {
  // 17.1
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Tu10x).usermode, 0xc461);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Tu11x).gpfifo, 0xc46f);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Ga100).gpfifo, 0xc56f);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Ad10x).usermode, 0xc561);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gh100).gpfifo, 0xc86f);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gb10x).usermode, 0xc661);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gb10x).gpfifo, 0xc96f);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gb10x).inline_to_memory, 0xcd40);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gb20x).usermode, 0xc761);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gb20x).gpfifo, 0xca6f);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gh100).inline_to_memory, 0xa140);
  for (uint32_t f = 0; f <= static_cast<uint32_t>(NvGspFamily::Gb20x); ++f) CHECK_EQ(nv_gsp_classes(static_cast<NvGspFamily>(f)).twod, 0x902d);
  // 13
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Ga100).copy, 0xc6b5);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Ad10x).copy, 0xc7b5);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Ad10x).nvdec, 0xc9b0);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gh100).nvdec, 0xb8b0);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gh100).nvenc, 0);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gb20x).nvjpg, 0xcfd1);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Tu10x).ofa, 0);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Ga10x).ofa, 0xc7fa);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gh100).threed, 0xcb97);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gb20x).compute, 0xcec0);
  CHECK_EQ(nv_gsp_engine_class(NvGspFamily::Gb10x, NvGspEngineKind::Nvjpg), 0xcdd1);
  CHECK_EQ(nv_gsp_engine_class(NvGspFamily::Ga100, NvGspEngineKind::Nvenc), 0);
  CHECK_EQ(nv_gsp_engine_class(NvGspFamily::Ga100, NvGspEngineKind::Other), 0);
  // 12.1
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Tu10x).disp_root, 0xc570);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Ad10x).disp_core, 0xc77d);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Ad10x).disp_window, 0xc67e);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gb20x).disp_caps, 0xca73);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Gh100).disp_root, 0);
  CHECK_EQ(nv_gsp_classes(NvGspFamily::Ga100).disp_cursor, 0);
}

void test_engine_types() {
  using V = NvGspVersion;
  CHECK(nv_gsp_nv2080_engine_type(V::R535, 0x01).value_or(0) == 0x01);
  CHECK(nv_gsp_nv2080_engine_type(V::R535, 0x09).value_or(0) == 0x09);
  CHECK(nv_gsp_nv2080_engine_type(V::R535, 0x1d).value_or(0) == 0x13);   // NVDEC0
  CHECK(nv_gsp_nv2080_engine_type(V::R535, 0x35).value_or(0) == 0x2b);   // NVJPEG0 (535)
  CHECK(nv_gsp_nv2080_engine_type(V::R570, 0x36).value_or(0) == 0x2b);   // NVJPEG0 (570)
  CHECK(nv_gsp_nv2080_engine_type(V::R535, 0x3d).value_or(0) == 0x33);   // OFA
  CHECK(nv_gsp_nv2080_engine_type(V::R570, 0x3e).value_or(0) == 0x33);   // OFA0
  CHECK(nv_gsp_nv2080_engine_type(V::R570, 0x3f).value_or(0) == 0x3e);   // OFA1
  CHECK(nv_gsp_nv2080_engine_type(V::R570, 0x13).value_or(0) == 0x34);   // COPY10
  CHECK(nv_gsp_nv2080_engine_type(V::R570, 0x28).value_or(0) == 0x3f);   // NVENC3
  CHECK(!nv_gsp_nv2080_engine_type(V::R570, 0x40).has_value());          // RESERVED40
  CHECK(!nv_gsp_nv2080_engine_type(V::R535, 0x0).has_value());
  CHECK(!nv_gsp_nv2080_engine_type(V::R535, 0x3e).has_value());
  CHECK(!nv_gsp_nv2080_engine_type(V::R535, 0xffffffffu).has_value());
  CHECK_EQ(nv_gsp_rm_engine_type_sw(V::R535), 0x2c);
  CHECK_EQ(nv_gsp_rm_engine_type_sw(V::R570), 0x2d);

  NvGspEngineId id = nv_gsp_engine_id(V::R570, 0x34);
  CHECK(id.kind == NvGspEngineKind::Copy && id.instance == 10);
  CHECK(nv_gsp_engine_id(V::R535, 0x34).kind == NvGspEngineKind::Other);
  id = nv_gsp_engine_id(V::R535, 0x12);
  CHECK(id.kind == NvGspEngineKind::Copy && id.instance == 9);
  id = nv_gsp_engine_id(V::R535, 0x14);
  CHECK(id.kind == NvGspEngineKind::Nvdec && id.instance == 1);
  id = nv_gsp_engine_id(V::R570, 0x3f);
  CHECK(id.kind == NvGspEngineKind::Nvenc && id.instance == 3);
  id = nv_gsp_engine_id(V::R570, 0x3e);
  CHECK(id.kind == NvGspEngineKind::Ofa && id.instance == 1);
  CHECK(nv_gsp_engine_id(V::R535, 0x08).kind == NvGspEngineKind::Graphics);
  CHECK(nv_gsp_engine_id(V::R535, 0x22).kind == NvGspEngineKind::Other);   // SW
  CHECK(nv_gsp_engine_id(V::R535, 0).kind == NvGspEngineKind::Other);
}

void test_control_table() {
  // Sorted, and every entry found by its number.
  for (uint32_t i = 1; i < kControlCallCount; ++i) CHECK(kControlCalls[i - 1].number <= kControlCalls[i].number);
  uint32_t misses = 0;
  for (uint32_t i = 0; i < kControlCallCount; ++i) {
    const NvGspControlCallEntry* e = nv_gsp_find_control(kControlCalls[i].number);
    misses += e == nullptr || e->number != kControlCalls[i].number;
  }
  CHECK_EQ(misses, 0);
  const NvGspControlCallEntry* promote = nv_gsp_find_control(0x2080012b);
  CHECK(promote != nullptr && strcmp(promote->name, "GPU_PROMOTE_CTX") == 0 && promote->nouveau && (promote->flags & kCtrlToGsp) != 0 &&
        promote->privilege == NvGspCtrlPrivilege::Admin && promote->number_535 == 0x2080012b);
  CHECK(promote != nullptr && promote->params_bytes == 0x230);
  const NvGspControlCallEntry* manual = nv_gsp_find_control(0x731365);
  CHECK(manual != nullptr && manual->params_bytes != kCtrlNoSize);
  const NvGspControlCallEntry* dup = nv_gsp_find_control(0x2080132a);
  CHECK(dup != nullptr && (dup->flags & kCtrlNotExported) != 0);
  CHECK(nv_gsp_find_control(0x12345678) == nullptr);
  CHECK(nv_gsp_find_control(0) == nullptr);
  CHECK(nv_gsp_find_control(0xffffffffu) == nullptr);
  // 17.3: renumbered display controls, and a 570-only call.
  CHECK(nv_gsp_control_number(NvGspVersion::R535, 0x730107).value_or(0) == 0x730120);
  CHECK(nv_gsp_control_number(NvGspVersion::R535, 0x73010c).value_or(0) == 0x730126);
  CHECK(nv_gsp_control_number(NvGspVersion::R570, 0x730107).value_or(0) == 0x730107);
  CHECK(!nv_gsp_control_number(NvGspVersion::R535, 0x208001b0).has_value());
  CHECK(nv_gsp_control_number(NvGspVersion::R535, 0x2080012b).value_or(0) == 0x2080012b);
  CHECK(!nv_gsp_control_number(NvGspVersion::R535, 0x12345678).has_value());
  // A call kernel RM does not export has no privilege; every exported one has one.
  uint32_t wrong = 0;
  for (uint32_t i = 0; i < kControlCallCount; ++i) {
    const bool not_exported = (kControlCalls[i].flags & kCtrlNotExported) != 0;
    wrong += not_exported != (kControlCalls[i].privilege == NvGspCtrlPrivilege::None);
  }
  CHECK_EQ(wrong, 0);
}

void test_engine_params() {
  DmaArena arena;
  ByteBuffer out(arena);
  CHECK(nv_gsp_engine_object_params(NvGspVersion::R535, 0x0b, &out));   // COPY2
  CHECK(out.size() == 8 && get32(out.view(), 0) == 1 && get32(out.view(), 4) == 0x0b);
  CHECK(nv_gsp_engine_object_params(NvGspVersion::R570, 0x35, &out));   // COPY11
  CHECK(out.size() == 8 && get32(out.view(), 4) == 0x35);
  CHECK(nv_gsp_engine_object_params(NvGspVersion::R535, 0x15, &out));   // NVDEC2
  CHECK(out.size() == 12 && get32(out.view(), 0) == 12 && get32(out.view(), 4) == 0 && get32(out.view(), 8) == 2);
  CHECK(nv_gsp_engine_object_params(NvGspVersion::R535, 0x1c, &out));   // NVENC1
  CHECK(out.size() == 12 && get32(out.view(), 8) == 1);
  CHECK(nv_gsp_engine_object_params(NvGspVersion::R570, 0x2d, &out));   // NVJPEG2
  CHECK(out.size() == 12 && get32(out.view(), 8) == 2);
  CHECK(nv_gsp_engine_object_params(NvGspVersion::R535, 0x33, &out));   // OFA, 535: no engineInstance
  CHECK(out.size() == 8 && get32(out.view(), 0) == 8);
  CHECK(nv_gsp_engine_object_params(NvGspVersion::R570, 0x3e, &out));   // OFA1, 570
  CHECK(out.size() == 12 && get32(out.view(), 0) == 12 && get32(out.view(), 8) == 1);
  CHECK(!nv_gsp_engine_object_params(NvGspVersion::R535, 0x3e, &out));
  CHECK(nv_gsp_engine_object_params(NvGspVersion::R535, 0x01, &out) && out.size() == 0);
  CHECK(!nv_gsp_engine_object_params(NvGspVersion::R535, 0x22, &out));  // SW
  ByteBuffer fresh(arena);
  arena.fail_after(0);
  CHECK(!nv_gsp_engine_object_params(NvGspVersion::R535, 0x15, &fresh));
  arena.clear_failures();
}

void test_notifications() {
  Bytes hp(8, 0);
  wr32(hp, 0, 0x101);
  wr32(hp, 4, 0x20);
  NvGspHotplug h;
  CHECK(nv_gsp_parse_hotplug(view(hp), &h) && h.plugged == 0x101 && h.unplugged == 0x20);
  for (size_t n = 0; n < hp.size(); ++n) CHECK(!nv_gsp_parse_hotplug(ConstByteView(hp.data(), n), &h));
  Bytes dp(4, 0);
  wr32(dp, 0, 0x400);
  uint32_t id = 0;
  CHECK(nv_gsp_parse_dp_irq(view(dp), &id) && id == 0x400);
  for (size_t n = 0; n < dp.size(); ++n) CHECK(!nv_gsp_parse_dp_irq(ConstByteView(dp.data(), n), &id));
}

void test_client(NvGspVersion version) {
  RmRig rig(version);
  CHECK(rig.up());
  NvGspRmClient client(rig.rpc);
  const NvGspRmResult r = client.create(5, StringView("theorycraft"));
  CHECK(r.ok());
  CHECK(client.created() && client.client() == 0xc1d00005 && client.index() == 5);
  CHECK(rig.rm.allocs.size() == 3);
  if (rig.rm.allocs.size() == 3) {
    const RmAlloc& c = rig.rm.allocs[0];
    CHECK(c.client == 0xc1d00005 && c.parent == 0xc1d00005 && c.object == 0xc1d00005 && c.class_id == 0);
    CHECK_EQ(c.params.size(), version == NvGspVersion::R535 ? 0x6c : 0x78);
    CHECK_EQ(rd32(c.params, 0), 0xc1d00005);
    CHECK_EQ(rd32(c.params, 4), 0xffffffffu);
    CHECK(memcmp(c.params.data() + 8, "theorycraft", 12) == 0);
    if (version == NvGspVersion::R570) CHECK_EQ(rd64(c.params, 0x70), 0);
    const RmAlloc& d = rig.rm.allocs[1];
    CHECK(d.client == 0xc1d00005 && d.parent == 0xc1d00005 && d.object == 0xde1d0000 && d.class_id == 0x80);
    CHECK(d.params.size() == 0x38 && rd32(d.params, 4) == 0xc1d00005 && rd32(d.params, 0) == 0);
    const RmAlloc& s = rig.rm.allocs[2];
    CHECK(s.parent == 0xde1d0000 && s.object == 0x5d1d0000 && s.class_id == 0x2080 && s.params.size() == 4 && rd32(s.params, 0) == 0);
  }
  CHECK(client.tracks(0xde1d0000) && client.tracks(0x5d1d0000) && client.tracked_objects() == 2);
  CHECK(client.create(6, StringView("x")).status == S::InvalidArgument);

  // Tracking: objects under the device, one under another; freeing the parent forgets the child.
  CHECK(client.alloc(client.device(), 0x1000, 0x90f1, ConstByteView()).ok());
  CHECK(client.alloc(0x1000, 0x1001, 0xc46f, ConstByteView()).ok());
  CHECK(client.alloc(0x1001, 0x1002, 0xc597, ConstByteView()).ok());
  CHECK(client.tracked_objects() == 5);
  CHECK(client.free(0x1000).ok());
  CHECK(!client.tracks(0x1000) && !client.tracks(0x1001) && !client.tracks(0x1002) && client.tracks(0x5d1d0000));
  // A refused allocation is not tracked; a refused free keeps the object.
  rig.rm.alloc_status[0xc5b5] = 0x1f;
  CHECK(client.alloc(client.device(), 0x2000, 0xc5b5, ConstByteView()).status == S::RmInvalid);
  CHECK(!client.tracks(0x2000));
  CHECK(client.alloc(client.device(), 0x2001, 0x90f1, ConstByteView()).ok());
  rig.rm.free_status[0x2001] = 0x55;
  CHECK(client.free(0x2001).status == S::Busy);
  CHECK(client.tracks(0x2001));
  CHECK(client.alloc(client.device(), 0, 0x90f1, ConstByteView()).status == S::InvalidArgument);

  // Destroy: newest first, then the client; a failure in the middle is reported and the rest still freed.
  rig.rm.clear_logs();
  CHECK(client.alloc(client.device(), 0x3000, 0x90f1, ConstByteView()).ok());
  rig.rm.clear_logs();
  rig.rm.free_status[0x2001] = 0x1f;
  const NvGspRmResult d = client.destroy();
  CHECK(d.status == S::RmInvalid);
  CHECK(rig.rm.order == (std::vector<std::string>{"free 0x3000", "free 0x2001", "free 0x5d1d0000", "free 0xde1d0000", "free 0xc1d00005"}));
  CHECK(!client.created() && client.tracked_objects() == 0);
  CHECK(client.destroy().ok());   // nothing left
  CHECK(client.alloc(0x1, 0x2, 0x3, ConstByteView()).status == S::InvalidArgument);
  CHECK(client.free(0x2).status == S::InvalidArgument);

  // Long names are cut to 99 bytes and terminated.
  rig.rm.clear_logs();
  NvGspRmClient named(rig.rpc);
  char name[150];
  memset(name, 'n', sizeof(name));
  CHECK(named.create(7, StringView(name, sizeof(name))).ok());
  CHECK(rig.rm.allocs.size() >= 1 && rig.rm.allocs[0].params[8 + 98] == 'n' && rig.rm.allocs[0].params[8 + 99] == 0);
  CHECK(named.destroy().ok());
  NvGspRmClient big(rig.rpc);
  CHECK(big.create(0x10000, StringView("x")).status == S::InvalidArgument);
}

void test_create_failures() {
  for (uint32_t step = 0; step < 3; ++step) {
    RmRig rig;
    CHECK(rig.up());
    const uint32_t classes[] = {0x0, 0x80, 0x2080};
    rig.rm.alloc_status[classes[step]] = 0x1f;
    NvGspRmClient client(rig.rpc);
    CHECK(client.create(1, StringView("x")).status == S::RmInvalid);
    CHECK(!client.created());
    // Whatever was created is freed again, the client last.
    CHECK_EQ(rig.rm.frees.size(), step == 0 ? 0 : step + 0);
    if (step > 0) CHECK(rig.rm.frees.back().object == 0xc1d00001);
  }
  {  // A GSP that does not answer.
    RmRig rig;
    CHECK(rig.up());
    rig.rm.no_reply.insert(FakeNvGspRm::kAlloc);
    NvGspRmClient client(rig.rpc);
    CHECK(client.create(1, StringView("x")).status == S::Timeout);
    CHECK(!client.created());
  }
}

void test_events() {
  RmRig rig;
  CHECK(rig.up());
  NvGspRmClient client(rig.rpc);
  CHECK(client.create(3, StringView("events")).ok());
  rig.rm.clear_logs();
  uint32_t hotplug = 0, dpirq = 0;
  CHECK(client.alloc_event(kNotifierHotplug, 0x1122334455667788ull, &hotplug).ok());
  CHECK_EQ(hotplug, 0x007e0000);
  CHECK(rig.rm.allocs.size() == 1 && rig.rm.calls.size() == 1);
  if (rig.rm.allocs.size() == 1 && rig.rm.calls.size() == 1) {
    const RmAlloc& a = rig.rm.allocs[0];
    CHECK(a.parent == 0x5d1d0000 && a.object == 0x007e0000 && a.class_id == 0x7e && a.params.size() == 0x18);
    CHECK_EQ(rd32(a.params, 0), 0xc1d00003);
    CHECK_EQ(rd32(a.params, 4), 0);
    CHECK_EQ(rd32(a.params, 8), 0x7e);
    CHECK_EQ(rd32(a.params, 12), 0x04000001);
    CHECK_EQ(rd64(a.params, 16), 0x1122334455667788ull);
    const RmControl& k = rig.rm.calls[0];
    CHECK(k.object == 0x5d1d0000 && k.cmd == 0x20800301 && k.params.size() == 0x14 && rd32(k.params, 0) == 1 && rd32(k.params, 4) == 2);
  }
  CHECK(client.alloc_event(kNotifierDpIrq, 7, &dpirq).ok());
  CHECK_EQ(dpirq, 0x007e0001);

  // Routing.
  Bytes data(8, 0);
  wr32(data, 0, 0x3);
  NvGspPostEvent event;
  event.client = 0x00000003;   // hClient & 0xffff is the index
  event.event = hotplug;
  event.event_data = view(data);
  NvGspRoutedEvent routed;
  CHECK(client.route_event(event, &routed));
  CHECK(routed.handle == hotplug && routed.notifier == kNotifierHotplug && routed.cookie == 0x1122334455667788ull && routed.data.size() == 8);
  NvGspHotplug h;
  CHECK(nv_gsp_parse_hotplug(routed.data, &h) && h.plugged == 3);
  event.client = 0xc1d00003;
  CHECK(client.route_event(event, &routed));
  event.client = 4;
  CHECK(!client.route_event(event, &routed));
  event.client = 3;
  event.event = 0x007e0009;
  CHECK(!client.route_event(event, &routed));
  event.event = dpirq;
  CHECK(client.route_event(event, &routed) && routed.notifier == kNotifierDpIrq && routed.cookie == 7);

  // free_event: the object goes, routing stops; an unknown handle is refused.
  CHECK(client.free_event(dpirq).ok());
  CHECK(!client.route_event(event, &routed));
  CHECK(client.free_event(0x007e0005).status == S::InvalidArgument);

  // Enabling refused: the event object is freed again and not routed.
  rig.rm.clear_logs();
  rig.rm.control_status[0x20800301] = 0x1f;
  uint32_t third = 0;
  CHECK(client.alloc_event(kNotifierHotplug, 1, &third).status == S::RmInvalid);
  CHECK(rig.rm.frees.size() == 1 && rig.rm.frees[0].object == 0x007e0002);
  event.event = 0x007e0002;
  CHECK(!client.route_event(event, &routed));
  rig.rm.control_status.clear();
  // Allocation refused.
  rig.rm.alloc_status[0x7e] = 0x1f;
  CHECK(client.alloc_event(kNotifierHotplug, 1, &third).status == S::RmInvalid && third == 0);
  rig.rm.alloc_status.clear();
  // Enabling refused and then the free refused too: the handle of the object RM still holds comes back, and free_event retries.
  const uint64_t tracked = client.tracked_objects();
  rig.rm.control_status[0x20800301] = 0x1f;
  rig.rm.free_status[0x007e0004] = 0x1f;
  CHECK(client.alloc_event(kNotifierHotplug, 1, &third).status == S::RmInvalid && third == 0x007e0004);
  CHECK(client.tracks(third) && client.tracked_objects() == tracked + 1);
  rig.rm.control_status.clear();
  rig.rm.free_status.clear();
  CHECK(client.free_event(third).ok() && !client.tracks(third) && client.tracked_objects() == tracked);
  // The event table is bounded.
  uint32_t made = 0;
  for (uint32_t i = 0; i < NvGspRmClient::kMaxEvents + 2; ++i) {
    uint32_t handle = 0;
    made += client.alloc_event(kNotifierHotplug, i, &handle).ok();
  }
  CHECK_EQ(made, NvGspRmClient::kMaxEvents - 1);   // one (hotplug) is still live
  uint32_t handle = 0;
  CHECK(client.alloc_event(kNotifierHotplug, 0, &handle).status == S::NoSlot);
  // Destroying the client forgets the events.
  CHECK(client.destroy().ok());
  event.event = hotplug;
  CHECK(!client.route_event(event, &routed));
  NvGspRmClient none(rig.rpc);
  CHECK(none.alloc_event(1, 0, &handle).status == S::InvalidArgument);
}

void test_out_of_memory() {
  for (uint32_t n = 0; n < 40; ++n) {
    RmRig rig;
    CHECK(rig.up());
    const uint64_t device = rig.arena.live_device_allocations();
    rig.arena.fail_after(n);
    NvGspRmClient client(rig.rpc);
    NvGspRmResult r = client.create(2, StringView("oom"));
    uint32_t handle = 0;
    if (r.ok()) r = client.alloc_event(kNotifierHotplug, 0, &handle);
    rig.arena.clear_failures();
    CHECK(r.ok() || r.status == S::OutOfMemory);
    (void)client.destroy();
    CHECK(!client.created());
    CHECK_EQ(rig.arena.live_device_allocations(), device);
  }
}

}  // namespace

int main() {
  test_classes();
  test_engine_types();
  test_control_table();
  test_engine_params();
  test_notifications();
  test_client(NvGspVersion::R535);
  test_client(NvGspVersion::R570);
  test_create_failures();
  test_events();
  test_out_of_memory();
  if (g_failed == 0) printf("NvGspObjectsTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
