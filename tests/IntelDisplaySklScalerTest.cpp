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

// Pipe scalers and the panel fitter (document 12.3): the phase formula against hand-computed values, the limits per version, the
// scaler assignment rules, the fitted window, PS_CTRL per version and use, the register sequence (coefficients before the arming
// PS_WIN_SZ), detach, the sharpness filter, and the two first-vblank workarounds.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklScaler.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;
using S = IntelDisplaySklScaler;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t scalers = 2) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.pipe_mask = 0xF;
  for (uint8_t& s : info.scalers_per_pipe) s = scalers;
  return info;
}

ScalerUse plane_use(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh) {
  ScalerUse u;
  u.plane = 0;
  u.src_width = sw, u.src_height = sh, u.dst_width = dw, u.dst_height = dh;
  return u;
}

void test_phase() {
  CHECK(scale_16_16(1920, 1920) == 0x10000 && scale_16_16(3840, 1920) == 0x20000 && scale_16_16(1, 0) == 0);
  CHECK(scaler_phase(1, 0x10000, false) == 0x0001);   // 0: trip
  CHECK(scaler_phase(1, 0x20000, false) == 0x2001);   // +0.5
  CHECK(scaler_phase(1, 0x8000, false) == 0x3000);    // -0.25 -> 0.75, no trip
  CHECK(scaler_phase(2, 0x10000, true) == 0x0001);    // co-sited chroma at 1.0
  CHECK(scaler_phase(2, 0x10000, false) == 0x3000);   // -0.25
  CHECK(scaler_phase(2, 0x20000, false) == 0x0001);   // 0
  CHECK(scaler_phase(1, 0x2FFFF, false) == ((((0x2FFFF / 2 - 0x8000) >> 2) & 0xFFFE) | 1));
}

