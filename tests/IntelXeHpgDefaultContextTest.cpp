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

// Host test of docs/Hardware/Intel/XeHPG.md 10.2 (IntelXeHpgDefaultContext.cpp): the recording batch as exact dwords for a hand-made
// context list (one LRI for the masked and full-value registers, the steered and unsteered read-modify-write sequences with MI_MATH, the
// GPRs and the steering register zeroed), the 3D state headers of Workarounds.md section 3 on the render class only, the batches of the
// real context lists of DG2 and Meteor Lake, every refusal, and the recorder's order of steps (an image with restore inhibit, the ring,
// the descriptor, the capture of the saved image, out-of-memory).
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDefaultContext.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity out;
  if (identify(0x56A0, 8, nullptr, &out) != XeHpgStatus::Ok) printf("identify failed\n");
  return out;
}

XeHpgIdentity mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl(70, 4);
  XeHpgIdentity out;
  if (identify(0x7D55, 0, &bar0.regs, &out) != XeHpgStatus::Ok) printf("identify failed\n");
  return out;
}

XeHpgTopology topology(const XeHpgIdentity& id, uint32_t dss) {
  FuseRegisters f;
  f.vebox_vdbox = 0x00030005;
  f.geometry_dss = f.compute_dss = dss;
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = id.dg2_class() ? 0xF : 1;
  f.fuse4 = 1u << 4;
  XeHpgTopology t;
  if (decode_topology(id, GtKind::Primary, f, true, &t) != XeHpgStatus::Ok) printf("decode failed\n");
  return t;
}

XeHpgEngine engine(EngineClass c, uint8_t instance) {
  XeHpgEngine e;
  e.engine_class = c;
  e.instance = instance;
  if (!engine_base(c, instance, &e.base) || !engine_domain(c, instance, &e.domain)) printf("no engine\n");
  return e;
}

std::vector<uint32_t> build(const XeHpgIdentity& id, const XeHpgTopology& t, const XeHpgEngine& e, const WaRegisterList& list,
                            XeHpgStatus* st) {
  std::vector<uint32_t> page(1024, 0xDEADBEEF);
  uint32_t bytes = 0;
  *st = build_default_context_batch(id, t, e, list, ArrayView<uint32_t>(page.data(), page.size()), &bytes);
  page.resize(bytes / 4);
  return page;
}

constexpr uint32_t kLriRel = 1u << 19;

