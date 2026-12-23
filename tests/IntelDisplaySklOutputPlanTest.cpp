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


// The output plan of IntelDisplaySklOutputPlan.cpp (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.1.2, 12.1.4, 12.4, 12.5.2, 12.10):
// the source's 128b/132b rates per PHY and Thunderbolt, FEC per version and port, the uncompressed link first (8b/10b, then UHBR with
// its time slots), the uncompressed joiner of 13+, DSC with FEC on an external port and without on eDP, the big joiner with DSC on
// version 11, the compressed bpp worked by hand from the link, the joiner RAM and the VESA values, the slice counts, the refusals (no
// FEC at either end, transcoder A on 11, the VBT forbidding DSC, an odd split, a sink without DSC), the CD clock need of a joined and
// a compressed plan, and the sink read of FEC and DSC capabilities (including failed reads).
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklMst.hpp"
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
DisplayInfo icl() { return info_for(0x8A52, 11); }
DisplayInfo tgl() { return info_for(0x9A49, 12); }
DisplayInfo dg2() { return info_for(0x56A0, 13); }
DisplayInfo mtl() { return info_for(0x7D55, 14); }

ModeTiming mode(uint32_t h, uint32_t htotal, uint32_t v, uint32_t vtotal, uint32_t clock) {
  ModeTiming m;
  m.clock_khz = clock;
  m.hdisplay = h, m.hblank_start = h, m.hblank_end = htotal, m.hsync_start = h + 48, m.hsync_end = h + 80, m.htotal = htotal;
  m.vdisplay = v, m.vblank_start = v, m.vblank_end = vtotal, m.vsync_start = v + 3, m.vsync_end = v + 8, m.vtotal = vtotal;
  return m;
}
const ModeTiming k4k60 = mode(3840, 4400, 2160, 2250, 594000);
const ModeTiming k4k120 = mode(3840, 4400, 2160, 2250, 1188000);
const ModeTiming k8k30 = mode(7680, 7840, 4320, 4400, 1034880);

DscSinkCaps dsc_caps(uint32_t slice_mask) {
  DscSinkCaps c;
  c.supported = true;
  c.major = 1, c.minor = 1;
  c.slice_mask = slice_mask;
  c.line_buf_depth = 9;
  c.block_prediction = true;
  c.rgb = true;
  c.bpc_mask = 1;   // 8 bpc
  c.throughput_444_khz = 400000;
  c.max_slice_width = 2560;
  c.bpp_step_x16 = 16;
  return c;
}
constexpr uint32_t kSlices1248 = 1u << 1 | 1u << 2 | 1u << 4 | 1u << 8;
constexpr uint32_t kSlices124 = 1u << 1 | 1u << 2 | 1u << 4;

DpSinkCaps dp_sink(uint8_t rate_code, uint8_t lanes) {
  DpSinkCaps c;
  c.rev = 0x14, c.max_link_rate_code = rate_code, c.max_lanes = lanes;
  c.enhanced_framing = true;
  return c;
}

SklConnector connector(uint8_t port, SklOutputKind kind) {
  SklConnector c;
  c.port = port, c.kind = kind, c.dp_max_lanes = 4;
  return c;
}

void test_source_rates() {
  // ICL combo/Type-C PHYs and TGL have no 128b/132b; DG2's Synopsys ports and MTL's C20 ports do; C10 ports do not.
  CHECK(skl_source_uhbr_rates(icl(), kPortB, false) == 0);
  CHECK(skl_source_uhbr_rates(tgl(), kPortTc1, false) == 0);
  CHECK((skl_source_uhbr_rates(dg2(), kPortB, false) & dpcd::kUhbr10) != 0);
  CHECK((skl_source_uhbr_rates(mtl(), kPortTc1, false) & dpcd::kUhbr10) != 0);
  CHECK(skl_source_uhbr_rates(mtl(), kPortA, false) == 0);   // C10
  // Thunderbolt: none below version 30.
  CHECK(skl_source_uhbr_rates(mtl(), kPortTc1, true) == 0);
  CHECK(skl_source_uhbr_rates(icl(), 40, false) == 0);   // no such port
  // FEC: version 12+, or 11 except port A.
  CHECK(!skl_source_fec(icl(), kPortA) && skl_source_fec(icl(), kPortB) && skl_source_fec(tgl(), kPortA));
  CHECK(!skl_source_fec(info_for(0x1912, 9), kPortB));
}

