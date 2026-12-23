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

// The supervisor's stage work of the NvEvo unit (DisplayEvo.md 12.3) against a register model and a VBIOS double that records script runs
// and VPLL programming in one event log with the register writes: the three stages of a G94 dual-link TMDS mode set (OffInt1, OffInt2,
// VPLL, OnInt2 with the dual-link flag, RG divider, SOR clock, the G94 workaround, OnInt3, a release after each stage and after the work),
// a GF119 DP head (transfer unit and watermark from the trained link, flags written 0), the NV50 LVDS override, a G84 PIOR (RG divider 1,
// PIOR clock, the PIOR's script key), GM200 routing to find the output, a head with no OR (12.3.5), scripts the VBIOS lacks, failures of a
// script, the VPLL and the device (the stage is still released), and the H6 path: acknowledged in NvEvoIrq's fast routine, run from the
// pumped deferred routine through NvEvoSuperSink.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSuperStage.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

NvEvoDcbOutput dcb(uint8_t type, uint8_t or_mask, uint8_t link, uint8_t location = 0, uint8_t ext = 0) {
  NvEvoDcbOutput o;
  o.type = type;
  o.or_mask = or_mask;
  o.link = link;
  o.location = location;
  o.ext_encoder = ext;
  o.heads = 3;
  return o;
}

NvEvoResources resources(uint32_t heads, uint32_t dacs, uint32_t sors, uint32_t piors) {
  NvEvoResources r;
  r.head_mask = heads, r.dac_mask = dacs, r.sor_mask = sors, r.pior_mask = piors;
  return r;
}

struct Rig {
  EventLog log;
  RegisterModel bar{"bar0", 0x1000000, &log};
  FakeDriverTime time;
  nvevotest::FakeNvEvoBios bios;
  NvEvoChip c;
  NvEvoOutputs outputs;
  NvEvoSuperStage stage;
  Rig(uint32_t chipset, const NvEvoResources& r) : c(chip(chipset)), outputs(bar, time, c), stage(bar, c, r, outputs, bios) { bios.log_ = &log; }
};

// EVO1 head state (12.3.6): assembly at 0x610ae8 + h*0x540, armed +4; pixel clock (kHz) at 0x610ad0.
void evo1_head(RegisterModel& bar, uint32_t head, uint32_t khz) {
  const uint32_t b = 0x610ae8 + head * 0x540;
  bar.poke(b + 0x00, 40u << 16 | 191u);     // blank end
  bar.poke(b + 0x08, 1120u << 16 | 2111u);  // blank start
  bar.poke(b + 0x10, 1125u << 16 | 2200u);  // total
  bar.poke(b + 0x18, 4u << 16 | 43u);       // sync end
  bar.poke(0x610ad0 + head * 0x540, khz);
}

void g94_tmds_dual() {
  Rig rig(0x94, resources(0x3, 0x7, 0xf, 0x7));
  RegisterModel& bar = rig.bar;
  rig.bios.dcb_ = {dcb(dcb_type::kCrt, 1, 0), dcb(dcb_type::kTmds, 2, 3), dcb(dcb_type::kDp, 4, 1)};
  // SOR 1 drives head 0 with dual TMDS, armed and assembly (G94 SOR state at 0x610794 + i*8, armed +4).
  bar.poke(0x61079c, 0x00000501u);
  bar.poke(0x6107a0, 0x00000501u);
  evo1_head(bar, 0, 162000);
  // Stage 1: head 0 affected (stage-1 bit 0x20) with a clock change.
  bar.poke(0x610030, 0x20u | 0x200u);
  NvEvoSuperReport r;
  CHECK(rig.stage.run(1, &r) == NvEvoStatus::Ok && r.stage == 1 && r.heads.affected == 1 && r.scripts_run == 1);
  CHECK(rig.bios.calls_.size() == 1 && rig.bios.called("ied off1 out1 t0002 m0142 p5 f0 clk0 or1 link3 head0"));
  CHECK(rig.log.in_order({"ied off1 out1 t0002 m0142 p5 f0 clk0 or1 link3 head0", "bar0 w 0x610030 0x80000000"}));
  // Stage 2: OffInt2, the VPLL, then the attach of 2.2 in the order of 12.3.3.
  rig.log.clear();
  bar.clear_log();
  bar.poke(0x610030, 0x80u | 0x200u);
  CHECK(rig.stage.run(2, &r) == NvEvoStatus::Ok && r.stage == 2 && r.vplls == 1 && r.scripts_run == 2);
  CHECK(rig.log.in_order({"ied off2 out1 t0002 m0142 p5 f0 clk0 or1 link3 head0", "vpll head0 162000",
                          "ied on2 out1 t0002 m0142 p5 f1 clk162000 or1 link3 head0", "bar0 w 0x614200 0x0", "bar0 w 0x614b00 0x101",
                          "bar0 w 0xe840 0x80000000", "bar0 w 0x610030 0x80000000"}));
  CHECK(bar.writes().back().offset == 0x610030 && bar.writes().back().value == 0x80000000u);
  // Stage 3: OnInt3, then the stage 3 workaround (SOR 1 is not powered: no sequencer writes).
  rig.log.clear();
  bar.clear_log();
  bar.poke(0x610030, 0x80u);
  CHECK(rig.stage.run(4, &r) == NvEvoStatus::Ok && r.stage == 3 && r.vplls == 0);
  CHECK(rig.log.in_order({"ied on3 out1 t0002 m0142 p5 f1 clk162000 or1 link3 head0", "bar0 w 0x614b00 0x101", "bar0 w 0xe840 0x0",
                          "bar0 w 0x610030 0x80000000"}));
  CHECK(bar.writes().back().offset == 0x610030);
}

