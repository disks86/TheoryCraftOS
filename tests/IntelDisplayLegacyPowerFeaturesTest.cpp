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

// The power features of DisplayLegacy.md section 15 against the register and mailbox models: the frame-counter wait (14.5), IPS (15.4:
// the conditions, Haswell ULT IPS_CTL with its readback wait, Broadwell pcode DISPLAY_IPS_CONTROL and the wait for the bit to clear, the
// vblank after the disable, the Haswell split-gamma rule) and package C8 (15.5: every blocker, the parked interrupt masks with only the
// PCH hotplug of B to D left and DDI A off, a pending hotplug that prevents entry, the Lynx Point and LCPLL steps, the leave sequence
// that brings back the LCPLL, CLKOUT_DP decision, clock gating and masks, and an LCPLL that never unlocks).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPc8.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVblank.hpp"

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

static constexpr uint64_t kFrameUs = 16667;

// PIPE_FRMCOUNT_G4X of pipe A steps every 16.667 ms of the fake clock.
static void model_frames(Rig& rig, uint64_t address = 0x70040) {
  rig.mmio.define(address).on_read([&rig](uint64_t) { return rig.time.now_us() / kFrameUs; });
}

static void test_vblank() {
  CHECK(has_g4x_frame_counter(Platform::GM45) && has_g4x_frame_counter(Platform::Ironlake) && has_g4x_frame_counter(Platform::Valleyview));
  CHECK(!has_g4x_frame_counter(Platform::I965G) && !has_g4x_frame_counter(Platform::I945G));
  {
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    model_frames(rig);
    rig.time.advance(1000);
    const uint64_t start = rig.time.now_us();
    CHECK(wait_frames(rig.io, 0, 2) == DisplayStatus::Ok);
    const uint64_t took = rig.time.now_us() - start;
    CHECK(took >= kFrameUs && took <= 2 * kFrameUs + kFramePollUs);   // the first step comes early (the counter was mid-frame)
    CHECK(wait_frames(rig.io, 3, 1) == DisplayStatus::InvalidArgument);
    const uint64_t reads = rig.mmio.read_count(0x70040);
    CHECK(wait_frames(rig.io, 0, 1, false) == DisplayStatus::Ok && rig.mmio.read_count(0x70040) == reads);
  }
  {  // A stopped pipe: the counter stands still.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    const uint64_t start = rig.time.now_us();
    CHECK(wait_frames(rig.io, 1, 1) == DisplayStatus::Timeout);
    CHECK(rig.time.now_us() - start >= kFrameTimeoutUs);
    Rig old(Platform::I965G);
    CHECK(wait_frames(old.io, 0, 1) == DisplayStatus::WrongPlatform);
  }
}

static IpsCandidate good_candidate() {
  IpsCandidate c;
  c.pipe = 0;
  c.pipe_bpp = 24;
  c.pixel_rate_khz = 148500;
  c.cdclk_khz = 450000;
  c.plane_enabled = true;
  return c;
}

static void test_ips_conditions() {
  const Chip hsw = make_chip(Platform::Haswell, Pch::LynxPointH);
  const Chip ult = make_chip(Platform::Haswell, Pch::LynxPointLp, true, true);
  const Chip bdw = make_chip(Platform::Broadwell, Pch::LynxPointLp, true, true);
  CHECK(!ips_supported(hsw) && ips_supported(ult) && ips_supported(bdw) && !ips_supported(make_chip(Platform::IvyBridge, Pch::CougarPoint)));
  IpsCandidate c = good_candidate();
  CHECK(ips_blockers(ult, c) == 0 && ips_blockers(bdw, c) == 0 && ips_blockers(hsw, c) == kIpsNotSupported);
  c.pipe = 1;
  c.pipe_bpp = 30;
  c.plane_enabled = false;
  CHECK(ips_blockers(ult, c) == (kIpsNotPipeA | kIpsPipeTooDeep | kIpsNoPlane));
  c = good_candidate();
  c.pixel_rate_khz = 427500;   // exactly 95% of 450 MHz
  CHECK(ips_blockers(bdw, c) == 0);
  c.pixel_rate_khz = 427501;
  CHECK(ips_blockers(bdw, c) == kIpsPixelRate && ips_blockers(ult, c) == 0);   // Haswell has no rate rule
  c.pixel_rate_khz = 0xFFFFFFFFu;   // no overflow in the comparison
  CHECK(ips_blockers(bdw, c) == kIpsPixelRate);
  CHECK(ips_blocks_split_gamma_load(ult) && !ips_blocks_split_gamma_load(bdw) && !ips_blocks_split_gamma_load(hsw));
}