void test_uncompressed() {
  SklOutputPlan plan;
  const SklConnector dp = connector(kPortB, SklOutputKind::Dp);
  // 4K60 at 24 bpp is 14.26 Gb/s: HBR2 x4 (17.28) is the lowest 8b/10b link; no DSC, no FEC, one pipe.
  DpSinkCaps sink = dp_sink(0x1E, 4);
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k4k60, true, true, &sink, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.port_clock == 540000 && plan.lanes == 4 && !plan.uhbr && !plan.dsc && !plan.fec && plan.pipes() == 1 && plan.pipe_mask() == 1);
  CHECK(plan.modeset.src_width == 3840 && plan.link_bpp_x16 == 24 * 16);
  // DG2: 4K120 (28.5 Gb/s) is above HBR3 x4 (25.92): UHBR10 x4 (38.79) with its time slots.
  DpSinkCaps uhbr = dp_sink(0x1E, 4);
  uhbr.coding_128b132b = true, uhbr.uhbr_rates = dpcd::kUhbr10 | dpcd::kUhbr20;
  CHECK(skl_output_plan(dg2(), dp, SklOutputKind::Dp, k4k120, true, true, &uhbr, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.uhbr && plan.port_clock == 1000000 && plan.lanes == 4 && !plan.dsc && !plan.fec);
  const uint32_t slots = dp_mst_slots(dp_pbn(1188000, 24 * 16, false), 1000000, 4);
  CHECK(plan.uhbr_slots == slots && slots > 40 && slots < 64);
  // The link M/N: link symbol clock 1000000 x 10 / 32 = 312500 kHz.
  CHECK(plan.modeset.m_n.link_n != 0 && uint64_t(plan.modeset.m_n.link_m) * 312500u / plan.modeset.m_n.link_n >= 1187990u);
  // The VBT's rate cap stops at HBR3: refused (no DSC caps).
  SklConnector capped = dp;
  capped.dp_max_rate_khz = 810000;
  CHECK(skl_output_plan(dg2(), capped, SklOutputKind::Dp, k4k120, true, true, &uhbr, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  // A sink without 128b/132b: refused at HBR3 x4.
  CHECK(skl_output_plan(dg2(), dp, SklOutputKind::Dp, k4k120, true, true, &sink, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  // Version 13+ uncompressed joiner: 5760 wide is above one pipe (5120); two pipes, the uncompressed primary/secondary bits.
  const ModeTiming wide = mode(5760, 5920, 2160, 2222, 590000);
  CHECK(skl_output_plan(dg2(), dp, SklOutputKind::Dp, wide, true, true, &uhbr, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.pipes() == 2 && plan.pipe_mask() == 3 && plan.modeset.joiner.uncompressed && !plan.dsc && plan.modeset.src_width == 2880);
  CHECK(plan.modeset.joiner.dss_ctl1[0] == 1u << 21 && plan.modeset.joiner.dss_ctl1[1] == 1u << 20);
  // An odd width cannot be split.
  const ModeTiming odd = mode(5761, 5920, 2160, 2222, 590000);
  CHECK(skl_output_plan(dg2(), dp, SklOutputKind::Dp, odd, true, true, &uhbr, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::BadMode);
  // On the last pipe there is no pipe to join.
  CHECK(skl_output_plan(dg2(), dp, SklOutputKind::Dp, wide, true, true, &uhbr, SklHdmiSink{}, kPipeD, &plan) == OutputStatus::BadMode);
  // HDMI takes the uncompressed joiner too (13+), but ICL has none: a 5760-wide HDMI mode is refused there.
  const SklConnector hdmi = connector(kPortB, SklOutputKind::Hdmi);
  SklHdmiSink hf;
  hf.hdmi = true, hf.scdc = true, hf.max_tmds_khz = 600000;
  CHECK(skl_output_plan(dg2(), hdmi, SklOutputKind::Hdmi, wide, true, true, nullptr, hf, kPipeA, &plan) == OutputStatus::Ok && plan.pipes() == 2);
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Hdmi, wide, true, true, nullptr, hf, kPipeA, &plan) == OutputStatus::BadMode);
}

void test_lspcon() {
  // 12.5.7: a Skylake-class port with an LSPCON is driven as DP; the HDMI sink behind the chip limits the mode like an HDMI port.
  const DisplayInfo skl = info_for(0x1912, 9);
  SklConnector k = connector(kPortB, SklOutputKind::Dp);
  k.lspcon = true;
  DpSinkCaps chip = dp_sink(0x14, 4);   // the chip's DPCD: HBR2 x4
  SklHdmiSink hdmi14;
  hdmi14.hdmi = true;
  SklOutputPlan plan;
  const ModeTiming k1080 = mode(1920, 2200, 1080, 1125, 148500);
  CHECK(skl_output_plan(skl, k, SklOutputKind::Dp, k1080, true, true, &chip, hdmi14, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.drive == SklOutputKind::Dp && plan.hdmi_infoframes && !plan.hdmi_scrambling && !plan.dsc && !plan.uhbr && plan.port_clock <= 540000);
  // A DVI sink behind it: no AVI.
  CHECK(skl_output_plan(skl, k, SklOutputKind::Dp, k1080, true, true, &chip, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok && !plan.hdmi_infoframes);
  // 4K60 (594 MHz) needs an HDMI 2.0 sink with SCDC: refused for an HDMI 1.4 sink although the DP link to the chip carries it.
  CHECK(skl_output_plan(skl, k, SklOutputKind::Dp, k4k60, true, true, &chip, hdmi14, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  SklHdmiSink hdmi20 = hdmi14;
  hdmi20.scdc = true, hdmi20.max_tmds_khz = 600000;
  CHECK(skl_output_plan(skl, k, SklOutputKind::Dp, k4k60, true, true, &chip, hdmi20, kPipeA, &plan) == OutputStatus::Ok && plan.lanes == 4);
  // The sink's own maximum and the VBT's cap.
  hdmi20.max_tmds_khz = 500000;
  CHECK(skl_output_plan(skl, k, SklOutputKind::Dp, k4k60, true, true, &chip, hdmi20, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  hdmi20.max_tmds_khz = 600000;
  k.hdmi_max_tmds_khz = 340000;
  CHECK(skl_output_plan(skl, k, SklOutputKind::Dp, k4k60, true, true, &chip, hdmi20, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  k.hdmi_max_tmds_khz = 0;
  // Never above HDMI 2.0's 600 MHz, whatever the sink claims, and never compressed or 128b/132b (a DG2 port with a UHBR-capable chip).
  hdmi20.max_tmds_khz = 1200000;
  CHECK(skl_output_plan(dg2(), k, SklOutputKind::Dp, k4k120, true, true, &chip, hdmi20, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  DpSinkCaps uhbr = dp_sink(0x1E, 4);
  uhbr.coding_128b132b = true, uhbr.uhbr_rates = dpcd::kUhbr10;
  CHECK(skl_output_plan(dg2(), k, SklOutputKind::Dp, k4k60, true, true, &uhbr, hdmi20, kPipeA, &plan) == OutputStatus::Ok && !plan.uhbr);
  SklPlanExtras extras;
  extras.dsc = dsc_caps(kSlices1248);
  extras.sink_fec = true;
  DpSinkCaps slow = dp_sink(0x0A, 4);   // HBR x4: 4K60 only with DSC, which the chip does not take
  CHECK(skl_output_plan(dg2(), k, SklOutputKind::Dp, k4k60, true, true, &slow, hdmi20, kPipeA, &plan, extras) == OutputStatus::LinkTooSlow);
}

void test_dsc() {
  SklOutputPlan plan;
  const SklConnector dp = connector(kPortB, SklOutputKind::Dp);
  // ICL DP, 4K60 on a sink with HBR2 x2 (8.64 Gb/s): uncompressed needs 14.26. With FEC (2.4 %) the link carries
  // 8640000 / (594000 x 1.024) = 14.2 bpp; the VESA values below 13 are 8, 10, 12 and 15: 12 bpp.
  const DpSinkCaps sink = dp_sink(0x14, 2);
  SklPlanExtras extras;
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k4k60, true, true, &sink, SklHdmiSink{}, kPipeA, &plan, extras) == OutputStatus::LinkTooSlow);
  extras.dsc = dsc_caps(kSlices1248);
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k4k60, true, true, &sink, SklHdmiSink{}, kPipeB, &plan, extras) == OutputStatus::LinkTooSlow);
  extras.sink_fec = true;
  // Transcoder A has no engine on version 11 (pipe A, transcoder A).
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k4k60, true, true, &sink, SklHdmiSink{}, kPipeA, &plan, extras) == OutputStatus::LinkTooSlow);
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k4k60, true, true, &sink, SklHdmiSink{}, kPipeB, &plan, extras) == OutputStatus::Ok);
  CHECK(plan.dsc && plan.fec && !plan.uhbr && plan.port_clock == 540000 && plan.lanes == 2 && plan.link_bpp_x16 == 12 * 16);
  CHECK(plan.pipes() == 1 && plan.transcoder == kTranscoderB);
  // Slices: ceil(594 / 400) = 2, raised to 2 at 85 % of the 652.8 MHz maximum, ceil(3840 / 2560) = 2: two slices, two engines.
  CHECK(plan.dsc_config.slices == 2 && plan.dsc_config.engines_per_pipe == 2 && plan.dsc_config.slice_width == 1920);
  CHECK(plan.dsc_config.bits_per_pixel == 12 * 16 && plan.dsc_config.pic_width == 3840 && plan.dsc_config.pic_height == 2160);
  CHECK(plan.dsc_config.line_buf_depth == 9 && plan.dsc_config.block_prediction);
  CHECK(plan.dsc_min_cdclk_khz != 0 && plan.dsc_min_cdclk_khz <= 652800);
  // M/N carry the compressed bpp: data M / N = 594000 x 12 x 1.024 / (540000 x 2 x 8).
  const uint64_t want = uint64_t(594000) * 12 * 1024 * 0x8000000ull / (uint64_t(540000) * 2 * 8 * 1000);
  const uint64_t got = uint64_t(plan.modeset.m_n.data_m) * 0x8000000ull / plan.modeset.m_n.data_n;
  CHECK(got + 64 >= want && got <= want + 0x8000000ull / 1000);
  // No FEC at the source (port A on 11) or the sink: refused.
  CHECK(skl_output_plan(icl(), connector(kPortA, SklOutputKind::Dp), SklOutputKind::Dp, k4k60, true, true, &sink, SklHdmiSink{}, kPipeB, &plan, extras) ==
        OutputStatus::LinkTooSlow);
  // A sink without RGB or 8 bpc decoding.
  SklPlanExtras no_rgb = extras;
  no_rgb.dsc.rgb = false;
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k4k60, true, true, &sink, SklHdmiSink{}, kPipeB, &plan, no_rgb) == OutputStatus::LinkTooSlow);
  SklPlanExtras no_8 = extras;
  no_8.dsc.bpc_mask = 2;
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k4k60, true, true, &sink, SklHdmiSink{}, kPipeB, &plan, no_8) == OutputStatus::LinkTooSlow);
  // The sink's maximum bpp of 10: 10 bpp.
  SklPlanExtras capped = extras;
  capped.dsc.max_bpp_x16 = 10 * 16;
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k4k60, true, true, &sink, SklHdmiSink{}, kPipeB, &plan, capped) == OutputStatus::Ok);
  CHECK(plan.link_bpp_x16 == 10 * 16);
  // A sink one lane wide (4.32 Gb/s): 8 bpp would need 4.87: refused.
  const DpSinkCaps narrow = dp_sink(0x14, 1);
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k4k60, true, true, &narrow, SklHdmiSink{}, kPipeB, &plan, extras) == OutputStatus::LinkTooSlow);
  // TGL: every pipe has engines (transcoder A included), FEC on port A too.
  CHECK(skl_output_plan(tgl(), connector(kPortA, SklOutputKind::Dp), SklOutputKind::Dp, k4k60, true, true, &sink, SklHdmiSink{}, kPipeA, &plan,
                        extras) == OutputStatus::Ok);
  CHECK(plan.dsc && plan.fec && plan.transcoder == kTranscoderA);
}

