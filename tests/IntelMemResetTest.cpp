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

// Reset, hang detection and quirks of the Intel memory-and-submission unit (MemoryAndSubmission.md 15.3, 15.4, 16) against the GT register
// model: the configuration-byte, G4x and Ironlake resets, GDRST in the i915 and xe forms, the gen 8 streamer stop, the readiness handshake
// with its retries and the catastrophic-error path, the SFC locks (with Wa_14010733141), Wa_22011802037, DG2's engine-first full reset,
// the Meteor Lake GSC handshake, timeouts and a dead device; the hang verdicts and heartbeats; the GTT workarounds.
//
// Model assumptions: GDRST bits clear themselves `gdrst_reads` reads after being written (never, when the test says so); RING_RESET_CTL
// shows "ready" once the request bit is set (or never / only from the n-th request); MI_MODE reports idle once STOP_RING is set; the
// SFC forced-lock acknowledge follows the lock bit unless the test withholds it.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeIntelMemRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemQuirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.hpp"

using namespace hardware::intel_mem;
using drivertest::IntelMemRig;
using drivertest::RegisterModel;
using W = RegisterModel::Write;
using R = IntelMemReset;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_clear(uint32_t bits) { return bits << 16; }

// GDRST: the written bits clear themselves after `reads` reads (never if `stuck`).
void model_gdrst(IntelMemRig& rig, uint32_t reads = 2, bool stuck = false, uint32_t offset = R::kGdrst) {
  if (stuck) return;
  rig.gt.regs.define(offset).self_clearing(0xFFFFFFFF, reads);
}

struct EngineModel {
  uint32_t ready_from_request = 1;   // the n-th request (1 = the first) makes the engine ready; 0 = never
  uint32_t requests = 0;
  bool catastrophic = false;
};

// MI_MODE idles on STOP_RING; RESET_CTL is a masked register whose ready bit follows the request as the engine model says.
void model_engine(IntelMemRig& rig, uint32_t base, EngineModel* m) {
  RegisterModel& regs = rig.gt.regs;
  regs.define(base + 0x9c).on_write([&regs, base](uint64_t v) {
    const uint32_t mask = static_cast<uint32_t>(v >> 16);
    uint32_t cur = static_cast<uint32_t>(regs.peek(base + 0x9c)) & 0xFFFF;
    cur = (cur & ~mask) | (static_cast<uint32_t>(v) & mask);
    if (cur & 0x100) cur |= 0x200;
    regs.poke(base + 0x9c, cur);
  });
  if (m->catastrophic) regs.poke(base + 0xd0, 0x4);
  regs.define(base + 0xd0).on_write([&regs, base, m](uint64_t v) {
    const uint32_t mask = static_cast<uint32_t>(v >> 16);
    uint32_t cur = static_cast<uint32_t>(regs.peek(base + 0xd0)) & 0xFFFF;
    const uint32_t written = static_cast<uint32_t>(v) & mask;
    if (written & 0x4) cur &= ~0x4u;   // writing the catastrophic bit clears it
    if ((mask & 1) && (written & 1)) {
      ++m->requests;
      cur |= 1;
      if (m->ready_from_request != 0 && m->requests >= m->ready_from_request) cur |= 2;
    } else if (mask & 1) {
      cur &= ~3u;
    }
    regs.poke(base + 0xd0, cur);
  });
}

