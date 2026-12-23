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

// Host test of docs/Hardware/Intel/XeHPG.md 5.2, 6.2, 7.6, 7.7 and 10.6 (IntelXeHpgEngines.cpp): engine bases and wells, engine lists of
// DG2 and both Meteor Lake GTs, the CCS mode plans (fixed slice mode, round-robin slices, partly fused DSS, refused counts), the RCU_MODE /
// CCS_MODE entries, the memory-and-submission unit's forcewake checked against 6.2 and woken through the documented registers, and the
// engine defaults as exact register writes with their failure paths.
#include <stdio.h>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgWorkarounds.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::Domain;
using hardware::intel_mem::EngineClass;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl(xehpgtest::FakeXeHpgBar0& bar0) {
  bar0.configure_mtl(70, 4);
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgTopology topo(const XeHpgIdentity& id, GtKind gt, uint32_t dss, uint32_t video = 0x00030005) {
  FuseRegisters f;
  f.vebox_vdbox = gt == GtKind::Media ? 0x00010005 : video;
  f.geometry_dss = dss;
  f.compute_dss = dss;
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = id.dg2_class() ? 0xF : 1;
  f.fuse4 = 1u << 4;
  XeHpgTopology t;
  if (decode_topology(id, gt, f, true, &t) != XeHpgStatus::Ok) printf("decode failed\n");
  return t;
}

void test_bases() {
  uint32_t b = 0;
  Domain d = Domain::Gt;
  CHECK(engine_base(EngineClass::Render, 0, &b) && b == 0x2000);
  CHECK(engine_base(EngineClass::Copy, 0, &b) && b == 0x22000);
  const uint32_t ccs[4] = {0x1a000, 0x1c000, 0x1e000, 0x26000};
  for (uint32_t i = 0; i < 4; ++i) CHECK(engine_base(EngineClass::Compute, i, &b) && b == ccs[i]);
  const uint32_t vcs[8] = {0x1c0000, 0x1c4000, 0x1d0000, 0x1d4000, 0x1e0000, 0x1e4000, 0x1f0000, 0x1f4000};
  for (uint32_t i = 0; i < 8; ++i) {
    CHECK(engine_base(EngineClass::Video, i, &b) && b == vcs[i]);
    CHECK(engine_domain(EngineClass::Video, i, &d) && static_cast<uint32_t>(d) == static_cast<uint32_t>(Domain::Vdbox0) + i);
  }
  const uint32_t vecs[4] = {0x1c8000, 0x1d8000, 0x1e8000, 0x1f8000};
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(engine_base(EngineClass::VideoEnhance, i, &b) && b == vecs[i]);
    CHECK(engine_domain(EngineClass::VideoEnhance, i, &d) && static_cast<uint32_t>(d) == static_cast<uint32_t>(Domain::Vebox0) + i);
  }
  CHECK(engine_base(EngineClass::Other, kGscInstance, &b) && b == 0x11a000);
  CHECK(engine_domain(EngineClass::Other, kGscInstance, &d) && d == Domain::Gsc);
  CHECK(engine_domain(EngineClass::Render, 0, &d) && d == Domain::Render);
  CHECK(engine_domain(EngineClass::Compute, 3, &d) && d == Domain::Render);
  CHECK(engine_domain(EngineClass::Copy, 0, &d) && d == Domain::Gt);
  CHECK(!engine_base(EngineClass::Render, 1, &b) && !engine_base(EngineClass::Compute, 4, &b) && !engine_base(EngineClass::Video, 8, &b));
  CHECK(!engine_base(EngineClass::Copy, 1, &b) && !engine_base(EngineClass::VideoEnhance, 4, &b) && !engine_base(EngineClass::Other, 1, &b));
  CHECK(!engine_domain(EngineClass::Compute, 4, &d));
}

