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

// Host test of docs/Hardware/Intel/XeHPG.md section 10 (IntelXeHpgSubmission.cpp) and of the command tables it writes with
// (IntelXeHpgCommandTables.hpp, IntelXeHpgCommandBuilder.hpp):
//  - the field writer: widths, in-place addresses, signed fields, fields across dwords, out-of-range refusals;
//  - 10.1: context images built by the memory-and-submission unit for every engine class of DG2 and Meteor Lake, checked against the
//    10.1 table (written out again below from the document, independently of both units) and the initial values; a corrupted image and a
//    golden-based image; the descriptor bits; the software IDs (with four threads);
//  - 10.3: the direct port driven through IntelMemExeclistEngine on the BAR 0 model: the submission-queue registers 0x510 / 0x514 and the
//    load bit 0x550 that 10.3 names;
//  - 10.4: exact job sequences (worked out by hand from the step list and the command companion) on render, compute, copy and video
//    engines of DG2 and Meteor Lake, with the GuC tail and the aux invalidation, and every refusal;
//  - 10.5: the indirect-context and per-context batches.
#include <stdio.h>
#include <set>
#include <thread>
#include <vector>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgAuxTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgSubmission.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2(uint16_t id = 0x56A0) {
  XeHpgIdentity out;
  if (identify(id, 8, nullptr, &out) != XeHpgStatus::Ok) printf("identify failed\n");
  return out;
}

XeHpgIdentity integrated(uint16_t device, uint32_t release, uint32_t revision) {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl(release, revision);
  XeHpgIdentity out;
  if (identify(device, 0, &bar0.regs, &out) != XeHpgStatus::Ok) printf("identify failed\n");
  return out;
}

XeHpgEngine engine(EngineClass c, uint8_t instance, GtKind gt = GtKind::Primary) {
  XeHpgEngine e;
  e.engine_class = c;
  e.instance = instance;
  e.gt = gt;
  if (!engine_base(c, instance, &e.base)) printf("no engine base\n");
  if (!engine_domain(c, instance, &e.domain)) printf("no engine domain\n");
  return e;
}

// --------------------------------------------------------------- the field writer and the tables

