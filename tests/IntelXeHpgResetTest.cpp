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

// Host test of docs/Hardware/Intel/XeHPG.md 15.4 (IntelXeHpgReset.cpp) against the reset model of tests/FakeIntelXeHpgReset.hpp: the
// GDRST bits of 15.4 against IntelMemReset's, the engine reset in its order (stop, request, ready, GDRST, release) with the catastrophic
// error path and each wait running out, the shared render domain, the full reset with Wa_22011100796 on DG2 and ATS-M, both waits of
// GDRST (xe once, i915 twice below 12.70), and the Meteor Lake media GT with its own GDRST and the GSC handshake.
#include <stdio.h>
#include <algorithm>
#include <memory>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "FakeIntelXeHpgReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgReset.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity make(uint16_t device, uint8_t revision) {
  XeHpgIdentity id;
  if (identify(device, revision, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl(xehpgtest::FakeXeHpgBar0& bar0) {
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgTopology topo(const XeHpgIdentity& id, GtKind gt, uint32_t dss) {
  FuseRegisters f;
  f.vebox_vdbox = gt == GtKind::Media ? 0x00010005 : 0x00030005;
  f.geometry_dss = dss;
  f.compute_dss = dss;
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = id.dg2_class() ? 0xF : 1;
  f.fuse4 = 1u << 4;
  XeHpgTopology t;
  if (decode_topology(id, gt, f, true, &t) != XeHpgStatus::Ok) printf("decode failed\n");
  return t;
}

uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
uint32_t masked_clear(uint32_t bits) { return bits << 16; }

struct Rig {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0{time};
  XeHpgIdentity id;
  XeHpgEngineList engines;
  std::unique_ptr<xehpgtest::GtRig> gt;
  std::unique_ptr<xehpgtest::FakeXeHpgReset> model;
  explicit Rig(const XeHpgIdentity& identity) : id(identity) {
    bar0.configure_dg2_g10();
    const XeHpgTopology t = topo(id, GtKind::Primary, 0xFFFFFFFF);
    if (list_engines(t, nullptr, &engines) != XeHpgStatus::Ok) printf("list failed\n");
    gt = std::make_unique<xehpgtest::GtRig>(bar0, time, id, false, steer_topology(t, true));
    model = std::make_unique<xehpgtest::FakeXeHpgReset>(bar0.regs, 0);
    for (const XeHpgEngine& e : engines.view()) model->add_engine(e.base, documented_reset_bit(e.engine_class, e.instance));
  }
  uint32_t base(EngineClass c, uint32_t instance) const { return engines.find(c, instance)->base; }
  uint32_t index(EngineClass c, uint32_t instance) const { return static_cast<uint32_t>(engines.find(c, instance) - engines.engines); }
};

void test_documented_bits() {
  CHECK(documented_reset_bit(EngineClass::Render, 0) == 2u && documented_reset_bit(EngineClass::Render, 1) == 0);
  for (uint32_t n = 0; n < 4; ++n) CHECK(documented_reset_bit(EngineClass::Compute, n) == 2u);
  CHECK(documented_reset_bit(EngineClass::Copy, 0) == 4u && documented_reset_bit(EngineClass::Copy, 1) == 0);
  for (uint32_t n = 0; n < 8; ++n) CHECK(documented_reset_bit(EngineClass::Video, n) == 1u << (5 + n));
  for (uint32_t n = 0; n < 4; ++n) CHECK(documented_reset_bit(EngineClass::VideoEnhance, n) == 1u << (13 + n));
  CHECK(documented_reset_bit(EngineClass::Other, 0) == 1u << 21 && documented_reset_bit(EngineClass::Video, 8) == 0);
  CHECK(gdrst_sfc(0) == 1u << 17 && gdrst_sfc(3) == 1u << 20 && kGdrstGuc == 8u);
}

void test_engine_reset() {
  Rig r(make(0x56A0, 8));
  XeHpgGtReset reset(r.id, r.engines, r.gt->uncore, ResetFlavour::Xe);
  const XeHpgEngine* bad = nullptr;
  CHECK(reset.check_reset_domains(&bad) == XeHpgStatus::Ok && bad == nullptr);
  CHECK(reset.config().xe_flavour && reset.config().engines.video == 0x5);
  // VCS2: stop, request, ready, GDRST bit 7, release.
  const uint32_t vcs2 = r.base(EngineClass::Video, 2);
  r.bar0.regs.clear_log();
  uint32_t affected = 0;
  CHECK(reset.reset_engine(EngineClass::Video, 2, &affected) == XeHpgStatus::Ok);
  CHECK(r.bar0.regs.wrote_in_order({{vcs2 + 0x9c, masked_set(1u << 8)}, {vcs2 + 0xd0, masked_set(1)}, {0x941c, 1u << 7},
                                    {vcs2 + 0xd0, masked_clear(1)}}));
  CHECK(r.model->gdrst_writes.size() == 1 && r.model->gdrst_writes.back() == 1u << 7);   // xe: one write, polled 5 ms
  CHECK(affected == 1u << r.index(EngineClass::Video, 2));
  CHECK((r.model->reset_ctl(vcs2) & 1u) == 0);
  // A compute engine: the render domain, which takes RCS0 and every CCS with it.
  r.model->gdrst_writes.clear();
  CHECK(reset.reset_engine(EngineClass::Compute, 1, &affected) == XeHpgStatus::Ok);
  CHECK(r.model->gdrst_writes.back() == 2u);
  uint32_t render_domain = 1u << r.index(EngineClass::Render, 0);
  for (uint32_t n = 0; n < 4; ++n) render_domain |= 1u << r.index(EngineClass::Compute, n);
  CHECK(affected == render_domain);
  CHECK(reset.shared_domain_mask(r.index(EngineClass::Copy, 0)) == 1u << r.index(EngineClass::Copy, 0));
  CHECK(reset.shared_domain_mask(99) == 0);
  // The catastrophic-error path: bit 2 written instead of the request.
  const uint32_t vcs0 = r.base(EngineClass::Video, 0);
  r.model->catastrophic(vcs0);
  r.bar0.regs.clear_log();
  CHECK(reset.reset_engine(EngineClass::Video, 0) == XeHpgStatus::Ok);
  CHECK(r.bar0.regs.writes_to(vcs0 + 0xd0).size() == 1 && r.bar0.regs.writes_to(vcs0 + 0xd0)[0] == masked_set(1u << 2));
  CHECK(r.model->gdrst_writes.back() == 1u << 5);
  // The engine never gets ready: 700 us, Timeout, GDRST untouched, the request released.
  r.model->never_ready.insert(vcs2);
  r.model->gdrst_writes.clear();
  r.bar0.regs.clear_log();
  const uint64_t before = r.time.now_us();
  CHECK(reset.reset_engine(EngineClass::Video, 2) == XeHpgStatus::Timeout);
  CHECK(r.time.now_us() - before >= 700 && r.model->gdrst_writes.empty());
  CHECK(r.bar0.regs.writes_to(vcs2 + 0xd0).back() == masked_clear(1));
  r.model->never_ready.clear();
  // A streamer that never idles: the reset goes on (it is what stops it), and the report counts it.
  r.model->never_idle.insert(vcs2);
  CHECK(reset.reset_engine(EngineClass::Video, 2) == XeHpgStatus::Ok && reset.report().stop_timeouts == 1);
  r.model->never_idle.clear();
  // GDRST never clears: 5 ms, Timeout.
  r.model->gdrst_hangs = true;
  const uint64_t t0 = r.time.now_us();
  CHECK(reset.reset_engine(EngineClass::Copy, 0) == XeHpgStatus::Timeout);
  CHECK(r.time.now_us() - t0 >= hardware::intel_mem::IntelMemReset::kGdrstXeTimeoutUs);
  r.model->gdrst_hangs = false;
  // Not an engine of this GT.
  CHECK(reset.reset_engine(EngineClass::Video, 1) == XeHpgStatus::BadArgument);
  CHECK(reset.reset_engine(EngineClass::Other, 0) == XeHpgStatus::BadArgument);
}

void test_i915_flavour() {
  // i915 below 12.70: GDRST written and polled twice (2 ms each), then 50 us.
  Rig r(make(0x56A0, 8));
  XeHpgGtReset reset(r.id, r.engines, r.gt->uncore, ResetFlavour::I915);
  CHECK(!reset.config().xe_flavour);
  CHECK(reset.reset_engine(EngineClass::Copy, 0) == XeHpgStatus::Ok);
  CHECK(r.model->gdrst_writes.size() == 2 && r.model->gdrst_writes[0] == 4u && r.model->gdrst_writes[1] == 4u);
  r.model->gdrst_hangs = true;
  const uint64_t t0 = r.time.now_us();
  CHECK(reset.reset_engine(EngineClass::Copy, 0) == XeHpgStatus::Timeout);
  CHECK(r.time.now_us() - t0 >= hardware::intel_mem::IntelMemReset::kGdrstI915TimeoutUs);
}

void check_engines_first(const Rig& r) {
  // Wa_22011100796: every engine domain on its own, then the full-reset bit last.
  const auto& w = r.model->gdrst_writes;
  CHECK(!w.empty() && w.back() == kGdrstFull);
  for (const XeHpgEngine& e : r.engines.view()) {
    const uint32_t bit = documented_reset_bit(e.engine_class, e.instance);
    CHECK(std::find(w.begin(), w.end() - 1, bit) != w.end() - 1);
  }
  for (size_t i = 0; i + 1 < w.size(); ++i) CHECK((w[i] & kGdrstFull) == 0);
}

void test_full_reset() {
  {
    Rig r(make(0x56A0, 8));
    XeHpgGtReset reset(r.id, r.engines, r.gt->uncore, ResetFlavour::Xe);
    CHECK(reset.reset_gt() == XeHpgStatus::Ok);
    check_engines_first(r);
    // Every engine was asked to get ready for the full reset, and released after it.
    for (const XeHpgEngine& e : r.engines.view()) CHECK((r.model->reset_ctl(e.base) & 1u) == 0 && r.model->requests(e.base) >= 2);
    // An engine that never gets ready: the first attempt is skipped, the later ones reset regardless.
    r.model->gdrst_writes.clear();
    r.model->never_ready.insert(r.base(EngineClass::Copy, 0));
    CHECK(reset.reset_gt() == XeHpgStatus::Ok && r.model->gdrst_writes.back() == kGdrstFull);
    CHECK(reset.report().attempts >= 1);
    r.model->never_ready.clear();
    // GDRST never clears.
    r.model->gdrst_hangs = true;
    CHECK(reset.reset_gt() == XeHpgStatus::Timeout);
    r.model->gdrst_hangs = false;
    r.bar0.regs.set_dead(true);
    CHECK(reset.reset_gt() != XeHpgStatus::Ok);
  }
  {
    // ATS-M (DG2 silicon): the same engine-by-engine resets first.
    Rig r(make(0x56C0, 8));
    XeHpgGtReset reset(r.id, r.engines, r.gt->uncore, ResetFlavour::Xe);
    CHECK(reset.check_reset_domains() == XeHpgStatus::Ok);
    CHECK(reset.reset_gt() == XeHpgStatus::Ok);
    check_engines_first(r);
  }
  {
    Rig r(make(0x56A0, 8));
    XeHpgGtReset bad(XeHpgIdentity{}, r.engines, r.gt->uncore, ResetFlavour::Xe);
    CHECK(bad.reset_gt() == XeHpgStatus::BadArgument && r.model->gdrst_writes.empty());
  }
}

void test_meteor_lake() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity m = mtl(bar0);
  const XeHpgTopology pt = topo(m, GtKind::Primary, 0xFF), mt = topo(m, GtKind::Media, 0);
  XeHpgEngineList primary, media;
  CHECK(list_engines(pt, nullptr, &primary) == XeHpgStatus::Ok);
  CHECK(list_engines(mt, nullptr, &media) == XeHpgStatus::Ok);
  xehpgtest::GtRig pg(bar0, time, m, false, steer_topology(pt, true));
  xehpgtest::GtRig mg(bar0, time, m, true, {}, {0x05, 0x01});
  xehpgtest::FakeXeHpgReset primary_model(bar0.regs, 0), media_model(bar0.regs, xehpgtest::kMedia);
  for (const XeHpgEngine& e : primary.view()) primary_model.add_engine(e.base, documented_reset_bit(e.engine_class, e.instance));
  for (const XeHpgEngine& e : media.view()) media_model.add_engine(e.base, documented_reset_bit(e.engine_class, e.instance));
  XeHpgGtReset primary_reset(m, primary, pg.uncore, ResetFlavour::Xe);
  XeHpgGtReset media_reset(m, media, mg.uncore, ResetFlavour::Xe);
  CHECK(primary_reset.check_reset_domains() == XeHpgStatus::Ok && media_reset.check_reset_domains() == XeHpgStatus::Ok);
  // The primary GT: no engine-by-engine pass (not DG2), the full bit at 0x941c only.
  CHECK(primary_reset.reset_gt() == XeHpgStatus::Ok);
  CHECK(primary_model.gdrst_writes.size() == 1 && primary_model.gdrst_writes[0] == kGdrstFull && media_model.gdrst_writes.empty());
  // The media GT with its GSC: the HECI handshake around the full reset, at 0x38941c.
  bar0.regs.clear_log();
  CHECK(media_reset.reset_gt(false) == XeHpgStatus::Ok);
  CHECK(media_model.gdrst_writes.size() == 1 && media_model.gdrst_writes[0] == kGdrstFull && primary_model.gdrst_writes.size() == 1);
  const auto gs1 = bar0.regs.writes_to(hardware::intel_mem::IntelMemReset::kHeciGs1);
  CHECK(gs1.size() == 2 && (gs1[0] & 1u) && (gs1[1] & 1u) == 0);
  CHECK(bar0.regs.wrote_in_order({{hardware::intel_mem::IntelMemReset::kHeciGs1, gs1[0]}, {xehpgtest::kMedia + 0x941c, kGdrstFull},
                                  {hardware::intel_mem::IntelMemReset::kHeciGs1, gs1[1]}}));
  // With the GSC idle: every media domain but the GSC's, no handshake.
  media_model.gdrst_writes.clear();
  bar0.regs.clear_log();
  CHECK(media_reset.reset_gt(true) == XeHpgStatus::Ok);
  CHECK(media_model.gdrst_writes.size() == 1 && media_model.gdrst_writes[0] == (gdrst_vcs(0) | gdrst_vcs(2) | gdrst_vecs(0)));
  CHECK(bar0.regs.writes_to(hardware::intel_mem::IntelMemReset::kHeciGs1).empty());
  // The GSC engine alone.
  uint32_t affected = 0;
  CHECK(media_reset.reset_engine(EngineClass::Other, 0, &affected) == XeHpgStatus::Ok);
  CHECK(media_model.gdrst_writes.back() == kGdrstGsc);
}

}  // namespace

int main() {
  test_documented_bits();
  test_engine_reset();
  test_i915_flavour();
  test_full_reset();
  test_meteor_lake();
  if (g_failed) {
    printf("IntelXeHpgResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgResetTest: all passed\n");
  return 0;
}
