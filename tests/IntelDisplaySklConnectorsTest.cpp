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


// The connector list and the EDID reading of IntelDisplaySklConnectors (docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.6.4, 8.6.6,
// 12.16.1) and the mode-set plan of IntelDisplaySklOutput (12.1, 12.5): connectors from VBT children (names, one per port, DSI and
// analog left out), the default pin pairs, detailed timings with their polarities and the preferred one, CTA blocks with the HDMI and
// HF vendor blocks; truncated and bit-flipped EDIDs never read out of bounds; HDMI/DVI/DP plans (TMDS limits, scrambling, the lowest
// DP link that carries the mode, the eDP rate table, transcoder EDP for port A below version 12) and the refusals.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplaySklDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklConnectors.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklOutput.hpp"

using namespace hardware::intel_display_skl;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_for(uint16_t id, uint8_t version) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, Stepping{}, &info);
  CHECK(ok);
  info.reference_khz = 38400;
  return info;
}
DisplayInfo skl() { return info_for(0x1912, 9); }
DisplayInfo icl() { return info_for(0x8A52, 11); }
DisplayInfo tgl() { return info_for(0x9A49, 12); }

VbtChild child(uint8_t port, uint16_t type, uint8_t pin = 0, uint8_t aux = kNoPort) {
  VbtChild c;
  c.port = port;
  c.device_type = type;
  c.gmbus_pin = pin;
  c.aux_channel = aux;
  return c;
}
constexpr uint16_t kHdmi = kDeviceTypeTmds, kDvi = kDeviceTypeTmds | kDeviceTypeNotHdmi, kDp = kDeviceTypeDisplayPort;
constexpr uint16_t kEdp = kDeviceTypeDisplayPort | kDeviceTypeInternal, kDpDual = kDeviceTypeDisplayPort | kDeviceTypeTmds;

void test_connectors() {
  const DisplayInfo info = tgl();
  VbtChild children[7] = {child(kPortA, kEdp, 0, kPortA), child(kPortB, kHdmi, 2), child(3, kDpDual, 9, 3), child(4, kDp, 0, 4),
                          child(kPortB, kDp),   // a second child on port B: left out
                          child(5, 0),           // no device type a DDI drives
                          child(kNoPort, kHdmi)};
  children[3].dsi = false;
  SklConnector out[8];
  const uint32_t n = skl_build_connectors(info, PchType::Tgp, ArrayView<const VbtChild>(children, 7), ArrayView<SklConnector>(out, 8));
  CHECK(n == 4);
  CHECK(out[0].kind == SklOutputKind::Edp && out[0].type == hardware::ConnectorType::Internal && out[0].aux_channel == kPortA);
  CHECK(out[1].kind == SklOutputKind::Hdmi && out[1].gmbus_pin == 2 && out[1].name[0] == 'H' && out[1].name[5] == '1' && out[1].tc == 0xFF);
  CHECK(out[2].kind == SklOutputKind::Dp && out[2].dual_mode && out[2].tc == 0 && out[2].is_dp() && out[2].dp_max_lanes == 4);
  CHECK(out[3].kind == SklOutputKind::Dp && !out[3].dual_mode && out[3].tc == 1);
  CHECK(out[2].name[0] == 'D' && out[2].name[1] == 'P' && out[2].name[3] == '1' && out[3].name[3] == '2');
  // A DSI child, and a port the part does not have.
  VbtChild dsi = child(kPortA, kEdp);
  dsi.dsi = true;
  VbtChild far = child(kPortI, kDp);
  VbtChild more[2] = {dsi, far};
  CHECK(skl_build_connectors(icl(), PchType::Icp, ArrayView<const VbtChild>(more, 2), ArrayView<SklConnector>(out, 8)) == 0);   // ICL: A-F
  // A full output array stops the walk.
  CHECK(skl_build_connectors(info, PchType::Tgp, ArrayView<const VbtChild>(children, 7), ArrayView<SklConnector>(out, 2)) == 2);
  // DVI.
  VbtChild dvi = child(kPortB, kDvi, 2);
  CHECK(skl_build_connectors(icl(), PchType::Icp, ArrayView<const VbtChild>(&dvi, 1), ArrayView<SklConnector>(out, 8)) == 1 &&
        out[0].kind == SklOutputKind::Dvi && out[0].type == hardware::ConnectorType::Dvi);
}

void test_default_pins() {
  CHECK(skl_default_gmbus_pin(skl(), PchType::Spt, kPortB) == 5 && skl_default_gmbus_pin(skl(), PchType::Spt, kPortC) == 4 &&
        skl_default_gmbus_pin(skl(), PchType::Spt, kPortD) == 6 && skl_default_gmbus_pin(skl(), PchType::Spt, kPortA) == 0);
  CHECK(skl_default_gmbus_pin(skl(), PchType::Cnp, kPortB) == 1 && skl_default_gmbus_pin(skl(), PchType::Cnp, kPortD) == 4);
  CHECK(skl_default_gmbus_pin(icl(), PchType::Icp, kPortA) == 1 && skl_default_gmbus_pin(icl(), PchType::Icp, kPortB) == 2);
  CHECK(skl_default_gmbus_pin(tgl(), PchType::Tgp, 3) == 9 && skl_default_gmbus_pin(tgl(), PchType::Tgp, 8) == 14);
  const DisplayInfo mtl = info_for(0x7D41, 14);
  CHECK(skl_default_gmbus_pin(mtl, PchType::Mtl, kPortA) == 1 && skl_default_gmbus_pin(mtl, PchType::Mtl, kPortB) == 2);
  const DisplayInfo glk = info_for(0x3185, 9);
  CHECK(skl_default_gmbus_pin(glk, PchType::None, kPortB) == 1 && skl_default_gmbus_pin(glk, PchType::None, kPortC) == 2 &&
        skl_default_gmbus_pin(glk, PchType::None, kPortA) == 0);
}

