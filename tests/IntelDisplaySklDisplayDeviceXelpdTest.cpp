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

// Host test: IntelDisplaySklDisplayDevice on version 14+ display engines (docs/Hardware/Intel/DisplaySkylakeAndLater.md 7.1, 12.1.3,
// 12.4.4, 12.6.5, 12.6.6, 15.4) with the model of FakeIntelDisplaySklXelpd.hpp: an external DisplayPort monitor on port B of a Meteor
// Lake (version 14), a Lunar Lake (version 20), a Panther Lake (version 30) and a Nova Lake (version 35, the LT PHY) part lit at a cold
// start through the commit's C10 PHY steps (the PLL programmed over the
// message bus, the PLL and reference-clock requests of PORT_CLOCK_CTL, the lanes out of reset), the PM demand request of 15.4 for the
// lit pipe, the transcoder and DDI buffer on, plane 1 on the surface; a monitor switched off and on (the PLL request dropped, the
// PM demand request again); and a PLL that never acknowledges (the commit fails, nothing stays on).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklVbt.hpp"
#include "FakeIntelDisplaySklXelpd.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPmDemand.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklHost;
using drivertest::FakeIntelDisplaySklXelpd;
using drivertest::FakeVbt;
using drivertest::FakeVbtChild;
using drivertest::RegisterModel;
using hardware::ConnectorInfo;
using hardware::ConnectorType;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint16_t kDpType = 0x68C6;
constexpr uint8_t kDvoDpA = 10, kDvoDpB = 7, kAuxA = 0x40, kAuxB = 0x10;
constexpr uint32_t kEnable = 1u << 31;
using Cx0 = IntelDisplaySklCx0Phy;

DisplayInfo info_for(uint16_t id, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, Stepping{}, &info);
  CHECK(ok);
  info.reference_khz = 38400;
  return info;
}

std::vector<uint8_t> dp_vbt(uint8_t dvo, uint8_t aux) {
  FakeVbt vbt;
  vbt.children.push_back(FakeVbtChild().type(kDpType).dvo(dvo).aux(aux));
  return vbt.build();
}

struct Rig {
  FakeIntelDisplaySklXelpd hw;
  RegisterModel& r = hw.r;
  FakeDriverTime time;
  FakeIntelDisplaySklHost host;
  DmaArena arena;
  std::vector<uint8_t> vbt = dp_vbt(kDvoDpB, kAuxB);
  DisplayInfo info;
  PchType pch;
  Rig(const DisplayInfo& display, PchType south) : hw(display.version), info(display), pch(south) {
    hw.dp_monitor(drivertest::monitor_edid(false));
  }
  IntelDisplaySklDeviceConfig config() {
    IntelDisplaySklDeviceConfig c;
    c.allocator = &arena;
    c.registers = &r;
    c.time = &time;
    c.info = info;
    c.pch = pch;
    c.host = &host;
    c.vbt = ConstByteView(vbt.data(), vbt.size());
    return c;
  }
  uint32_t surface(uint8_t pipe) const { return uint32_t(r.peek(IntelDisplaySklPlane::reg(IntelDisplaySklPlane::kSurf, pipe, 0))); }
  bool pll_requested(uint8_t port) const { return (r.peek(Cx0::clock_ctl(info.version, port)) & (1u << 31)) != 0; }
};