void test_limits() {
  const DisplayInfo skl = info_of(Platform::Skylake, 9), glk = info_of(Platform::GeminiLake, 10), icl = info_of(Platform::IceLake, 11),
                    tgl = info_of(Platform::TigerLake, 12), mtl = info_of(Platform::MeteorLake, 14);
  CHECK(check_scaler(skl, 0, plane_use(1920, 1080, 3840, 2160)) == ScalerStatus::Ok);
  CHECK(check_scaler(skl, 2, plane_use(1920, 1080, 3840, 2160)) == ScalerStatus::NoSuchScaler);
  CHECK(check_scaler(skl, 0, plane_use(7, 100, 100, 100)) == ScalerStatus::SourceTooSmall);
  CHECK(check_scaler(skl, 0, plane_use(100, 100, 100, 7)) == ScalerStatus::DestinationTooSmall);
  CHECK(check_scaler(skl, 0, plane_use(4097, 100, 4096, 100)) == ScalerStatus::SourceTooLarge);
  CHECK(check_scaler(icl, 0, plane_use(5120, 100, 4096, 100)) == ScalerStatus::Ok);
  CHECK(check_scaler(icl, 0, plane_use(5120, 4097, 4096, 4096)) == ScalerStatus::SourceTooLarge);
  CHECK(check_scaler(tgl, 0, plane_use(5120, 8192, 5120, 8192)) == ScalerStatus::Ok);
  CHECK(check_scaler(mtl, 0, plane_use(5120, 100, 5120, 100)) == ScalerStatus::SourceTooLarge);
  CHECK(check_scaler(skl, 0, plane_use(100, 100, 4097, 100)) == ScalerStatus::DestinationTooLarge);
  CHECK(check_scaler(icl, 0, plane_use(100, 100, 5121, 100)) == ScalerStatus::DestinationTooLarge);
  CHECK(check_scaler(tgl, 0, plane_use(100, 100, 8192, 8192)) == ScalerStatus::Ok);
  // Downscale below 3.0.
  CHECK(check_scaler(tgl, 0, plane_use(2999, 100, 1000, 100)) == ScalerStatus::Ok);
  CHECK(check_scaler(tgl, 0, plane_use(3000, 100, 1000, 100)) == ScalerStatus::ScaleTooLarge);
  CHECK(check_scaler(tgl, 0, plane_use(100, 3000, 100, 1000)) == ScalerStatus::ScaleTooLarge);
  // Semi-planar: 16x16 minimum; version 9 up to 2.0 (Gemini Lake: version 10); Skylake/Broxton refuse planar (#0870).
  ScalerUse nv = plane_use(15, 100, 100, 100);
  nv.semi_planar = true;
  CHECK(check_scaler(glk, 0, nv) == ScalerStatus::SourceTooSmall);
  nv = plane_use(2000, 1000, 1000, 1000);
  nv.semi_planar = true;
  CHECK(check_scaler(skl, 0, nv) == ScalerStatus::NoPlanarFormats);
  CHECK(check_scaler(info_of(Platform::Broxton, 9), 0, nv) == ScalerStatus::NoPlanarFormats);
  CHECK(check_scaler(glk, 0, nv) == ScalerStatus::Ok);
  nv.src_width = 2100;
  CHECK(check_scaler(glk, 0, nv) == ScalerStatus::Ok);
  // Version 14+: scaler 1 cannot downscale vertically.
  CHECK(check_scaler(mtl, 1, plane_use(100, 200, 100, 100)) == ScalerStatus::VerticalDownscale);
  CHECK(check_scaler(mtl, 0, plane_use(100, 200, 100, 100)) == ScalerStatus::Ok);
  CHECK(check_scaler(mtl, 1, plane_use(200, 100, 100, 100)) == ScalerStatus::Ok);
  CHECK(check_scaler(tgl, 1, plane_use(100, 200, 100, 100)) == ScalerStatus::Ok);
  // YCbCr 4:2:0 pipe output: horizontal below 1.5, no vertical downscale.
  ScalerUse y = plane_use(1400, 1000, 1000, 1000);
  y.pipe = true, y.ycbcr420_output = true;
  CHECK(check_scaler(tgl, 0, y) == ScalerStatus::Ok);
  y.src_width = 1500;
  CHECK(check_scaler(tgl, 0, y) == ScalerStatus::Ycbcr420Downscale);
  y.src_width = 1000, y.src_height = 1001;
  CHECK(check_scaler(tgl, 0, y) == ScalerStatus::VerticalDownscale);
  // needs_scaler.
  CHECK(!needs_scaler(tgl, plane_use(100, 100, 100, 100)) && needs_scaler(tgl, plane_use(100, 100, 200, 100)));
  ScalerUse n = plane_use(100, 100, 100, 100);
  n.semi_planar = true;
  CHECK(needs_scaler(glk, n) && needs_scaler(tgl, n));
  n.hdr_plane = true;
  CHECK(!needs_scaler(tgl, n) && needs_scaler(glk, n));
  ScalerUse pipe = plane_use(100, 100, 100, 100);
  pipe.pipe = true;
  CHECK(!needs_scaler(tgl, pipe));
  pipe.ycbcr420_output = true;
  CHECK(needs_scaler(tgl, pipe));
  for (ScalerStatus s : {ScalerStatus::Ok, ScalerStatus::NoSuchScaler, ScalerStatus::SourceTooSmall, ScalerStatus::SourceTooLarge,
                         ScalerStatus::DestinationTooSmall, ScalerStatus::DestinationTooLarge, ScalerStatus::ScaleTooLarge,
                         ScalerStatus::VerticalDownscale, ScalerStatus::Ycbcr420Downscale, ScalerStatus::NoFreeScaler, ScalerStatus::NoPlanarFormats})
    CHECK(std::string(scaler_status_name(s)) != "?");
}