void test_dsc_edp() {
  SklOutputPlan plan;
  const SklConnector edp = connector(kPortA, SklOutputKind::Edp);
  // An ICL eDP panel, 4K60 on HBR2 x2: transcoder EDP (its own engines), no FEC, 8640000 / 594000 = 14.5 bpp: 12. The slice count is
  // the panel's maximum (4: two engines, two slices each).
  const DpSinkCaps panel = dp_sink(0x14, 2);
  SklPlanExtras extras;
  extras.dsc = dsc_caps(kSlices124);
  CHECK(skl_output_plan(icl(), edp, SklOutputKind::Edp, k4k60, true, true, &panel, SklHdmiSink{}, kPipeA, &plan, extras) == OutputStatus::Ok);
  CHECK(plan.dsc && !plan.fec && plan.transcoder == kTranscoderEdp && plan.link_bpp_x16 == 12 * 16 && plan.dsc_config.slices == 4);
  CHECK(plan.port_clock == 540000 && plan.lanes == 2);
  // The VBT forbids DSC on the panel.
  extras.edp_dsc_allowed = false;
  CHECK(skl_output_plan(icl(), edp, SklOutputKind::Edp, k4k60, true, true, &panel, SklHdmiSink{}, kPipeA, &plan, extras) == OutputStatus::LinkTooSlow);
  // A panel whose highest slice count the engines cannot split (8 slices on one pipe).
  extras.edp_dsc_allowed = true;
  extras.dsc = dsc_caps(kSlices1248);
  CHECK(skl_output_plan(icl(), edp, SklOutputKind::Edp, k4k60, true, true, &panel, SklHdmiSink{}, kPipeA, &plan, extras) == OutputStatus::BadMode);
}