void gf119_dp() {
  Rig rig(0xd9, resources(0xf, 0xf, 0xff, 0));
  RegisterModel& bar = rig.bar;
  rig.bios.dcb_ = {dcb(dcb_type::kDp, 1, 1)};
  CHECK(rig.stage.set_dp_link(0, NvEvoDpLinkConfig{4, 0x0a, true}) == NvEvoStatus::Ok);
  CHECK(rig.stage.set_dp_link(32, NvEvoDpLinkConfig{4, 0x0a, true}) == NvEvoStatus::BadArgument);
  // SOR 0 assembled on head 1 with DP A; head 1's assembly state at 0x660300.
  bar.poke(0x660200, 0x00000802u);
  const uint32_t h = 0x660000 + 0x300;
  bar.poke(h + 0x404, 5u << 6);
  bar.poke(h + 0x414, 1125u << 16 | 2200u);
  bar.poke(h + 0x418, 4u << 16 | 43u);
  bar.poke(h + 0x41c, 40u << 16 | 191u);
  bar.poke(h + 0x420, 1120u << 16 | 2111u);
  bar.poke(h + 0x450, 148500000u);
  bar.poke(0x6101d4 + 0x800, 1u << 12);
  NvEvoSuperReport r;
  CHECK(rig.stage.run(2, &r) == NvEvoStatus::Ok && r.heads.affected == 0x2 && r.heads.clock_change == 0);
  CHECK(bar.peek(0x6101d4 + 0x800) == 0);   // the head's flags written 0 after use
  CHECK(rig.bios.called("ied on2 out0 t0006 m0241 p8 f0 clk148500 or0 link1 head1"));
  // 12.7.6 with bestTU 64 on GF119: h 490, v 1905, watermark 21.
  CHECK(bar.peek(0x616620 + 0x800) == 490 && bar.peek(0x616624 + 0x800) == 1905 && bar.peek(0x616610 + 0x800) == (0x08000000u | 21));
  CHECK(bar.writes_to(0x612a00).size() == 1 && bar.writes_to(0x612300).size() == 1);   // RG divider of head 1, SOR 0 clock
  CHECK(bar.writes().back().offset == 0x6101d0 && bar.writes().back().value == 0x80000000u);
  // Without a trained link the DP step is skipped.
  CHECK(rig.stage.set_dp_link(0, NvEvoDpLinkConfig{}) == NvEvoStatus::Ok);
  bar.clear_log();
  bar.poke(0x6101d4 + 0x800, 1u << 12);
  CHECK(rig.stage.run(2, &r) == NvEvoStatus::Ok && bar.writes_to(0x616610 + 0x800).empty());
}

void nv50_lvds() {
  Rig rig(0x50, resources(0x3, 0x7, 0x3, 0x7));
  RegisterModel& bar = rig.bar;
  rig.bios.dcb_ = {dcb(dcb_type::kLvds, 1, 3)};
  rig.bios.has_panel_ = true;
  rig.bios.panel_.dual_link = true;
  rig.bios.panel_.bpc8 = true;
  bar.poke(0x610b70, 0x00000002u);   // SOR 0, LVDS, head 1 (assembly)
  evo1_head(bar, 1, 108000);
  bar.poke(0x610030, 0x80u << 1);
  NvEvoSuperReport r;
  CHECK(rig.stage.run(2, &r) == NvEvoStatus::Ok);
  CHECK(rig.bios.called("ied on2 out0 t0003 m0241 p0 f3 clk108000 or0 link3 head1"));   // dual link and 24-bit from the panel data
  CHECK(bar.peek(0x614300) == 0x101);
  // Without panel data: single link, 18 bits.
  rig.bios.has_panel_ = false;
  bar.poke(0x610030, 0x80u << 1);
  CHECK(rig.stage.run(2, &r) == NvEvoStatus::Ok && rig.bios.called("ied on2 out0 t0003 m0241 p0 f0 clk108000 or0 link1 head1"));
  CHECK(bar.peek(0x614300) == 0);
  bar.poke(0x610030, 0x80u << 1);
  CHECK(rig.stage.run(4, &r) == NvEvoStatus::Ok && rig.bios.called("ied on3 out0 t0003 m0241 p0 f0 clk108000 or0 link1 head1"));
}

