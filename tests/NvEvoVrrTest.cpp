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

// VRR of the NvEvo unit (DisplayEvo.md 12.19): the 110% rule, the G-SYNC raster, the minimum frame idle with its fallback, the vblank
// extension, the lock pin codes of both families, STALL_LOCK on 947d and NVDisplay (c57d and the ca7d stride), DISPLAY_RATE with the
// interval clamp, MIN_FRAME_IDLE, the per-head activate and deactivate of 12.19.4 and 12.19.5, the media-VRR raster, the cursor RELEASE_ELV,
// the Adaptive-Sync SDP bytes and its AD102 shared-generic and GB202 generic slots (with the busy wait and a dead device), the MSA-ignore
// bit, the VTEM payload and the head infoframe methods, and the failure cases.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoVrr.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvevotest::FakeNvEvoDpSink;
using W = RegisterModel::Write;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }
constexpr uint32_t kGk104 = 0xe4, kGm107 = 0x117, kGp102 = 0x132, kGv100 = 0x140, kTu102 = 0x162, kAd102 = 0x192, kGb202 = 0x1a2;

uint32_t get(const NvEvoMethodList& l, uint32_t offset) {
  uint32_t v = 0xdeadbeefu;
  (void)l.find(offset, v);
  return v;
}

// 3840 x 2160 at 594 MHz: htotal 4400, vtotal 2250, blank end 82, blank start 82 + 2160.
NvEvoRaster raster() {
  NvEvoRaster r;
  r.h_active = 4400;
  r.v_active = 2250;
  r.v_blanke = 82;
  r.v_blanks = 82 + 2160;
  r.clock_khz = 594000;
  return r;
}

void mode_rules() {
  CHECK(nv_evo_vrr_mode_allowed(60000, 48000) && nv_evo_vrr_mode_allowed(52800, 48000) && !nv_evo_vrr_mode_allowed(52799, 48000));
  CHECK(!nv_evo_vrr_mode_allowed(60000, 0));
  NvEvoRaster r = raster();
  CHECK(nv_evo_vrr_gsync_raster(r) == NvEvoStatus::Ok && r.v_active == 2252 && r.v_blanke == 84 && r.v_blanks == 2244);
  r.v_active = 0xfffe;
  CHECK(nv_evo_vrr_gsync_raster(r) == NvEvoStatus::BadArgument && r.v_active == 0xfffe);

  // Full-screen viewport: leading = 82 + 0 + 0 + 1, trailing = 2250 - 83 - 2160.
  NvEvoMinFrameIdle idle = nv_evo_min_frame_idle(raster(), 2160, 0);
  CHECK(idle.leading == 83 && idle.trailing == 7);
  // A 2000-line viewport centred, moved 3 lines up.
  idle = nv_evo_min_frame_idle(raster(), 2000, -3);
  CHECK(idle.leading == 82 + 80 - 3 + 1 && idle.trailing == 2250 - 160 - 2000);
  // Leading below 2 is raised to 2.
  NvEvoRaster small = raster();
  small.v_blanke = 0;
  small.v_blanks = 2160;
  idle = nv_evo_min_frame_idle(small, 2160, -5);
  CHECK(idle.leading == 2 && idle.trailing == 88);
  // Fallbacks: viewport taller than the active area, lines past the total.
  idle = nv_evo_min_frame_idle(raster(), 2161, 0);
  CHECK(idle.leading == 2 && idle.trailing == 1);
  idle = nv_evo_min_frame_idle(raster(), 2160, 100);
  CHECK(idle.leading == 2 && idle.trailing == 1);

  // 594 MHz / (48 Hz * 4400) = 2812 lines: 562 more than the 2250 of the mode.
  uint32_t lines = 0;
  CHECK(nv_evo_vrr_max_vblank_extension(raster(), 48000, lines) == NvEvoStatus::Ok && lines == 562);
  CHECK(nv_evo_vrr_max_vblank_extension(raster(), 60000, lines) == NvEvoStatus::Ok && lines == 0);
  CHECK(nv_evo_vrr_max_vblank_extension(raster(), 0, lines) == NvEvoStatus::BadArgument);
  NvEvoRaster dead = raster();
  dead.clock_khz = 0;
  CHECK(nv_evo_vrr_max_vblank_extension(dead, 48000, lines) == NvEvoStatus::BadArgument);
}