void run_cold_start(const DisplayInfo& info, PchType pch, const char* name) {
  Rig rig(info, pch);
  IntelDisplaySklDisplayDevice dev(rig.config());
  const bool ok = dev.initialize();
  CHECK(ok);
  if (!ok) {
    printf("%s: error %s, output %d, modeset %d, dp %d\n", name, skl_display_error_name(dev.last_error()), int(dev.output_status()),
           int(dev.output(kPipeA)->modeset_status()), int(dev.output(kPipeA)->dp_status()));
    const DpTrainOutcome& t = dev.output(kPipeA)->training();
    printf("training result %d cr %u eq %u hop %d\n", int(t.result), t.cr_loops, t.eq_loops, t.failed_hop);
    return;
  }
  CHECK(dev.connector_count() == 1);
  ConnectorInfo ci;
  CHECK(dev.connector_info(0, &ci) && ci.connected && ci.type == ConnectorType::DisplayPort && ci.preferred_width == 1920);
  CHECK(dev.width() == 1920 && dev.height() == 1080 && dev.pipe_connector(kPipeA) == 0);
  // 12.6.5: the C10 PLL of port B over the message bus, its lane-0 PLL request acknowledged.
  CHECK(rig.hw.transactions(kPortB) > 10);
  CHECK(rig.pll_requested(kPortB));
  if (info.version >= 35) {
    // 12.6.6: the LT PHY's MacCLK out of reset and the rate update sent point to point on the message bus.
    uint32_t p2p = 0;
    for (const auto& t : rig.hw.phy.log) p2p += t.port == kPortB && t.p2p;
    CHECK(p2p >= 1);
    CHECK((rig.r.peek(IntelDisplaySklLtPhy::buf_ctl5(kPortB)) & (1u << 11)) == 0);
  }
  // 15.4: a PM demand request was made for the lit pipe.
  CHECK(!rig.r.writes_to(IntelDisplaySklPmDemand::kRequest1).empty());
  CHECK((rig.r.peek(reg::Transconf(kTranscoderA)) & kEnable) != 0);
  CHECK((rig.r.peek(reg::DdiBufCtl(kPortB)) & kEnable) != 0);
  CHECK(rig.surface(kPipeA) == uint32_t(rig.host.ggtt));
  // Off and on again through a mode set of the same size: the PLL is released and programmed again.
  rig.r.clear_log();
  const uint32_t before = rig.hw.transactions(kPortB);
  CHECK(dev.set_display_mode(0, 1920, 1080));
  CHECK(rig.hw.transactions(kPortB) > before && rig.pll_requested(kPortB));
  CHECK(!rig.r.writes_to(IntelDisplaySklPmDemand::kRequest1).empty());
  CHECK((rig.r.peek(reg::Transconf(kTranscoderA)) & kEnable) != 0);
}

void test_meteor_lake() { run_cold_start(info_for(0x7D41, 14), PchType::Mtl, "Meteor Lake"); }
void test_lunar_lake() { run_cold_start(info_for(0x6420, 20), PchType::Lnl, "Lunar Lake"); }
void test_panther_lake() { run_cold_start(info_for(0xB080, 30), PchType::Lnl, "Panther Lake"); }
// Nova Lake (version 35): the LT PHY of 12.6.6 instead of C10 (MacCLK, the PLL groups over the message bus, the P2P rate update and
// its pulse status).
void test_nova_lake() { run_cold_start(info_for(0xD750, 35), PchType::Lnl, "Nova Lake"); }