static void test_ips_haswell() {
  {  // Enable: one vblank, IPS_CTL = IPS_ENABLE, the readback; disable: 0, posting read, one vblank.
    Rig rig(Platform::Haswell, Pch::LynxPointLp, true, true);
    model_frames(rig);
    IntelDisplayLegacyIps ips(rig.io);
    CHECK(!ips.read_state());
    const uint64_t frame = rig.time.now_us() / kFrameUs;
    CHECK(ips.enable(good_candidate()) == DisplayStatus::Ok && ips.enabled());
    CHECK(rig.time.now_us() / kFrameUs == frame + 1);   // the write came after the next vblank
    CHECK(rig.mmio.writes_to(0x43408) == std::vector<uint64_t>{0x80000000u});
    CHECK(ips.enable(good_candidate()) == DisplayStatus::Ok && rig.mmio.writes_to(0x43408).size() == 1);   // already on
    const uint64_t before = rig.time.now_us() / kFrameUs;
    CHECK(ips.disable() == DisplayStatus::Ok && !ips.enabled());
    CHECK(rig.mmio.writes_to(0x43408) == (std::vector<uint64_t>{0x80000000u, 0}) && rig.time.now_us() / kFrameUs == before + 1);
    CHECK(ips.disable() == DisplayStatus::Ok && rig.mmio.writes_to(0x43408).size() == 2);   // already off
    CHECK(rig.boxes.pcode_requests().empty());
  }
  {  // The bit never reads back: IPS_CTL is written 0 again.
    Rig rig(Platform::Haswell, Pch::LynxPointLp, true, true);
    model_frames(rig);
    rig.mmio.define(0x43408).on_read([](uint64_t) { return uint64_t{0}; });
    IntelDisplayLegacyIps ips(rig.io);
    CHECK(ips.enable(good_candidate()) == DisplayStatus::Timeout && !ips.enabled());
    CHECK(rig.mmio.writes_to(0x43408) == (std::vector<uint64_t>{0x80000000u, 0}));
  }
  {  // Refused: a blocker, a part without IPS, a pipe without vblanks (nothing written).
    Rig rig(Platform::Haswell, Pch::LynxPointLp, true, true);
    IntelDisplayLegacyIps ips(rig.io);
    IpsCandidate deep = good_candidate();
    deep.pipe_bpp = 36;
    CHECK(ips.enable(deep) == DisplayStatus::WrongState);
    CHECK(ips.enable(good_candidate()) == DisplayStatus::Timeout && rig.mmio.writes_to(0x43408).empty());
    Rig desk(Platform::Haswell, Pch::LynxPointH);
    IntelDisplayLegacyIps none(desk.io);
    CHECK(none.enable(good_candidate()) == DisplayStatus::WrongPlatform && none.disable() == DisplayStatus::WrongPlatform);
  }
  {  // Firmware left it on; a split-gamma load runs with IPS off and IPS comes back.
    Rig rig(Platform::Haswell, Pch::LynxPointLp, true, true);
    model_frames(rig);
    rig.mmio.poke(0x43408, 0x80000000u);
    IntelDisplayLegacyIps ips(rig.io);
    CHECK(ips.read_state());
    bool ips_was_off = false;
    const DisplayStatus s = ips.around_split_gamma_load(good_candidate(), [&] {
      ips_was_off = rig.mmio.peek(0x43408) == 0;
      return DisplayStatus::Ok;
    });
    CHECK(s == DisplayStatus::Ok && ips_was_off && ips.enabled());
    CHECK(rig.mmio.writes_to(0x43408) == (std::vector<uint64_t>{0, 0x80000000u}));
    // The load's failure is returned, IPS is still restored.
    CHECK(ips.around_split_gamma_load(good_candidate(), [] { return DisplayStatus::Timeout; }) == DisplayStatus::Timeout && ips.enabled());
    // Disabling after pipe A stopped does not wait for a vblank.
    const uint64_t t = rig.time.now_us();
    CHECK(ips.disable(false) == DisplayStatus::Ok && rig.time.now_us() == t);
  }
}