void pins() {
  uint32_t c = 0;
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::Evo2, {}, c) == NvEvoStatus::Ok && c == 0x10);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::NvDisplay, {}, c) == NvEvoStatus::Ok && c == 0);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::Evo2, {NvEvoLockPinKind::Pin, 5}, c) == NvEvoStatus::Ok && c == 5);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::NvDisplay, {NvEvoLockPinKind::Pin, 15}, c) == NvEvoStatus::Ok && c == 0x10);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::Evo2, {NvEvoLockPinKind::InternalFlip, 1}, c) == NvEvoStatus::Ok && c == 0x1f);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::NvDisplay, {NvEvoLockPinKind::InternalFlip, 3}, c) == NvEvoStatus::Ok && c == 0x17);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::Evo2, {NvEvoLockPinKind::InternalScan, 3}, c) == NvEvoStatus::Ok && c == 0x1b);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::NvDisplay, {NvEvoLockPinKind::InternalScan, 7}, c) == NvEvoStatus::Ok && c == 0x1f);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::Evo2, {NvEvoLockPinKind::Pin, 16}, c) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::Evo2, {NvEvoLockPinKind::InternalFlip, 2}, c) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::Evo2, {NvEvoLockPinKind::InternalScan, 4}, c) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::NvDisplay, {NvEvoLockPinKind::InternalFlip, 4}, c) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::NvDisplay, {NvEvoLockPinKind::InternalScan, 8}, c) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_lock_pin_code(NvEvoFamily::Evo1, {}, c) == NvEvoStatus::Unsupported);
}

