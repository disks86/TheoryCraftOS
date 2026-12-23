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

// Valleyview/Cherryview watermarks (DisplayLegacy.md section 12.19): the FIFO split, the per-level values worked out by hand from the
// formulas (1080p60 at 148.5 MHz: 120 entries at PM2 and PM5, 360 at DDR DVFS), the level choice, CxSR conditions, overflow, every
// register field and the ninth bits, and the Cherryview transitions through the Punit model (order, the DDR ACK wait and its timeout,
// the missing vblank waiter).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVlvWatermarks.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

namespace {

VlvPipe hd_pipe() {
  VlvPipe p;
  p.active = true;
  p.pixel_rate_khz = 148500;
  p.htotal = 2200;
  p.primary = {true, 1920, 4};
  p.cursor = {true, 64, 4};
  return p;
}

struct Waiter final : IVblankWaiter {
  RegisterModel* mmio = nullptr;
  size_t writes_at_wait = 0;
  int waits = 0;
  void wait_vblank() override {
    ++waits;
    writes_at_wait = mmio->writes().size();
  }
};

// DDR_SETUP2: the Punit clears the ACK bit when a request is written (unless `stuck`).
void model_ddr(Rig& rig, const bool* stuck) {
  rig.boxes.on_iosf_write([&rig, stuck](uint8_t port, uint32_t address, uint32_t value) {
    if (port == 0x04 && address == 0x139 && !(stuck && *stuck)) rig.boxes.set_iosf(0x04, 0x139, value & ~0x100u);
  });
}

}  // namespace

static void test_plane_wm_and_split() {
  const VlvPipe p = hd_pipe();
  CHECK(vlv_wm::plane_wm(p, p.primary, VlvLevel::Pm2) == 120);
  CHECK(vlv_wm::plane_wm(p, p.primary, VlvLevel::Pm5) == 120);
  CHECK(vlv_wm::plane_wm(p, p.primary, VlvLevel::DdrDvfs) == 360);
  CHECK(vlv_wm::plane_wm(p, p.cursor, VlvLevel::Pm2) == 4);
  CHECK(vlv_wm::plane_wm(p, p.cursor, VlvLevel::DdrDvfs) == 12);
  CHECK(vlv_wm::plane_wm(p, p.sprite0, VlvLevel::Pm2) == 0);
  CHECK(vlv_wm::sr_fifo(Platform::Valleyview) == 1023 && vlv_wm::sr_fifo(Platform::Cherryview) == 1535);
  CHECK(vlv_wm::levels(Platform::Valleyview) == 1 && vlv_wm::levels(Platform::Cherryview) == 3);

  VlvFifoSplit s = vlv_fifo_split(p);
  CHECK(s.primary == 511 && s.sprite0 == 0 && s.sprite1 == 0);
  VlvPipe two = p;
  two.sprite0 = {true, 720, 2};
  s = vlv_fifo_split(two);
  CHECK(s.primary == 341 && s.sprite0 == 170 && s.sprite1 == 0);
  VlvPipe only1 = p;
  only1.sprite1 = {true, 720, 4};
  s = vlv_fifo_split(only1);
  CHECK(s.primary == 255 && s.sprite0 == 1 && s.sprite1 == 255);
  VlvPipe three = p;
  three.sprite0 = {true, 100, 4};
  three.sprite1 = {true, 100, 4};
  s = vlv_fifo_split(three);
  CHECK(s.primary == 171 && s.sprite0 == 170 && s.sprite1 == 170);
  CHECK(uint32_t{s.primary} + s.sprite0 + s.sprite1 == 511);
  VlvPipe none = p;
  none.primary.enabled = false;
  s = vlv_fifo_split(none);
  CHECK(s.primary == 511 && s.sprite0 == 0);
  VlvPipe off;
  s = vlv_fifo_split(off);
  CHECK(s.primary == 511);
}