void g84_pior() {
  Rig rig(0x84, resources(0x3, 0x7, 0x3, 0x7));
  RegisterModel& bar = rig.bar;
  rig.bios.dcb_ = {dcb(dcb_type::kCrt, 1, 0), dcb(dcb_type::kTmds, 1, 0, 1, 0x01)};
  bar.poke(0x610b80, 0x00000002u);   // PIOR 0, external TMDS, head 1
  evo1_head(bar, 1, 2 * 65000);
  bar.poke(0x610030, 0x80u << 1 | 0x200u << 1);
  NvEvoSuperReport r;
  CHECK(rig.stage.run(2, &r) == NvEvoStatus::Ok && r.vplls == 1);
  CHECK(rig.bios.called("vpll head1 130000"));
  CHECK(rig.bios.called("ied on2 out1 t0112 m0201 p0 f0 clk130000 or0 link0 head1"));
  CHECK(bar.peek(0x614a00) == 1 && bar.peek(0x614380) == 1);   // RG divider 1, PIOR clock
  CHECK(rig.log.in_order({"bar0 w 0x614a00 0x1", "bar0 w 0x614380 0x1"}));
}

void gm200_routing() {
  Rig rig(0x124, resources(0xf, 0, 0xf, 0));
  RegisterModel& bar = rig.bar;
  rig.bios.dcb_ = {dcb(dcb_type::kTmds, 1, 1), dcb(dcb_type::kTmds, 2, 1)};
  bar.poke(0x640200 + 3 * 0x20, 0x00000101u);   // SOR 3 armed on head 0, TMDS A
  bar.poke(0x612408, 0x04u);                     // pad 1, sublink A: SOR 3
  NvEvoHeadOr o;
  CHECK(rig.stage.head_or(0, true, o) == NvEvoStatus::Ok && o.found && o.type == NvEvoOrType::Sor && o.index == 3 && o.has_output && o.dcb_index == 1);
  bar.poke(0x612408, 0);
  CHECK(rig.stage.head_or(0, true, o) == NvEvoStatus::Ok && o.found && !o.has_output);
  bar.poke(0x6101d4, 1u << 12);
  NvEvoSuperReport r;
  CHECK(rig.stage.run(1, &r) == NvEvoStatus::Ok && r.ors_without_output == 1 && rig.bios.calls_.empty());
  CHECK(rig.stage.head_or(4, true, o) == NvEvoStatus::BadArgument);
}

void nothing_attached_and_failures() {
  Rig rig(0x94, resources(0x3, 0x7, 0xf, 0x7));
  RegisterModel& bar = rig.bar;
  rig.bios.dcb_ = {dcb(dcb_type::kTmds, 2, 1)};
  // 12.3.5: head 1 affected but no OR anywhere: nothing but the release.
  bar.poke(0x610030, 0x80u << 1);
  NvEvoSuperReport r;
  CHECK(rig.stage.run(2, &r) == NvEvoStatus::Ok && r.heads_without_or == 0x2 && rig.bios.calls_.empty());
  CHECK(bar.writes().size() == 1 && bar.writes()[0].offset == 0x610030);
  // A script the VBIOS does not have: counted, the stage goes on.
  bar.poke(0x6107a0, 0x00000101u);   // SOR 1 armed on head 0, TMDS A
  bar.poke(0x61079c, 0x00000101u);
  evo1_head(bar, 0, 74250);
  rig.bios.ied_status_ = NvEvoStatus::NotFound;
  bar.poke(0x610030, 0x20u);
  CHECK(rig.stage.run(1, &r) == NvEvoStatus::Ok && r.scripts_missing == 1 && r.scripts_run == 0);
  // A failing script: reported, but the rest of 2.2 runs and the stage is released.
  rig.bios.ied_status_ = NvEvoStatus::BusError;
  bar.clear_log();
  bar.poke(0x610030, 0x80u);
  bar.poke(0x614b00, 0x00010000u);   // a DP clock mode: no G94 workaround
  CHECK(rig.stage.run(2, &r) == NvEvoStatus::BusError && r.first_error == NvEvoStatus::BusError);
  CHECK(bar.writes_to(0x614200).size() == 1 && bar.writes_to(0x614b00).size() == 1 && bar.writes().back().offset == 0x610030);
  // VPLL failure.
  rig.bios.ied_status_ = NvEvoStatus::Ok;
  rig.bios.vpll_status_ = NvEvoStatus::BadArgument;
  bar.clear_log();
  bar.poke(0x610030, 0x80u | 0x200u);
  CHECK(rig.stage.run(2, &r) == NvEvoStatus::BadArgument && r.vplls == 0 && bar.writes().back().offset == 0x610030);
  // A head whose new clock is 0 (switched off): no VPLL.
  rig.bios.vpll_status_ = NvEvoStatus::Ok;
  bar.poke(0x610ad0, 0);
  bar.poke(0x610030, 0x200u);
  CHECK(rig.stage.run(2, &r) == NvEvoStatus::Ok && r.vplls == 0);
  // No stage named: nothing done, nothing released.
  bar.clear_log();
  CHECK(rig.stage.run(0, &r) == NvEvoStatus::BadArgument && bar.writes().empty());
  // Dead device.
  bar.set_dead(true);
  CHECK(rig.stage.run(1, &r) == NvEvoStatus::DeviceLost);
}

