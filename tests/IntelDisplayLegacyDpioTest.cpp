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

// The Valleyview/Cherryview DPIO PHY lanes (DisplayLegacy.md section 12.21) against the IOSF mailbox model: the port-to-channel map, the
// Valleyview pre-PLL, pre-encoder, signal level and disable writes (with their order), the Cherryview common lane 2 override, lane
// power gating, clock distribution, used clock channel, soft reset, lane stagger and UPAR, the signal level programming per lane, the
// lane-ready wait with its timeout, and the failure paths (wrong platform, no sideband, bad port or lane count, a sideband that fails).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpio.hpp"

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

static constexpr uint8_t kDpio = 0x12, kDpio2 = 0x1A;

// The DPIO writes of the log (opcode 1), as (address, value).
static std::vector<std::pair<uint32_t, uint32_t>> dpio_writes(const Rig& rig, uint8_t port = kDpio) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  for (const auto& r : rig.boxes.iosf_requests()) {
    if (r.port == port && r.opcode == 0x01) out.emplace_back(r.address, r.data);
  }
  return out;
}

static void test_mapping() {
  CHECK(dpio_port(Platform::Valleyview, kPortB)->channel == 0 && dpio_port(Platform::Valleyview, kPortC)->channel == 1);
  CHECK(!dpio_port(Platform::Valleyview, kPortD) && !dpio_port(Platform::Valleyview, 0));
  const DpioPort d = *dpio_port(Platform::Cherryview, kPortD);
  CHECK(d.unit.port == kDpio2 && d.phy == 1 && d.channel == 0);
  CHECK(dpio_port(Platform::Cherryview, kPortC)->unit.port == kDpio);
  CHECK(!dpio_port(Platform::IvyBridge, kPortB));
  CHECK(dpio_unused_lanes(1) == 0xE && dpio_unused_lanes(2) == 0xC && dpio_unused_lanes(4) == 0);
  CHECK(chv_lane_stagger(540000) == 0x18 && chv_lane_stagger(270000) == 0xD && chv_lane_stagger(162000) == 0xD &&
        chv_lane_stagger(135000) == 7 && chv_lane_stagger(67500) == 4 && chv_lane_stagger(33750) == 2);
}