void test_fields() {
  uint32_t space[4] = {};
  XeHpgFields f(ArrayView<uint32_t>(space, 4));
  CHECK(f.set(Field{0, 4, 4, FieldKind::Value}, 0xA) && space[0] == 0xA0);
  CHECK(!f.set(Field{0, 4, 4, FieldKind::Value}, 0x10) && space[0] == 0xA0 && !f.ok());
  XeHpgFields g(ArrayView<uint32_t>(space, 4));
  // A 48-bit address in place across dwords 1-2 (bits 47:2).
  CHECK(g.set(Field{1, 2, 46, FieldKind::InPlace}, 0x0000'1234'5678'9ABCull) && space[1] == 0x56789ABC && space[2] == 0x1234);
  CHECK(g.get(Field{1, 2, 46, FieldKind::InPlace}) == 0x0000'1234'5678'9ABCull);
  CHECK(!g.set(Field{1, 2, 46, FieldKind::InPlace}, 0x2));                        // misaligned
  CHECK(!g.set(Field{1, 2, 46, FieldKind::InPlace}, uint64_t{1} << 48));          // too high
  CHECK(!g.set(Field{3, 0, 64, FieldKind::Value}, 1));                            // past the end
  XeHpgFields h(ArrayView<uint32_t>(space, 4));
  CHECK(h.set_signed(Field{3, 8, 8, FieldKind::Signed}, -2) && ((space[3] >> 8) & 0xFF) == 0xFE);
  CHECK(!h.set_signed(Field{3, 8, 8, FieldKind::Signed}, 128) && !h.set_signed(Field{3, 8, 8, FieldKind::Signed}, -129));
  CHECK(h.set(Field{0, 30, 4, FieldKind::Value}, 0xF) && (space[0] >> 30) == 3 && (space[1] & 3) == 3);   // a field across dwords
  CHECK(h.get(Field{0, 30, 4, FieldKind::Value}) == 0xF);
  // A packet is all or nothing.
  XeHpgPacket<2> p(0x11);
  p.set(Field{1, 0, 4, FieldKind::Value}, 0x20);
  uint32_t ring[4] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(ring, 4));
  CHECK(!p.emit(w) && w.count() == 0);
  XeHpgPacket<3> q(0x22);
  IntelMemCommandWriter small(ArrayView<uint32_t>(ring, 2));
  CHECK(!q.emit(small) && small.count() == 0);
}

void test_tables() {
  // Headers worked out from the companions: type 3, pipeline / opcode / sub-opcode, length.
  CHECK(cmd::pipe_control::kHeader == 0x7a000004 && cmd::pipe_control::kDwords == 6);
  CHECK(cmd::state_base_address::kHeader == 0x61010014 && cmd::state_base_address::kDwords == 22);
  CHECK(cmd::cfe_state::kHeader == 0x72000004 && cmd::compute_walker::kHeader == 0x72080025 && cmd::compute_walker::kDwords == 39);
  CHECK(cmd::mi_semaphore_wait::kHeader == 0x0e000002 && cmd::mi_semaphore_wait::kDwords == 4);
  CHECK(cmd::mi_flush_dw::kHeader == 0x13000003 && cmd::mi_batch_buffer_start::kHeader == 0x18800001);
  CHECK(cmd::c3dstate_so_buffer_index_2::kHeader == 0x78620006);
  // The default-context list: 50 commands, lengths as Workarounds.md section 3, headers with their length fields.
  CHECK(kDefaultContextCommandCount == 50);
  uint32_t total = 0;
  for (const DefaultContextCommand& c : kDefaultContextCommands) {
    total += c.dwords;
    CHECK((c.header >> 29) == 3);
    CHECK((c.header & 0xFF) + 2 == c.dwords);
  }
  CHECK(total == kDefaultContextCommandDwords);
  CHECK(kDefaultContextCommands[4].header == 0x78090043 && kDefaultContextCommands[4].dwords == 69);   // 3DSTATE_VERTEX_ELEMENTS
  // Structures: COMPUTE_WALKER_BODY sits at dword 1 of COMPUTE_WALKER, INTERFACE_DESCRIPTOR_DATA at body dword 17.
  CHECK(cmd::compute_walker::kBodyDword == 1 && st::compute_walker_body::kInterfaceDescriptorDword == 17);
  CHECK(st::compute_walker_body::element::kStartBit == 30 * 32 && st::compute_walker_body::element::kCount == 8);
}

// --------------------------------------------------------------- 10.1

struct Image {
  std::vector<uint32_t> words;
  explicit Image(uint32_t bytes) : words(bytes / 4, 0xDEADBEEF) {}
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(words.data(), words.size()); }
};

XeHpgContextParams params(bool batches) {
  XeHpgContextParams p;
  p.image_ggtt = 0x00100000;
  p.ring_ggtt = 0x00200000;
  p.ring_size = 16 * 1024;
  p.pml4 = 0x0000'0012'3456'7000ull;
  if (batches) {
    p.per_context_batch = 0x00100000 + 14 * 4096;
    p.indirect_context_batch = 0x00100000 + 15 * 4096;
    p.indirect_context_bytes = 128;
  }
  return p;
}

void check_class(const XeHpgIdentity& id, const XeHpgEngine& e, bool batches) {
  XeHpgContextParams p = params(batches);
  hardware::intel_mem::ContextSetup setup;
  CHECK(context_setup(id, e, p, &setup) == XeHpgStatus::Ok);
  hardware::intel_mem::ContextImageLayout layout;
  CHECK(hardware::intel_mem::context_image_layout(id.mem(), e.engine_class, kContextFlavour, &layout) == hardware::intel_mem::MemStatus::Ok);
  CHECK(layout.image_pages == context_image_pages(e.engine_class));
  if (batches) {
    p.per_context_batch = p.image_ggtt + layout.per_context_batch;
    p.indirect_context_batch = p.image_ggtt + layout.indirect_context_batch;
    CHECK(context_setup(id, e, p, &setup) == XeHpgStatus::Ok);
  }
  Image image(layout.total_bytes);
  hardware::intel_mem::IntelMemLogicalContext ctx(id.mem());
  CHECK(ctx.create(setup, image.view()) == hardware::intel_mem::MemStatus::Ok);
  uint32_t bad = 0;
  const XeHpgStatus st = check_context_image(id, e, p, ctx.register_state(), true, &bad);
  CHECK(st == XeHpgStatus::Ok);
  if (st != XeHpgStatus::Ok) printf("  class %u: dword 0x%x = 0x%08x\n", static_cast<unsigned>(e.engine_class), bad, ctx.register_state()[bad]);
  // A fresh image's LRI pair at dword 2: RING_CONTEXT_CONTROL with restore inhibit.
  CHECK(ctx.register_state()[3] == 0x00090009);
  // Corruptions are found at their dword.
  for (uint32_t dword : {1u, 0x0eu, 0x21u, 0x33u}) {
    const uint32_t saved = ctx.register_state()[dword];
    ctx.register_state()[dword] ^= 0x10;
    CHECK(check_context_image(id, e, p, ctx.register_state(), true, &bad) == XeHpgStatus::Invalid && bad == dword);
    ctx.register_state()[dword] = saved;
  }
  // A golden-based context: the engine state is the recorded one, restore inhibit clear.
  std::vector<uint8_t> golden((layout.image_pages - 1) * 4096u, 0);
  for (uint32_t i = 0; i < 4096; ++i) golden[i] = reinterpret_cast<const uint8_t*>(ctx.register_state().data())[i];
  Image second(layout.total_bytes);
  hardware::intel_mem::IntelMemLogicalContext from_golden(id.mem());
  CHECK(from_golden.create_from_golden(setup, second.view(), ConstByteView(golden.data(), golden.size())) == hardware::intel_mem::MemStatus::Ok);
  CHECK(check_context_image(id, e, p, from_golden.register_state(), false, &bad) == XeHpgStatus::Ok);
  CHECK(from_golden.register_state()[3] == 0x00090008);
  CHECK(check_context_image(id, e, p, from_golden.register_state(), true, &bad) == XeHpgStatus::Invalid && bad == 3);
}

void test_context_images() {
  const XeHpgIdentity d = dg2();
  for (EngineClass c : {EngineClass::Render, EngineClass::Compute, EngineClass::Copy, EngineClass::Video, EngineClass::VideoEnhance}) {
    check_class(d, engine(c, 0), false);
    check_class(d, engine(c, 0), true);
  }
  const XeHpgIdentity m = integrated(0x7D55, 70, 4);
  for (EngineClass c : {EngineClass::Render, EngineClass::Compute, EngineClass::Copy}) check_class(m, engine(c, 0), true);
  check_class(m, engine(EngineClass::Video, 2, GtKind::Media), true);
  check_class(m, engine(EngineClass::Other, kGscInstance, GtKind::Media), false);
  // Sizes of 10.1.
  CHECK(context_image_pages(EngineClass::Render) == 14 && context_image_pages(EngineClass::Compute) == 14);
  CHECK(context_image_pages(EngineClass::Copy) == 2 && context_image_pages(EngineClass::Video) == 2);
  // Refusals.
  hardware::intel_mem::ContextSetup s;
  XeHpgContextParams p = params(false);
  p.ring_size = 12 * 1024;
  CHECK(context_setup(d, engine(EngineClass::Render, 0), p, &s) == XeHpgStatus::BadArgument);   // not a power of two pages
  p = params(false);
  p.pxp = true;
  CHECK(context_setup(d, engine(EngineClass::Render, 0), p, &s) == XeHpgStatus::BadArgument);   // no PXP on DG2
  CHECK(context_setup(m, engine(EngineClass::Render, 0), p, &s) == XeHpgStatus::Ok && s.pxp);
  p = params(false);
  p.pml4 = 0x1234;
  CHECK(context_setup(d, engine(EngineClass::Render, 0), p, &s) == XeHpgStatus::BadArgument);
  CHECK(context_setup(XeHpgIdentity{}, engine(EngineClass::Render, 0), params(false), &s) == XeHpgStatus::BadArgument);
  uint32_t bad = 0;
  uint32_t tiny[16] = {};
  CHECK(check_context_image(d, engine(EngineClass::Render, 0), params(false), ArrayView<const uint32_t>(tiny), true, &bad) == XeHpgStatus::BadArgument);
}

void test_descriptor() {
  const XeHpgIdentity d = dg2();
  uint64_t desc = 0;
  CHECK(context_descriptor(d, 0x00345000, 0x1234, false, &desc) == XeHpgStatus::Ok);
  CHECK((desc & 1) == 1);                                  // valid
  CHECK(((desc >> 3) & 3) == 3);                           // legacy 64-bit
  CHECK((desc & (1u << 8)) != 0);                          // privilege
  CHECK((desc & 0xFFFFF000u) == 0x00345000);
  CHECK(((desc >> 39) & 0xFFFF) == 0x1234);                // 54:39
  CHECK(context_descriptor(d, 0x00345000, 0, false, &desc) == XeHpgStatus::BadArgument);
  CHECK(context_descriptor(d, 0x00345000, 0xFFFF, false, &desc) == XeHpgStatus::BadArgument);
  CHECK(context_descriptor(d, 0x00345800, 1, false, &desc) == XeHpgStatus::BadArgument);
  CHECK(context_descriptor(d, 0x00345000, 1, true, &desc) == XeHpgStatus::Ok && (desc & 4) != 0);
}

void test_software_ids() {
  XeHpgSoftwareIds ids;
  CHECK(ids.next() == 1 && ids.next() == 2);
  for (uint32_t i = 3; i < 0xFFFF; ++i) (void)ids.next();
  CHECK(ids.next() == 1);   // after 65534: never 0, never 0xffff
  XeHpgSoftwareIds shared;
  std::vector<uint32_t> got[4];
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t)
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 10000; ++i) got[t].push_back(shared.next());
    });
  for (auto& t : threads) t.join();
  std::set<uint32_t> all;
  for (const auto& v : got) all.insert(v.begin(), v.end());
  CHECK(all.size() == 40000 && *all.begin() == 1 && *all.rbegin() == 40000);
}