void methods() {
  NvEvoMethodList l;
  NvEvoStallLock lock;
  lock.enable = true;
  // 947d head 1: 0x868 = enable | one shot << 1 | UNSPECIFIED << 2 | line lock << 7.
  CHECK(nv_evo_stall_lock(chip(kGm107), 1, lock, l) == NvEvoStatus::Ok && get(l, 0x868) == (1u | 2u | 0x10u << 2 | 0x80u));
  l.clear();
  CHECK(nv_evo_stall_lock(chip(kGp102), 3, lock, l) == NvEvoStatus::Ok && get(l, 0x568 + 3 * 0x300) == (1u | 2u | 0x40u | 0x80u));
  NvEvoStallLock te = lock;
  te.te_negative = true;
  CHECK(nv_evo_stall_lock(chip(kGm107), 0, te, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_stall_lock(chip(kGk104), 0, lock, l) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_stall_lock(chip(kGm107), 4, lock, l) == NvEvoStatus::BadArgument);
  // c57d head 2 (0x2834 + 0x400): enable | one shot << 2 | pin 3 (code 4) << 4 | line lock << 12 | TE negative << 14.
  l.clear();
  te.pin = {NvEvoLockPinKind::Pin, 3};
  CHECK(nv_evo_stall_lock(chip(kTu102), 2, te, l) == NvEvoStatus::Ok && get(l, 0x2834u) == (1u | 4u | 4u << 4 | 1u << 12 | 1u << 14));
  // ca7d: stride 0x800.
  l.clear();
  CHECK(nv_evo_stall_lock(chip(kGb202), 2, lock, l) == NvEvoStatus::Ok && get(l, 0x3034u) == (1u | 4u | 1u << 12));
  CHECK(nv_evo_stall_lock(chip(kGb202), 8, lock, l) == NvEvoStatus::BadArgument);

  // DISPLAY_RATE: 48 Hz gives 20833 us; one shot with MIN_REFRESH; disable is continuous 0; the interval is clamped to 22 bits.
  l.clear();
  CHECK(nv_evo_display_rate(chip(kTu102), 1, true, 48000, l) == NvEvoStatus::Ok && get(l, 0x25a8u) == (1u | 1u << 2 | 20833u << 4));
  l.clear();
  CHECK(nv_evo_display_rate(chip(kGb202), 1, false, 48000, l) == NvEvoStatus::Ok && get(l, 0x29a8u) == 0);
  l.clear();
  CHECK(nv_evo_display_rate(chip(kTu102), 0, true, 1, l) == NvEvoStatus::Ok && get(l, 0x21a8u) == (1u | 1u << 2 | 0x3fffffu << 4));
  l.clear();
  CHECK(nv_evo_display_rate(chip(kTu102), 0, true, 0, l) == NvEvoStatus::Ok && get(l, 0x21a8u) == 1u);   // no interval: MIN_REFRESH off
  CHECK(nv_evo_display_rate(chip(kGm107), 0, true, 48000, l) == NvEvoStatus::Unsupported);

  // MIN_FRAME_IDLE.
  l.clear();
  CHECK(nv_evo_min_frame_idle_method(chip(kGv100), 1, {83, 7}, l) == NvEvoStatus::Ok && get(l, 0x2618u) == (83u | 7u << 16));
  CHECK(nv_evo_min_frame_idle_method(chip(kGv100), 0, {0x8000, 7}, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_min_frame_idle_method(chip(kGp102), 0, {2, 1}, l) == NvEvoStatus::Unsupported);

  // Per-head activate / deactivate.
  NvEvoVrrHead on;
  on.active = true;
  on.min_refresh_mhz = 48000;
  l.clear();
  CHECK(nv_evo_vrr_head(chip(kAd102), 0, on, l) == NvEvoStatus::Ok && l.size() == 2);
  CHECK(l.offsets()[0] == 0x2034u && l.data()[0] == (1u | 4u | 1u << 12) && l.offsets()[1] == 0x21a8u && l.data()[1] == (5u | 20833u << 4));
  NvEvoVrrHead off = on;
  off.active = false;
  l.clear();
  CHECK(nv_evo_vrr_head(chip(kAd102), 0, off, l) == NvEvoStatus::Ok && l.data()[0] == 1u << 12 && l.data()[1] == 0);
  // Frame lock in crash-lock mode on internal flip lock 1.
  on.frame_lock_pin = {NvEvoLockPinKind::InternalFlip, 1};
  on.frame_lock_crash = true;
  l.clear();
  CHECK(nv_evo_vrr_head(chip(kAd102), 0, on, l) == NvEvoStatus::Ok && l.data()[0] == (1u | 4u | 0x15u << 4));
  // EVO: stall lock only.
  l.clear();
  CHECK(nv_evo_vrr_head(chip(kGm107), 0, on, l) == NvEvoStatus::Ok && l.size() == 1 && get(l, 0x568u) == (1u | 2u | 0x40u | 0x80u));
  l.clear();
  CHECK(nv_evo_vrr_head(chip(kGm107), 0, off, l) == NvEvoStatus::Ok && l.size() == 1 && get(l, 0x568u) == 0x40u);
  CHECK(nv_evo_vrr_head(chip(kGk104), 0, on, l) == NvEvoStatus::Unsupported);

  // Media VRR (c87d on: GB202): raster size and fraction; a total past 15 bits is capped with fraction 0.
  l.clear();
  CHECK(nv_evo_vrr_media_raster(chip(kGb202), 1, 4400, 2700, 0x8000, l) == NvEvoStatus::Ok);
  CHECK(get(l, 0x2864u) == (4400u | 2700u << 16) && get(l, 0x2bccu) == 0x8000u);
  l.clear();
  CHECK(nv_evo_vrr_media_raster(chip(kGb202), 0, 4400, 0x9000, 0x1234, l) == NvEvoStatus::Ok && get(l, 0x2064u) == (4400u | 0x7fffu << 16) &&
        get(l, 0x23ccu) == 0);
  CHECK(nv_evo_vrr_media_raster(chip(kAd102), 0, 4400, 2700, 0, l) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_vrr_media_raster(chip(kGb202), 0, 0, 2700, 0, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_vrr_media_raster(chip(kGb202), 0, 4400, 2700, 0x10000, l) == NvEvoStatus::BadArgument);

  // Cursor RELEASE_ELV.
  NvEvoPioMethod m;
  CHECK(nv_evo_vrr_cursor_release(chip(kTu102), m) == NvEvoStatus::Ok && m.offset == 0x200 && m.data == 1);
  CHECK(nv_evo_vrr_cursor_release(chip(kGb202), m) == NvEvoStatus::Ok && m.data == 1);
  CHECK(nv_evo_vrr_cursor_release(chip(kGv100), m) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_vrr_cursor_release(chip(kGm107), m) == NvEvoStatus::Unsupported);
}

std::vector<uint8_t> sdp_bytes() {
  NvEvoAdaptiveSyncSdp s;
  s.min_vtotal = 2250;
  std::vector<uint8_t> b(kNvEvoAsSdpBytes);
  (void)nv_evo_adaptive_sync_sdp(s, ByteView(b.data(), b.size()));
  return b;
}

void adaptive_sync() {
  const auto b = sdp_bytes();
  const std::vector<uint8_t> want = {0x00, 0x22, 0x02, 0x09, 0x00, 0xca, 0x08, 0, 0, 0, 0, 0, 0};
  CHECK(b == want);
  NvEvoAdaptiveSyncSdp f;
  f.mode = NvEvoAsFrameRateMode::FavtReached;
  f.disable_sync_in_replay = true;
  f.rfb_update = true;
  f.min_vtotal = 0x1234;
  f.target_refresh = 0x3c5;
  f.target_divider = true;
  uint8_t out[kNvEvoAsSdpBytes];
  CHECK(nv_evo_adaptive_sync_sdp(f, ByteView(out, sizeof(out))) == NvEvoStatus::Ok);
  CHECK(out[4] == 0x0f && out[5] == 0x34 && out[6] == 0x12 && out[7] == 0xc5 && out[8] == (0x03 | 0x20));
  f.target_refresh = 0x400;
  CHECK(nv_evo_adaptive_sync_sdp(f, ByteView(out, sizeof(out))) == NvEvoStatus::BadArgument);
  f.target_refresh = 0;
  f.min_vtotal = 0x10000;
  CHECK(nv_evo_adaptive_sync_sdp(f, ByteView(out, sizeof(out))) == NvEvoStatus::BadArgument);
  f.min_vtotal = 0;
  CHECK(nv_evo_adaptive_sync_sdp(f, ByteView(out, 12)) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_has_adaptive_sync_sdp(chip(kAd102)) && nv_evo_has_adaptive_sync_sdp(chip(kGb202)) && !nv_evo_has_adaptive_sync_sdp(chip(kTu102)));

  // AD102: shared generic slot 0 of head 1 at 0x6f0600.
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  NvEvoVrrPackets ad(bar, time, chip(kAd102));
  bar.poke(0x6f0600, 0x101);
  CHECK(ad.adaptive_sync(1, ConstByteView(b.data(), b.size())) == NvEvoStatus::Ok);
  std::vector<W> seq = {{0x6f0600, 0x100}, {0x6f0604, 0x09022200u}, {0x6f0608, 0x0008ca00u}};
  for (uint32_t k = 1; k < 8; ++k) seq.push_back({0x6f0608 + k * 4, 0});
  seq.push_back({0x6f0600, 0x101});
  CHECK(bar.wrote_exactly(seq));
  bar.clear_log();
  CHECK(ad.adaptive_sync(1, ConstByteView()) == NvEvoStatus::Ok && bar.write_count() == 1 && bar.peek(0x6f0600) == 0x100);
  CHECK(ad.adaptive_sync(8, ConstByteView(b.data(), b.size())) == NvEvoStatus::BadArgument);
  CHECK(ad.adaptive_sync(0, ConstByteView(b.data(), 12)) == NvEvoStatus::BadArgument);

  // GB202: generic slot 2 of head 0 (control 0x6f0140, config 0x6f0144, data port 0x6f03f0 / 0x6f03f4).
  RegisterModel gb("bar0", 0x1000000);
  NvEvoVrrPackets g(gb, time, chip(kGb202));
  CHECK(g.adaptive_sync(0, ConstByteView(b.data(), b.size())) == NvEvoStatus::Ok);
  std::vector<W> gseq = {{0x6f0140, 0}, {0x6f0140, 0x00800000u}, {0x6f03f0, 2}, {0x6f03f4, 0x09022200u}, {0x6f03f4, 0x0008ca00u}};
  for (uint32_t k = 2; k < 9; ++k) gseq.push_back({0x6f03f4, 0});
  gseq.push_back({0x6f0144, 0});
  gseq.push_back({0x6f0140, 0x91u});
  CHECK(gb.wrote_exactly(gseq));
  // Busy for a while, then free; busy for ever: Timeout and nothing written; a dead device: DeviceLost.
  gb.clear_log();
  gb.poke(0x6f0540, 0x00400091u);
  gb.define(0x6f0540).script({0x00400091u, 0x00400090u, 0x00000090u});
  const uint64_t before = time.total_delay_us();
  CHECK(g.adaptive_sync(1, ConstByteView(b.data(), b.size())) == NvEvoStatus::Ok && time.total_delay_us() > before && gb.peek(0x6f0540) == 0x91u);
  RegisterModel stuck("bar0", 0x1000000);
  NvEvoVrrPackets s(stuck, time, chip(kGb202));
  stuck.poke(0x6f0140, 0x00400000u);
  const uint64_t t0 = time.total_delay_us();
  CHECK(s.adaptive_sync(0, ConstByteView(b.data(), b.size())) == NvEvoStatus::Timeout &&
        time.total_delay_us() - t0 >= NvEvoVrrPackets::kBusyTimeoutUs && stuck.writes_to(0x6f03f4).empty());
  stuck.set_dead(true);
  CHECK(s.adaptive_sync(0, ConstByteView(b.data(), b.size())) == NvEvoStatus::DeviceLost);
  // Other chips: Unsupported (MSA ignore only).
  NvEvoVrrPackets tu(bar, time, chip(kTu102));
  CHECK(tu.adaptive_sync(0, ConstByteView(b.data(), b.size())) == NvEvoStatus::Unsupported);

  // MSA ignore: bit 7 of 0x107, the spread bits kept.
  FakeNvEvoDpSink sink;
  sink.at(0x107) = 0x10;
  CHECK(nv_evo_vrr_msa_ignore(sink, true) == NvEvoStatus::Ok && sink.at(0x107) == 0x90);
  CHECK(nv_evo_vrr_msa_ignore(sink, true) == NvEvoStatus::Ok && sink.writes_to(0x107).size() == 1);
  CHECK(nv_evo_vrr_msa_ignore(sink, false) == NvEvoStatus::Ok && sink.at(0x107) == 0x10);
  sink.fail_read_at_ = 0x107;
  CHECK(nv_evo_vrr_msa_ignore(sink, true) == NvEvoStatus::NoDevice);
}

void vtem() {
  uint8_t d[kNvEvoVtemDataBytes];
  NvEvoVtem v;
  CHECK(nv_evo_vtem(v, ByteView(d, sizeof(d))) == NvEvoStatus::Ok);
  CHECK(d[0] == 0x84 && d[1] == 0 && d[2] == 1 && d[3] == 0 && d[4] == 1 && d[5] == 0 && d[6] == 4 && d[7] == 1 && d[8] == 0);
  for (uint32_t i = 11; i < sizeof(d); ++i) CHECK(d[i] == 0);
  // IT timing: base front porch 4, base refresh 0x13c (316 / 10 bits), HDMI 2.1 reduced blanking, sync requested.
  v.it_timing = true;
  v.base_vfront = 4;
  v.base_refresh = 0x13c;
  v.hdmi21_rb = true;
  v.sync = true;
  CHECK(nv_evo_vtem(v, ByteView(d, sizeof(d))) == NvEvoStatus::Ok && d[0] == 0x86 && d[8] == 4 && d[9] == (0x01 | 0x04) && d[10] == 0x3c);
  // QMS instead of VRR_EN; disabling: end bit, length 0, metadata 0.
  NvEvoVtem q;
  q.qms = true;
  CHECK(nv_evo_vtem(q, ByteView(d, sizeof(d))) == NvEvoStatus::Ok && d[7] == 0x06);
  NvEvoVtem off;
  off.enable = false;
  CHECK(nv_evo_vtem(off, ByteView(d, sizeof(d))) == NvEvoStatus::Ok && d[0] == (0x80 | 0x40 | 0x04) && d[6] == 0 && d[7] == 0);
  v.base_refresh = 0x400;
  CHECK(nv_evo_vtem(v, ByteView(d, sizeof(d))) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_vtem(q, ByteView(d, 31)) == NvEvoStatus::BadArgument);

  // GB202 (ca7d) head 1: CTRL EMP_OTHERS (2) | vsync (1) << 4 | every frame; HEADER 7f c0; DATA0 to DATA7.
  NvEvoVtem on;
  CHECK(nv_evo_vtem(on, ByteView(d, sizeof(d))) == NvEvoStatus::Ok);
  NvEvoMethodList l;
  CHECK(nv_evo_vtem_methods(chip(kGb202), 1, true, ConstByteView(d, sizeof(d)), l) == NvEvoStatus::Ok && l.size() == 10);
  CHECK(get(l, 0x2ba4u) == (2u | 1u << 4) && get(l, 0x2ba8u) == 0xc07fu && get(l, 0x2bacu) == 0x00010084u && get(l, 0x2bb0u) == 0x01040001u);
  CHECK(get(l, 0x2bc8u) == 0);
  l.clear();
  CHECK(nv_evo_vtem_methods(chip(kGb202), 0, false, ConstByteView(d, sizeof(d)), l) == NvEvoStatus::Ok && get(l, 0x23a4u) == (2u | 1u << 4 | 1u << 12));
  CHECK(nv_evo_vtem_methods(chip(kAd102), 0, true, ConstByteView(d, sizeof(d)), l) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_vtem_methods(chip(kGb202), 0, true, ConstByteView(d, 31), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_vtem_methods(chip(kGb202), 8, true, ConstByteView(d, sizeof(d)), l) == NvEvoStatus::BadArgument);
}

}  // namespace

int main() {
  mode_rules();
  pins();
  methods();
  adaptive_sync();
  vtem();
  if (g_failed) {
    printf("NvEvoVrrTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoVrrTest: all passed\n");
  return 0;
}