uint32_t timings_of(const std::vector<uint8_t>& e, SklEdidTiming* out, uint32_t cap, uint32_t* preferred) {
  return skl_edid_timings(ConstByteView(e.data(), e.size()), ArrayView<SklEdidTiming>(out, cap), preferred);
}

void test_edid_timings() {
  const std::vector<uint8_t> e = drivertest::monitor_edid(true);
  SklEdidTiming t[8];
  uint32_t preferred = 0;
  CHECK(timings_of(e, t, 8, &preferred) == 2 && preferred == 0);
  const ModeTiming& m = t[0].mode;
  CHECK(m.clock_khz == 148500 && m.hdisplay == 1920 && m.htotal == 2200 && m.hsync_start == 2008 && m.hsync_end == 2052);
  CHECK(m.vdisplay == 1080 && m.vtotal == 1125 && m.vsync_start == 1084 && m.vsync_end == 1089);
  CHECK(t[0].hsync_high && t[0].vsync_high && skl_refresh_millihz(m) == 60000);
  CHECK(t[1].mode.hdisplay == 1280 && t[1].mode.vdisplay == 720 && t[1].mode.clock_khz == 74250);
  // A capacity of one: the first only.
  CHECK(timings_of(e, t, 1, &preferred) == 1);
  // Negative polarities.
  std::vector<uint8_t> neg = e;
  neg[54 + 17] = 0x18;
  CHECK(timings_of(neg, t, 8, &preferred) == 2 && !t[0].hsync_high && !t[0].vsync_high);
  // Interlaced and stereo descriptors are left out.
  std::vector<uint8_t> inter = e;
  inter[54 + 17] |= 0x80;
  CHECK(timings_of(inter, t, 8, &preferred) == 1 && preferred == 0xFFFFFFFFu && t[0].mode.hdisplay == 1280);
  std::vector<uint8_t> stereo = e;
  stereo[54 + 17] |= 0x20;
  CHECK(timings_of(stereo, t, 8, &preferred) == 1);
  // Truncated: under one block nothing; one block only the base timings.
  for (size_t n = 0; n < e.size(); n += 7) {
    const std::vector<uint8_t> cut(e.begin(), e.begin() + long(n));
    const uint32_t count = timings_of(cut, t, 8, &preferred);
    CHECK(count <= 2);
    if (n < 128) CHECK(count == 0);
    if (n >= 128 && n < 256) CHECK(count == 1);
  }
  // Every single bit flipped: decodes or not, never past the data, the count bounded.
  for (size_t byte = 0; byte < e.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = e;
      f[byte] ^= uint8_t(1u << bit);
      const uint32_t count = timings_of(f, t, 8, &preferred);
      CHECK(count <= 8 && (preferred == 0xFFFFFFFFu || preferred < count));
      (void)skl_edid_hdmi(ConstByteView(f.data(), f.size()));
    }
  }
  // The CTA detailed-timing offset pointing past the block, or into the data block collection.
  std::vector<uint8_t> bad = e;
  bad[128 + 2] = 0xFF;
  CHECK(timings_of(bad, t, 8, &preferred) == 1);
  bad[128 + 2] = 0;   // no data blocks, no timings
  CHECK(timings_of(bad, t, 8, &preferred) == 1);
}

void test_edid_hdmi() {
  const std::vector<uint8_t> e = drivertest::monitor_edid(true);
  SklHdmiSink h = skl_edid_hdmi(ConstByteView(e.data(), e.size()));
  CHECK(h.hdmi && !h.scdc && h.max_tmds_khz == 0);
  const std::vector<uint8_t> dvi = drivertest::monitor_edid(false);
  h = skl_edid_hdmi(ConstByteView(dvi.data(), dvi.size()));
  CHECK(!h.hdmi && !h.scdc);
  // An HF-VSDB (C4-5D-D8): Max_TMDS_Character_Rate 120 (600 MHz), SCDC_Present.
  std::vector<uint8_t> hf = e;
  uint8_t* x = &hf[128];
  const uint8_t block[] = {0x67, 0xD8, 0x5D, 0xC4, 0x01, 120, 0x80, 0x00};
  const uint8_t at = x[2];
  for (size_t i = 0; i < sizeof(block); ++i) x[at + i] = block[i];
  x[2] = uint8_t(at + sizeof(block));
  const uint8_t dtd[18] = {0x01, 0x1D, 0x00, 0x72, 0x51, 0xD0, 0x1E, 0x20, 0x6E, 0x28, 0x55, 0x00, 0xC4, 0x8E, 0x21, 0x00, 0x00, 0x1E};
  for (size_t i = 0; i < 18; ++i) x[x[2] + i] = dtd[i];
  drivertest::edid_checksum(hf, 1);
  h = skl_edid_hdmi(ConstByteView(hf.data(), hf.size()));
  CHECK(h.hdmi && h.scdc && h.max_tmds_khz == 600000);
  // A data block running past the collection is not read.
  std::vector<uint8_t> over = e;
  over[128 + 4] = 0x7F;   // vendor block of 31 bytes in a 6-byte collection
  h = skl_edid_hdmi(ConstByteView(over.data(), over.size()));
  CHECK(!h.hdmi);
  // Only a base block.
  h = skl_edid_hdmi(ConstByteView(e.data(), 128));
  CHECK(!h.hdmi);
  h = skl_edid_hdmi(ConstByteView(e.data(), 0));
  CHECK(!h.hdmi);
}