void test_big_joiner() {
  SklOutputPlan plan;
  const SklConnector dp = connector(kPortB, SklOutputKind::Dp);
  // ICL, 8K30 on HBR3 x4: one pipe carries 5120 pixels; version 11 joins only compressed streams.
  const DpSinkCaps sink = dp_sink(0x1E, 4);
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k8k30, true, true, &sink, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::BadMode);
  SklPlanExtras extras;
  extras.dsc = dsc_caps(kSlices1248);
  extras.sink_fec = true;
  // Transcoder A has no engine on version 11: the set cannot start on pipe A.
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k8k30, true, true, &sink, SklHdmiSink{}, kPipeA, &plan, extras) == OutputStatus::BadMode);
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k8k30, true, true, &sink, SklHdmiSink{}, kPipeB, &plan, extras) == OutputStatus::Ok);
  // Two pipes, big joiner bits (primary on pipe B), 3840 each.
  CHECK(plan.dsc && plan.fec && plan.pipes() == 2 && plan.pipe_mask() == 6 && plan.modeset.src_width == 3840 && !plan.modeset.joiner.uncompressed);
  CHECK(plan.modeset.joiner.dss_ctl1[0] == (1u << 29 | 1u << 28) && plan.modeset.joiner.dss_ctl1[1] == 1u << 29);
  // bpp: the small joiner RAM of two pipes gives 7680 x 8 x 2 / 7680 = 16, the link 25.92 / (1.03488 x 1.024) = 24.4: 15 (VESA).
  CHECK(plan.link_bpp_x16 == 15 * 16);
  // Slices: ceil(1034.88 / 400) = 3 and ceil(7680 / 2560) = 3; the smallest the sink decodes that two pipes split: 4.
  CHECK(plan.dsc_config.slices == 4 && plan.dsc_config.joined_pipes == 2);
  // The CD clock need of one joined pipe: half the pixel rate.
  uint32_t need = 0;
  uint8_t voltage = 0;
  skl_plan_cdclk_need(icl(), plan, &need, &voltage);
  SklOutputPlan single = plan;
  single.modeset.joiner.pipes = 1;
  single.dsc = false;
  uint32_t need_single = 0;
  skl_plan_cdclk_need(icl(), single, &need_single, &voltage);
  CHECK(need >= plan.dsc_min_cdclk_khz && need_single > need);
  // Port A on version 11 is never joined; pipe C has no pipe after it.
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, k8k30, true, true, &sink, SklHdmiSink{}, kPipeC, &plan, extras) == OutputStatus::BadMode);
  CHECK(skl_output_plan(icl(), connector(kPortA, SklOutputKind::Dp), SklOutputKind::Dp, k8k30, true, true, &sink, SklHdmiSink{}, kPipeB, &plan, extras) ==
        OutputStatus::BadMode);
}