void test_lists() {
  const XeHpgIdentity id = dg2();
  const XeHpgTopology t = topo(id, GtKind::Primary, 0xFFFFFFFF);
  XeHpgEngineList all;
  CHECK(list_engines(t, nullptr, &all) == XeHpgStatus::Ok);
  CHECK(all.count == 10);   // RCS0 BCS0 CCS0-3 VCS0 VCS2 VECS0 VECS1
  CHECK(all.find(EngineClass::Compute, 3) && all.find(EngineClass::Video, 2) && !all.find(EngineClass::Video, 1));
  CHECK(all.first_render_compute() == all.find(EngineClass::Render, 0));
  CcsModePlan plan;
  CHECK(plan_ccs_mode(id, t, 1, &plan) == XeHpgStatus::Ok);
  XeHpgEngineList one;
  CHECK(list_engines(t, &plan, &one) == XeHpgStatus::Ok);
  CHECK(one.count == 7 && one.find(EngineClass::Compute, 0) && !one.find(EngineClass::Compute, 1));
  CHECK(one.find(EngineClass::Video, 0)->base == 0x1c0000 && one.find(EngineClass::Video, 0)->domain == Domain::Vdbox0);
  CcsModePlan wrong = plan;
  wrong.exposed = 0x10;
  CHECK(list_engines(t, &wrong, &one) == XeHpgStatus::BadArgument && one.count == 0);
  XeHpgTopology bad = t;
  bad.engines.copy = 2;
  CHECK(list_engines(bad, nullptr, &one) == XeHpgStatus::BadArgument);
  // A GT with compute but no render engine: the first compute engine carries the shared workarounds.
  XeHpgTopology no_render = t;
  no_render.engines.render = 0;
  no_render.engines.compute = 0xC;
  CHECK(list_engines(no_render, nullptr, &one) == XeHpgStatus::Ok);
  CHECK(one.first_render_compute() == one.find(EngineClass::Compute, 2));

  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity m = mtl(bar0);
  XeHpgEngineList media;
  CHECK(list_engines(topo(m, GtKind::Media, 0), nullptr, &media) == XeHpgStatus::Ok);
  CHECK(media.count == 4 && media.find(EngineClass::Other, kGscInstance) && media.find(EngineClass::Video, 2));
  CHECK(media.first_render_compute() == nullptr);
  CHECK(media.find(EngineClass::Video, 0)->gt == GtKind::Media);
  XeHpgEngineList primary;
  CHECK(list_engines(topo(m, GtKind::Primary, 0xFF), nullptr, &primary) == XeHpgStatus::Ok);
  CHECK(primary.count == 3);   // RCS0 BCS0 CCS0
}