void test_old_generations() {
  {
    IntelMemRig rig(Platform::I830);
    IntelMemReset r(rig.uncore, ResetConfig{});
    CHECK(r.reset_full() == MemStatus::Unsupported);
    CHECK(r.reset_engines(EngineSet{}) == MemStatus::Unsupported);
  }
  // 915: request, status bit 1 rises, release, falls.
  {
    IntelMemRig rig(Platform::I915G);
    RegisterModel cfg("cfg", 256);
    cfg.define(0xc0).width(1).on_read([](uint64_t v) -> uint64_t { return (v & 1) ? (v | 2) : (v & ~uint64_t{2}); });
    ResetConfig c;
    IntelMemReset none(rig.uncore, c);
    CHECK(none.reset_full() == MemStatus::BadArgument);
    c.device_config = &cfg;
    IntelMemReset r(rig.uncore, c);
    const uint64_t before = rig.time.now_us();
    CHECK(r.reset_full() == MemStatus::Ok);
    CHECK(cfg.wrote_exactly({{0xc0, 1}, {0xc0, 0}}));
    CHECK(rig.time.now_us() - before >= 100);
    CHECK(cfg.violations().empty());
    // The status bit never rises: Timeout, and the request is still released.
    cfg.define(0xc0).on_read([](uint64_t v) -> uint64_t { return v & 1; });
    cfg.clear_log();
    CHECK(r.reset_full() == MemStatus::Timeout);
    CHECK(cfg.wrote_exactly({{0xc0, 1}, {0xc0, 0}}));
  }
  // G33: bit 0 clears by itself.
  {
    IntelMemRig rig(Platform::G33);
    RegisterModel cfg("cfg", 256);
    cfg.define(0xc0).width(1).self_clearing(0x1, 3);
    ResetConfig c;
    c.device_config = &cfg;
    IntelMemReset r(rig.uncore, c);
    CHECK(r.reset_full() == MemStatus::Ok);
    CHECK(cfg.wrote_exactly({{0xc0, 1}}));
    cfg.define(0xc0).self_clearing(0, 0);
    CHECK(r.reset_full() == MemStatus::Timeout);
  }
  // G4x: the VCP clock gate around a media then a render reset.
  {
    IntelMemRig rig(Platform::G4x);
    RegisterModel cfg("cfg", 256);
    cfg.define(0xc0).width(1).self_clearing(0x1, 1);
    rig.gt.regs.poke(R::kVdecClkGateD, 0x3);
    ResetConfig c;
    c.device_config = &cfg;
    IntelMemReset r(rig.uncore, c);
    CHECK(r.reset_full() == MemStatus::Ok);
    CHECK(cfg.wrote_exactly({{0xc0, 0x0d}, {0xc0, 0x05}, {0xc0, 0}}));
    CHECK(rig.gt.regs.writes_to(R::kVdecClkGateD) == std::vector<uint64_t>({0x13, 0x3}));
  }
  // Ironlake: ILK_GDSR render then media.
  {
    IntelMemRig rig(Platform::Ironlake);
    rig.gt.regs.define(R::kIlkGdsr).self_clearing(0x1, 1);
    IntelMemReset r(rig.uncore, ResetConfig{});
    CHECK(r.reset_full() == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(R::kIlkGdsr) == std::vector<uint64_t>({3, 7, 0}));
    rig.gt.regs.define(R::kIlkGdsr).self_clearing(0, 0);
    rig.gt.regs.poke(R::kIlkGdsr, 0);
    rig.gt.regs.clear_log();
    CHECK(r.reset_full() == MemStatus::Timeout);
    CHECK(rig.gt.regs.writes_to(R::kIlkGdsr) == std::vector<uint64_t>({3, 0}));
    rig.gt.regs.set_dead(true);
    CHECK(r.reset_full() == MemStatus::Dead);
  }
}

