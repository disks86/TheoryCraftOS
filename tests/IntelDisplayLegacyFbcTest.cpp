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

// Frame buffer compression (DisplayLegacy.md section 12.20) against the register model: the family of each part, every plane blocker,
// the CFB size and limit choice, the placement rules, and the activate/deactivate/nuke sequences of the three register families
// (Gen2 stride units, i965GM FBC_CONTROL2, i945GM C3 idle, G4x DPFC with self-refresh, Ironlake fence number, Sandy Bridge GT fence,
// Ivy Bridge plane field, Haswell/Broadwell nuke message), a compressor that never goes idle, and the refusals.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyFbc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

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

static FbcPlaneState plane(uint32_t stride = 8192) {
  FbcPlaneState s;
  s.plane = 0;
  s.format = PixelFormat::Xrgb8888;
  s.tiling = Tiling::X;
  s.fence = 3;
  s.width = 1920;
  s.height = 1080;
  s.stride_bytes = stride;
  s.refresh_hz = 60;
  s.pixel_rate_khz = 148500;
  s.cdclk_khz = 450000;
  s.fence_y_offset = 16;
  return s;
}

static FbcBuffers buffers(uint64_t cfb_bytes, uint8_t limit = 1) {
  FbcBuffers b;
  b.stolen_base = 0x7C000000u;
  b.stolen_size = 64ull << 20;
  b.cfb_offset = 0x00100000u;
  b.cfb_bytes = cfb_bytes;
  b.llb_offset = 0x00080000u;
  b.limit = limit;
  return b;
}

static void test_family_and_blockers() {
  CHECK(fbc_family(make_chip(Platform::I865G)) == FbcFamily::Gen2 && fbc_family(make_chip(Platform::I85x, Pch::None, true)) == FbcFamily::Gen2);
  CHECK(fbc_family(make_chip(Platform::I945GM, Pch::None, true)) == FbcFamily::Gen3 && fbc_family(make_chip(Platform::I945G)) == FbcFamily::None);
  CHECK(fbc_family(make_chip(Platform::I965GM, Pch::None, true)) == FbcFamily::I965gm && fbc_family(make_chip(Platform::G45)) == FbcFamily::None);
  CHECK(fbc_family(make_chip(Platform::GM45, Pch::None, true)) == FbcFamily::G4x);
  CHECK(fbc_family(make_chip(Platform::Ironlake, Pch::IbexPeak, true)) == FbcFamily::Ironlake &&
        fbc_family(make_chip(Platform::Ironlake, Pch::IbexPeak)) == FbcFamily::None);
  CHECK(fbc_family(make_chip(Platform::Broadwell, Pch::LynxPointLp)) == FbcFamily::HaswellBroadwell &&
        fbc_family(make_chip(Platform::Valleyview)) == FbcFamily::None);

  const Chip gen3 = make_chip(Platform::I945GM, Pch::None, true);
  CHECK(fbc_blockers(gen3, plane()) == 0);
  FbcPlaneState s = plane();
  s.plane = 1;
  s.stride_bytes = 7680;
  s.rotated = true;
  s.interlaced = true;
  s.double_wide = true;
  s.refresh_hz = 0;
  CHECK(fbc_blockers(gen3, s) == (kFbcWrongPlane | kFbcStride | kFbcRotation | kFbcInterlace | kFbcDoubleWide | kFbcInterval));
  s = plane();
  s.x = 200;   // 200 + 1920 > 2048
  CHECK(fbc_blockers(gen3, s) == kFbcSourceSize);
  s = plane();
  s.tiling = Tiling::Linear;
  CHECK(fbc_blockers(gen3, s) == kFbcTiling);
  s = plane();
  s.fence = -1;
  CHECK(fbc_blockers(gen3, s) == kFbcTiling);
  s = plane();
  s.format = PixelFormat::Rgb565;
  CHECK(fbc_blockers(gen3, s) == 0 && fbc_blockers(make_chip(Platform::I865G), s) == kFbcFormat);
  CHECK(fbc_blockers(make_chip(Platform::GM45, Pch::None, true), s) == kFbcFormat);
  s.format = PixelFormat::Xrgb2101010;
  CHECK(fbc_blockers(gen3, s) == kFbcFormat);
  s = plane();
  s.x = 0xFFFFFFFFu;   // no wrap in the area check
  CHECK(fbc_blockers(make_chip(Platform::IvyBridge, Pch::CougarPoint), s) == kFbcSourceSize);
  // i965GM stride range, rotation allowed from G4x, Ivy Bridge plane C, Haswell plane A and the 95% rule, fence ranges.
  const Chip i965 = make_chip(Platform::I965GM, Pch::None, true);
  s = plane(16384);
  CHECK(fbc_blockers(i965, s) == 0);
  s.stride_bytes = 16448;
  CHECK(fbc_blockers(i965, s) == kFbcStride);
  s = plane(7680);
  s.rotated = true;
  s.refresh_hz = 0;
  CHECK(fbc_blockers(make_chip(Platform::GM45, Pch::None, true), s) == 0);
  s.plane = 2;
  s.height = 2000;
  CHECK(fbc_blockers(make_chip(Platform::IvyBridge, Pch::CougarPoint), s) == 0 && fbc_blockers(make_chip(Platform::SandyBridge, Pch::CougarPoint), s) == kFbcWrongPlane);
  const Chip hsw = make_chip(Platform::Haswell, Pch::LynxPointH);
  s = plane(7680);
  s.plane = 1;
  s.pixel_rate_khz = 427501;
  CHECK(fbc_blockers(hsw, s) == (kFbcWrongPlane | kFbcPixelRate));
  s = plane(7680);
  s.fence = 20;
  CHECK(fbc_blockers(hsw, s) == 0 && fbc_blockers(gen3, s) == (kFbcFence | kFbcStride));
}