static void test_vlv() {
  {  // Pre-PLL on port C (channel 1): the group registers of channel 1, in the document's order.
    Rig rig(Platform::Valleyview);
    CHECK(vlv_phy_pre_pll_enable(rig.io, kPortC) == DisplayStatus::Ok);
    const auto w = dpio_writes(rig);
    CHECK(w.size() == 5);
    CHECK(w[0] == std::make_pair(0x8400u, 0x00010080u) && w[1] == std::make_pair(0x8404u, 0x00600060u) &&
          w[2] == std::make_pair(0x8430u, 0x00750F00u) && w[3] == std::make_pair(0x84ACu, 0x00001500u) &&
          w[4] == std::make_pair(0x84B8u, 0x40400000u));
  }
  {  // Pre-encoder: pipe B selects the used clock channel.
    Rig rig(Platform::Valleyview);
    CHECK(vlv_phy_pre_encoder_enable(rig.io, kPortB, 1) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(kDpio, 0x8220) == 0x003000C4u && rig.boxes.iosf(kDpio, 0x8238) == 0x00760018u && rig.boxes.iosf(kDpio, 0x825C) == 0x00400888u);
    CHECK(vlv_phy_pre_encoder_enable(rig.io, kPortB, 0) == DisplayStatus::Ok && rig.boxes.iosf(kDpio, 0x8220) == 0x001000C4u);
    CHECK(vlv_phy_pre_encoder_enable(rig.io, kPortB, 2) == DisplayStatus::InvalidArgument);
    CHECK(vlv_phy_post_disable(rig.io, kPortB) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(kDpio, 0x8200) == 0 && rig.boxes.iosf(kDpio, 0x8204) == 0x00E00060u);
  }
  {  // Signal levels: the table and the seven writes in order.
    CHECK(vlv_dp_signal_level(0, 0)->tx_dw4 == 0x2B405555u && vlv_dp_signal_level(0, 0)->tx_dw2 == 0x552AB83Au &&
          vlv_dp_signal_level(0, 0)->pcs_dw9 == 0x00004000u);
    CHECK(vlv_dp_signal_level(3, 0)->tx_dw2 == 0x5598DA3Au && vlv_dp_signal_level(2, 1)->tx_dw2 == 0x55ADDA3Au);
    CHECK(vlv_dp_signal_level(1, 2)->tx_dw4 == 0x2B2B4040u && vlv_dp_signal_level(1, 2)->pcs_dw9 == 0);
    CHECK(vlv_dp_signal_level(0, 3)->tx_dw4 == 0x1B405555u && vlv_dp_signal_level(0, 3)->pcs_dw9 == 0x00006000u);
    CHECK(!vlv_dp_signal_level(2, 2) && !vlv_dp_signal_level(4, 0) && !vlv_dp_signal_level(1, 3));
    Rig rig(Platform::Valleyview);
    CHECK(vlv_set_signal_level(rig.io, kPortB, *vlv_dp_signal_level(1, 1)) == DisplayStatus::Ok);
    const auto w = dpio_writes(rig);
    CHECK(w.size() == 7);
    CHECK(w[0] == std::make_pair(0x8294u, 0u) && w[1] == std::make_pair(0x8290u, 0x2B404848u) && w[2] == std::make_pair(0x8288u, 0x5580B83Au) &&
          w[3] == std::make_pair(0x828Cu, 0x0C782040u) && w[4] == std::make_pair(0x822Cu, 0x00030000u) &&
          w[5] == std::make_pair(0x8224u, 0x00002000u) && w[6] == std::make_pair(0x8294u, 0x80000000u));
  }
  {  // Failures: wrong platform, no sideband, a port without a PHY channel, a sideband that stays busy.
    Rig chv(Platform::Cherryview);
    CHECK(vlv_phy_pre_pll_enable(chv.io, kPortB) == DisplayStatus::WrongPlatform);
    Rig none(Platform::Valleyview, Pch::None, false, false, false);
    CHECK(vlv_phy_pre_pll_enable(none.io, kPortB) == DisplayStatus::NoSideband);
    Rig rig(Platform::Valleyview);
    CHECK(vlv_phy_pre_pll_enable(rig.io, kPortD) == DisplayStatus::InvalidArgument);
    rig.boxes.hold_iosf_busy(true);
    CHECK(vlv_set_signal_level(rig.io, kPortB, *vlv_dp_signal_level(0, 0)) == DisplayStatus::SidebandFailed);
    CHECK(dpio_writes(rig).empty());
  }
}

