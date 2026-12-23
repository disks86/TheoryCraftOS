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

// Display initialisation (DisplayLegacy.md sections 7.2 and 7.3) against a register model: the clock gating and chicken bits of every
// platform and PCH in the table, trickle feed, and the VGA plane disable through a fake VGA port block (screen off, memory decode off,
// 300 us, VGACNTRL), with the cases where the ports are missing, refused or already routed away.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInit.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::Rig;
using intel_display_legacy_test::display_writes;
using intel_display_legacy_test::same_writes;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

// A VGA port block: the sequencer (index/data) and the miscellaneous output register, with a log of every access.
class FakeVgaPorts final : public IVgaPorts {
 public:
  bool decoding = true;
  bool grant = true;
  int acquired = 0, released = 0;
  uint8_t sequencer[8] = {0x03, 0x01, 0x0F, 0x00, 0x0E, 0, 0, 0};
  uint8_t misc = 0x67;
  uint8_t index = 0;
  struct Access {
    bool write;
    uint16_t port;
    uint8_t value;
  };
  std::vector<Access> log;

  bool decoding_enabled() override { return decoding; }
  bool acquire() override {
    if (!grant) return false;
    ++acquired;
    return true;
  }
  void release() override { ++released; }
  uint8_t in8(uint16_t port) override {
    uint8_t v = 0xFF;
    if (port == 0x3C5) v = sequencer[index & 7];
    else if (port == 0x3CC) v = misc;
    else if (port == 0x3C4) v = index;
    log.push_back({false, port, v});
    return v;
  }
  void out8(uint16_t port, uint8_t value) override {
    log.push_back({true, port, value});
    if (port == 0x3C4) index = value;
    else if (port == 0x3C5) sequencer[index & 7] = value;
    else if (port == 0x3C2) misc = value;
  }
};

static void test_gmch_gating() {
  {
    Rig rig(Platform::I965GM, Pch::None, true);
    rig.mmio.poke(0x6200, 0xFFFF);
    CHECK(apply_clock_gating(rig.io) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x6200, 0}}));
  }
  {  // GM45: DSSUNIT too; trickle feed off on both planes with a DSPSURF rewrite each.
    Rig rig(Platform::GM45, Pch::None, true);
    rig.mmio.poke(0x70180, 0x80000000);
    rig.mmio.poke(0x7019C, 0x00100000);
    rig.mmio.poke(0x7119C, 0x00200000);
    CHECK(apply_clock_gating(rig.io) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x6200, 0x1004000C}, {0x70180, 0x80004000}, {0x7019C, 0x00100000}, {0x71180, 0x4000}, {0x7119C, 0x00200000}}));
    CHECK(rig.mmio.read_count(0x7019C) >= 2);   // read for the rewrite, read again to post it
  }
  {
    Rig rig(Platform::G45);
    CHECK(apply_clock_gating(rig.io) == DisplayStatus::Ok && rig.mmio.peek(0x6200) == 0x1000000C);
  }
  {  // Gen2/Gen3/i965G: nothing in the table.
    Rig rig(Platform::I915G);
    CHECK(apply_clock_gating(rig.io) == DisplayStatus::Ok && display_writes(rig.mmio).empty());
    Rig vlv(Platform::Valleyview);
    CHECK(apply_clock_gating(vlv.io) == DisplayStatus::WrongPlatform && display_writes(vlv.mmio).empty());
  }
}

static void test_pch_platform_gating() {
  {  // Ironlake mobile with Ibex Peak.
    Rig rig(Platform::Ironlake, Pch::IbexPeak, true);
    rig.mmio.poke(0x42004, 0x1);
    CHECK(apply_clock_gating(rig.io) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x42020) == 0x100003A0);
    CHECK(rig.mmio.peek(0x42004) == 0x02600001);
    CHECK(rig.mmio.peek(0x45000) == 0x8000);
    CHECK(rig.mmio.peek(0x42000) == 0x400000);
    CHECK(rig.mmio.peek(0x70180) == 0x4000 && rig.mmio.peek(0x71180) == 0x4000);
    CHECK(rig.mmio.peek(0xC2020) == 0x20000000);
    Rig desktop(Platform::Ironlake, Pch::IbexPeak, false);
    CHECK(apply_clock_gating(desktop.io) == DisplayStatus::Ok && desktop.mmio.writes_to(0x42000).empty());
  }
  {  // Sandy Bridge with Cougar Point, FDI polarity reversed in the VBT.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    rig.mmio.poke(0xF0064, 0x06000000);
    rig.mmio.poke(0xF1064, 0x20000000);
    ClockGatingInputs inputs;
    inputs.fdi_rx_polarity_reversed = true;
    CHECK(apply_clock_gating(rig.io, inputs) == DisplayStatus::Ok);
    CHECK(rig.mmio.writes_to(0x42020).size() == 2 && rig.mmio.peek(0x42020) == 0x100000A0);
    CHECK(rig.mmio.peek(0x42004) == 0x02600000 && rig.mmio.peek(0x42000) == 0x600000);
    CHECK(rig.mmio.peek(0xC2020) == 0x60004000 && rig.mmio.peek(0xC2004) == 1);
    CHECK(rig.mmio.peek(0xF0064) == 0xA0000000 && rig.mmio.peek(0xF1064) == 0xA0000000);
    CHECK(rig.mmio.peek(0xF0060) == 0x10 && rig.mmio.peek(0xF1060) == 0x10);
    CHECK(rig.mmio.writes_to(0xF2064).empty());   // two pipes on Sandy Bridge
  }
  {  // Ivy Bridge: three transcoders, polarity not reversed.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    rig.mmio.poke(0xF2064, 0x20000000);
    CHECK(apply_clock_gating(rig.io) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x42020) == 0x10000000 && rig.mmio.peek(0x42000) == 0x400000);
    CHECK(rig.mmio.peek(0xF2064) == 0x80000000 && rig.mmio.peek(0xF2060) == 0x10);
    CHECK(rig.mmio.peek(0x72180) == 0x4000);
  }
  {  // Haswell with LPT-H: CHICKEN_PIPESL_1 per pipe, TRANS_CHICKEN1(A).
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    CHECK(apply_clock_gating(rig.io) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x420B0) == (kHswFbcqDis | kHswUnmaskVblToRegsInSrd));
    CHECK(rig.mmio.peek(0x420B4) == kHswUnmaskVblToRegsInSrd && rig.mmio.peek(0x420B8) == kHswUnmaskVblToRegsInSrd);
    CHECK(rig.mmio.peek(0x42080) == 0x8000 && rig.mmio.writes_to(0x42090).empty());
    CHECK(rig.mmio.peek(0xF0060) == 0x10 && rig.mmio.writes_to(0xC2020).empty());
    CHECK(rig.mmio.writes_to(0x70180).empty());   // no trickle feed write on Haswell
  }
  {  // Broadwell ULT with LPT-LP.
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, true, true);
    CHECK(apply_clock_gating(rig.io) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x420B0) == (kHswFbcqDis | kBdwUnmaskVblToRegsInSrd) && rig.mmio.peek(0x420B8) == kBdwUnmaskVblToRegsInSrd);
    CHECK(rig.mmio.peek(0x42090) == 0x4000 && rig.mmio.peek(0xC2020) == 0x1000 && rig.mmio.peek(0xF0060) == 0x10);
  }
}