static void test_ips_broadwell() {
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, true, true);
    model_frames(rig);
    // IPS_ENABLE follows the last DISPLAY_IPS_CONTROL request.
    rig.mmio.define(0x43408).on_read([&rig](uint64_t) {
      const auto requests = rig.boxes.pcode_requests();
      uint64_t value = 0;
      for (const auto& r : requests) {
        if (r.command == 0x19) value = r.data0 & 0x80000000u;
      }
      return value;
    });
    IntelDisplayLegacyIps ips(rig.io);
    CHECK(ips.enable(good_candidate()) == DisplayStatus::Ok && ips.enabled());
    auto requests = rig.boxes.pcode_requests();
    CHECK(requests.size() == 1 && requests[0].command == 0x19 && requests[0].data0 == 0xC0000000u);
    CHECK(rig.mmio.writes_to(0x43408).empty());   // Broadwell does not write IPS_CTL
    CHECK(ips.disable() == DisplayStatus::Ok && !ips.enabled());
    requests = rig.boxes.pcode_requests();
    CHECK(requests.size() == 2 && requests[1].command == 0x19 && requests[1].data0 == 0);
    IpsCandidate fast = good_candidate();
    fast.pixel_rate_khz = 430000;
    CHECK(ips.enable(fast) == DisplayStatus::WrongState && rig.boxes.pcode_requests().size() == 2);
    // No cycle around a palette load on Broadwell.
    CHECK(ips.enable(good_candidate()) == DisplayStatus::Ok);
    bool on_during = false;
    CHECK(ips.around_split_gamma_load(good_candidate(), [&] {
      on_during = ips.enabled();
      return DisplayStatus::Ok;
    }) == DisplayStatus::Ok);
    CHECK(on_during && rig.boxes.pcode_requests().size() == 3);
  }
  {  // The bit never clears; pcode refuses; no mailbox.
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, true, true);
    model_frames(rig);
    rig.mmio.define(0x43408).on_read([](uint64_t) { return uint64_t{0x80000000u}; });
    IntelDisplayLegacyIps ips(rig.io);
    CHECK(ips.enable(good_candidate()) == DisplayStatus::Ok);
    const uint64_t start = rig.time.now_us();
    CHECK(ips.disable() == DisplayStatus::Timeout && rig.time.now_us() - start >= kIpsBdwDisableTimeoutUs);
    Rig err(Platform::Broadwell, Pch::LynxPointLp, true, true);
    model_frames(err);
    err.boxes.set_pcode_error(1);
    IntelDisplayLegacyIps e(err.io);
    CHECK(e.enable(good_candidate()) == DisplayStatus::SidebandFailed && !e.enabled());
    Rig bare(Platform::Broadwell, Pch::LynxPointLp, true, true, false);
    model_frames(bare);
    IntelDisplayLegacyIps b(bare.io);
    CHECK(b.enable(good_candidate()) == DisplayStatus::NoSideband);
  }
}

// --- package C8

// LCPLL_CTL model: FCLK_DONE follows CD_SOURCE_FCLK, LOCK follows !PLL_DISABLE (unless frozen).
static void model_lcpll(Rig& rig, const bool* freeze_lock) {
  rig.mmio.poke(0x130040, reg::kLcpllPllLock);
  rig.mmio.define(0x130040).on_write([&rig, freeze_lock](uint64_t v) {
    uint64_t next = (v & reg::kLcpllCdSourceFclk) ? v | reg::kLcpllCdSourceFclkDone : v & ~uint64_t{reg::kLcpllCdSourceFclkDone};
    const uint64_t old = rig.mmio.peek(0x130040);
    if (!*freeze_lock) next = (v & reg::kLcpllPllDisable) ? next & ~uint64_t{reg::kLcpllPllLock} : next | reg::kLcpllPllLock;
    else next = (next & ~uint64_t{reg::kLcpllPllLock}) | (old & reg::kLcpllPllLock);
    rig.mmio.poke(0x130040, next);
  });
}

struct Pc8Rig {
  Rig rig{Platform::Broadwell, Pch::LynxPointLp, true, true};
  bool freeze_lock = false;
  InterruptConfig config{};
  DisplayInterrupts irq{rig.io, config};
  Pc8Rig() {
    model_lcpll(rig, &freeze_lock);
    rig.mmio.poke(0x138144, 0x100);               // D_COMP: COMP_FORCE, no compensation running
    rig.mmio.poke(0xC2020, reg::kPchLpPartitionLevelDisable);
    rig.boxes.set_sbi(false, 0x1F00, 1);         // CLKOUT_DP: LPT-LP GEN0 buffer enabled, SSC running (SSCCTL 0x020C = 0)
    irq.install();
  }
};

