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

// Scaling and underscan (RadeonKmsCore/AmdRadeonScaling) against docs/Hardware/AMD/RadeonKmsCore.md 12.9: the 20.12 ratios, the
// scaler mode for every RMX type, native modes and TV outputs, underscan on, automatic on HDTV timings only, user borders, the
// refusal of borders that leave nothing, and the DATA_FORMAT interleave bit on AVIVO and DCE4 CRTCs.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScaling.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ScalingRequest mode(uint32_t h, uint32_t v) {
  ScalingRequest r;
  r.hdisplay = h, r.vdisplay = v;
  return r;
}

void ratios() {
  CHECK(scale_ratio(768, 1080) == (768u << 12) / 1080 && scale_ratio(1920, 1920) == 0x1000 && scale_ratio(1, 0) == 0);
  CHECK(scale_ratio(2560, 1280) == 0x2000);
}

void scaler_modes() {
  ScalingResult s;
  ScalingRequest r = mode(1024, 768);
  r.rmx = RmxType::Full;
  CHECK(compute_scaling(r, &s) && s.scaler == ScalerMode::Expansion && !s.underscan_active && s.hborder == 0);
  r.rmx = RmxType::Aspect;
  CHECK(compute_scaling(r, &s) && s.scaler == ScalerMode::Expansion);
  r.rmx = RmxType::Centre;
  CHECK(compute_scaling(r, &s) && s.scaler == ScalerMode::Centre);
  r.rmx = RmxType::Off;
  CHECK(compute_scaling(r, &s) && s.scaler == ScalerMode::Disable);
  r.rmx = RmxType::Full;
  r.native_mode = true;
  CHECK(compute_scaling(r, &s) && s.scaler == ScalerMode::Disable);
  r.tv_output = true;
  CHECK(compute_scaling(r, &s) && s.scaler == ScalerMode::MultiTap);
  CHECK(static_cast<uint8_t>(ScalerMode::MultiTap) == 3 && static_cast<uint8_t>(ScalerMode::Centre) == 1);
}

void underscan() {
  ScalingResult s;
  // On: computed borders (1920 >> 5) + 16 = 76, (1080 >> 5) + 16 = 49; expansion.
  ScalingRequest r = mode(1920, 1080);
  r.underscan = UnderscanType::On;
  CHECK(compute_scaling(r, &s) && s.underscan_active && s.hborder == 76 && s.vborder == 49 && s.scaler == ScalerMode::Expansion);
  // User values win.
  r.user_hborder = 10, r.user_vborder = 0;
  CHECK(compute_scaling(r, &s) && s.hborder == 10 && s.vborder == 49);
  // Auto: HDMI sinks with HDTV timings only.
  r = mode(1280, 720);
  r.underscan = UnderscanType::Auto;
  CHECK(compute_scaling(r, &s) && !s.underscan_active);   // not an HDMI sink
  r.hdmi_sink = true;
  CHECK(compute_scaling(r, &s) && s.underscan_active && s.hborder == 56 && s.vborder == 38);
  r = mode(1280, 1024);
  r.underscan = UnderscanType::Auto;
  r.hdmi_sink = true;
  CHECK(compute_scaling(r, &s) && !s.underscan_active && s.scaler == ScalerMode::Disable);
  CHECK(hdtv_timing(720, 480) && !hdtv_timing(640, 480) && hdtv_timing(720, 576) && hdtv_timing(1024, 576) && hdtv_timing(1920, 1080));
  // Borders that leave no picture.
  r = mode(32, 24);   // 17-pixel borders on each side of 32
  r.underscan = UnderscanType::On;
  CHECK(!compute_scaling(r, &s));
  r = mode(1920, 1080);
  r.underscan = UnderscanType::On;
  r.user_hborder = 960;
  CHECK(!compute_scaling(r, &s));
}

void interleave() {
  FakeDriverTime time;
  RegisterModel juniper_mmio("mmio", 0x20000);
  AmdRadeonRegisterAccess juniper(juniper_mmio, AmdRadeonChip(Family::Juniper, flag::kPcie, 0x68b8), time);
  CHECK(write_interleave(juniper, 3, true) && juniper_mmio.peek(0x6b00 + 0xa400) == 1);
  CHECK(write_interleave(juniper, 3, false) && juniper_mmio.peek(0x6b00 + 0xa400) == 0);
  CHECK(!write_interleave(juniper, 6, true));
  RegisterModel rv610_mmio("mmio", 0x10000);
  AmdRadeonRegisterAccess rv610(rv610_mmio, AmdRadeonChip(Family::RV610, flag::kPcie, 0x94c1), time);
  CHECK(write_interleave(rv610, 1, true) && rv610_mmio.peek(0x6d28) == 1 && !write_interleave(rv610, 2, true));
  RegisterModel r300_mmio("mmio", 0x10000);
  AmdRadeonRegisterAccess r300(r300_mmio, AmdRadeonChip(Family::R300, flag::kAgp, 0x4144), time);
  CHECK(!write_interleave(r300, 0, true) && r300_mmio.writes().empty());
}

}  // namespace

int main() {
  ratios();
  scaler_modes();
  underscan();
  interleave();
  if (g_failed != 0) {
    printf("AmdRadeonScalingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonScalingTest: all passed\n");
  return 0;
}