void test_gen6_gen8() {
  // Sandy Bridge: GDRST bit 0, twice (i915), no engine handshake.
  {
    IntelMemRig rig(Platform::SandyBridge);
    model_gdrst(rig);
    IntelMemReset r(rig.uncore, ResetConfig{});
    CHECK(r.reset_full() == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(R::kGdrst) == std::vector<uint64_t>({1, 1}));
    CHECK(r.reset_engines(EngineSet{}) == MemStatus::Unsupported);
    CHECK(r.domain_bit(EngineClass::VideoEnhance, 0) == 0x10 && r.domain_bit(EngineClass::Video, 1) == 0);
  }
  // Broadwell: stop, readiness, GDRST, release, in that order.
  {
    IntelMemRig rig(Platform::Broadwell);
    model_gdrst(rig);
    EngineModel render, copy;
    model_engine(rig, 0x2000, &render);
    model_engine(rig, 0x22000, &copy);
    ResetConfig c;
    c.engines.render = 1;
    c.engines.copy = 1;
    IntelMemReset r(rig.uncore, c);
    CHECK(r.domain_bit(EngineClass::Video, 1) == 0x80);
    CHECK(r.reset_full() == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_in_order({{0x209c, masked_set(0x100)}, {0x2209c, masked_set(0x100)}, {0x20d0, masked_set(1)},
                                      {0x220d0, masked_set(1)}, {R::kGdrst, 1}, {R::kGdrst, 1}, {0x20d0, masked_clear(1)},
                                      {0x220d0, masked_clear(1)}}));
    CHECK(r.report().attempts == 1 && r.report().not_ready == 0 && r.report().stop_timeouts == 0);
    CHECK(rig.gt.regs.writes_to(0x2029c).empty());   // Wa_22011802037 is for gen 11 and 12
    // An engine reset of the blitter alone.
    rig.gt.regs.clear_log();
    EngineSet blitter;
    blitter.copy = 1;
    CHECK(r.reset_engines(blitter) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(R::kGdrst) == std::vector<uint64_t>({0x8, 0x8}));
    CHECK(rig.gt.regs.writes_to(0x20d0).empty());
    EngineSet other;
    other.video = 1;
    CHECK(r.reset_engines(other) == MemStatus::BadArgument);
  }
  // Readiness only from the second request: the first attempt is skipped, the second resets.
  {
    IntelMemRig rig(Platform::Skylake);
    model_gdrst(rig);
    EngineModel render;
    render.ready_from_request = 2;
    model_engine(rig, 0x2000, &render);
    ResetConfig c;
    c.engines.render = 1;
    IntelMemReset r(rig.uncore, c);
    CHECK(r.reset_full() == MemStatus::Ok);
    CHECK(render.requests == 2 && r.report().attempts == 1 && r.report().not_ready == 0);
    // Never ready: a single-engine reset times out without touching GDRST; a full reset goes on in its second attempt.
    render.ready_from_request = 0;
    render.requests = 0;
    rig.gt.regs.clear_log();
    EngineSet e;
    e.render = 1;
    CHECK(r.reset_engines(e) == MemStatus::Timeout);
    CHECK(rig.gt.regs.writes_to(R::kGdrst).empty());
    CHECK(rig.gt.regs.wrote_in_order({{0x20d0, masked_set(1)}, {0x20d0, masked_clear(1)}}));
    CHECK(r.report().not_ready == 0x2);
    rig.gt.regs.clear_log();
    CHECK(r.reset_full() == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(R::kGdrst) == std::vector<uint64_t>({1, 1}) && r.report().not_ready == 0x2);
  }
  // The catastrophic-error path: cleared by writing it, no readiness request.
  {
    IntelMemRig rig(Platform::KabyLake);
    model_gdrst(rig);
    EngineModel render;
    render.catastrophic = true;
    model_engine(rig, 0x2000, &render);
    ResetConfig c;
    c.engines.render = 1;
    IntelMemReset r(rig.uncore, c);
    EngineSet e;
    e.render = 1;
    CHECK(r.reset_engines(e) == MemStatus::Ok);
    CHECK(render.requests == 0);
    CHECK(rig.gt.regs.wrote_in_order({{0x20d0, masked_set(4)}, {R::kGdrst, 2}}));
  }
  // GDRST never completes: three attempts, Timeout.
  {
    IntelMemRig rig(Platform::Broadwell);
    model_gdrst(rig, 0, true);
    EngineModel render;
    model_engine(rig, 0x2000, &render);
    ResetConfig c;
    c.engines.render = 1;
    IntelMemReset r(rig.uncore, c);
    CHECK(r.reset_full() == MemStatus::Timeout);
    CHECK(r.report().attempts == 3);
    CHECK(rig.gt.regs.read_count(0x20d0) >= 3);
    CHECK((rig.gt.regs.peek(0x20d0) & 1) == 0);   // the request was released each time
  }
  // A streamer that never idles: counted, the reset goes on.
  {
    IntelMemRig rig(Platform::Broadwell);
    model_gdrst(rig);
    EngineModel render;
    model_engine(rig, 0x2000, &render);
    rig.gt.regs.define(0x209c).on_write([](uint64_t) {});
    ResetConfig c;
    c.engines.render = 1;
    IntelMemReset r(rig.uncore, c);
    const uint64_t before = rig.time.now_us();
    CHECK(r.reset_full() == MemStatus::Ok);
    CHECK(r.report().stop_timeouts == 1);
    CHECK(rig.time.now_us() - before >= R::kStopBusyUs + R::kStopSlowUs);
    rig.gt.regs.set_dead(true);
    CHECK(r.reset_full() != MemStatus::Ok);
  }
}