void depth_bits() {
  CHECK(nv_evo_depth_bits(NvEvoFamily::Evo1, 2) == 18 && nv_evo_depth_bits(NvEvoFamily::Evo1, 5) == 24 && nv_evo_depth_bits(NvEvoFamily::Evo1, 6) == 30);
  CHECK(nv_evo_depth_bits(NvEvoFamily::Evo2, 0) == 24 && nv_evo_depth_bits(NvEvoFamily::Evo2, 1) == 16 && nv_evo_depth_bits(NvEvoFamily::Evo2, 9) == 24);
  CHECK(nv_evo_depth_bits(NvEvoFamily::NvDisplay, 1) == 18 && nv_evo_depth_bits(NvEvoFamily::NvDisplay, 4) == 24 &&
        nv_evo_depth_bits(NvEvoFamily::NvDisplay, 5) == 30);
}

// H6: the interrupt bit is acknowledged in the fast routine; the stage work and the release happen in the deferred routine.
struct NextSink final : INvEvoEventSink {
  void on_display_events(const NvEvoEvents& e) override { supervisor_bits.push_back(e.supervisor); }
  std::vector<uint8_t> supervisor_bits;
};

void deferred_path() {
  Rig rig(0xd9, resources(0xf, 0xf, 0xff, 0));
  RegisterModel& bar = rig.bar;
  bar.define(0x6100ac).write_one_to_clear();
  bar.define(0x610088).on_read([&bar](uint64_t) -> uint64_t { return (bar.peek(0x6100ac) & 7) ? 1u << 20 : 0u; });
  rig.bios.dcb_ = {dcb(dcb_type::kTmds, 1, 1)};
  bar.poke(0x660200, 0x00000101u);   // SOR 0 assembled on head 0, TMDS A
  bar.poke(0x660000 + 0x450, 74250000u);
  NextSink next;
  NvEvoSuperSink sink(rig.stage, &next);
  NvEvoIrq irq(bar, rig.c, NvEvoInterruptContext{0xf, false}, nullptr, nullptr, sink);
  CHECK(!irq.start("nvevo"));   // no thread under KernelStubs: pumped
  bar.poke(0x6100ac, 0x4);       // stage 3 pending
  bar.poke(0x6101d4, 1u << 12);
  CHECK(irq.fast(0x04000000u));
  CHECK(bar.peek(0x6100ac) == 0);                // acknowledged in the fast routine
  CHECK(bar.writes_to(0x6101d0).empty());        // but not released there
  CHECK(rig.bios.calls_.empty() && sink.runs() == 0);
  CHECK(irq.pump());
  CHECK(sink.runs() == 1 && sink.last_status() == NvEvoStatus::Ok && sink.last_report().stage == 3);
  CHECK(rig.bios.called("ied on3 out0 t0002 m0141 p1 f0 clk74250 or0 link1 head0"));
  CHECK(bar.writes_to(0x6101d0) == std::vector<uint64_t>{0x80000000u});
  CHECK(next.supervisor_bits.size() == 1 && next.supervisor_bits[0] == 4);
  irq.stop();
}

}  // namespace

int main() {
  g94_tmds_dual();
  gf119_dp();
  nv50_lvds();
  g84_pior();
  gm200_routing();
  nothing_attached_and_failures();
  depth_bits();
  deferred_path();
  if (g_failed) {
    printf("NvEvoSuperStageTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoSuperStageTest: all passed\n");
  return 0;
}
