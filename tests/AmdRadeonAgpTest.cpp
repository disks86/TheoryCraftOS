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

// AGP set-up (RadeonKmsCore/AmdRadeonAgp) against docs/Hardware/AMD/RadeonKmsCore.Platform.md 1 and 1.1: the generated quirk table
// (27 entries, first and last rows, the duplicate-board rows), the supported mode with and without AGP_STATUS, the default rates of
// AGP 2.0 and 3.0, quirks and forced rates with their range checks, the mode words, the whole init on a made-up bridge with the
// AGP_CNTL workaround before R200 only, every refusal (not AGP, off, no bridge, small aperture, refused mode), and the resume.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAgp.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kAgpCntl = 0x0174, kAgpStatus = 0x0f5c;

struct Bridge final : IAmdRadeonAgpBridge {
  AgpBridgeInfo info{0x1f000a1b, 0xe000'0000ull, 64ull << 20, 0x8086, 0x2570};
  bool present = true, accepts = true;
  std::vector<uint32_t> enabled;
  uint32_t acquired = 0, released = 0;
  bool acquire(AgpBridgeInfo* out) override {
    if (!present) return false;
    ++acquired;
    *out = info;
    return true;
  }
  bool enable(uint32_t mode) override {
    enabled.push_back(mode);
    return accepts;
  }
  void release() override { ++released; }
};

struct Board {
  explicit Board(Family family, uint16_t device = 0x5964, uint32_t flags = flag::kAgp, uint16_t sv = 0, uint16_t sd = 0)
      : mmio("mmio", 0x10000), access(mmio, AmdRadeonChip(family, flags, device, sv, sd), time), agp(access, bridge) {
    mmio.poke(kAgpStatus, 0x1f00020f);   // the chip: AGP 3.0 capable, 4x/8x
    mmio.poke(kAgpCntl, 0x00000003);
  }
  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonRegisterAccess access;
  Bridge bridge;
  AmdRadeonAgp agp;
};

void table() {
  const ArrayView<const AgpQuirk> q = agp_quirks();
  CHECK(q.size() == 27);
  CHECK(q[0].host_vendor == 0x8086 && q[0].host_device == 0x2550 && q[0].gpu_device == 0x4152 && q[0].subsystem_vendor == 0x1458 &&
        q[0].subsystem_device == 0x4038 && q[0].rate == 4);
  CHECK(q[26].host_vendor == 0x1002 && q[26].host_device == 0xcbb2 && q[26].gpu_device == 0x5c61 && q[26].subsystem_device == 0x8175 &&
        q[26].rate == 1);
  for (const AgpQuirk& e : q) CHECK(e.gpu_vendor == 0x1002 && (e.rate == 1 || e.rate == 2 || e.rate == 4 || e.rate == 8));
  CHECK(agp_quirk_rate(0x8086, 0x3340, 0x5c61, 0x104d, 0x8195) == 8);
  CHECK(agp_quirk_rate(0x8086, 0x3340, 0x5c61, 0x104d, 0x816b) == 2);
  CHECK(agp_quirk_rate(0x1106, 0x3189, 0x5964, 0x148c, 0x2073) == 4);
  CHECK(agp_quirk_rate(0x8086, 0x3580, 0x4e50, 0x10cf, 0x127f) == 1);
  CHECK(agp_quirk_rate(0x8086, 0x3580, 0x4e50, 0x10cf, 0x1280) == 0);   // one id off
  CHECK(agp_quirk_rate(0x8087, 0x3580, 0x4e50, 0x10cf, 0x127f) == 0);
}

void rules() {
  const AmdRadeonChip r300(Family::R300, flag::kAgp, 0x4e44), rv380(Family::RV380, flag::kAgp, 0x3e50);
  CHECK(agp_supported_mode(r300, 0x00000007, 0x1f00000a) == 0x0000000a);   // AGP_STATUS | v3 masked by the bridge
  CHECK(agp_supported_mode(r300, 0x00000000, 0x1f00000f) == 0x00000008);
  CHECK(agp_supported_mode(rv380, 0, 0x1f00000f) == 0x1f00000f);          // the bridge alone
  CHECK(agp_default_rate(0x8 | 0x2) == 8 && agp_default_rate(0x8 | 0x1) == 4 && agp_default_rate(0x8) == 4);
  CHECK(agp_default_rate(0x7) == 4 && agp_default_rate(0x3) == 2 && agp_default_rate(0x1) == 1 && agp_default_rate(0) == 1);
  CHECK(agp_forced_rate_valid(0x8, 4) && agp_forced_rate_valid(0x8, 8));
  CHECK(!agp_forced_rate_valid(0x8, 2) && !agp_forced_rate_valid(0x8, 6) && !agp_forced_rate_valid(0x8, 16) && !agp_forced_rate_valid(0x8, 0));
  CHECK(agp_forced_rate_valid(0x7, 1) && agp_forced_rate_valid(0x7, 2) && agp_forced_rate_valid(0x7, 4));
  CHECK(!agp_forced_rate_valid(0x7, 3) && !agp_forced_rate_valid(0x7, 8) && !agp_forced_rate_valid(0x7, -1) && !agp_forced_rate_valid(0x7, -4));
  CHECK(agp_mode_word(0x1f00001f, 8) == 0x1f00000a);
  CHECK(agp_mode_word(0x1f00001f, 4) == 0x1f000009);
  CHECK(agp_mode_word(0x1f00001b, 2) == 0x1f000009);   // AGP 3.0 with a 2x quirk: the 4x bit
  CHECK(agp_mode_word(0x1f000017, 4) == 0x1f000004);
  CHECK(agp_mode_word(0x1f000017, 2) == 0x1f000002);
  CHECK(agp_mode_word(0x1f000017, 1) == 0x1f000001);
  CHECK(agp_mode_word(0x1f000017, 8) == 0x1f000001);   // not an AGP 2.0 rate
}

void init() {
  {
    // RV350 (reads AGP_STATUS): (0x1f00020f | 8) & 0x1f000a1b = 0x1f00020b -> AGP 3.0 with 8x.
    Board b(Family::RV350, 0x4150);
    AgpSetup s;
    CHECK(b.agp.init(0, &s) == AgpStatus::Ok);
    CHECK(s.rate == 8 && !s.quirk && !s.forced && s.mode == 0x1f00020a);
    CHECK(b.bridge.enabled == std::vector<uint32_t>{0x1f00020a});
    CHECK(s.gtt.base == 0xe000'0000ull && s.gtt.size == 64ull << 20);
    CHECK(b.mmio.writes_to(kAgpCntl).empty());   // R200 and later: no workaround
    CHECK(b.agp.enabled());
    CHECK(b.agp.resume() == AgpStatus::Ok && b.bridge.enabled.size() == 2 && b.bridge.enabled[1] == 0x1f00020a);
  }
  {
    // R100: the AGP_CNTL bits 19:17, the other bits kept.
    Board b(Family::R100, 0x5144);
    AgpSetup s;
    CHECK(b.agp.init(0, &s) == AgpStatus::Ok);
    CHECK(b.mmio.peek(kAgpCntl) == 0x000e0003);
  }
  {
    // The quirk (Intel 0x2570, 0x5964 with 148c:2073) picks 4x; a forced 8x then wins; a forced 2x is refused (AGP 3.0).
    Board b(Family::RV280, 0x5964, flag::kAgp, 0x148c, 0x2073);
    AgpSetup s;
    CHECK(b.agp.init(0, &s) == AgpStatus::Ok && s.quirk && s.rate == 4 && s.mode == 0x1f000209);
    Board c(Family::RV280, 0x5964, flag::kAgp, 0x148c, 0x2073);
    CHECK(c.agp.init(8, &s) == AgpStatus::Ok && s.forced && s.rate == 8);
    Board d(Family::RV280, 0x5964, flag::kAgp, 0x148c, 0x2073);
    CHECK(d.agp.init(2, &s) == AgpStatus::Ok && s.forced_invalid && !s.forced && s.rate == 4);
  }
  {
    // AGP 2.0 bridge on R420 (no AGP_STATUS read): 4x.
    Board b(Family::R420, 0x4a4e);
    b.bridge.info.mode = 0x1f000007;
    AgpSetup s;
    CHECK(b.agp.init(0, &s) == AgpStatus::Ok && s.rate == 4 && s.mode == 0x1f000004);
  }
  // Refusals.
  {
    Board b(Family::RV350, 0x4150, flag::kPci);
    AgpSetup s;
    CHECK(b.agp.init(0, &s) == AgpStatus::NotAgp && b.bridge.acquired == 0);
  }
  {
    Board b(Family::RV350, 0x4150);
    AgpSetup s;
    CHECK(b.agp.init(agp::kForceOff, &s) == AgpStatus::Disabled && b.bridge.acquired == 0);
    CHECK(b.agp.resume() == AgpStatus::NotEnabled);
  }
  {
    Board b(Family::RV350, 0x4150);
    b.bridge.present = false;
    AgpSetup s;
    CHECK(b.agp.init(0, &s) == AgpStatus::NoBridge);
  }
  {
    Board b(Family::RV350, 0x4150);
    b.bridge.info.aperture_bytes = (32ull << 20) - 4096;
    AgpSetup s;
    CHECK(b.agp.init(0, &s) == AgpStatus::SmallAperture && b.bridge.released == 1 && b.bridge.enabled.empty());
    b.bridge.info.aperture_bytes = 32ull << 20;
    CHECK(b.agp.init(0, &s) == AgpStatus::Ok);
  }
  {
    Board b(Family::R100, 0x5144);
    b.bridge.accepts = false;
    AgpSetup s;
    CHECK(b.agp.init(0, &s) == AgpStatus::EnableFailed && b.bridge.released == 1 && !b.agp.enabled());
    CHECK(b.mmio.peek(kAgpCntl) == 3);   // nothing written to the chip
  }
  CHECK(agp_status_name(AgpStatus::SmallAperture)[0] != '?');
}

}  // namespace

int main() {
  table();
  rules();
  init();
  if (g_failed != 0) {
    printf("AmdRadeonAgpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonAgpTest: all passed\n");
  return 0;
}