static void test_compute() {
  const VlvPipe pipes[1] = {hd_pipe()};
  // Valleyview: PM2 only.
  Optional<VlvWatermarks> v = compute_vlv_watermarks(Platform::Valleyview, ArrayView<const VlvPipe>(pipes, 1));
  CHECK(v.has_value());
  CHECK(v->level == VlvLevel::Pm2 && v->cxsr && !v->pm5 && !v->ddr_dvfs && !v->overflow);
  CHECK(v->pipe[0].primary == 391 && v->pipe[0].cursor == 59 && v->pipe[0].sprite0 == 0);
  CHECK(v->sr_plane == 903 && v->sr_cursor == 59);
  // Cherryview: the DDR DVFS level fits.
  Optional<VlvWatermarks> c = compute_vlv_watermarks(Platform::Cherryview, ArrayView<const VlvPipe>(pipes, 1));
  CHECK(c->level == VlvLevel::DdrDvfs && c->pm5 && c->ddr_dvfs && c->cxsr);
  CHECK(c->pipe[0].primary == 151 && c->pipe[0].cursor == 51 && c->sr_plane == 1175 && c->sr_cursor == 51);

  // Two active pipes: PM2, no CxSR.
  const VlvPipe both[2] = {hd_pipe(), hd_pipe()};
  c = compute_vlv_watermarks(Platform::Cherryview, ArrayView<const VlvPipe>(both, 2));
  CHECK(c->level == VlvLevel::Pm2 && !c->cxsr && !c->pm5 && !c->ddr_dvfs);
  CHECK(c->pipe[1].primary == 391);
  // Pipe C alone: levels yes, CxSR no.
  VlvPipe c_only[3] = {VlvPipe{}, VlvPipe{}, hd_pipe()};
  c = compute_vlv_watermarks(Platform::Cherryview, ArrayView<const VlvPipe>(c_only, 3));
  CHECK(c->level == VlvLevel::DdrDvfs && !c->cxsr);
  // Two planes on the one pipe: no CxSR.
  VlvPipe with_sprite[1] = {hd_pipe()};
  with_sprite[0].sprite0 = {true, 640, 4};
  c = compute_vlv_watermarks(Platform::Cherryview, ArrayView<const VlvPipe>(with_sprite, 1));
  CHECK(!c->cxsr);
  // A level that does not fit stops the search: 2560 wide, DDR DVFS needs 3 * 2560 * 4 / 64 = 480 > fifo share.
  VlvPipe wide[1] = {hd_pipe()};
  wide[0].primary.width = 2560;
  wide[0].sprite0 = {true, 2560, 4};
  c = compute_vlv_watermarks(Platform::Cherryview, ArrayView<const VlvPipe>(wide, 1));
  CHECK(c->level == VlvLevel::Pm5 && c->pm5 && !c->ddr_dvfs && !c->overflow);
  // PM2 overflow: clamped to 0 free entries and reported.
  VlvPipe huge[1] = {hd_pipe()};
  huge[0].primary.width = 4096;
  huge[0].sprite0 = {true, 4096, 4};
  c = compute_vlv_watermarks(Platform::Cherryview, ArrayView<const VlvPipe>(huge, 1));
  CHECK(c->overflow && !c->cxsr && c->level == VlvLevel::Pm2);
  CHECK(c->fifo[0].primary == 256 && c->fifo[0].sprite0 == 255 && c->pipe[0].sprite0 == 0 && c->pipe[0].primary == 0);
  // Not these platforms, or too many pipes.
  CHECK(!compute_vlv_watermarks(Platform::G45, ArrayView<const VlvPipe>(pipes, 1)).has_value());
  const VlvPipe three[3] = {hd_pipe(), hd_pipe(), hd_pipe()};
  CHECK(!compute_vlv_watermarks(Platform::Valleyview, ArrayView<const VlvPipe>(three, 3)).has_value());
  // No active pipe: everything at its FIFO size, no CxSR.
  c = compute_vlv_watermarks(Platform::Cherryview, ArrayView<const VlvPipe>());
  CHECK(!c->cxsr && c->pipe[0].primary == 511 && c->pipe[0].cursor == 63 && c->sr_plane == 1535);
}

