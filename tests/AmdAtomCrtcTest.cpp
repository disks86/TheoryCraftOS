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

// Host test of AmdAtomCrtc (docs/Hardware/AMD/AtomBios.md 12.9): every CRTC table's parameter space as the table sees it (each fake table
// copies its first six PS dwords to registers 0x100..), the overscan computation for centring, aspect scaling (wider and taller targets) and
// borders, the DTD arithmetic with borders, SetCRTC_Timing's misc word with double scan and replication, argument checks, missing and failing
// tables.
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kEcho = 0x100;

std::vector<uint8_t> echo_table() {
  std::vector<uint8_t> code;
  for (uint32_t i = 0; i < 6; ++i) {
    const uint32_t reg = kEcho + i;
    code.insert(code.end(), {kMove + kDReg, attr(kSPs), lo(reg), hi(reg), static_cast<uint8_t>(i)});
  }
  code.push_back(kEot);
  return code;
}

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  std::unique_ptr<AmdAtomInterpreter> interp;
  Rig() {
    for (uint8_t index : {command::kSetCRTC_OverScan, command::kEnableScaler, command::kUpdateCRTC_DoubleBufferRegisters, command::kEnableCRTC,
                          command::kBlankCRTC, command::kEnableDispPowerGating, command::kSetCRTC_UsingDTDTiming, command::kSetCRTC_Timing}) {
      builder.command(index, echo_table(), 0, 24);
    }
  }
  bool open() {
    bytes = builder.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return false;
    interp = std::make_unique<AmdAtomInterpreter>(image, host, time, arena);
    return interp->initialize(AmdAtomInterpreter::Config()) == AtomError::None;
  }
  uint32_t in(uint32_t dword) { return host.regs.count(kEcho + dword) ? host.regs[kEcho + dword] : 0xDEADBEEF; }
};

// 1920x1080 with borders 8/4, as an adjusted mode.
AtomCrtcTiming mode_1080p() {
  AtomCrtcTiming t;
  t.hdisplay = 1920; t.hblank_end = 2200; t.hsync_start = 2008; t.hsync_end = 2052; t.htotal = 2200;
  t.vdisplay = 1080; t.vblank_end = 1125; t.vsync_start = 1084; t.vsync_end = 1089; t.vtotal = 1125;
  t.h_border = 8; t.v_border = 4;
  return t;
}

void test_misc() {
  AtomCrtcTiming t;
  CHECK(crtc_misc(t, true) == 0);
  t.nhsync = t.nvsync = t.csync = t.interlace = t.doublescan = t.pixel_double = true;
  CHECK(crtc_misc(t, false) == (0x2 | 0x4 | 0x40 | 0x80 | 0x100));
  CHECK(crtc_misc(t, true) == (0x2 | 0x4 | 0x40 | 0x80 | 0x100 | 0x10 | 0x20));
}

void test_overscan_math() {
  AtomCrtcTiming src, dst;
  src.hdisplay = 1024; src.vdisplay = 768; src.h_border = 3; src.v_border = 5;
  dst.hdisplay = 1920; dst.vdisplay = 1080;
  AtomOverscan o = compute_overscan(AtomScaling::Center, src, dst);
  CHECK(o.left == 448 && o.right == 448 && o.top == 156 && o.bottom == 156);
  // 4:3 on 16:9: the target is wider: 768 x 1920 > 1080 x 1024, width 1024 x 1080 / 768 = 1440, borders (1920 - 1440) / 2.
  o = compute_overscan(AtomScaling::Aspect, src, dst);
  CHECK(o.left == 240 && o.right == 240 && o.top == 0 && o.bottom == 0);
  // 16:9 on 4:3: the target is taller: height 1920... -> 1024 x 1080 / 1920 = 576, borders (768 - 576) / 2.
  AtomCrtcTiming wide = dst;
  wide.h_border = 0;
  AtomCrtcTiming square = src;
  o = compute_overscan(AtomScaling::Aspect, wide, square);
  CHECK(o.top == 96 && o.bottom == 96 && o.left == 0 && o.right == 0);
  // Same aspect: nothing.
  o = compute_overscan(AtomScaling::Aspect, src, src);
  CHECK(o.left == 0 && o.top == 0);
  o = compute_overscan(AtomScaling::None, src, dst);
  CHECK(o.left == 3 && o.right == 3 && o.top == 5 && o.bottom == 5);
  o = compute_overscan(AtomScaling::Full, src, dst);
  CHECK(o.left == 3 && o.top == 5);
  // A source larger than the target: no negative borders; a zero-sized source: no aspect borders.
  o = compute_overscan(AtomScaling::Center, dst, src);
  CHECK(o.left == 0 && o.top == 0);
  AtomCrtcTiming zero;
  o = compute_overscan(AtomScaling::Aspect, zero, dst);
  CHECK(o.left == 0 && o.top == 0);
}