// A DPCD of 0x200 bytes; `fail_from` makes reads at and above an address fail.
class FakeDpcd final : public hardware::IDpcdAux {
 public:
  uint8_t mem[0x200] = {};
  uint32_t fail_from = 0xFFFFFFFFu;
  bool dpcd_read(uint32_t address, ByteView out) override {
    if (address >= fail_from || address + out.size() > sizeof(mem)) return false;
    out.copy_from(ConstByteView(mem + address, out.size()));
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (address + data.size() > sizeof(mem)) return false;
    ByteView(mem + address, data.size()).copy_from(data);
    return true;
  }
};

void test_read_extras() {
  FakeDpcd d;
  d.mem[0x090] = 0x01;
  d.mem[0x060] = 0x01, d.mem[0x061] = 0x11, d.mem[0x064] = 0x0B;   // DSC 1.1, 1, 2 and 4 slices
  d.mem[0x065] = 0x00, d.mem[0x069] = 0x01, d.mem[0x06A] = 0x02, d.mem[0x06B] = 0x02, d.mem[0x06C] = 8;
  SklPlanExtras e;
  skl_read_plan_extras(d, &e);
  CHECK(e.sink_fec && e.dsc.supported && e.dsc.rgb && e.dsc.slice_mask == kSlices124 && e.dsc.max_slice_width == 2560);
  CHECK(e.dsc.throughput_444_khz == 400000 && (e.dsc.bpc_mask & 1u) != 0);
  // FEC not capable; the DSC block unreadable (or reserved): both off.
  d.mem[0x090] = 0;
  d.fail_from = 0x060;
  skl_read_plan_extras(d, &e);
  CHECK(!e.sink_fec && !e.dsc.supported);
  d.fail_from = 0xFFFFFFFFu;
  d.mem[0x065] = 0x0F;   // a reserved line buffer depth
  skl_read_plan_extras(d, &e);
  CHECK(!e.dsc.supported);
  // Every single-bit flip of the capability bytes decodes without reading past the block.
  for (uint32_t byte = 0x060; byte < 0x070; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      d.mem[byte] = uint8_t(d.mem[byte] ^ (1u << bit));
      skl_read_plan_extras(d, &e);
      d.mem[byte] = uint8_t(d.mem[byte] ^ (1u << bit));
    }
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_source_rates();
  test_uncompressed();
  test_lspcon();
  test_dsc();
  test_dsc_edp();
  test_big_joiner();
  test_read_extras();
  if (g_failed == 0) printf("IntelDisplaySklOutputPlanTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