static void test_write_registers() {
  Rig rig(Platform::Valleyview);
  VlvPipe pipes[2] = {hd_pipe(), hd_pipe()};
  pipes[0].sprite0 = {true, 720, 2};
  pipes[1].sprite1 = {true, 320, 4};
  const VlvWatermarks w = *compute_vlv_watermarks(Platform::Valleyview, ArrayView<const VlvPipe>(pipes, 2));
  rig.mmio.poke(0x1F0060, 0x80000000u);   // a bit outside the fields stays
  CHECK(write_vlv_watermarks(rig.io, w) == DisplayStatus::Ok);
  // Pipe A: sprite 0 starts at 341 (0x155), sprite 1 at 511 (0x1FF). Pipe B: primary 255, sprite 0 1: starts 255 and 256.
  CHECK(w.fifo[1].primary == 255 && w.fifo[1].sprite0 == 1 && w.fifo[1].sprite1 == 255);
  CHECK(rig.mmio.peek(0x1F0030) == (0x55u | 0xFFu << 8 | 0xFFu << 16 | 0x00u << 24));
  CHECK(rig.mmio.peek(0x1F0060) == (0x80000000u | 1u << 0 | 1u << 4 | 0u << 8 | 1u << 12));
  CHECK(rig.mmio.peek(0x1F0050) == 0x82828282u && rig.mmio.peek(0x1F0054) == 0x82828282u);
  for (uint64_t r : {0x1F0068ull, 0x1F0070ull, 0x1F0074ull, 0x1F0078ull}) CHECK(rig.mmio.peek(r) == 0);
  CHECK(rig.mmio.writes_to(0x1F0064).size() == 2 && rig.mmio.writes_to(0x1F0064)[0] == 0);
  // Pipe A primary 341 - 120 = 221; sprite 0: 720 * 2 / 64 = 23 -> 170 - 23 = 147; cursor 59. Pipe B primary 255 - 120 = 135, sprite 1
  // 255 - 20 = 235, sprite 0 1 - 0 = 1. SR (no CxSR, written anyway): 1023 - 120 = 903.
  CHECK(w.pipe[0].primary == 221 && w.pipe[0].sprite0 == 147 && w.pipe[1].primary == 135 && w.pipe[1].sprite1 == 235 && w.pipe[1].sprite0 == 1);
  const uint32_t fw1 = (903u & 0x1FFu) << 23 | 59u << 16 | 135u << 8 | 221u;
  CHECK(rig.mmio.peek(0x1F0034) == fw1);
  CHECK(rig.mmio.peek(0x1F0038) == (0u << 16 | 59u << 8 | 147u));   // sprite 1 of pipe A off: 0 free entries of 0
  CHECK(rig.mmio.peek(0x1F003C) == 59u << 24);
  CHECK(rig.mmio.peek(0x1F007C) == (235u << 16 | 1u));
  CHECK(rig.mmio.peek(0x1F0064) == ((903u >> 9) << 24));   // no plane value above 255 here

  // Ninth bits: one pipe with the whole FIFO, on Cherryview.
  Rig chv(Platform::Cherryview);
  const VlvPipe one[1] = {hd_pipe()};
  VlvWatermarks c = *compute_vlv_watermarks(Platform::Valleyview, ArrayView<const VlvPipe>(one, 1));   // PM2 values (391 > 255)
  c.pipe[2].primary = 300;
  c.pipe[2].cursor = 7;
  c.pipe[2].sprite0 = 260;
  c.pipe[2].sprite1 = 10;
  c.fifo[2] = {200, 100, 211};
  CHECK(write_vlv_watermarks(chv.io, c) == DisplayStatus::Ok);
  CHECK((chv.mmio.peek(0x1F0034) & 0xFFu) == (391u & 0xFFu));
  const uint32_t howm = chv.mmio.peek(0x1F0064);
  CHECK((howm & 1u) != 0);                      // plane A bit 8
  CHECK((howm & (1u << 21)) != 0);              // plane C bit 8
  CHECK((howm & (1u << 22)) != 0);              // sprite E (pipe C sprite 0) bit 8
  CHECK((howm & (1u << 23)) == 0);
  CHECK(((howm >> 24) & 3u) == (903u >> 9));
  CHECK(chv.mmio.peek(0x1F007C) == ((300u & 0xFFu) << 16 | 7u));   // DSPFW9_CHV
  CHECK(chv.mmio.peek(0x1F00B8) == (10u << 16 | (260u & 0xFFu)));  // DSPFW8_CHV
  CHECK(chv.mmio.peek(0x1F006C) == (200u | (300u & 0xFFu) << 8));   // DSPARB3: starts 200 and 300
  CHECK((chv.mmio.peek(0x1F0060) & (1u << 20)) != 0 && (chv.mmio.peek(0x1F0060) & (1u << 16)) == 0);
  CHECK(chv.mmio.peek(0x1F0058) == 0x82828282u);

  Rig g45(Platform::G45);
  CHECK(write_vlv_watermarks(g45.io, c) == DisplayStatus::WrongPlatform);
}