void test_hand_list() {
  const XeHpgIdentity d = dg2();
  const XeHpgTopology t = topology(d, 0x10);   // DSS 4 only: steering group 1, instance 0
  const XeHpgEngine ccs = engine(EngineClass::Compute, 0);
  WaRegisterList list;
  CHECK(list.add({0x4910, 0x30, 0x10, 0x30, kWaRegMcr}) == XeHpgStatus::Ok);             // RMW, implicit steering: read plainly
  CHECK(list.add({0x7004, 0x800, 0x800, 0x800, kWaRegMcr | kWaRegMasked}) == XeHpgStatus::Ok);   // masked
  CHECK(list.add({0x7010, 0x0f00, 0x0300, 0x0f00, kWaRegMcr}) == XeHpgStatus::Ok);       // RMW, a DSS register: steered
  CHECK(list.add({0x9400, 0xFFFFFFFF, 0x12345678, 0, 0}) == XeHpgStatus::Ok);            // full value
  XeHpgStatus st;
  const std::vector<uint32_t> b = build(d, t, ccs, list, &st);
  CHECK(st == XeHpgStatus::Ok && b.size() == default_context_batch_dwords(d, t, ccs, list));
  SteerTarget target;
  CHECK(steer_target(d, t, McrType::Dss, &target) && target.group == 1 && target.instance == 0);
  const uint32_t steering = (1u << 30) | (1u << 23);
  const auto math = [](std::vector<uint32_t>& v) {
    const uint32_t m[9] = {0x0d000007, 0x08008000, 0x48008401, 0x10200000, 0x18000031, 0x08008000, 0x08008402, 0x10300000, 0x18000031};
    v.insert(v.end(), m, m + 9);
  };
  std::vector<uint32_t> want = {0x11000003, 0x7004, 0x08000800, 0x9400, 0x12345678};   // one LRI of both
  // 0x4910: no steering.
  want.insert(want.end(), {0x15000001 | kLriRel, 0x4910, 0x600});
  want.insert(want.end(), {0x11000007 | kLriRel, 0x608, 0x30, 0x60c, 0, 0x610, 0x10, 0x614, 0});
  math(want);
  want.insert(want.end(), {0x15000001 | (1u << 18), 0x600, 0x4910});
  // 0x7010: steered to the live DSS first.
  want.insert(want.end(), {0x11000001 | kLriRel, 0xcc, steering});
  want.insert(want.end(), {0x15000001 | kLriRel, 0x7010, 0x600});
  want.insert(want.end(), {0x11000007 | kLriRel, 0x608, 0x0f00, 0x60c, 0, 0x610, 0x0300, 0x614, 0});
  math(want);
  want.insert(want.end(), {0x15000001 | (1u << 18), 0x600, 0x7010});
  // GPR0-2 and the steering register zeroed.
  want.insert(want.end(), {0x1100000d | kLriRel, 0x600, 0, 0x604, 0, 0x608, 0, 0x60c, 0, 0x610, 0, 0x614, 0, 0xcc, 0});
  want.push_back(0x05000000);
  if (want.size() & 1) want.push_back(0);
  CHECK(b == want);
  if (b != want)
    for (size_t i = 0; i < b.size() && i < want.size(); ++i)
      if (b[i] != want[i]) {
        printf("  first difference at %zu: 0x%08x, wanted 0x%08x\n", i, b[i], want[i]);
        break;
      }
  // Only masked / full-value registers: no GPR traffic, no steering.
  WaRegisterList plain;
  CHECK(plain.add({0x7004, 0x800, 0x800, 0x800, kWaRegMcr | kWaRegMasked}) == XeHpgStatus::Ok);
  const std::vector<uint32_t> p = build(d, t, ccs, plain, &st);
  CHECK(st == XeHpgStatus::Ok && p == (std::vector<uint32_t>{0x11000001, 0x7004, 0x08000800, 0x05000000}));
  // An empty list on a copy engine: just the end.
  WaRegisterList none;
  CHECK(build(d, t, engine(EngineClass::Copy, 0), none, &st) == (std::vector<uint32_t>{0x05000000, 0}) && st == XeHpgStatus::Ok);
}

void test_state_headers() {
  const XeHpgIdentity d = dg2();
  const XeHpgTopology t = topology(d, 0xFFFFFFFF);
  const XeHpgEngine rcs = engine(EngineClass::Render, 0);
  CHECK(needs_default_state_headers(d, rcs) && !needs_default_state_headers(d, engine(EngineClass::Compute, 0)));
  CHECK(needs_default_state_headers(mtl(), rcs));
  WaRegisterList none;
  XeHpgStatus st;
  const std::vector<uint32_t> b = build(d, t, rcs, none, &st);
  CHECK(st == XeHpgStatus::Ok && b.size() == ((kDefaultContextCommandDwords + 1 + 1) & ~1u));
  // Walk the headers: each command's length field gives the next one; bodies are zero.
  uint32_t at = 0, commands = 0;
  while (at < kDefaultContextCommandDwords) {
    const uint32_t header = b[at];
    CHECK(header == kDefaultContextCommands[commands].header);
    const uint32_t length = (header & 0xFF) + 2;
    for (uint32_t i = 1; i < length; ++i) CHECK(b[at + i] == 0);
    at += length;
    ++commands;
  }
  CHECK(commands == 50 && at == kDefaultContextCommandDwords && b[at] == 0x05000000);
  // The first, the vertex elements and the last header by hand: 3DSTATE_CONSTANT_VS (3/3/0/0x15, 11 dwords), 3DSTATE_VERTEX_ELEMENTS
  // (3/3/0/9, 69 dwords), 3DSTATE_DRAWING_RECTANGLE (3/3/1/0, 4 dwords).
  CHECK(b[0] == 0x78150009 && b[44] == 0x78090043 && b[kDefaultContextCommandDwords - 4] == 0x79000002);
  // Four SO_BUFFER_INDEX commands, sub-opcodes 0x60 to 0x63.
  uint32_t so = 0;
  for (const DefaultContextCommand& c : kDefaultContextCommands) so += (c.header & 0xFFFF0000u) == 0x78600000u + (so << 16);
  CHECK(so == 4);
}