static void test_cfb() {
  const Chip gen3 = make_chip(Platform::I945GM, Pch::None, true);
  FbcPlaneState s = plane();
  const auto one = fbc_cfb_size(gen3, s, 1);
  CHECK(one && one->stride_bytes == 8192 && one->lines == 1080 && one->bytes == 1080ull * 8192);
  CHECK(fbc_cfb_size(gen3, s, 4)->bytes == 1080ull * 2048 && !fbc_cfb_size(gen3, s, 3));
  s.height = 1536;
  s.format = PixelFormat::Rgb565;
  s.stride_bytes = 4096;   // 2048 pixels, CFB 4 bytes each
  CHECK(!fbc_cfb_size(gen3, s, 1) && fbc_cfb_size(gen3, s, 2)->stride_bytes == 8192 && fbc_cfb_size(gen3, s, 2)->bytes == 1536ull * 4096);
  const Chip g4x = make_chip(Platform::GM45, Pch::None, true);
  s = plane(16384);
  s.height = 3000;
  CHECK(fbc_cfb_size(g4x, s, 1)->lines == 2048 && !fbc_cfb_size(g4x, s, 2));
  CHECK(fbc_cfb_size(make_chip(Platform::Broadwell, Pch::LynxPointLp), s, 1)->lines == 2048);
  // Limit choice: 1x if it fits, else 2x, 4x, else none.
  s = plane();
  CHECK(*fbc_choose_limit(gen3, s, 1080ull * 8192) == 1 && *fbc_choose_limit(gen3, s, 1080ull * 4096) == 2);
  CHECK(*fbc_choose_limit(gen3, s, 1080ull * 2048) == 4 && !fbc_choose_limit(gen3, s, 1080ull * 2048 - 1));
  CHECK(!fbc_choose_limit(g4x, s, 1080ull * 4096));
  s.stride_bytes = 8190;   // not whole pixels
  CHECK(!fbc_cfb_size(gen3, s, 1));

  // Placement.
  CHECK(fbc_buffers_valid(gen3, buffers(1 << 20)));
  FbcBuffers b = buffers(1 << 20);
  b.cfb_offset += 0x800;
  CHECK(!fbc_buffers_valid(gen3, b));
  b = buffers(1 << 20);
  b.llb_offset = 0x001FF000u;   // inside the CFB
  CHECK(!fbc_buffers_valid(gen3, b));
  b = buffers(1 << 20);
  b.stolen_base = 0xFFF00000u;   // the CFB ends above 4 GiB
  CHECK(!fbc_buffers_valid(gen3, b) && fbc_buffers_valid(make_chip(Platform::IvyBridge, Pch::CougarPoint), b));
  b = buffers(70ull << 20);   // past stolen memory
  CHECK(!fbc_buffers_valid(gen3, b));
  b = buffers(1 << 20);
  b.stolen_size = 512ull << 20;
  b.cfb_offset = 255ull << 20;
  b.cfb_bytes = 2ull << 20;   // crosses 256 MiB
  CHECK(!fbc_buffers_valid(g4x, b) && fbc_buffers_valid(gen3, b));   // the 256 MiB window is G4x and later
  b = buffers(1 << 20);
  b.cfb_offset = 56ull << 20;   // the last 8 MiB of 64
  CHECK(!fbc_buffers_valid(make_chip(Platform::Broadwell, Pch::LynxPointLp), b) && fbc_buffers_valid(make_chip(Platform::Haswell, Pch::LynxPointH), b));
  b.cfb_offset = ~0ull - 4095;   // no wrap
  CHECK(!fbc_buffers_valid(g4x, b));
}