void test_assign() {
  ScalerAssignment a;
  ScalerStatus s;
  const ScalerUse up = plane_use(100, 100, 200, 200), down = plane_use(200, 200, 100, 100);
  // Version 9: one use on a two-scaler pipe runs HQ on scaler 0; pipe C (one scaler) does not.
  DisplayInfo skl = info_of(Platform::Skylake, 9);
  skl.scalers_per_pipe[2] = 1;
  ScalerUse one[1] = {up};
  CHECK(assign_scalers(skl, kPipeA, ArrayView<const ScalerUse>(one, 1), &a, &s) && a.id[0] == 0 && a.high_quality);
  CHECK(assign_scalers(skl, kPipeC, ArrayView<const ScalerUse>(one, 1), &a, &s) && a.id[0] == 0 && !a.high_quality);
  ScalerUse two[2] = {up, down};
  CHECK(assign_scalers(skl, kPipeA, ArrayView<const ScalerUse>(two, 2), &a, &s) && a.id[0] == 0 && a.id[1] == 1 && !a.high_quality);
  CHECK(!assign_scalers(skl, kPipeC, ArrayView<const ScalerUse>(two, 2), &a, &s) && s == ScalerStatus::NoFreeScaler);
  CHECK(!assign_scalers(skl, 5, ArrayView<const ScalerUse>(one, 1), &a, &s) && s == ScalerStatus::NoFreeScaler);
  // Version 14: the vertical downscaler goes to scaler 0.
  const DisplayInfo mtl = info_of(Platform::MeteorLake, 14);
  CHECK(assign_scalers(mtl, kPipeA, ArrayView<const ScalerUse>(two, 2), &a, &s) && a.id[1] == 0 && a.id[0] == 1 && !a.high_quality);
  ScalerUse both[2] = {down, down};
  CHECK(!assign_scalers(mtl, kPipeA, ArrayView<const ScalerUse>(both, 2), &a, &s) && s == ScalerStatus::VerticalDownscale);
  CHECK(assign_scalers(info_of(Platform::TigerLake, 12), kPipeA, ArrayView<const ScalerUse>(both, 2), &a, &s) && a.id[0] == 0 && a.id[1] == 1);
  // A use outside the limits.
  ScalerUse bad[1] = {plane_use(4000, 100, 100, 100)};
  CHECK(!assign_scalers(mtl, kPipeA, ArrayView<const ScalerUse>(bad, 1), &a, &s) && s == ScalerStatus::ScaleTooLarge);
}

void test_fit() {
  FitWindow w = fit_window(FitMode::Full, 1280, 720, 1920, 1200);
  CHECK(w.x == 0 && w.y == 0 && w.width == 1920 && w.height == 1200);
  w = fit_window(FitMode::Center, 1280, 720, 1920, 1200);
  CHECK(w.x == 320 && w.y == 240 && w.width == 1280 && w.height == 720);
  w = fit_window(FitMode::Center, 1281, 721, 1920, 1200);
  CHECK(w.x == 318 && w.y == 238);   // even offsets
  CHECK(fit_window(FitMode::Center, 2000, 720, 1920, 1200).width == 0);
  // 16:9 on 16:10: letterbox.
  w = fit_window(FitMode::Aspect, 1280, 720, 1920, 1200);
  CHECK(w.width == 1920 && w.height == 1080 && w.x == 0 && w.y == 60);
  // 4:3 on 16:9: pillarbox.
  w = fit_window(FitMode::Aspect, 1024, 768, 1920, 1080);
  CHECK(w.height == 1080 && w.width == 1440 && w.x == 240 && w.y == 0);
  w = fit_window(FitMode::Aspect, 960, 600, 1920, 1200);
  CHECK(w.width == 1920 && w.height == 1200 && w.x == 0 && w.y == 0);
  CHECK(fit_window(FitMode::Aspect, 0, 600, 1920, 1200).width == 0 && fit_window(FitMode::Full, 10, 10, 0, 10).width == 0);
}