// --------------------------------------------------------------- 10.3

void test_port() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity id = dg2();
  FuseRegisters f;
  f.vebox_vdbox = 0x00030005;
  f.geometry_dss = f.compute_dss = 0xFFFFFFFF;
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = 0xF;
  XeHpgTopology t;
  CHECK(decode_topology(id, GtKind::Primary, f, true, &t) == XeHpgStatus::Ok);
  xehpgtest::GtRig rig(bar0, time, id, false, steer_topology(t, true));
  const XeHpgEngine rcs = engine(EngineClass::Render, 0);
  std::vector<uint32_t> page(1024, 0);
  hardware::intel_mem::ExeclistConfig config;
  CHECK(execlist_config(rcs, ArrayView<uint32_t>(page.data(), 512), 0x5000, &config) == XeHpgStatus::BadArgument);
  CHECK(execlist_config(rcs, ArrayView<uint32_t>(page.data(), 1024), 0x5800, &config) == XeHpgStatus::BadArgument);
  CHECK(execlist_config(rcs, ArrayView<uint32_t>(page.data(), 1024), uint64_t{1} << 32, &config) == XeHpgStatus::BadArgument);
  CHECK(execlist_config(rcs, ArrayView<uint32_t>(page.data(), 1024), 0x5000, &config) == XeHpgStatus::Ok);
  CHECK(config.flavour == hardware::intel_mem::DriverFlavour::Xe && config.status_page_ggtt == 0x5000);
  hardware::intel_mem::IntelMemExeclistEngine port(rig.uncore, config);
  CHECK(port.start() == hardware::intel_mem::MemStatus::Ok);
  CHECK(bar0.regs.writes_to(0x2000 + 0x80) == std::vector<uint64_t>{0x5000});   // RING_HWS_PGA, once
  uint64_t desc = 0;
  CHECK(context_descriptor(id, 0x00345000, 7, false, &desc) == XeHpgStatus::Ok);
  const hardware::intel_mem::ExeclistElement one[1] = {{desc, 1}};
  bar0.regs.clear_log();
  CHECK(port.submit(ArrayView<const hardware::intel_mem::ExeclistElement>(one)) == hardware::intel_mem::MemStatus::Ok);
  // 10.3 steps 3 and 4: low half to base + 0x510, high half to base + 0x514, then 1 to base + 0x550.
  CHECK(bar0.regs.wrote_in_order({{0x2510, static_cast<uint32_t>(desc)}, {0x2514, static_cast<uint32_t>(desc >> 32)}, {0x2550, 1}}));
  // The idle context's ring.
  uint32_t ring[2] = {1, 1};
  IntelMemCommandWriter w(ArrayView<uint32_t>(ring, 2));
  CHECK(emit_idle_ring(w) == XeHpgStatus::Ok && ring[0] == 0 && ring[1] == 0 && w.count() * 4 == kIdleRingTail);
  CHECK(emit_idle_ring(w) == XeHpgStatus::NoSpace);
}