ModeTiming mode_of(const std::vector<uint8_t>& e, uint32_t index) {
  SklEdidTiming t[4];
  uint32_t preferred = 0;
  (void)skl_edid_timings(ConstByteView(e.data(), e.size()), ArrayView<SklEdidTiming>(t, 4), &preferred);
  return t[index].mode;
}

void test_plans() {
  const std::vector<uint8_t> e = drivertest::monitor_edid(true);
  const ModeTiming m1080 = mode_of(e, 0), m720 = mode_of(e, 1);
  SklConnector hdmi;
  hdmi.port = kPortB, hdmi.kind = SklOutputKind::Hdmi;
  SklHdmiSink sink;
  sink.hdmi = true;
  SklOutputPlan plan;
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Hdmi, m1080, true, true, nullptr, sink, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.port_clock == 148500 && plan.transcoder == 0 && plan.hdmi_infoframes && !plan.hdmi_scrambling && plan.bpc == 8);
  CHECK(plan.modeset.mode.hdisplay == 1920 && !plan.modeset.dp);
  // DVI: no infoframes; 165 MHz single link.
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Dvi, m1080, true, true, nullptr, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(!plan.hdmi_infoframes);
  ModeTiming fast = m1080;
  fast.clock_khz = 200000;
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Dvi, fast, true, true, nullptr, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  // HDMI 2.0 rates: refused without SCDC, scrambled with it.
  ModeTiming uhd = m1080;
  uhd.clock_khz = 594000;
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Hdmi, uhd, true, true, nullptr, sink, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  SklHdmiSink hf = sink;
  hf.scdc = true, hf.max_tmds_khz = 600000;
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Hdmi, uhd, true, true, nullptr, hf, kPipeA, &plan) == OutputStatus::Ok && plan.hdmi_scrambling);
  // Skylake tops out at 300 MHz.
  CHECK(skl_output_plan(skl(), hdmi, SklOutputKind::Hdmi, uhd, true, true, nullptr, hf, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  // An empty mode.
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Hdmi, ModeTiming{}, true, true, nullptr, sink, kPipeA, &plan) == OutputStatus::BadMode);
  // DP: the lowest link that carries the mode. 720p at 24 bpp is 1.78 Gb/s: RBR (1.62) x 2 lanes.
  SklConnector dp;
  dp.port = kPortB, dp.kind = SklOutputKind::Dp, dp.dp_max_lanes = 4;
  DpSinkCaps caps;
  caps.rev = 0x12, caps.max_link_rate_code = 0x14, caps.max_lanes = 4;
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, m720, true, true, &caps, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.port_clock == 162000 && plan.lanes == 2 && plan.modeset.dp && plan.modeset.m_n.link_n != 0);
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, m1080, true, true, &caps, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.port_clock == 162000 && plan.lanes == 4);
  // A one-lane RBR sink cannot carry 1080p; no sink at all.
  caps.max_lanes = 1, caps.max_link_rate_code = 0x06;
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, m1080, true, true, &caps, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, m1080, true, true, nullptr, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::NoSink);
  // eDP on port A below version 12 uses transcoder EDP, and the sink's rate table.
  SklConnector edp;
  edp.port = kPortA, edp.kind = SklOutputKind::Edp, edp.dp_max_lanes = 4;
  DpSinkCaps panel;
  panel.rev = 0x14, panel.max_lanes = 4, panel.max_link_rate_code = 0x0A;
  panel.edp_rates[0] = 216000, panel.edp_rates[1] = 270000, panel.edp_rate_count = 2;
  CHECK(skl_output_plan(icl(), edp, SklOutputKind::Edp, m1080, true, true, &panel, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.transcoder == kTranscoderEdp && plan.port_clock == 216000 && plan.lanes == 4);
  CHECK(skl_output_plan(tgl(), edp, SklOutputKind::Edp, m1080, true, true, &panel, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.transcoder == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_connectors();
  test_default_pins();
  test_edid_timings();
  test_edid_hdmi();
  test_plans();
  if (g_failed == 0) printf("IntelDisplaySklConnectorsTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