void test_gen11_sfc() {
  // Tiger Lake video 0 holds its SFC: locked, added to GDRST (bit 17), unlocked; Wa_22011802037 on each engine; xe waits once.
  {
    IntelMemRig rig(Platform::TigerLake);
    model_gdrst(rig);
    EngineModel vcs0;
    model_engine(rig, 0x1c0000, &vcs0);
    RegisterModel& regs = rig.gt.regs;
    regs.poke(0x1c0890, 1);   // usage
    regs.define(0x1c088c).on_write([&regs](uint64_t v) {
      const uint32_t status = static_cast<uint32_t>(regs.peek(0x1c0890));
      regs.poke(0x1c0890, (v & 1) ? (status | 2) : (status & ~2u));
    });
    regs.poke(0x8004, 0x3e000000 | 0x0200);   // a forcewake message pending: (value & value >> 16 & bits 13:9) != 0
    ResetConfig c;
    c.engines.video = 1;
    c.xe_flavour = true;
    IntelMemReset r(rig.uncore, c);
    CHECK(r.needs_message_wait());
    EngineSet e;
    e.video = 1;
    CHECK(r.reset_engines(e) == MemStatus::Ok);
    CHECK(r.report().message_timeouts == 1 && r.report().sfc_locked == (1u << 17));
    CHECK(regs.writes_to(R::kGdrst) == std::vector<uint64_t>({(1u << 5) | (1u << 17)}));
    CHECK(regs.wrote_in_order({{0x1c009c, masked_set(0x100)}, {0x1c029c, masked_set(0x400)}, {0x1c088c, 1}, {0x1c00d0, masked_set(1)},
                               {R::kGdrst, (1u << 5) | (1u << 17)}, {0x1c00d0, masked_clear(1)}, {0x1c088c, 0}}));
    // The SFC acknowledge never comes: the reset fails and the lock is released.
    regs.define(0x1c088c).on_write([](uint64_t) {});
    regs.clear_log();
    CHECK(r.reset_engines(e) == MemStatus::Timeout);
    CHECK(regs.writes_to(R::kGdrst).empty());
    CHECK(regs.peek(0x1c088c) == 0);
    // Released meanwhile: the usage bit drops once the lock is set: the SFC is left alone.
    regs.define(0x1c088c).on_write([&regs](uint64_t v) { regs.poke(0x1c0890, (v & 1) ? 2u : 0u); });
    regs.poke(0x1c0890, 1);
    regs.clear_log();
    CHECK(r.reset_engines(e) == MemStatus::Ok);
    CHECK(regs.writes_to(R::kGdrst) == std::vector<uint64_t>({1u << 5}));
  }
  // Wa_14010733141: video 0 not using the SFC itself, but its HCP half does through video enhance 0.
  {
    IntelMemRig rig(Platform::TigerLake);
    model_gdrst(rig);
    EngineModel vcs0;
    model_engine(rig, 0x1c0000, &vcs0);
    RegisterModel& regs = rig.gt.regs;
    regs.poke(0x1c2914, 1);
    regs.define(0x1ca01c).on_write([&regs](uint64_t v) { regs.poke(0x1ca018, v & 1); });
    ResetConfig c;
    c.engines.video = 1;
    c.engines.video_enhance = 1;
    IntelMemReset r(rig.uncore, c);
    EngineSet e;
    e.video = 1;
    CHECK(r.reset_engines(e) == MemStatus::Ok);
    CHECK(regs.writes_to(R::kGdrst) == std::vector<uint64_t>({(1u << 5) | (1u << 17), (1u << 5) | (1u << 17)}));
    CHECK(regs.writes_to(0x1ca01c) == std::vector<uint64_t>({1, 0}));
    // The video enhance engine still uses it itself: left alone.
    regs.poke(0x1ca014, 1);
    regs.clear_log();
    CHECK(r.reset_engines(e) == MemStatus::Ok);
    CHECK(regs.writes_to(R::kGdrst) == std::vector<uint64_t>({1u << 5, 1u << 5}));
  }
  // Which decode engines reach an SFC.
  {
    IntelMemRig icl(Platform::IceLake);
    ResetConfig c;
    c.engines.video = 0b0101;
    IntelMemReset r(icl.uncore, c);
    uint32_t bit = 0;
    CHECK(r.vcs_has_sfc(0, 0, &bit) && bit == (1u << 17));
    CHECK(!r.vcs_has_sfc(2, 0, &bit));   // logical index 1
    IntelMemRig tgl(Platform::TigerLake);
    c.engines.video = 0b1010;
    IntelMemReset t(tgl.uncore, c);
    CHECK(t.vcs_has_sfc(1, 0, &bit) && bit == (1u << 17));
    CHECK(t.vcs_has_sfc(3, 0, &bit) && bit == (1u << 18));
    c.engines.video = 0b0011;
    IntelMemReset t2(tgl.uncore, c);
    CHECK(!t2.vcs_has_sfc(1, 0, &bit));
    IntelMemRig dg2(Platform::Dg2);
    c.engines.video = 0b0101;
    c.engines.video_enhance = 0b11;
    IntelMemReset d(dg2.uncore, c);
    CHECK(!d.vcs_has_sfc(0, 0, &bit));                    // SFC 0 fused off
    CHECK(d.vcs_has_sfc(2, 1u << 25, &bit) && bit == (1u << 18));
    CHECK(d.vecs_has_sfc(1, 1u << 25, &bit) && bit == (1u << 18));
    CHECK(!d.vecs_has_sfc(0, 1u << 25, &bit));
    CHECK(d.domain_bit(EngineClass::Compute, 2) == 2 && d.domain_bit(EngineClass::VideoEnhance, 3) == (1u << 16));
    IntelMemRig pvc(Platform::PonteVecchio);
    IntelMemReset p(pvc.uncore, c);
    CHECK(p.domain_bit(EngineClass::Copy, 1) == (1u << 24) && p.domain_bit(EngineClass::Copy, 8) == (1u << 31));
    CHECK(p.needs_message_wait());   // 12.60: before 12.70
    IntelMemRig mtl(Platform::MeteorLake);
    IntelMemReset m(mtl.uncore, c);
    CHECK(!m.needs_message_wait());
  }
}