static void test_chv_pll() {
  {  // Pipe B on port B (channel 0), two lanes: the common lane 2 override is taken, lanes 2 and 3 gated, the data lanes in reset,
     // the right-hand buffers of pipe B's clock distribution, the used clock channel on PCS01 only.
    Rig rig(Platform::Cherryview);
    rig.boxes.set_iosf(kDpio, 0x200, 0x00010080u);   // PCS01_DW0 lanes out of reset
    rig.boxes.set_iosf(kDpio, 0x204, 0x00000020u);   // PCS01_DW1 clock soft reset deasserted
    rig.boxes.set_iosf(kDpio, 0x8084, 0x00180000u);  // CMN_DW1_CH1: right buffer forced from before
    rig.boxes.set_iosf(kDpio, 0x814C, 0);
    ChvPhyControl control;
    control.set_value(0x3);   // both common lanes out of reset
    bool cl2 = false;
    CHECK(chv_phy_pre_pll_enable(rig.io, kPortB, kPipeB, 2, control, &cl2) == DisplayStatus::Ok && cl2);
    // CL2 override enable (phy 0, ch 1: bit 28) with mask 0; channel 0's override (bit 27) with lanes 2 and 3 off (mask 0xC at bit 11).
    CHECK(control.value() == (0x3u | 1u << 28 | 1u << 27 | 0xCu << 11));
    const std::vector<uint64_t> phy_control = rig.mmio.writes_to(0x1E0100);
    CHECK(phy_control.size() == 2 && phy_control[0] == (0x3u | 1u << 28) && phy_control[1] == control.value());
    CHECK(rig.boxes.iosf(kDpio, 0x200) == 0 && (rig.boxes.iosf(kDpio, 0x204) & 0x00800020u) == 0x00800000u);
    CHECK(rig.boxes.iosf(kDpio, 0x8084) == 0x00060000u);   // left buffer 2 forced, right cleared
    CHECK(rig.boxes.iosf(kDpio, 0x220) == 0x00300000u && rig.boxes.iosf(kDpio, 0x420) == 0);
    CHECK(rig.boxes.iosf(kDpio, 0x814C) == 0x2000u);
    CHECK(rig.boxes.iosf(kDpio, 0x400) == 0 && rig.boxes.iosf(kDpio, 0x404) == 0);   // PCS23 not touched with two lanes
    // After the PLL is off: the distribution cleared, both overrides released (lane mask 0).
    CHECK(chv_phy_post_pll_disable(rig.io, kPortB, kPipeB, control, cl2) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(kDpio, 0x8084) == 0 && control.value() == 0x3u && rig.mmio.peek(0x1E0100) == 0x3u);
  }
  {  // Pipe A on port C (channel 1), four lanes: no CL2 override, right buffer 1 in CMN_DW5_CH0, PCS23 written too, pipe A clears USEDCLK.
    Rig rig(Platform::Cherryview);
    rig.boxes.set_iosf(kDpio, 0x2620, 0x00200000u);   // PCS01_DW8(ch1) left with pipe B's clock channel
    rig.boxes.set_iosf(kDpio, 0x8098, 0x2000u);       // CMN_DW19(ch1)
    ChvPhyControl control;
    bool cl2 = true;
    CHECK(chv_phy_pre_pll_enable(rig.io, kPortC, kPipeA, 4, control, &cl2) == DisplayStatus::Ok && !cl2);
    CHECK(control.value() == (1u << 28));   // channel 1's override with no lanes gated
    CHECK(rig.boxes.iosf(kDpio, 0x8114) == 0x00300000u);
    CHECK(rig.boxes.iosf(kDpio, 0x2620) == 0x00100000u && rig.boxes.iosf(kDpio, 0x2820) == 0x00100000u);
    CHECK(rig.boxes.iosf(kDpio, 0x8098) == 0);
    CHECK(chv_phy_post_pll_disable(rig.io, kPortC, kPipeA, control, cl2) == DisplayStatus::Ok && control.value() == 0);
  }
  {  // A CL2 override some other port already holds is neither taken nor released.
    Rig rig(Platform::Cherryview);
    ChvPhyControl control;
    control.override_lanes(0, 1, 0x3);
    bool cl2 = true;
    CHECK(chv_phy_pre_pll_enable(rig.io, kPortB, kPipeB, 4, control, &cl2) == DisplayStatus::Ok && !cl2);
    CHECK(chv_phy_post_pll_disable(rig.io, kPortB, kPipeB, control, cl2) == DisplayStatus::Ok);
    CHECK((control.value() & (1u << 28)) != 0 && ((control.value() >> 15) & 0xF) == 0x3);
  }
  {  // Port D lives on PHY 1.
    Rig rig(Platform::Cherryview);
    ChvPhyControl control;
    CHECK(chv_phy_pre_pll_enable(rig.io, kPortD, kPipeC, 1, control, nullptr) == DisplayStatus::Ok);
    CHECK(control.value() == (1u << 29 | 0xEu << 19));
    CHECK(rig.boxes.iosf(kDpio2, 0x8114) == 0x00C00000u && dpio_writes(rig, kDpio).empty());
  }
  {  // Failures.
    Rig rig(Platform::Cherryview);
    ChvPhyControl control;
    CHECK(chv_phy_pre_pll_enable(rig.io, kPortB, kPipeA, 3, control, nullptr) == DisplayStatus::InvalidArgument);
    CHECK(chv_phy_pre_pll_enable(rig.io, kPortB, 3, 2, control, nullptr) == DisplayStatus::InvalidArgument);
    CHECK(chv_phy_pre_pll_enable(rig.io, 0, kPipeA, 2, control, nullptr) == DisplayStatus::InvalidArgument);
    CHECK(control.value() == 0 && rig.mmio.writes_to(0x1E0100).empty());
    Rig vlv(Platform::Valleyview);
    CHECK(chv_phy_pre_pll_enable(vlv.io, kPortB, kPipeA, 2, control, nullptr) == DisplayStatus::WrongPlatform);
    rig.boxes.hold_iosf_busy(true);
    CHECK(chv_phy_pre_pll_enable(rig.io, kPortB, kPipeA, 2, control, nullptr) == DisplayStatus::SidebandFailed);
  }
}