static void test_gmch() {
  {  // i945GM: tags, physical bases, Gen3 stride units, C3 idle, fence; deactivate waits for the compressor; nuke rewrites DSPADDR.
    Rig rig(Platform::I945GM, Pch::None, true);
    rig.mmio.poke(0x70184, 0x00400000u);
    IntelDisplayLegacyFbc fbc(rig.io);
    const FbcPlaneState s = plane();
    CHECK(fbc.nuke() == DisplayStatus::WrongState);
    CHECK(fbc.activate(s, buffers(1080 * 2048, 4)) == DisplayStatus::Ok && fbc.active());
    CHECK(rig.mmio.peek(0x3200) == 0x7C100000u && rig.mmio.peek(0x3204) == 0x7C080000u);
    CHECK(rig.mmio.writes_to(0x3300).size() == 1 && rig.mmio.writes_to(0x3300 + 4 * 48).size() == 1 && rig.mmio.writes_to(0x3300 + 4 * 49).empty());
    // 8192 / 4 / 64 - 1 = 31.
    CHECK(rig.mmio.peek(0x3208) == (0x80000000u | 0x40000000u | (60u << 16) | 0x2000u | (31u << 5) | 3u));
    CHECK(rig.mmio.writes_to(0x3214).empty());   // no FBC_CONTROL2 before i965GM
    CHECK(fbc.activate(s, buffers(1080 * 2048, 4)) == DisplayStatus::WrongState);   // already active
    CHECK(fbc.nuke() == DisplayStatus::Ok && rig.mmio.writes_to(0x70184) == std::vector<uint64_t>{0x00400000u});
    rig.mmio.poke(0x3210, 0x80000000u);
    rig.time.at(3000, [&] { rig.mmio.poke(0x3210, 0x40000000u); });
    CHECK(fbc.deactivate() == DisplayStatus::Ok && !fbc.active() && fbc.compressing());
    CHECK(fbc.deactivate() == DisplayStatus::Ok && rig.mmio.writes_to(0x3208).size() == 2);   // already off
  }
  {  // i865G (Gen2): 32-byte stride units, no C3 idle; a compressor that never idles.
    Rig rig(Platform::I865G);
    IntelDisplayLegacyFbc fbc(rig.io);
    FbcPlaneState s = plane(4096);
    s.width = 1024;
    s.height = 768;
    CHECK(fbc.activate(s, buffers(768 * 4096)) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x3208) == (0xC0000000u | (60u << 16) | (127u << 5) | 3u));
    rig.mmio.poke(0x3210, 0x80000000u);
    CHECK(fbc.deactivate() == DisplayStatus::Timeout && !fbc.active());
  }
  {  // i965GM: FBC_CONTROL2 and the fence offset; nuke on DSPSURF of plane B.
    Rig rig(Platform::I965GM, Pch::None, true);
    IntelDisplayLegacyFbc fbc(rig.io);
    FbcPlaneState s = plane(8192);
    s.plane = 1;
    rig.mmio.poke(0x7119C, 0x01000000u);
    CHECK(fbc.activate(s, buffers(1080 * 8192)) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x3214) == (reg::kFbcCtlFenceDbl | reg::kFbcCtlCpuFenceEn | 1u) && rig.mmio.peek(0x3218) == 16);
    CHECK((rig.mmio.peek(0x3208) & 0x2000u) == 0 && ((rig.mmio.peek(0x3208) >> 5) & 0xFF) == 127);
    CHECK(fbc.nuke() == DisplayStatus::Ok && rig.mmio.writes_to(0x7119C).size() == 1);
  }
  {  // Refusals: a blocker; a CFB too small for the limit; a bad placement; no FBC.
    Rig rig(Platform::I945GM, Pch::None, true);
    IntelDisplayLegacyFbc fbc(rig.io);
    FbcPlaneState s = plane();
    s.interlaced = true;
    CHECK(fbc.activate(s, buffers(1 << 24)) == DisplayStatus::WrongState);
    CHECK(fbc.activate(plane(), buffers(1080 * 8192 - 1)) == DisplayStatus::InvalidArgument);
    FbcBuffers b = buffers(1 << 24);
    b.llb_offset = 0x101000u;
    CHECK(fbc.activate(plane(), b) == DisplayStatus::InvalidArgument && rig.mmio.write_count() == 0);
    Rig vlv(Platform::Valleyview);
    IntelDisplayLegacyFbc none(vlv.io);
    CHECK(none.activate(plane(), buffers(1 << 24)) == DisplayStatus::WrongPlatform && none.deactivate() == DisplayStatus::WrongPlatform &&
          none.nuke() == DisplayStatus::WrongPlatform && !none.active() && !none.compressing());
  }
}