void test_real_lists() {
  for (const XeHpgIdentity& id : {dg2(), mtl()}) {
    const XeHpgTopology t = topology(id, id.dg2_class() ? 0xFFFFFFFF : 0xFF);
    XeHpgEngineList engines;
    CHECK(list_engines(t, nullptr, &engines) == XeHpgStatus::Ok);
    for (const XeHpgEngine& e : engines.view()) {
      WaRegisterList list;
      CHECK(build_context_workarounds(id, e, &list) == XeHpgStatus::Ok);
      CHECK(add_engine_context_defaults(id, e, &list) == XeHpgStatus::Ok);
      XeHpgStatus st;
      const std::vector<uint32_t> b = build(id, t, e, list, &st);
      CHECK(st == XeHpgStatus::Ok && !b.empty() && b.size() == default_context_batch_dwords(id, t, e, list) && b.size() % 2 == 0);
      CHECK(b.size() <= 1024);
      // Every register of the list appears in the batch (an LRI pair or an LRR source).
      for (const WaEntry& w : list.entries()) {
        bool found = false;
        for (size_t i = 0; i + 1 < b.size() && !found; ++i) found = b[i] == w.offset;
        CHECK(found);
      }
    }
  }
}

void test_refusals() {
  const XeHpgIdentity d = dg2();
  const XeHpgTopology t = topology(d, 0xFFFFFFFF);
  const XeHpgEngine rcs = engine(EngineClass::Render, 0);
  WaRegisterList none;
  XeHpgStatus st;
  CHECK(build(XeHpgIdentity{}, t, rcs, none, &st).empty() && st == XeHpgStatus::BadArgument);
  XeHpgTopology media = t;
  media.gt = GtKind::Media;
  CHECK(build(d, media, rcs, none, &st).empty() && st == XeHpgStatus::BadArgument);
  // A replicated L3-bank register with no live bank: nothing to steer to.
  XeHpgTopology no_l3 = t;
  no_l3.meml3 = 0;
  no_l3.l3_bank_mask = 0;
  WaRegisterList l3;
  CHECK(l3.add({0xb100, 0x3, 0x1, 0x3, kWaRegMcr}) == XeHpgStatus::Ok);
  CHECK(build(d, no_l3, rcs, l3, &st).empty() && st == XeHpgStatus::Invalid);
  // A page too small: NoSpace, nothing claimed.
  uint32_t small[64];
  uint32_t bytes = 7;
  CHECK(build_default_context_batch(d, t, rcs, none, ArrayView<uint32_t>(small), &bytes) == XeHpgStatus::NoSpace && bytes == 0);
  // The ring of the recording context.
  uint32_t ring[4] = {9, 9, 9, 9};
  IntelMemCommandWriter w(ArrayView<uint32_t>(ring, 4));
  CHECK(emit_recording_ring(0x00123000, w) == XeHpgStatus::Ok);
  CHECK(ring[0] == 0x18800001 && ring[1] == 0x00123000 && ring[2] == 0 && ring[3] == 0);
  CHECK(emit_recording_ring(0x00123000, w) == XeHpgStatus::NoSpace);
  IntelMemCommandWriter w2(ArrayView<uint32_t>(ring, 4));
  CHECK(emit_recording_ring(0x00123002, w2) == XeHpgStatus::BadArgument && emit_recording_ring(uint64_t{1} << 32, w2) == XeHpgStatus::BadArgument);
}