static void test_vga() {
  CHECK(vga_control_register(Platform::I830).offset == 0x71400 && vga_control_register(Platform::GM45).offset == 0x71400);
  CHECK(vga_control_register(Platform::Ironlake).offset == 0x41000 && vga_control_register(Platform::Broadwell).offset == 0x41000);
  CHECK(vga_control_register(Platform::Cherryview).offset == 0x1F1400);
  {  // Full sequence: screen off, memory and colour addressing off, 300 us, VGACNTRL.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    rig.mmio.poke(0x41000, 0x0000008E);
    FakeVgaPorts ports;
    bool skipped = true;
    CHECK(disable_vga_plane(rig.io, &ports, &skipped) == DisplayStatus::Ok && !skipped);
    CHECK(ports.acquired == 1 && ports.released == 1);
    CHECK(ports.log.size() == 5);
    CHECK(ports.log[0].write && ports.log[0].port == 0x3C4 && ports.log[0].value == 0x01);
    CHECK(!ports.log[1].write && ports.log[1].port == 0x3C5);
    CHECK(ports.log[2].write && ports.log[2].port == 0x3C5 && ports.log[2].value == 0x21);
    CHECK(!ports.log[3].write && ports.log[3].port == 0x3CC);
    CHECK(ports.log[4].write && ports.log[4].port == 0x3C2 && ports.log[4].value == 0x64);
    CHECK(rig.time.total_delay_us() == 300);
    CHECK(same_writes(display_writes(rig.mmio), {{0x41000, 0x80000000}}));
    CHECK(rig.mmio.read_count(0x41000) >= 2);
  }
  {  // Already disabled and decoding routed away: the final write only.
    Rig rig(Platform::G45);
    rig.mmio.poke(0x71400, 0x80000000);
    FakeVgaPorts ports;
    ports.decoding = false;
    CHECK(disable_vga_plane(rig.io, &ports) == DisplayStatus::Ok);
    CHECK(ports.log.empty() && ports.acquired == 0 && rig.time.total_delay_us() == 0);
    CHECK(same_writes(display_writes(rig.mmio), {{0x71400, 0x80000000}}));
  }
  {  // Already disabled but still decoding: the screen is turned off anyway.
    Rig rig(Platform::G45);
    rig.mmio.poke(0x71400, 0x80000000);
    FakeVgaPorts ports;
    CHECK(disable_vga_plane(rig.io, &ports) == DisplayStatus::Ok && ports.log.size() == 5);
  }
  {  // Ports refused or missing: the plane is disabled, and the caller is told the screen was not turned off.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    FakeVgaPorts ports;
    ports.grant = false;
    bool skipped = false;
    CHECK(disable_vga_plane(rig.io, &ports, &skipped) == DisplayStatus::Ok && skipped);
    CHECK(ports.log.empty() && ports.released == 0 && rig.mmio.peek(0x41000) == 0x80000000);
    Rig none(Platform::Valleyview);
    skipped = false;
    CHECK(disable_vga_plane(none.io, nullptr, &skipped) == DisplayStatus::Ok && skipped && none.mmio.peek(0x1F1400) == 0x80000000);
  }
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointH);
    rig.mmio.poke(0x41000, 0x1234);
    rewrite_vga_disable(rig.io);
    CHECK(same_writes(display_writes(rig.mmio), {{0x41000, 0x80000000}}));
  }
}

int main() {
  test_gmch_gating();
  test_pch_platform_gating();
  test_vga();
  if (g_failed) {
    printf("IntelDisplayLegacyInitTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyInitTest: all passed\n");
  return 0;
}