// --------------------------------------------------------------- 10.4

std::vector<uint32_t> run_job(const XeHpgIdentity& id, const XeHpgJob& job, XeHpgStatus* st) {
  std::vector<uint32_t> space(256, 0xDEADBEEF);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
  *st = emit_job(id, job, w);
  space.resize(w.count());
  return space;
}

void test_render_job() {
  const XeHpgIdentity d = dg2();
  const XeHpgEngine rcs = engine(EngineClass::Render, 0);
  XeHpgJob j;
  j.engine = &rcs;
  j.batch = 0x0000'7f00'1234'5000ull;
  j.sequence = 0x55;
  j.status_page = 0x00100000;
  j.tlb_invalidate = true;
  XeHpgStatus st;
  const std::vector<uint32_t> got = run_job(d, j, &st);
  CHECK(st == XeHpgStatus::Ok);
  const uint32_t invalidate = (1u << 29) | (1u << 11) | (1u << 10) | (1u << 4) | (1u << 3) | (1u << 2) | (1u << 14) | (1u << 21) |
                              (1u << 20) | (1u << 18);
  const std::vector<uint32_t> want = {
      0x02800101,                                                         // 1.
      0x7a000004 | (1u << 10), invalidate, 0xd0, 0, 0, 0,                 // 2.
      0x02800100,                                                         // 4.
      0x10400002, 0x00100008, 0, 0x55,                                    // 5.
      0x18800101, 0x12345000, 0x7f00,                                     // 6.
      0x04000000,                                                         // 7.
      0x7a000004, 1u << 0, 0, 0, 0, 0,                                    // 8.
      0x7a000004 | (1u << 9), (1u << 28) | (1u << 12) | (1u << 0) | (1u << 5) | (1u << 7) | (1u << 20), 0, 0, 0, 0,   // 9.
      0x7a000004, (1u << 14) | (1u << 24) | (1u << 7) | (1u << 20), 0x00100000, 0, 0x55, 0,   // 11.
      0x01000000, 0x04000001, 0x02800000,                                 // 12. to 14.
      0,                                                                  // padding
  };
  CHECK(got == want);
  CHECK(job_dwords(d, j) == want.size());
  // Without a TLB change, with a user fence, from the GGTT.
  j.tlb_invalidate = false;
  j.user_fence = true;
  j.user_fence_address = 0x0000'1000'0000'0008ull;
  j.user_fence_value = 0x1122334455667788ull;
  j.ppgtt = false;
  const std::vector<uint32_t> fenced = run_job(d, j, &st);
  CHECK(st == XeHpgStatus::Ok && fenced.size() == job_dwords(d, j));
  CHECK(fenced[2] == (invalidate & ~(1u << 18)));
  CHECK(fenced[12] == 0x18800001);
  const std::vector<uint32_t> fence(fenced.begin() + 28, fenced.begin() + 33);
  CHECK(fence == (std::vector<uint32_t>{0x10200003, 0x00000008, 0x1000, 0x55667788, 0x11223344}));
}