void test_ccs_mode() {
  const XeHpgIdentity id = dg2();
  const XeHpgTopology t = topo(id, GtKind::Primary, 0xFFFFFFFF);
  CcsModePlan p;
  CHECK(plan_ccs_mode(id, t, 1, &p) == XeHpgStatus::Ok);
  CHECK(p.fixed && p.rcu_mode == 0x00030003 && p.ccs_mode == 0x000 && p.exposed == 1 && p.slices == 0xF);
  CHECK(plan_ccs_mode(id, t, 2, &p) == XeHpgStatus::Ok);
  CHECK(p.ccs_mode == ((1u << 3) | (1u << 9)) && p.exposed == 3);
  CHECK(plan_ccs_mode(id, t, 4, &p) == XeHpgStatus::Ok);
  CHECK(p.ccs_mode == ((1u << 3) | (2u << 6) | (3u << 9)) && p.exposed == 0xF);
  CHECK(plan_ccs_mode(id, t, 3, &p) == XeHpgStatus::BadArgument && p.rcu_mode == 0);
  CHECK(plan_ccs_mode(id, t, 0, &p) == XeHpgStatus::BadArgument);
  CHECK(plan_ccs_mode(id, t, 5, &p) == XeHpgStatus::BadArgument);
  // DSS only in quadrants 0 and 2: CCS0 and CCS2 exist, slices 1 and 3 stay unassigned.
  const XeHpgTopology half = topo(id, GtKind::Primary, 0x00FF00FF);
  CHECK(half.engines.compute == 0x5);
  CHECK(plan_ccs_mode(id, half, 1, &p) == XeHpgStatus::Ok);
  CHECK(p.slices == 0x5 && p.ccs_mode == 0xE38 && p.exposed == 0x1);
  CHECK(plan_ccs_mode(id, half, 2, &p) == XeHpgStatus::Ok);
  CHECK(p.ccs_mode == (0xE38u | (2u << 6)) && p.exposed == 0x5);
  CHECK(plan_ccs_mode(id, half, 4, &p) == XeHpgStatus::BadArgument);
  WaRegisterList list;
  CHECK(plan_ccs_mode(id, t, 1, &p) == XeHpgStatus::Ok);
  CHECK(add_ccs_mode(p, &list) == XeHpgStatus::Ok);
  CHECK(list.size() == 2);
  CHECK(list.find(0x14800)->masked_value() == 0x00030003 && list.find(0x14804)->full_value() && list.find(0x14804)->set == 0);
  CHECK(add_ccs_mode(CcsModePlan{}, &list) == XeHpgStatus::BadArgument);

  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity m = mtl(bar0);
  CHECK(plan_ccs_mode(m, topo(m, GtKind::Primary, 0xFF), 1, &p) == XeHpgStatus::Ok);
  CHECK(!p.fixed && p.rcu_mode == 0x00010001 && p.ccs_mode == 0 && p.exposed == 1);
  WaRegisterList mlist;
  CHECK(add_ccs_mode(p, &mlist) == XeHpgStatus::Ok && mlist.size() == 1);
  CHECK(plan_ccs_mode(m, topo(m, GtKind::Primary, 0xFF), 2, &p) == XeHpgStatus::BadArgument);
  CHECK(plan_ccs_mode(m, topo(m, GtKind::Media, 0), 1, &p) == XeHpgStatus::Unsupported);
  CHECK(plan_ccs_mode(XeHpgIdentity{}, t, 1, &p) == XeHpgStatus::BadArgument);
}

void wake_every_well(xehpgtest::FakeXeHpgBar0& bar0, const XeHpgIdentity& id, const XeHpgTopology& t, hardware::intel_mem::IntelMemForcewake& fw) {
  for (uint32_t d = 0; d < hardware::intel_mem::kDomainCount; ++d) {
    const Domain domain = static_cast<Domain>(d);
    if ((expected_domains(id, t) & hardware::intel_mem::domain_bit(domain)) == 0) continue;
    hardware::intel_mem::ForcewakeRegisters r;
    CHECK(documented_forcewake_registers(id, t.gt, domain, &r));
    bar0.regs.clear_log();
    CHECK(fw.get(hardware::intel_mem::domain_bit(domain)) == hardware::intel_mem::ForcewakeStatus::Ok);
    CHECK(bar0.regs.wrote_in_order({{r.request, 0x00010001}}));
    CHECK(bar0.regs.read_count(r.ack) > 0);
    fw.put_now(hardware::intel_mem::domain_bit(domain));
    CHECK(bar0.regs.wrote_in_order({{r.request, 0x00010000}}));
  }
}