void test_dg2_and_mtl() {
  // DG2: every engine domain on its own, then the full reset.
  {
    IntelMemRig rig(Platform::Dg2);
    model_gdrst(rig);
    EngineModel render, copy;
    model_engine(rig, 0x2000, &render);
    model_engine(rig, 0x22000, &copy);
    rig.gt.regs.poke(R::kPavpFuse1, 0);
    ResetConfig c;
    c.engines.render = 1;
    c.engines.copy = 1;
    IntelMemReset r(rig.uncore, c);
    CHECK(r.reset_full() == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(R::kGdrst) == std::vector<uint64_t>({2, 2, 4, 4, 1, 1}));
  }
  // Meteor Lake media GT with a GSC: the HECI handshake around a full reset, or the reset without the GSC when it is idle.
  {
    IntelMemRig rig(Platform::MeteorLake, true);
    model_gdrst(rig, 2, false, 0x380000 + R::kGdrst);
    EngineModel vcs0, gsc;
    model_engine(rig, 0x1c0000, &vcs0);
    model_engine(rig, 0x11a000, &gsc);
    rig.gt.regs.poke(R::kHeciCsr, 0x10);
    ResetConfig c;
    c.engines.video = 1;
    c.engines.gsc = true;
    IntelMemReset r(rig.uncore, c);
    const uint64_t before = rig.time.now_us();
    CHECK(r.reset_full() == MemStatus::Ok);
    CHECK(rig.time.now_us() - before >= R::kGscSettleUs);
    CHECK(rig.gt.regs.wrote_in_order({{R::kHeciGs1, 1}, {R::kHeciCsr, 0x4}, {0x380000 + R::kGdrst, 1}, {R::kHeciGs1, 0}}));
    CHECK(rig.gt.regs.writes_to(0x380000 + R::kGdrst).size() == 1);   // 12.70 and later: one request even in the i915 form
    rig.gt.regs.clear_log();
    CHECK(r.reset_full(true) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0x380000 + R::kGdrst) == std::vector<uint64_t>({1u << 5}));
    CHECK(rig.gt.regs.writes_to(R::kHeciGs1).empty());
  }
}