static void test_chv_transitions() {
  Rig rig(Platform::Cherryview);
  bool stuck = false;
  model_ddr(rig, &stuck);
  rig.mmio.poke(0x186500, 0x8000u);              // CxSR on
  rig.boxes.set_iosf(0x04, 0x36, 0x40u);          // PM5 on
  rig.boxes.set_iosf(0x04, 0x139, 0x2u);          // DVFS on (not forced high), a stale low-frequency force
  VlvPowerState state;
  CHECK(read_vlv_power_state(rig.io, &state) == DisplayStatus::Ok && state.cxsr && state.pm5 && state.ddr_dvfs);

  // Down to two pipes: DVFS off, PM5 off, CxSR off, vblank, then the values.
  const VlvPipe both[2] = {hd_pipe(), hd_pipe()};
  const VlvWatermarks low = *compute_vlv_watermarks(Platform::Cherryview, ArrayView<const VlvPipe>(both, 2));
  Waiter waiter;
  waiter.mmio = &rig.mmio;
  // Without a waiter: refused, nothing written.
  rig.mmio.clear_log();
  CHECK(apply_vlv_watermarks(rig.io, low, nullptr) == DisplayStatus::WrongState);
  CHECK(rig.mmio.writes_to(0x1F0034).empty() && rig.mmio.writes_to(0x186500).empty());
  const size_t requests_before = rig.boxes.iosf_requests().size();
  CHECK(apply_vlv_watermarks(rig.io, low, &waiter, &state) == DisplayStatus::Ok);
  CHECK(!state.cxsr && !state.pm5 && !state.ddr_dvfs);
  CHECK(waiter.waits == 1);
  std::vector<FakeMailboxes::IosfRequest> writes;
  const auto all = rig.boxes.iosf_requests();
  for (size_t i = requests_before; i < all.size(); ++i) {
    if (all[i].port == 0x04 && all[i].opcode == 0x07) writes.push_back(all[i]);
  }
  CHECK(writes.size() == 2 && writes[0].address == 0x139 && writes[0].data == 0x101u && writes[1].address == 0x36 && writes[1].data == 0);
  CHECK(rig.boxes.iosf(0x04, 0x139) == 0x1u);
  CHECK(rig.mmio.peek(0x186500) == 0);
  // CxSR went off before the wait; the values after it.
  const auto mm = rig.mmio.writes();
  size_t cxsr_write = mm.size(), fw1_write = 0;
  for (size_t i = 0; i < mm.size(); ++i) {
    if (mm[i].offset == 0x186500 && cxsr_write == mm.size()) cxsr_write = i;
    if (mm[i].offset == 0x1F0034) fw1_write = i;
  }
  CHECK(cxsr_write < waiter.writes_at_wait && fw1_write >= waiter.writes_at_wait);

  // Back to one pipe: CxSR, PM5, DVFS on in that order.
  const VlvPipe one[1] = {hd_pipe()};
  const VlvWatermarks high = *compute_vlv_watermarks(Platform::Cherryview, ArrayView<const VlvPipe>(one, 1));
  const size_t before = rig.boxes.iosf_requests().size();
  CHECK(apply_vlv_watermarks(rig.io, high, &waiter, &state) == DisplayStatus::Ok);
  CHECK(state.cxsr && state.pm5 && state.ddr_dvfs && waiter.waits == 1);
  CHECK(rig.mmio.peek(0x186500) == 0x8000u);
  CHECK((rig.boxes.iosf(0x04, 0x36) & 0x40u) != 0 && rig.boxes.iosf(0x04, 0x139) == 0);
  writes.clear();
  const auto all2 = rig.boxes.iosf_requests();
  for (size_t i = before; i < all2.size(); ++i) {
    if (all2[i].port == 0x04 && all2[i].opcode == 0x07) writes.push_back(all2[i]);
  }
  CHECK(writes.size() == 2 && writes[0].address == 0x36 && writes[1].address == 0x139 && writes[1].data == 0x100u);

  // The ACK never clears: Timeout after 3 ms.
  stuck = true;
  const uint64_t t0 = rig.time.now_us();
  CHECK(chv_set_ddr_dvfs(rig.io, false) == DisplayStatus::Timeout);
  CHECK(rig.time.now_us() - t0 >= 3000);
  stuck = false;
  // Valleyview: no Punit levels; CxSR only.
  Rig vlv(Platform::Valleyview);
  CHECK(chv_set_pm5(vlv.io, true) == DisplayStatus::WrongPlatform);
  CHECK(chv_set_ddr_dvfs(vlv.io, true) == DisplayStatus::WrongPlatform);
  CHECK(read_vlv_power_state(vlv.io, &state) == DisplayStatus::Ok && !state.pm5 && !state.ddr_dvfs);
  // Cherryview without a sideband.
  Rig bare(Platform::Cherryview, Pch::None, false, false, false);
  CHECK(read_vlv_power_state(bare.io, &state) == DisplayStatus::NoSideband);
  CHECK(chv_set_pm5(bare.io, false) == DisplayStatus::NoSideband);
}

int main() {
  test_plane_wm_and_split();
  test_compute();
  test_write_registers();
  test_chv_transitions();
  if (g_failed != 0) {
    printf("IntelDisplayLegacyVlvWatermarksTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyVlvWatermarksTest: all passed\n");
  return 0;
}