void test_compute_job() {
  const XeHpgIdentity d = dg2();
  const XeHpgEngine ccs = engine(EngineClass::Compute, 0);
  XeHpgJob j;
  j.engine = &ccs;
  j.batch = 0x40000;
  j.sequence = 9;
  j.status_page = 0x00200000;
  j.guc_submission = true;
  XeHpgStatus st;
  const std::vector<uint32_t> got = run_job(d, j, &st);
  CHECK(st == XeHpgStatus::Ok && got.size() == job_dwords(d, j));
  // No VF invalidate (2.), no render target / depth / tile flush (9.); the depth-flush workaround PIPE_CONTROL stays (8.).
  CHECK((got[2] & (1u << 4)) == 0);
  CHECK(got[16] == 0x7a000004 && got[17] == 1u);
  CHECK(got[22] == (0x7a000004 | (1u << 9)) && got[23] == ((1u << 5) | (1u << 7) | (1u << 20)));
  // The GuC tail after MI_ARB_ON_OFF enable: MI_ATOMIC move of 1 (11 dwords), MI_SEMAPHORE_WAIT for 0 (GGTT, poll, equal).
  const uint32_t at = 28 + 6 + 2;
  CHECK(got[at - 1] == 0x04000001);
  CHECK(got[at] == (0x17800000 | 9 | (4u << 8) | (1u << 17) | (1u << 18) | (1u << 22)));
  CHECK(got[at + 1] == 0x00200540 && got[at + 2] == 0 && got[at + 3] == 1);
  for (uint32_t i = 4; i < 11; ++i) CHECK(got[at + i] == 0);
  CHECK(got[at + 11] == (0x0e000002 | (4u << 12) | (1u << 15) | (1u << 22)) && got[at + 12] == 0 && got[at + 13] == 0x00200540);
  CHECK(got[at + 15] == 0x02800000);
  // No tail without the GuC, nor on render, nor on Meteor Lake.
  j.guc_submission = false;
  CHECK(got.size() == 52 && job_dwords(d, j) == 38);
  const XeHpgEngine rcs = engine(EngineClass::Render, 0);
  CHECK(!needs_guc_switch_out_tail(d, rcs, true) && needs_guc_switch_out_tail(d, ccs, true));
  CHECK(!needs_guc_switch_out_tail(integrated(0x7D55, 70, 4), ccs, true));
}