void test_program() {
  // Version 9 HQ on pipe B scaler 0, plane 2.
  {
    RegisterModel r("display", 0x100000);
    S s(r, info_of(Platform::Skylake, 9));
    ScalerUse u = plane_use(1920, 1080, 3840, 2160);
    u.plane = 1;
    u.dst_x = 10, u.dst_y = 20;
    CHECK(s.program(kPipeB, 0, u, true) == ScalerStatus::Ok);
    const uint32_t ctrl = S::kEnable | S::kModeHq9 | 2u << S::kBindingShift;
    CHECK(r.wrote_exactly({{0x68980, ctrl}, {0x68988, scaler_phase(1, 0x8000, false)}, {0x68994, scaler_phase(1, 0x8000, false)},
                           {0x68970, 10u << 16 | 20u}, {0x68974, 3840u << 16 | 2160u}}));
    // HQ only on scaler 0.
    CHECK(s.ctrl_value(u, false) == (S::kEnable | 2u << S::kBindingShift));
    r.clear_log();
    CHECK(s.program(kPipeB, 1, u, true) == ScalerStatus::Ok && r.peek(0x68A80) == (S::kEnable | 2u << S::kBindingShift));
    s.detach(kPipeB, 1);
    CHECK(r.peek(0x68A80) == 0 && r.peek(0x68A70) == 0 && r.peek(0x68A74) == 0);
    CHECK(s.program(kPipeB, 2, u) == ScalerStatus::NoSuchScaler);
    u.dst_width = 4097;
    CHECK(s.program(kPipeA, 0, u) == ScalerStatus::DestinationTooLarge);
  }
  // Version 10 NV12: planar mode, NV12 phases; nearest neighbour coefficients before PS_CTRL.
  {
    RegisterModel r("display", 0x100000);
    S s(r, info_of(Platform::GeminiLake, 10));
    ScalerUse u = plane_use(1920, 1080, 1920, 1080);
    u.semi_planar = true;
    u.filter = ScalerFilter::NearestNeighbour;
    CHECK(s.program(kPipeA, 0, u) == ScalerStatus::Ok);
    const std::vector<uint64_t> data = r.writes_to(0x6819C);
    CHECK(data.size() == 60 && data[0] == (0x3000u | 0x3000u << 16) && data[1] == (0x3000u | 0x0800u << 16) && data[59] == (0x3000u | 0x3000u << 16));
    CHECK(data[5] == (0x0800u | 0x3000u << 16));   // taps 10, 11: 10 % 7 = 3 -> 0x0800
    CHECK(r.writes_to(0x68198) == std::vector<uint64_t>({S::kCoefAutoIncrement, 0}));
    CHECK(r.peek(0x68180) == (S::kEnable | S::kModePlanar | 1u << S::kBindingShift | S::kFilterProgrammed));
    CHECK(r.peek(0x68188) == (uint32_t(scaler_phase(1, 0x10000, false)) << 16 | scaler_phase(2, 0x10000, false)));
    CHECK(r.peek(0x68194) == (uint32_t(scaler_phase(1, 0x10000, false)) << 16 | scaler_phase(2, 0x10000, true)));
    CHECK(r.wrote_in_order({{0x68198, 0}, {0x68180, r.peek(0x68180)}, {0x68174, 1920u << 16 | 1080u}}));
  }
  // Version 9: NV12 mode; no programmed filter.
  {
    RegisterModel r("display", 0x100000);
    S s(r, info_of(Platform::KabyLake, 9));
    ScalerUse u = plane_use(1920, 1080, 1920, 1080);
    u.filter = ScalerFilter::NearestNeighbour;
    CHECK(s.ctrl_value(u, false) == (S::kEnable | 1u << S::kBindingShift));
    CHECK(s.program(kPipeA, 0, u) == ScalerStatus::Ok && r.writes_to(0x68198).empty());
  }
  // Version 11 SDR plane NV12 with a linked Y plane 6 (index 5); HDR plane: no planar mode, RGB phases.
  {
    RegisterModel r("display", 0x100000);
    S s(r, info_of(Platform::IceLake, 11));
    ScalerUse u = plane_use(1920, 1080, 1920, 1080);
    u.plane = 3, u.semi_planar = true, u.y_plane = 5;
    CHECK(s.ctrl_value(u, false) == (S::kEnable | S::kModePlanar | 4u << S::kBindingShift | 6u << S::kYPlaneShift));
    u.hdr_plane = true, u.plane = 0, u.y_plane = 0xFF;
    CHECK(s.ctrl_value(u, false) == (S::kEnable | 1u << S::kBindingShift));
    uint32_t v = 0, h = 0;
    s.phases(u, &v, &h);
    CHECK(v == scaler_phase(1, 0x10000, false) && h == scaler_phase(1, 0x10000, false));
    ScalerUse p = plane_use(1280, 720, 1920, 1080);
    p.pipe = true;
    CHECK(s.ctrl_value(p, false) == S::kEnable);
  }
}