static void test_chv_encoder() {
  {  // Four lanes at 2.7 GHz: deskew override cleared, UPAR on lanes 0, 2, 3, stagger 0xD, then the lanes out of reset.
    Rig rig(Platform::Cherryview);
    rig.boxes.set_iosf(kDpio, 0x22C, 0x0000000Fu);
    rig.boxes.set_iosf(kDpio, 0x42C, 0x00000008u);
    CHECK(chv_phy_pre_encoder_enable(rig.io, kPortB, 4, 270000) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(kDpio, 0x22C) == (0x7u | 0x1Fu << 24) && rig.boxes.iosf(kDpio, 0x42C) == (0x1Fu << 24));
    CHECK(rig.boxes.iosf(kDpio, 0xB8) == 0x40000000u && rig.boxes.iosf(kDpio, 0x2B8) == 0 && rig.boxes.iosf(kDpio, 0x4B8) == 0x40000000u &&
          rig.boxes.iosf(kDpio, 0x6B8) == 0x40000000u);
    CHECK(rig.boxes.iosf(kDpio, 0x230) == (0xDu | 0x40u | 0x1Fu << 8 | 6u << 16 | 0u << 20));
    CHECK(rig.boxes.iosf(kDpio, 0x430) == (0xDu | 0x40u | 0x1Fu << 8 | 7u << 16 | 5u << 20));
    CHECK(rig.boxes.iosf(kDpio, 0x200) == 0x00010080u && rig.boxes.iosf(kDpio, 0x400) == 0x00010080u);
    CHECK(rig.boxes.iosf(kDpio, 0x204) == 0x00800020u && rig.boxes.iosf(kDpio, 0x404) == 0x00800020u);
    // The soft reset again clears the lane resets and the clock reset, and keeps the request enable.
    CHECK(chv_data_lane_soft_reset(rig.io, kPortB, 4, true) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(kDpio, 0x200) == 0 && rig.boxes.iosf(kDpio, 0x404) == 0x00800000u);
  }
  {  // One lane at 1.62 GHz on channel 1: no UPAR, no PCS23 writes.
    Rig rig(Platform::Cherryview);
    CHECK(chv_phy_pre_encoder_enable(rig.io, kPortC, 1, 162000) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(kDpio, 0x24B8) == 0);
    CHECK((rig.boxes.iosf(kDpio, 0x2630) & 0x1F) == 0xD);
    for (const auto& w : dpio_writes(rig)) CHECK(!(w.first >= 0x2800 && w.first < 0x2900));
    CHECK(chv_phy_pre_encoder_enable(rig.io, kPortC, 2, 0) == DisplayStatus::InvalidArgument);
  }
}