void test_aux_and_xcs_jobs() {
  const XeHpgIdentity m = integrated(0x7D55, 70, 4);
  const XeHpgEngine rcs = engine(EngineClass::Render, 0);
  XeHpgJob j;
  j.engine = &rcs;
  j.batch = 0x80000;
  j.sequence = 3;
  j.status_page = 0x00300000;
  XeHpgStatus st;
  const std::vector<uint32_t> r = run_job(m, j, &st);
  CHECK(st == XeHpgStatus::Ok && r.size() == job_dwords(m, j));
  // 3. after the invalidating PIPE_CONTROL: LRI of 1 with MMIO remap to GFX_CCS_AUX_INV, then the register-poll wait for 0.
  AuxEngineRegisters regs;
  CHECK(aux_engine_registers(EngineClass::Render, 0, &regs));
  CHECK(r[7] == (0x11000001 | (1u << 17)) && r[8] == regs.invalidate && r[9] == 1);
  CHECK(r[10] == kMiSemaphoreWaitRegisterPollHeader && r[11] == 0 && r[12] == regs.invalidate);
  CHECK(r[14] == 0x02800100);
  // Copy engine: MI_FLUSH_DW before (store dword to the scratch, GGTT bit 2) and after (the sequence number), then the interrupt.
  const XeHpgEngine bcs = engine(EngineClass::Copy, 0);
  j.engine = &bcs;
  j.tlb_invalidate = true;
  const XeHpgIdentity d = dg2();
  const std::vector<uint32_t> c = run_job(d, j, &st);
  CHECK(st == XeHpgStatus::Ok);
  const std::vector<uint32_t> want = {
      0x02800101,
      0x13000003 | (1u << 14) | (1u << 18), 0x003000d0 | 4, 0, 0, 0,
      0x02800100,
      0x10400002, 0x00300008, 0, 3,
      0x18800101, 0x80000, 0,
      0x04000000,
      0x13000003 | (1u << 14), 0x00300000 | 4, 0, 3, 0,
      0x01000000, 0x04000001, 0x02800000,
      0,
  };
  CHECK(c == want);
  // On Meteor Lake the copy engine has an aux invalidation register too.
  CHECK(run_job(m, j, &st).size() == 23 + kAuxInvalidateDwords && job_dwords(m, j) == 30 && st == XeHpgStatus::Ok);
  // Video decode on the media GT.
  const XeHpgEngine vcs = engine(EngineClass::Video, 2, GtKind::Media);
  j.engine = &vcs;
  CHECK(run_job(m, j, &st).size() == job_dwords(m, j) && st == XeHpgStatus::Ok);
}

void test_job_refusals() {
  const XeHpgIdentity d = dg2();
  const XeHpgEngine rcs = engine(EngineClass::Render, 0);
  const XeHpgEngine gsc = engine(EngineClass::Other, kGscInstance, GtKind::Media);
  XeHpgJob good;
  good.engine = &rcs;
  good.batch = 0x1000;
  good.status_page = 0x1000;
  XeHpgStatus st;
  XeHpgJob j = good;
  j.engine = nullptr;
  CHECK(run_job(d, j, &st).empty() && st == XeHpgStatus::BadArgument);
  j = good;
  j.engine = &gsc;
  CHECK(run_job(d, j, &st).empty() && st == XeHpgStatus::BadArgument);
  j = good;
  j.status_page = 0x1800;
  CHECK(run_job(d, j, &st).empty() && st == XeHpgStatus::BadArgument);
  j.status_page = uint64_t{1} << 32;
  CHECK(run_job(d, j, &st).empty() && st == XeHpgStatus::BadArgument);
  j = good;
  j.batch = 0x1002;
  CHECK(run_job(d, j, &st).empty() && st == XeHpgStatus::BadArgument);
  j.batch = uint64_t{1} << 48;
  CHECK(run_job(d, j, &st).empty() && st == XeHpgStatus::BadArgument);
  j = good;
  j.user_fence = true;
  j.user_fence_address = 0x1004;
  CHECK(run_job(d, j, &st).empty() && st == XeHpgStatus::BadArgument);
  CHECK(run_job(XeHpgIdentity{}, good, &st).empty() && st == XeHpgStatus::BadArgument);
  // A writer one dword short: nothing written.
  std::vector<uint32_t> space(job_dwords(d, good) - 1, 0);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
  CHECK(emit_job(d, good, w) == XeHpgStatus::NoSpace && w.count() == 0);
}