void test_sharpness() {
  RegisterModel r("display", 0x100000);
  S s(r, info_of(Platform::PantherLake, 30));
  r.poke(0x68280, S::kEnable);
  CHECK(s.set_sharpness(kPipeA, 0x40, 1) == ScalerStatus::Ok);
  CHECK(r.peek(0x682B0) == (S::kSharpnessEnable | 0x40u << 8 | 1u) && r.peek(0x68280) == (S::kEnable | S::kFilterProgrammed));
  CHECK(s.set_sharpness(kPipeA, 0, 0) == ScalerStatus::Ok && r.peek(0x682B0) == 0 && r.peek(0x68280) == S::kEnable);
  CHECK(s.set_sharpness(kPipeA, 1, 3) == ScalerStatus::NoSuchScaler);
  S old(r, info_of(Platform::LunarLake, 20));
  CHECK(old.set_sharpness(kPipeA, 1, 0) == ScalerStatus::NoSuchScaler);
  S single(r, info_of(Platform::PantherLake, 30, 1));
  CHECK(single.set_sharpness(kPipeA, 1, 0) == ScalerStatus::NoSuchScaler);
}

void test_pfit() {
  ScalerUse u = plane_use(1280, 720, 1920, 1080);
  // ADL-P: mask, program, ECC clear; after the vblank the mask returns to 0 once both pipes saw theirs.
  {
    RegisterModel r("display", 0x100000);
    S s(r, info_of(Platform::AlderLakeP, 13));
    CHECK(s.pfit_enable(kPipeA, 0, u) == ScalerStatus::Ok);
    CHECK(r.wrote_in_order({{S::kErrFatalMask, 0xFFFFFFFFu}, {0x68180, S::kEnable}, {0x68174, 1920u << 16 | 1080u}, {0x681D0, 1}}));
    CHECK(s.pfit_enable(kPipeB, 1, u) == ScalerStatus::Ok && s.pfit_vblank_pending(kPipeA) && s.pfit_vblank_pending(kPipeB));
    s.pfit_after_vblank(kPipeA);
    CHECK(r.peek(S::kErrFatalMask) == 0xFFFFFFFFu && !s.pfit_vblank_pending(kPipeA));
    s.pfit_after_vblank(kPipeB);
    CHECK(r.peek(S::kErrFatalMask) == 0 && !s.pfit_vblank_pending(kPipeB));
    const uint64_t n = r.write_count();
    s.pfit_after_vblank(kPipeB);
    s.pfit_after_vblank(9);
    CHECK(r.write_count() == n);
    CHECK(r.writes_to(0x46520).empty());
  }
  // Version 10: DPF gating disabled until the vblank.
  {
    RegisterModel r("display", 0x100000);
    S s(r, info_of(Platform::GeminiLake, 10));
    r.poke(0x46524, 1u << 28);
    CHECK(s.pfit_enable(kPipeB, 0, u) == ScalerStatus::Ok);
    CHECK(r.peek(0x46524) == (1u << 28 | S::kPipeScalerGating) && r.peek(0x68980) == S::kEnable);
    s.pfit_after_vblank(kPipeB);
    CHECK(r.peek(0x46524) == 1u << 28 && r.writes_to(S::kErrFatalMask).empty());
  }
  // Other versions: just the scaler; refusals write nothing.
  {
    RegisterModel r("display", 0x100000);
    S s(r, info_of(Platform::TigerLake, 12));
    CHECK(s.pfit_enable(kPipeA, 0, u) == ScalerStatus::Ok && r.write_count() == 5);
    r.clear_log();
    ScalerUse big = plane_use(4000, 720, 1000, 720);
    CHECK(s.pfit_enable(kPipeA, 0, big) == ScalerStatus::ScaleTooLarge && r.write_count() == 0);
    CHECK(s.pfit_enable(kPipeA, 3, u) == ScalerStatus::NoSuchScaler && r.write_count() == 0);
  }
}

}  // namespace

int main() {
  test_phase();
  test_limits();
  test_assign();
  test_fit();
  test_program();
  test_sharpness();
  test_pfit();
  if (g_failed) {
    printf("IntelDisplaySklScalerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklScalerTest: all passed\n");
  return 0;
}