static void test_chv_levels() {
  CHECK(chv_dp_signal_level(0, 0)->deemphasis == 128 && chv_dp_signal_level(0, 0)->margin == 52);
  CHECK(chv_dp_signal_level(3, 0)->margin == 154 && chv_dp_signal_level(3, 0)->unique_transition_scale);
  CHECK(!chv_dp_signal_level(2, 0)->unique_transition_scale && chv_dp_signal_level(2, 1)->deemphasis == 85);
  CHECK(chv_dp_signal_level(1, 2)->deemphasis == 64 && chv_dp_signal_level(1, 2)->margin == 154);
  CHECK(chv_dp_signal_level(0, 3)->deemphasis == 43 && !chv_dp_signal_level(1, 3) && !chv_dp_signal_level(3, 1));
  CHECK(kChvHdmiSignalLevel.deemphasis == 128 && kChvHdmiSignalLevel.margin == 102);
  Rig rig(Platform::Cherryview);
  rig.boxes.set_iosf(kDpio, 0x228, 0xC2020000u);   // PCS01_DW10: calc bits and de-emphasis 6.0 dB set before
  rig.boxes.set_iosf(kDpio, 0x224, 0x0000FC00u);   // PCS01_DW9: margins set
  rig.boxes.set_iosf(kDpio, 0x8C, 0);
  rig.boxes.set_iosf(kDpio, 0x28C, 0x08000000u);
  CHECK(chv_set_signal_level(rig.io, kPortB, 2, *chv_dp_signal_level(3, 0)) == DisplayStatus::Ok);
  CHECK(rig.boxes.iosf(kDpio, 0x228) == 0xC0000000u && rig.boxes.iosf(kDpio, 0x224) == 0);
  CHECK(rig.boxes.iosf(kDpio, 0x90) == 128u << 24 && rig.boxes.iosf(kDpio, 0x290) == 128u << 24);
  CHECK(rig.boxes.iosf(kDpio, 0x88) == (154u << 16 | 0x9Au << 8) && rig.boxes.iosf(kDpio, 0x288) == (154u << 16 | 0x9Au << 8));
  CHECK(rig.boxes.iosf(kDpio, 0x8C) == 0x08000000u && rig.boxes.iosf(kDpio, 0x48C) == 0);   // lane 2 not used
  // The calculation is switched off before the lanes are written and on again after: the first PCS01_DW10 write has it clear.
  const auto w = dpio_writes(rig);
  CHECK(!w.empty() && w.front().first == 0x228 && (w.front().second & 0xC0000000u) == 0 && w.back().first == 0x228);
  CHECK(chv_set_signal_level(rig.io, kPortB, 1, *chv_dp_signal_level(1, 0)) == DisplayStatus::Ok);
  CHECK(rig.boxes.iosf(kDpio, 0x8C) == 0 && rig.boxes.iosf(kDpio, 0x88) == (77u << 16 | 0x9Au << 8));
  CHECK(chv_set_signal_level(rig.io, kPortB, 0, kChvHdmiSignalLevel) == DisplayStatus::InvalidArgument);
}

static void test_lane_ready() {
  {  // Valleyview port C: DPLL(A) bits 7:4 must read 0.
    Rig rig(Platform::Valleyview);
    rig.mmio.poke(0x186014, 0x000000F3u);
    rig.time.at(5000, [&] { rig.mmio.poke(0x186014, 0x00000003u); });
    CHECK(vlv_wait_lanes_ready(rig.io, kPortC, 0) == DisplayStatus::Ok && rig.time.now_us() >= 5000);
    rig.mmio.poke(0x186014, 0x00000010u);
    const uint64_t start = rig.time.now_us();
    CHECK(vlv_wait_lanes_ready(rig.io, kPortC, 0) == DisplayStatus::Timeout && rig.time.now_us() - start >= kDpioLaneReadyTimeoutUs);
    CHECK(vlv_wait_lanes_ready(rig.io, kPortD, 0) == DisplayStatus::InvalidArgument);
  }
  {  // Cherryview port D, one lane: DPIO_PHY_STATUS bits 3:0 must read the unused lanes.
    Rig rig(Platform::Cherryview);
    rig.mmio.poke(0x186240, 0xE);
    CHECK(vlv_wait_lanes_ready(rig.io, kPortD, dpio_unused_lanes(1)) == DisplayStatus::Ok);
    CHECK(vlv_wait_lanes_ready(rig.io, kPortB, 0) == DisplayStatus::Ok);
    Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
    CHECK(vlv_wait_lanes_ready(ivb.io, kPortB, 0) == DisplayStatus::WrongPlatform);
  }
}

int main() {
  test_mapping();
  test_vlv();
  test_chv_pll();
  test_chv_encoder();
  test_chv_levels();
  test_lane_ready();
  if (g_failed) {
    printf("IntelDisplayLegacyDpioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyDpioTest: all passed\n");
  return 0;
}