static void test_dpfc() {
  {  // GM45: offset in stolen memory, fence offset first, then DPFC_CONTROL with plane, SR, fence.
    Rig rig(Platform::GM45, Pch::None, true);
    IntelDisplayLegacyFbc fbc(rig.io);
    FbcPlaneState s = plane(7680);
    s.plane = 1;
    CHECK(fbc.activate(s, buffers(1080 * 7680)) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x3200) == 0x00100000u && rig.mmio.peek(0x3218) == 16);
    CHECK(rig.mmio.peek(0x3208) == (0x80000000u | 0x40000000u | 0x20000000u | 0x400u | 3u));
    CHECK(rig.mmio.writes_to(0x3300).empty());
    const auto all = rig.mmio.writes();
    CHECK(all.size() == 3 && all[1].offset == 0x3218 && all[2].offset == 0x3208);
    rig.mmio.poke(0x3210, 0x5);
    CHECK(fbc.compressing() && fbc.deactivate() == DisplayStatus::Ok && rig.mmio.peek(0x3208) == (0x40000000u | 0x20000000u | 0x400u | 3u));
  }
  {  // Ironlake: ILK block, fence number in DPFC_CONTROL, no GT fence; nuke through DSPSURF.
    Rig rig(Platform::Ironlake, Pch::IbexPeak, true);
    IntelDisplayLegacyFbc fbc(rig.io);
    CHECK(fbc.activate(plane(7680), buffers(1080 * 7680 / 2, 2)) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x43200) == 0x00100000u && rig.mmio.peek(0x43218) == 16);
    CHECK(rig.mmio.peek(0x43208) == (0x80000000u | 0x40u | 0x20000000u | 3u) && rig.mmio.writes_to(0x100100).empty());
    CHECK(fbc.nuke() == DisplayStatus::Ok && rig.mmio.writes_to(0x7019C).size() == 1 && rig.mmio.writes_to(0x50380).empty());
  }
  {  // Sandy Bridge: the GT fence carries the number; nuke message.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    IntelDisplayLegacyFbc fbc(rig.io);
    FbcPlaneState s = plane(7680);
    s.plane = 1;
    s.fence = 17;
    CHECK(fbc.activate(s, buffers(1080 * 7680 / 4, 4)) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x100100) == (0x20000000u | 17u) && rig.mmio.peek(0x100104) == 16);
    CHECK(rig.mmio.peek(0x43208) == (0x80000000u | 0x80u | 0x40000000u | 0x20000000u));
    CHECK(fbc.nuke() == DisplayStatus::Ok && rig.mmio.writes_to(0x50380) == std::vector<uint64_t>{0x4u} && rig.mmio.read_count(0x50380) == 1);
  }
  {  // Ivy Bridge plane C; Haswell no plane field, Ivy Bridge+ fence bit; status from STATUS2.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    IntelDisplayLegacyFbc fbc(rig.io);
    FbcPlaneState s = plane(7680);
    s.plane = 2;
    CHECK(fbc.activate(s, buffers(1080 * 7680)) == DisplayStatus::Ok && rig.mmio.peek(0x43208) == (0x80000000u | (2u << 29) | 0x10000000u));
    rig.mmio.poke(0x43214, 0x800);
    CHECK(fbc.compressing());
    Rig hsw(Platform::Haswell, Pch::LynxPointH);
    IntelDisplayLegacyFbc h(hsw.io);
    CHECK(h.activate(plane(7680), buffers(1080 * 7680)) == DisplayStatus::Ok && hsw.mmio.peek(0x43208) == (0x80000000u | 0x10000000u));
    CHECK(hsw.mmio.peek(0x100100) == (0x20000000u | 3u));
  }
}

int main() {
  test_family_and_blockers();
  test_cfb();
  test_gmch();
  test_dpfc();
  if (g_failed != 0) {
    printf("IntelDisplayLegacyFbcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyFbcTest: all passed\n");
  return 0;
}