// --------------------------------------------------------------- 10.5

std::vector<uint32_t> indirect_batch(const XeHpgIdentity& id, const XeHpgEngine& e, XeHpgStatus* st, uint32_t* bytes,
                                     hardware::intel_mem::IntelMemLogicalContext& ctx, Image& image) {
  XeHpgContextParams p = params(false);
  hardware::intel_mem::ContextSetup setup;
  if (context_setup(id, e, p, &setup) != XeHpgStatus::Ok) printf("setup failed\n");
  if (ctx.create(setup, image.view()) != hardware::intel_mem::MemStatus::Ok) printf("create failed\n");
  std::vector<uint32_t> page(1024, 0xDEADBEEF);
  *st = build_indirect_context_batch(id, e, ctx, ArrayView<uint32_t>(page.data(), page.size()), bytes);
  page.resize(*st == XeHpgStatus::Ok ? *bytes / 4 : 0);
  return page;
}

void test_indirect_batch() {
  const uint32_t image_base = 0x00100000 + 4096;   // the register-state page
  // DG2-G11 render: timestamp twice, CMD_BUF_CCTL through GPR0, GPR0, Wa_16013000631, the draw watermark.
  {
    const XeHpgIdentity g11 = dg2(0x56A5);
    const XeHpgEngine rcs = engine(EngineClass::Render, 0);
    hardware::intel_mem::IntelMemLogicalContext ctx(g11.mem());
    Image image(18 * 4096);
    XeHpgStatus st;
    uint32_t bytes = 0;
    const std::vector<uint32_t> b = indirect_batch(g11, rcs, &st, &bytes, ctx, image);
    CHECK(st == XeHpgStatus::Ok && bytes % 64 == 0 && bytes == 64 * 2);
    const uint32_t lrm = 0x14800002 | (1u << 22) | (1u << 19);
    const uint32_t lrr = 0x15000001 | (1u << 18) | (1u << 19);
    const std::vector<uint32_t> want = {
        lrm, 0x600, image_base + 0x23 * 4, 0,
        lrr, 0x600, 0x3a8,
        lrr, 0x600, 0x3a8,
        lrm, 0x600, image_base + 0xc7 * 4, 0,
        lrr, 0x600, 0x84,
        lrm, 0x600, image_base + 0x85 * 4, 0,
        0x7a000004, 1u << 11, 0, 0, 0, 0,
        0x11000001, 0x26c0, 0x3ff,
        0x05000000,
    };
    CHECK(b.size() == 32);
    CHECK(std::vector<uint32_t>(b.begin(), b.begin() + want.size()) == want);
    CHECK(b[31] == 0);
    // Compute of the same die: timestamp, GPR0, the instruction-cache invalidate; no CCTL, no watermark.
    const XeHpgEngine ccs = engine(EngineClass::Compute, 0);
    hardware::intel_mem::IntelMemLogicalContext cctx(g11.mem());
    Image cimage(18 * 4096);
    const std::vector<uint32_t> c = indirect_batch(g11, ccs, &st, &bytes, cctx, cimage);
    CHECK(st == XeHpgStatus::Ok && c[10] == lrm && c[12] == image_base + 0x85 * 4 && c[14] == 0x7a000004 && c[15] == (1u << 11) && c[20] == 0x05000000);
  }
  // DG2-G10 copy: timestamp and GPR0 only.
  {
    const XeHpgIdentity g10 = dg2();
    const XeHpgEngine bcs = engine(EngineClass::Copy, 0);
    hardware::intel_mem::IntelMemLogicalContext ctx(g10.mem());
    Image image(4 * 4096);
    XeHpgStatus st;
    uint32_t bytes = 0;
    const std::vector<uint32_t> b = indirect_batch(g10, bcs, &st, &bytes, ctx, image);
    CHECK(st == XeHpgStatus::Ok && bytes == 64 && b[10] == (0x14800002 | (1u << 22) | (1u << 19)) && b[14] == 0x05000000);
  }
  // Meteor Lake A0 render: the aux invalidation and the watermark; B0: no watermark.
  for (uint32_t revision : {0u, 4u}) {
    const XeHpgIdentity m = integrated(0x7D55, 70, revision);
    const XeHpgEngine rcs = engine(EngineClass::Render, 0);
    hardware::intel_mem::IntelMemLogicalContext ctx(m.mem());
    Image image(18 * 4096);
    XeHpgStatus st;
    uint32_t bytes = 0;
    const std::vector<uint32_t> b = indirect_batch(m, rcs, &st, &bytes, ctx, image);
    CHECK(st == XeHpgStatus::Ok);
    AuxEngineRegisters regs;
    CHECK(aux_engine_registers(EngineClass::Render, 0, &regs));
    CHECK(b[21] == (0x11000001 | (1u << 17)) && b[22] == regs.invalidate);
    const bool watermark = b[28] == 0x11000001 && b[29] == 0x26c0;
    CHECK(watermark == (revision == 0));
  }
  // Refusals: no room, a context not created.
  {
    const XeHpgIdentity g10 = dg2();
    const XeHpgEngine rcs = engine(EngineClass::Render, 0);
    hardware::intel_mem::IntelMemLogicalContext none(g10.mem());
    uint32_t page[64];
    uint32_t bytes = 0;
    CHECK(build_indirect_context_batch(g10, rcs, none, ArrayView<uint32_t>(page), &bytes) == XeHpgStatus::NotReady);
    hardware::intel_mem::IntelMemLogicalContext ctx(g10.mem());
    Image image(18 * 4096);
    XeHpgStatus st;
    (void)indirect_batch(g10, rcs, &st, &bytes, ctx, image);
    uint32_t small[8];
    CHECK(build_indirect_context_batch(g10, rcs, ctx, ArrayView<uint32_t>(small), &bytes) == XeHpgStatus::NoSpace);
  }
}