static void test_pc8_blockers() {
  struct Case {
    uint64_t address;
    uint32_t value;
    uint32_t blocker;
  };
  const Case cases[] = {
      {0x70008, 0x80000000u, kPc8PipeRunning},  {0x7F008, 0x80000000u, kPc8PipeRunning}, {0x72008, 0x80000000u, kPc8PipeRunning},
      {0x64000, 0x80000000u, kPc8PortEnabled},  {0x64400, 0x80000000u, kPc8PortEnabled}, {0x46020, 0x80000000u, kPc8PllRunning},
      {0x46060, 0x80000000u, kPc8PllRunning},   {0x45404, 0x40000000u, kPc8PowerWell},   {0xC7200, 0x80000000u, kPc8PanelPower},
      {0xC7204, 0x1u, kPc8PanelPower},          {0x48250, 0x80000000u, kPc8CpuBacklight}, {0xC8250, 0x80000000u, kPc8PchBacklight},
      {0x48400, 0x80000000u, kPc8UtilityPin},   {0xE7000, 0x80000000u, kPc8Gtc},         {0x650C0, 0x40u, kPc8AudioOutput},
  };
  for (const Case& c : cases) {
    Pc8Rig p;
    CHECK(pc8_blockers(p.rig.io) == 0);
    p.rig.mmio.poke(c.address, c.value);
    CHECK(pc8_blockers(p.rig.io) == c.blocker);
    const uint64_t writes = p.rig.mmio.write_count();
    uint32_t blockers = 0;
    CHECK(pc8_enter(p.rig.io, p.irq, {}, &blockers) == DisplayStatus::WrongState && blockers == c.blocker);
    CHECK(p.rig.mmio.write_count() == writes && !p.irq.parked());   // nothing written
  }
  Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
  DisplayInterrupts irq(ivb.io, {});
  CHECK(pc8_blockers(ivb.io) == 0 && pc8_enter(ivb.io, irq, {}) == DisplayStatus::WrongPlatform);
  CHECK(pc8_leave(ivb.io, irq, {}) == DisplayStatus::WrongPlatform && irq.park_for_package_c8() == DisplayStatus::WrongPlatform);
}

static void test_pc8_cycle() {
  Pc8Rig p;
  CHECK(p.irq.set_hotplug_pins((1u << kHotplugA) | (1u << kHotplugB) | (1u << kHotplugD)) == DisplayStatus::Ok);
  const uint32_t port_imr = static_cast<uint32_t>(p.rig.mmio.peek(0x44444));
  const uint32_t sde_imr = static_cast<uint32_t>(p.rig.mmio.peek(0xC4004));
  const uint32_t pipe_imr = static_cast<uint32_t>(p.rig.mmio.peek(0x44404));
  const uint32_t port_a = static_cast<uint32_t>(p.rig.mmio.peek(0x44030));
  CHECK((port_a & reg::kDigitalPortaHotplugEnable) != 0 && (port_imr & (1u << 3)) == 0);

  CHECK(pc8_enter(p.rig.io, p.irq, {}) == DisplayStatus::Ok && p.irq.parked());
  // Interrupts: the CPU groups masked whole, the PCH only hotplug B (bit 21) and D (bit 23), DDI A detection off.
  CHECK(p.rig.mmio.peek(0x44444) == 0xFFFFFFFFu && p.rig.mmio.peek(0x44464) == 0xFFFFFFFFu && p.rig.mmio.peek(0x44404) == 0xFFFFFFFFu);
  CHECK(p.rig.mmio.peek(0xC4004) == ~((1u << 21) | (1u << 23)));
  CHECK((p.rig.mmio.peek(0x44030) & reg::kDigitalPortaHotplugEnable) == 0);
  // Lynx Point: partition bit cleared, CLKOUT_DP off. LCPLL: FCLK, PLL off, D_COMP disable, power-down allowed.
  CHECK((p.rig.mmio.peek(0xC2020) & reg::kPchLpPartitionLevelDisable) == 0 && p.rig.boxes.sbi(false, 0x1F00) == 0 &&
        p.rig.boxes.sbi(false, 0x020C) == 0x9);
  CHECK(p.rig.mmio.peek(0x130040) ==
        (reg::kLcpllCdSourceFclk | reg::kLcpllCdSourceFclkDone | reg::kLcpllPllDisable | reg::kLcpllPowerDownAllow));
  CHECK(p.rig.mmio.peek(0x138144) == 0x101);
  // A mask change while parked is kept for the unpark; a hotplug change too.
  CHECK(p.irq.enable_pipe_events(0, kPipeVblank) == DisplayStatus::Ok && p.rig.mmio.peek(0x44404) == 0xFFFFFFFFu);
  CHECK(pc8_enter(p.rig.io, p.irq, {}) == DisplayStatus::Ok);   // already there

  Pc8LeaveResult result;
  CHECK(pc8_leave(p.rig.io, p.irq, {}, &result) == DisplayStatus::Ok && result.lcpll_restored && !p.irq.parked());
  CHECK(p.rig.mmio.peek(0x130040) == reg::kLcpllPllLock && p.rig.mmio.peek(0x138144) == 0x100);
  CHECK((p.rig.mmio.peek(0xC2020) & reg::kPchLpPartitionLevelDisable) != 0);   // clock gating again
  CHECK(p.rig.mmio.peek(0x44444) == port_imr && p.rig.mmio.peek(0xC4004) == sde_imr);
  CHECK(p.rig.mmio.peek(0x44404) == (pipe_imr & ~1u));   // vblank of pipe A, asked for while parked
  CHECK((p.rig.mmio.peek(0x44030) & reg::kDigitalPortaHotplugEnable) != 0);
  CHECK((p.rig.mmio.peek(0xC4030) & reg::kPortbHotplugEnable) != 0);   // PCH_PORT_HOTPLUG programmed again
}