void test_forcewake() {
  {
    drivertest::FakeDriverTime time;
    xehpgtest::FakeXeHpgBar0 bar0(time);
    bar0.configure_dg2_g10();
    const XeHpgIdentity id = dg2();
    const XeHpgTopology t = topo(id, GtKind::Primary, 0xFFFFFFFF);
    CHECK(expected_domains(id, t) == (hardware::intel_mem::domain_bit(Domain::Gt) | hardware::intel_mem::domain_bit(Domain::Render) |
                                      hardware::intel_mem::domain_bit(Domain::Vdbox0) | hardware::intel_mem::domain_bit(Domain::Vdbox2) |
                                      hardware::intel_mem::domain_bit(Domain::Vebox0) | hardware::intel_mem::domain_bit(Domain::Vebox1)));
    hardware::intel_mem::IntelMemForcewake fw(bar0.regs, time, forcewake_config(id, t));
    Domain bad = Domain::Gt;
    CHECK(check_forcewake(id, t, fw, &bad) == XeHpgStatus::Ok);
    hardware::intel_mem::ForcewakeRegisters r;
    CHECK(documented_forcewake_registers(id, GtKind::Primary, Domain::Gt, &r) && r.ack == 0x130044);
    CHECK(!documented_forcewake_registers(id, GtKind::Primary, Domain::Media, &r));
    wake_every_well(bar0, id, t, fw);
    // A configuration that leaves out the fused video engines: VDBOX0 is then missing.
    hardware::intel_mem::IntelMemForcewake::Config c = forcewake_config(id, t);
    c.engines = {0, 0};
    hardware::intel_mem::IntelMemForcewake narrow(bar0.regs, time, c);
    CHECK(check_forcewake(id, t, narrow, &bad) == XeHpgStatus::Invalid && bad == Domain::Vdbox0);
  }
  {
    drivertest::FakeDriverTime time;
    xehpgtest::FakeXeHpgBar0 bar0(time);
    const XeHpgIdentity id = mtl(bar0);
    const XeHpgTopology pt = topo(id, GtKind::Primary, 0xFF), mt = topo(id, GtKind::Media, 0);
    hardware::intel_mem::IntelMemForcewake primary(bar0.regs, time, forcewake_config(id, pt));
    hardware::intel_mem::IntelMemForcewake media(bar0.regs, time, forcewake_config(id, mt));
    Domain bad = Domain::Gt;
    CHECK(check_forcewake(id, pt, primary, &bad) == XeHpgStatus::Ok);
    CHECK(check_forcewake(id, mt, media, &bad) == XeHpgStatus::Ok);
    hardware::intel_mem::ForcewakeRegisters r;
    CHECK(documented_forcewake_registers(id, GtKind::Media, Domain::Gsc, &r) && r.request == 0x38a618 && r.ack == 0x380df8);
    CHECK(documented_forcewake_registers(id, GtKind::Primary, Domain::Gt, &r) && r.ack == 0xdfc);
    wake_every_well(bar0, id, pt, primary);
    wake_every_well(bar0, id, mt, media);
    // The primary GT's forcewake checked as the media GT's: Invalid.
    CHECK(check_forcewake(id, mt, primary, &bad) == XeHpgStatus::Invalid);
  }
}