void test_reset_threads() {
  IntelMemRig rig(Platform::Broadwell);
  model_gdrst(rig);
  EngineModel render, copy;
  model_engine(rig, 0x2000, &render);
  model_engine(rig, 0x22000, &copy);
  ResetConfig c;
  c.engines.render = 1;
  c.engines.copy = 1;
  IntelMemReset r(rig.uncore, c);
  std::vector<std::thread> threads;
  for (int t = 0; t < 3; ++t) {
    threads.emplace_back([&r, t] {
      EngineSet e;
      if (t & 1) e.copy = 1;
      else e.render = 1;
      for (int i = 0; i < 20; ++i) CHECK(r.reset_engines(e) == MemStatus::Ok);
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK((rig.gt.regs.peek(0x20d0) & 1) == 0 && (rig.gt.regs.peek(0x220d0) & 1) == 0);
}

void test_hang_check() {
  IntelMemRig rig(Platform::Skylake);
  IntelMemHangCheck h(rig.uncore, EngineClass::Render, 0);
  CHECK(h.recovery() == HangRecovery::EngineReset);
  HangVerdict v = HangVerdict::Idle;
  const uint64_t t0 = rig.time.now_us();
  CHECK(h.check(5, false, 0, &v) == MemStatus::Ok && v == HangVerdict::Idle);
  rig.gt.regs.poke(0x2074, 0x1000);
  rig.gt.regs.poke(0x205c, 0x1);
  rig.gt.regs.poke(0x206c, 0xaa);
  CHECK(h.check(5, true, t0 + 1000, &v) == MemStatus::Ok && v == HangVerdict::Progressing);
  CHECK(h.last_acthd() == 0x100001000ULL && h.last_instdone() == 0xaa);
  rig.time.advance(2000);
  // Past the deadline, ACTHD moved: progressing; then nothing moves: hung.
  rig.gt.regs.poke(0x2074, 0x1040);
  CHECK(h.check(5, true, t0 + 1000, &v) == MemStatus::Ok && v == HangVerdict::Progressing);
  CHECK(h.check(5, true, t0 + 1000, &v) == MemStatus::Ok && v == HangVerdict::Hung);
  // INSTDONE alone moving counts as progress; so does a completed request.
  rig.gt.regs.poke(0x206c, 0xab);
  CHECK(h.check(5, true, t0 + 1000, &v) == MemStatus::Ok && v == HangVerdict::Progressing);
  CHECK(h.check(6, true, t0 + 1000, &v) == MemStatus::Ok && v == HangVerdict::Progressing);
  // Overdue with no earlier sample: suspect.
  IntelMemHangCheck fresh(rig.uncore, EngineClass::Render, 0);
  CHECK(fresh.check(1, true, 0, &v) == MemStatus::Ok && v == HangVerdict::Suspect);
  IntelMemHangCheck missing(rig.uncore, EngineClass::Compute, 0);
  CHECK(missing.check(1, true, 0, &v) == MemStatus::BadArgument);
  // Heartbeats: due after the interval without completions, once per interval.
  CHECK(!h.heartbeat_due(10, true, 5000));
  rig.time.advance(4000);
  CHECK(!h.heartbeat_due(10, true, 5000));
  rig.time.advance(1000);
  CHECK(h.heartbeat_due(10, true, 5000));
  CHECK(!h.heartbeat_due(10, true, 5000));
  rig.time.advance(5000);
  CHECK(!h.heartbeat_due(11, true, 5000));   // progress restarts the interval
  CHECK(!h.heartbeat_due(11, false, 0));
  // Before gen 8: the device is reset; gen 2 / 3 read ACTHD at base + 0xc8.
  IntelMemRig old(Platform::I945G);
  IntelMemHangCheck o(old.uncore, EngineClass::Render, 0);
  CHECK(o.recovery() == HangRecovery::DeviceReset);
  old.gt.regs.poke(0x20c8, 0x777);
  CHECK(o.check(1, true, 1, &v) == MemStatus::Ok && o.last_acthd() == 0x777);
  old.gt.regs.set_dead(true);
  CHECK(o.check(1, true, 1, &v) == MemStatus::Dead);
}

void test_quirks() {
  {
    IntelMemRig rig(Platform::Broadwell);
    rig.gt.regs.poke(IntelMemQuirks::kGamwEcoDevRwIa, 0x100);
    CHECK(IntelMemQuirks::apply_gtt_workarounds(rig.uncore, true, true) == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_in_order({{0x4dd4, 0x67f1427f}, {0x4080, 0x10f}, {0x4024, 0}}));
    rig.gt.regs.clear_log();
    CHECK(IntelMemQuirks::apply_gtt_workarounds(rig.uncore, false, false) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0x4080).empty() && rig.gt.regs.peek(0x4024) == 0xf0007fff);
  }
  {
    IntelMemRig rig(Platform::Cherryview);
    CHECK(IntelMemQuirks::apply_gtt_workarounds(rig.uncore, false, false) == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0x4dd4) == 0x5ff101ff);
  }
  {
    IntelMemRig rig(Platform::IceLake);
    CHECK(IntelMemQuirks::apply_gtt_workarounds(rig.uncore, true, false) == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0x4dd4) == 0x67f1427f && rig.gt.regs.writes_to(0x4080).empty() && rig.gt.regs.peek(0x4024) == 0xf0007fff);
  }
  {
    IntelMemRig rig(Platform::TigerLake);
    CHECK(IntelMemQuirks::apply_gtt_workarounds(rig.uncore, true, true) == MemStatus::Ok);
    CHECK(rig.gt.regs.write_count() == 0);
    uint32_t banks = 0;
    CHECK(IntelMemQuirks::l3_bank_fuse(rig.uncore, false, &banks) == MemStatus::Unsupported);
  }
  {
    IntelMemRig rig(Platform::MeteorLake);
    rig.gt.regs.poke(IntelMemQuirks::kXehpFuse4, 0x50);
    rig.gt.regs.poke(IntelMemQuirks::kMtlGtActivityFactor, 0x18);
    uint32_t banks = 0;
    CHECK(IntelMemQuirks::l3_bank_fuse(rig.uncore, false, &banks) == MemStatus::Ok && banks == 5);
    CHECK(IntelMemQuirks::l3_bank_fuse(rig.uncore, true, &banks) == MemStatus::Ok && banks == 3);
    CHECK(!IntelMemQuirks::stolen_for_user(make_device(Platform::MeteorLake, 0)));
    CHECK(IntelMemQuirks::stolen_for_user(make_device(Platform::MeteorLake, 4)));
  }
  IntelMemDevice ilk = make_device(Platform::Ironlake);
  CHECK(!IntelMemQuirks::idle_before_unmap(ilk));
  ilk.mobile = true;
  ilk.vtd_active = true;
  CHECK(IntelMemQuirks::idle_before_unmap(ilk));
  CHECK(IntelMemQuirks::ppgtt_read_only(make_device(Platform::Skylake)) && !IntelMemQuirks::ppgtt_read_only(make_device(Platform::IceLake)));
  CHECK(IntelMemQuirks::parser_mandatory(make_device(Platform::KabyLake), EngineClass::Copy));
  CHECK(!IntelMemQuirks::parser_mandatory(make_device(Platform::KabyLake), EngineClass::Render));
  CHECK(IntelMemQuirks::relocations_into_ggtt(make_device(Platform::SandyBridge)));
}

}  // namespace

int main() {
  test_old_generations();
  test_gen6_gen8();
  test_gen11_sfc();
  test_dg2_and_mtl();
  test_reset_threads();
  test_hang_check();
  test_quirks();
  if (g_failed) {
    printf("IntelMemResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemResetTest: all passed\n");
  return 0;
}