void test_per_context_batch() {
  const XeHpgIdentity d = dg2();
  const XeHpgEngine bcs = engine(EngineClass::Copy, 0);
  const XeHpgEngine rcs = engine(EngineClass::Render, 0);
  std::vector<uint32_t> page(1024, 0xDEADBEEF);
  uint32_t bytes = 0;
  bool needed = false;
  CHECK(build_per_context_batch(d, bcs, 0x0000'00ff'0000'1000ull, ArrayView<uint32_t>(page.data(), page.size()), &bytes, &needed) == XeHpgStatus::Ok);
  CHECK(needed && bytes == 17 * 4);
  const std::vector<uint32_t> want = {0x5100000e, (1u << 22) | 0x3f, 0, 0x00040001, 0x1000, 0xff, 0, 0, 0, 0, 0, 0, 0,
                                      0x20004004, 0x10, 0, 0x05000000};
  CHECK(std::vector<uint32_t>(page.begin(), page.begin() + 17) == want);
  // Meteor Lake 12.70: the uncached MOCS index of that table; Arrow Lake H 12.74 and the render engine: no batch.
  const XeHpgIdentity m = integrated(0x7D55, 70, 4);
  CHECK(build_per_context_batch(m, bcs, 0x1000, ArrayView<uint32_t>(page.data(), page.size()), &bytes, &needed) == XeHpgStatus::Ok);
  CHECK(needed && page[1] == ((uint32_t{facts(Family::MeteorLake).uncached_mocs} << 22) | 0x3fu));
  const XeHpgIdentity a = integrated(0x7D51, 74, 0);
  CHECK(build_per_context_batch(a, bcs, 0x1000, ArrayView<uint32_t>(page.data(), page.size()), &bytes, &needed) == XeHpgStatus::Ok);
  CHECK(!needed && bytes == 0);
  CHECK(build_per_context_batch(d, rcs, 0x1000, ArrayView<uint32_t>(page.data(), page.size()), &bytes, &needed) == XeHpgStatus::Ok && !needed);
  CHECK(build_per_context_batch(d, bcs, 0x1800, ArrayView<uint32_t>(page.data(), page.size()), &bytes, &needed) == XeHpgStatus::BadArgument && !needed);
  CHECK(build_per_context_batch(d, bcs, uint64_t{1} << 48, ArrayView<uint32_t>(page.data(), page.size()), &bytes, &needed) == XeHpgStatus::BadArgument);
  uint32_t small[8];
  CHECK(build_per_context_batch(d, bcs, 0x1000, ArrayView<uint32_t>(small), &bytes, &needed) == XeHpgStatus::NoSpace && !needed);
}

}  // namespace

int main() {
  test_fields();
  test_tables();
  test_context_images();
  test_descriptor();
  test_software_ids();
  test_port();
  test_render_job();
  test_compute_job();
  test_aux_and_xcs_jobs();
  test_job_refusals();
  test_indirect_batch();
  test_per_context_batch();
  if (g_failed) {
    printf("IntelXeHpgSubmissionTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgSubmissionTest: all passed\n");
  return 0;
}