void test_tables() {
  Rig rig;
  CHECK(rig.open());
  AtomRun run;
  AtomOverscan o;
  o.right = 0x11; o.left = 0x22; o.bottom = 0x33; o.top = 0x44;
  CHECK(set_crtc_overscan(*rig.interp, rig.image, 1, o, &run) == AtomError::None && run.ok());
  CHECK(rig.in(0) == (0x11u | (0x22u << 16)) && rig.in(1) == (0x33u | (0x44u << 16)) && rig.in(2) == 1);
  CHECK(enable_scaler(*rig.interp, rig.image, 1, AtomScaler::Expansion) == AtomError::None && rig.in(0) == (1u | (2u << 8)));
  CHECK(enable_scaler(*rig.interp, rig.image, 0, AtomScaler::Center) == AtomError::None && rig.in(0) == (0u | (1u << 8)));
  CHECK(lock_crtc_registers(*rig.interp, rig.image, 1, true) == AtomError::None && rig.in(0) == (1u | (1u << 8)));
  CHECK(lock_crtc_registers(*rig.interp, rig.image, 1, false) == AtomError::None && rig.in(0) == 1u);
  CHECK(enable_crtc(*rig.interp, rig.image, 5, true) == AtomError::None && rig.in(0) == (5u | (1u << 8)));
  CHECK(blank_crtc(*rig.interp, rig.image, 2, true) == AtomError::None && rig.in(0) == (2u | (1u << 8)) && rig.in(1) == 0);
  CHECK(blank_crtc(*rig.interp, rig.image, 2, false) == AtomError::None && rig.in(0) == 2u);
  CHECK(display_power_gating(*rig.interp, rig.image, 3, AtomPowerGate::Enable) == AtomError::None && rig.in(0) == (3u | (1u << 8)));
  CHECK(display_power_gating(*rig.interp, rig.image, 3, AtomPowerGate::Init) == AtomError::None && rig.in(0) == (0u | (7u << 8)));
}

void test_dtd() {
  Rig rig;
  CHECK(rig.open());
  AtomCrtcTiming t = mode_1080p();
  t.nhsync = true;
  t.interlace = true;
  t.pixel_double = true;   // not part of the DTD misc word
  CHECK(set_crtc_dtd_timing(*rig.interp, rig.image, 1, t) == AtomError::None);
  // H size 1920 - 16; H blank 2200 - 1920 + 16; V size 1080 - 8; V blank 1125 - 1080 + 8.
  CHECK(rig.in(0) == (1904u | (296u << 16)) && rig.in(1) == (1072u | (53u << 16)));
  // Sync offsets 2008 - 1920 + 8 and 1084 - 1080 + 4; widths 44 and 5.
  CHECK(rig.in(2) == (96u | (44u << 16)) && rig.in(3) == (8u | (5u << 16)));
  // misc (negative hsync, interlace), borders, CRTC.
  CHECK(rig.in(4) == (0x82u | (8u << 16) | (4u << 24)) && (rig.in(5) & 0xFF) == 1);
  // Positions out of order: refused before the table runs.
  rig.host.log.clear();
  AtomCrtcTiming bad = mode_1080p();
  bad.hsync_end = 2000;
  CHECK(set_crtc_dtd_timing(*rig.interp, rig.image, 1, bad) == AtomError::BadArgument);
  bad = mode_1080p();
  bad.h_border = 200;
  bad.hdisplay = 300;   // hdisplay - 2 x border < 0
  CHECK(set_crtc_dtd_timing(*rig.interp, rig.image, 1, bad) == AtomError::BadArgument && rig.host.log.empty());
}