static void test_pc8_failures() {
  {  // A hotplug of port B is already pending: no C8, masks back.
    Pc8Rig p;
    CHECK(p.irq.set_hotplug_pins(1u << kHotplugB) == DisplayStatus::Ok);
    const uint32_t sde_imr = static_cast<uint32_t>(p.rig.mmio.peek(0xC4004));
    p.rig.mmio.define(0xC4008).on_read([](uint64_t) { return uint64_t{1u << 21}; });
    CHECK(pc8_enter(p.rig.io, p.irq, {}) == DisplayStatus::WrongState && !p.irq.parked());
    CHECK(p.rig.mmio.peek(0xC4004) == sde_imr && p.rig.mmio.peek(0x130040) == reg::kLcpllPllLock);
    CHECK(p.rig.boxes.sbi_requests().empty());
  }
  {  // The LCPLL never unlocks: the leave sequence runs, the masks come back, the timeout is returned.
    Pc8Rig p;
    p.freeze_lock = true;
    CHECK(p.irq.set_hotplug_pins(1u << kHotplugC) == DisplayStatus::Ok);
    const uint32_t sde_imr = static_cast<uint32_t>(p.rig.mmio.peek(0xC4004));
    CHECK(pc8_enter(p.rig.io, p.irq, {}) == DisplayStatus::Timeout && !p.irq.parked());
    CHECK(p.rig.mmio.peek(0xC4004) == sde_imr);
    CHECK((p.rig.mmio.peek(0x130040) & (reg::kLcpllPllDisable | reg::kLcpllCdSourceFclk | reg::kLcpllPowerDownAllow)) == 0);
    CHECK((p.rig.mmio.peek(0xC2020) & reg::kPchLpPartitionLevelDisable) != 0);
  }
  {  // The SBI fails during the Lynx Point step: nothing of the LCPLL is touched.
    Pc8Rig p;
    p.rig.boxes.sbi_fails(true);
    CHECK(pc8_enter(p.rig.io, p.irq, {}) == DisplayStatus::SidebandFailed && !p.irq.parked());
    CHECK(p.rig.mmio.peek(0x130040) == reg::kLcpllPllLock && p.rig.mmio.writes_to(0x130040).empty());
  }
}

int main() {
  test_vblank();
  test_ips_conditions();
  test_ips_haswell();
  test_ips_broadwell();
  test_pc8_blockers();
  test_pc8_cycle();
  test_pc8_failures();
  if (g_failed != 0) {
    printf("IntelDisplayLegacyPowerFeaturesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyPowerFeaturesTest: all passed\n");
  return 0;
}