void test_recorder() {
  drivertest::DmaArena arena;
  const XeHpgIdentity d = dg2();
  const XeHpgTopology t = topology(d, 0xFFFFFFFF);
  const XeHpgEngine rcs = engine(EngineClass::Render, 0);
  WaRegisterList list;
  CHECK(build_context_workarounds(d, rcs, &list) == XeHpgStatus::Ok);
  XeHpgContextParams p;
  p.image_ggtt = 0x00100000;
  p.ring_ggtt = 0x00200000;
  p.ring_size = 4096;
  p.pml4 = 0x7000;
  std::vector<uint32_t> image(16 * 1024, 0xDEADBEEF), ring(1024, 0xDEADBEEF), batch(1024, 0xDEADBEEF);
  XeHpgDefaultContextRecorder r(arena);
  uint64_t desc = 0;
  uint32_t tail = 0;
  CHECK(r.recording_submission(5, &desc, &tail) == XeHpgStatus::NotReady && r.capture() == XeHpgStatus::NotReady);
  CHECK(r.prepare(d, t, rcs, list, p, ArrayView<uint32_t>(image.data(), image.size()), ArrayView<uint32_t>(ring.data(), ring.size()),
                  0x00300000, ArrayView<uint32_t>(batch.data(), batch.size())) == XeHpgStatus::Ok);
  CHECK(r.stage() == XeHpgDefaultContextRecorder::Stage::Prepared && r.context() != nullptr);
  CHECK(r.context()->register_state()[3] == 0x00090009);   // restore inhibit
  CHECK(ring[0] == 0x18800001 && ring[1] == 0x00300000);
  CHECK((batch[0] >> 23) == 34);   // MI_LOAD_REGISTER_IMM first
  CHECK(r.capture() == XeHpgStatus::NotReady);
  CHECK(r.recording_submission(5, &desc, &tail) == XeHpgStatus::Ok && tail == 16);
  CHECK((desc & 0xFFFFF000u) == 0x00100000 && ((desc >> 39) & 0xFFFF) == 5);
  CHECK(r.context()->register_state()[7] == 16);           // RING_TAIL in the image
  CHECK(r.recording_submission(5, &desc, &tail) == XeHpgStatus::NotReady);
  // The hardware saved the image (simulated: an engine-state word changes); the template is taken from it.
  image[1024 + 0x200] = 0xCAFE;
  CHECK(r.capture() == XeHpgStatus::Ok && r.stage() == XeHpgDefaultContextRecorder::Stage::Captured);
  CHECK(r.golden().valid() && r.golden().bytes().size() == 13 * 4096u);
  CHECK(r.golden().bytes()[0x200 * 4] == 0xFE && r.golden().bytes()[0x200 * 4 + 1] == 0xCA);
  // Out of memory on the capture.
  XeHpgDefaultContextRecorder r2(arena);
  CHECK(r2.prepare(d, t, rcs, list, p, ArrayView<uint32_t>(image.data(), image.size()), ArrayView<uint32_t>(ring.data(), ring.size()),
                   0x00300000, ArrayView<uint32_t>(batch.data(), batch.size())) == XeHpgStatus::Ok);
  CHECK(r2.recording_submission(6, &desc, &tail) == XeHpgStatus::Ok);
  arena.fail_after(0);
  CHECK(r2.capture() == XeHpgStatus::OutOfMemory && !r2.golden().valid());
  arena.clear_failures();
  // Refusals of prepare: a ring view shorter than the ring, a bad batch address, an image too small.
  XeHpgDefaultContextRecorder r3(arena);
  CHECK(r3.prepare(d, t, rcs, list, p, ArrayView<uint32_t>(image.data(), image.size()), ArrayView<uint32_t>(ring.data(), 512), 0x00300000,
                   ArrayView<uint32_t>(batch.data(), batch.size())) == XeHpgStatus::BadArgument);
  CHECK(r3.prepare(d, t, rcs, list, p, ArrayView<uint32_t>(image.data(), image.size()), ArrayView<uint32_t>(ring.data(), ring.size()),
                   0x00300001, ArrayView<uint32_t>(batch.data(), batch.size())) == XeHpgStatus::BadArgument);
  CHECK(r3.prepare(d, t, rcs, list, p, ArrayView<uint32_t>(image.data(), 1024), ArrayView<uint32_t>(ring.data(), ring.size()), 0x00300000,
                   ArrayView<uint32_t>(batch.data(), batch.size())) == XeHpgStatus::BadArgument);
  CHECK(r3.stage() == XeHpgDefaultContextRecorder::Stage::Idle && r3.context() == nullptr);
}

}  // namespace

int main() {
  test_hand_list();
  test_state_headers();
  test_real_lists();
  test_refusals();
  test_recorder();
  if (g_failed) {
    printf("IntelXeHpgDefaultContextTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgDefaultContextTest: all passed\n");
  return 0;
}