// 12.17: DC's setcrtc_usingdtdtiming 3: addressable sizes, borders inside the blanking (not as bytes), V sync offset + 1 when interlaced,
// misc 0x100 for a horizontal count by two, no csync bit.
void test_dtd_dc() {
  Rig rig;
  CHECK(rig.open());
  AtomCrtcTiming t = mode_1080p();
  t.nvsync = true;
  t.csync = true;
  CHECK(set_crtc_dtd_timing_dc(*rig.interp, rig.image, 3, t) == AtomError::None);
  // H size 1920, blank 2200 - 1920; V size 1080, blank 1125 - 1080.
  CHECK(rig.in(0) == (1920u | (280u << 16)) && rig.in(1) == (1080u | (45u << 16)));
  // Sync offsets 2008 - 1920 and 1084 - 1080; widths 44 and 5.
  CHECK(rig.in(2) == (88u | (44u << 16)) && rig.in(3) == (4u | (5u << 16)));
  // misc: negative vsync only; borders 0; CRTC 3, encoder mode 0.
  CHECK(rig.in(4) == 0x4u && rig.in(5) == 3u);
  t = mode_1080p();
  t.interlace = true;
  t.doublescan = true;
  t.nhsync = true;
  CHECK(set_crtc_dtd_timing_dc(*rig.interp, rig.image, 0, t) == AtomError::None);
  CHECK(rig.in(3) == (5u | (5u << 16)));   // 4 + 1
  CHECK(rig.in(4) == (0x2u | 0x80u | 0x100u));
  rig.host.log.clear();
  AtomCrtcTiming bad = mode_1080p();
  bad.htotal = 100;   // total below the addressable size
  CHECK(set_crtc_dtd_timing_dc(*rig.interp, rig.image, 0, bad) == AtomError::BadArgument && rig.host.log.empty());
  bad = mode_1080p();
  bad.vsync_start = 1000;
  CHECK(set_crtc_dtd_timing_dc(*rig.interp, rig.image, 0, bad) == AtomError::BadArgument && rig.host.log.empty());
}

void test_timing() {
  Rig rig;
  CHECK(rig.open());
  AtomCrtcTiming t = mode_1080p();
  t.nvsync = true;
  t.csync = true;
  t.doublescan = true;
  t.pixel_double = true;
  CHECK(set_crtc_timing(*rig.interp, rig.image, 0, t) == AtomError::None);
  CHECK(rig.in(0) == (2200u | (1920u << 16)) && rig.in(1) == (2008u | (44u << 16)));
  CHECK(rig.in(2) == (1125u | (1080u << 16)) && rig.in(3) == (1084u | (5u << 16)));
  // misc: negative vsync, composite, double clock, H and V replication; then CRTC 0 and the overscan bytes right 8.
  CHECK(rig.in(4) == ((0x4u | 0x40u | 0x100u | 0x10u | 0x20u) | (0u << 16) | (8u << 24)));
  CHECK(rig.in(5) == (8u | (4u << 8) | (4u << 16)));
  t.vsync_end = 1000;
  CHECK(set_crtc_timing(*rig.interp, rig.image, 0, t) == AtomError::BadArgument);
}

void test_failures() {
  {
    Rig rig;
    rig.builder.command(command::kEnableCRTC, {0xFF}, 0, 4);   // replaces the echo table's master entry
    CHECK(rig.open());
    AtomRun run;
    CHECK(enable_crtc(*rig.interp, rig.image, 0, true, &run) == AtomError::InvalidOpcode && !run.ok());
  }
  {
    ImageBuilder b;
    b.command(1, {kEot});
    std::vector<uint8_t> bytes = b.build();
    AmdAtomImage image;
    CHECK(image.open(ConstByteView(bytes.data(), bytes.size())) == AtomError::None);
    FakeAtomHost host;
    drivertest::FakeDriverTime time;
    drivertest::DmaArena arena{1u << 20};
    AmdAtomInterpreter interp(image, host, time, arena);
    CHECK(interp.initialize(AmdAtomInterpreter::Config()) == AtomError::None);
    CHECK(enable_crtc(interp, image, 0, true) == AtomError::TableMissing);
    CHECK(blank_crtc(interp, image, 0, true) == AtomError::TableMissing);
    CHECK(set_crtc_overscan(interp, image, 0, AtomOverscan()) == AtomError::TableMissing);
    CHECK(set_crtc_dtd_timing(interp, image, 0, mode_1080p()) == AtomError::TableMissing);
    CHECK(set_crtc_dtd_timing_dc(interp, image, 0, mode_1080p()) == AtomError::TableMissing);
    CHECK(set_crtc_timing(interp, image, 0, mode_1080p()) == AtomError::TableMissing);
    CHECK(enable_scaler(interp, image, 0, AtomScaler::Disable) == AtomError::TableMissing);
    CHECK(lock_crtc_registers(interp, image, 0, true) == AtomError::TableMissing);
    CHECK(display_power_gating(interp, image, 0, AtomPowerGate::Init) == AtomError::TableMissing);
    // An interpreter that was never initialized.
    AmdAtomInterpreter cold(image, host, time, arena);
    CHECK(enable_crtc(cold, image, 0, true) == AtomError::NotOpen);
  }
}

}  // namespace

int main() {
  test_misc();
  test_overscan_math();
  test_tables();
  test_dtd();
  test_dtd_dc();
  test_timing();
  test_failures();
  if (g_failed) {
    printf("AmdAtomCrtcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomCrtcTest: all passed\n");
  return 0;
}