void test_defaults() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity id = dg2();
  const XeHpgTopology t = topo(id, GtKind::Primary, 0xFFFFFFFF);
  XeHpgEngineList engines;
  CHECK(list_engines(t, nullptr, &engines) == XeHpgStatus::Ok);
  xehpgtest::GtRig rig(bar0, time, id, false, steer_topology(t, true));
  CHECK(cmd_cctl_value(1) == 0x3F7E0102 && cmd_cctl_value(9) == 0x3F7E0912);
  const XeHpgEngine& rcs = *engines.find(EngineClass::Render, 0);
  bar0.regs.clear_log();
  CHECK(program_engine_defaults(id, rcs, 0x10000, rig.uncore) == XeHpgStatus::Ok);
  CHECK(bar0.regs.wrote_in_order({{0x2098, 0xFFFFFFFF}, {0x2080, 0x10000}, {0x229c, 0x00080008}, {0x20c4, 0x3F7E0102}}));
  CHECK(rig.forcewake.users(Domain::Render) == 0);   // the well is given back
  const XeHpgEngine& vcs2 = *engines.find(EngineClass::Video, 2);
  CHECK(program_engine_defaults(id, vcs2, 0x11000, rig.uncore) == XeHpgStatus::Ok);
  CHECK(bar0.regs.peek(0x1d0080) == 0x11000 && bar0.regs.peek(0x1d029c) == 0x00080008);
  CHECK(program_engine_defaults(id, rcs, 0x10010, rig.uncore) == XeHpgStatus::BadArgument);
  CHECK(program_engine_defaults(id, rcs, uint64_t{1} << 32, rig.uncore) == XeHpgStatus::BadArgument);
  CHECK(program_engine_defaults(id, rcs, 0, rig.uncore) == XeHpgStatus::BadArgument);
  CHECK(program_engine_defaults(XeHpgIdentity{}, rcs, 0x10000, rig.uncore) == XeHpgStatus::BadArgument);
  // The status page register does not keep the address.
  bar0.regs.define(0x2080).read_only();
  bar0.regs.poke(0x2080, 0);
  CHECK(program_engine_defaults(id, rcs, 0x20000, rig.uncore) == XeHpgStatus::Invalid);
  // A dead device.
  bar0.regs.set_dead(true);
  CHECK(program_engine_defaults(id, vcs2, 0x11000, rig.uncore) != XeHpgStatus::Ok);
  bar0.regs.set_dead(false);
  {
    // The render well never wakes (from a cold start): nothing reaches the engine.
    drivertest::FakeDriverTime cold_time;
    xehpgtest::FakeXeHpgBar0 cold(cold_time);
    cold.configure_dg2_g10();
    cold.deaf.insert(0xd84);
    xehpgtest::GtRig cold_rig(cold, cold_time, id, false, steer_topology(t, true));
    CHECK(program_engine_defaults(id, rcs, 0x10000, cold_rig.uncore) == XeHpgStatus::NoWake);
    CHECK(cold.regs.writes_to(0x2080).empty() && cold.regs.writes_to(0x2098).empty());
  }
  // BLIT_CCTL goes on the copy engine's context list.
  WaRegisterList ctx;
  CHECK(add_engine_context_defaults(id, *engines.find(EngineClass::Copy, 0), &ctx) == XeHpgStatus::Ok && ctx.size() == 1);
  CHECK(add_engine_context_defaults(id, rcs, &ctx) == XeHpgStatus::Ok && ctx.size() == 1);
}

void test_gsc_defaults() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity id = mtl(bar0);
  const XeHpgTopology mt = topo(id, GtKind::Media, 0);
  XeHpgEngineList engines;
  CHECK(list_engines(mt, nullptr, &engines) == XeHpgStatus::Ok);
  xehpgtest::GtRig media(bar0, time, id, true, steer_topology(mt, true), {0x05, 0x01});
  const XeHpgEngine& gsc = *engines.find(EngineClass::Other, kGscInstance);
  bar0.regs.poke(0x11a054, 0xFFF00005);
  bar0.regs.clear_log();
  CHECK(program_engine_defaults(id, gsc, 0x30000, media.uncore) == XeHpgStatus::Ok);
  CHECK(bar0.regs.wrote_in_order({{0x11a098, 0xFFFFFFFF}, {0x11a080, 0x30000}, {0x11a29c, 0x00080008}, {0x11a0c4, 0x3F7E0912},
                                  {0x11a050, 0x00010000}, {0x11a054, 0xFFF0000A}}));
  CHECK(media.forcewake.users(Domain::Gsc) == 0);
  // The engine of one GT through the other GT's uncore.
  xehpgtest::GtRig primary(bar0, time, id, false, {0xFF, 1, 1u << 4, 0, 4});
  CHECK(program_engine_defaults(id, gsc, 0x30000, primary.uncore) == XeHpgStatus::BadArgument);
}

}  // namespace

int main() {
  test_bases();
  test_lists();
  test_ccs_mode();
  test_forcewake();
  test_defaults();
  test_gsc_defaults();
  if (g_failed) {
    printf("IntelXeHpgEnginesTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgEnginesTest: all passed\n");
  return 0;
}