// Battlemage (14.1): C20 PHYs on every port. A DisplayPort 2.0 monitor on port A that 8b/10b cannot carry the mode over (one lane
// of RBR) but UHBR10 can: the commit trains 128b/132b (12.5.4) over the C20 PHY with the 40-bit data path of PORT_BUF_CTL1.
void test_battlemage_uhbr() {
  const DisplayInfo info = info_for(0xE20B, 14, 1);
  Rig rig(info, PchType::Mtl);
  rig.vbt = dp_vbt(kDvoDpA, kAuxA);
  auto& d = rig.hw.hw.aux_a.dpcd;
  d[0x000] = 0x14, d[0x001] = 0x06, d[0x002] = 0x81, d[0x003] = 0x81, d[0x006] = 0x03;   // RBR x1; 8b/10b and 128b/132b coding
  d[0x00E] = 0x80;                                                                   // extended receiver capabilities
  for (uint32_t i = 0; i < 16; ++i) d[0x2200 + i] = d[i];
  d[0x2200] = 0x20;   // DPCD 2.0
  d[0x2215] = 0x01;   // UHBR10
  rig.hw.hw.aux_a.i2c.add_edid(drivertest::monitor_edid(false));
  rig.hw.hw.aux_a.on_transfer = [&d] {
    const uint8_t pattern = d[0x102] & 0x0F;
    if (d[0x108] == 0x02) {
      // 128b/132b: TPS1 nothing yet; EQ done (lane bit 1, interlane bit 2) on TPS2, symbol lock and CDS done too (lane bit 2,
      // interlane bit 3) on TPS2 for CDS (pattern code 3).
      const uint8_t lane = pattern == 2 ? 0x02 : pattern == 3 ? 0x06 : 0x00;
      d[0x202] = d[0x203] = uint8_t(lane | lane << 4);
      d[0x204] = pattern == 2 ? 0x04 : pattern == 3 ? 0x0C : 0x00;
      // The payload table (0x1C0-0x1C2) is taken at once and the ACT handled (0x2C0: updated, ACT handled).
      d[0x2C0] = d[0x1C2] != 0 ? 0x03 : 0x00;
      return;
    }
    const uint8_t lane = pattern == 0 ? 0 : pattern == 1 ? 0x1 : 0x7;
    d[0x202] = d[0x203] = uint8_t(lane | lane << 4);
    d[0x204] = pattern > 1 ? 0x01 : 0x00;
  };
  IntelDisplaySklDisplayDevice dev(rig.config());
  const bool ok = dev.initialize();
  CHECK(ok);
  if (!ok) {
    const DpTrainOutcome& t = dev.output(kPipeA)->training();
    printf("Battlemage: error %s, output %d, modeset %d, dp %d, training %d\n", skl_display_error_name(dev.last_error()), int(dev.output_status()),
           int(dev.output(kPipeA)->modeset_status()), int(dev.output(kPipeA)->dp_status()), int(t.result));
    return;
  }
  const SklOutputPlan& plan = dev.output(kPipeA)->plan();
  CHECK(plan.uhbr && plan.port_clock == 1000000 && plan.lanes == 1);
  CHECK(d[0x108] == 0x02 && d[0x100] == 0x01);   // 128b/132b coding, link rate code of UHBR10
  CHECK(rig.hw.transactions(kPortA) > 10 && rig.pll_requested(kPortA));
  CHECK((rig.r.peek(Cx0::buf_ctl1(14, kPortA)) & (1u << 19)) != 0 || (rig.r.peek(Cx0::buf_ctl1(14, kPortA)) & (3u << 19)) != 0);
  CHECK((rig.r.peek(reg::DdiBufCtl(kPortA)) & kEnable) != 0 && (rig.r.peek(reg::Transconf(kTranscoderA)) & kEnable) != 0);
  CHECK(rig.surface(kPipeA) == uint32_t(rig.host.ggtt));
  CHECK(!rig.r.writes_to(IntelDisplaySklPmDemand::kRequest1).empty());
}

void test_pll_never_locks() {
  Rig rig(info_for(0x7D41, 14), PchType::Mtl);
  rig.hw.stuck_pll = true;
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(!dev.initialize());
  CHECK(dev.last_error() == SklDisplayError::Output || dev.last_error() == SklDisplayError::NoDisplay);
  CHECK((rig.r.peek(reg::Transconf(kTranscoderA)) & kEnable) == 0);
  CHECK((rig.r.peek(reg::DdiBufCtl(kPortB)) & kEnable) == 0);
  CHECK(!rig.pll_requested(kPortB));
  CHECK(dev.pipe_connector(kPipeA) == ~0u);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_meteor_lake();
  test_lunar_lake();
  test_panther_lake();
  test_nova_lake();
  test_battlemage_uhbr();
  test_pll_never_locks();
  if (g_failed != 0) {
    printf("IntelDisplaySklDisplayDeviceXelpdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklDisplayDeviceXelpdTest: all passed\n");
  return 0;
}
