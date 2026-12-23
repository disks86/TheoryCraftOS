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

// Haswell/Broadwell PSR (DisplayLegacy.md section 12.23) against a register model and a DisplayPort sink behind AUX A: the sink read
// (version, setup time, sync latency, the default latency), the setup-time table, the TP codes and workaround 0479, the availability
// rules (port A, a PSR sink, setup time inside the blank, no interlace, no audio), the SRD_CTL/SRD_DEBUG/DP_PSR_EN_CFG values on
// Haswell (ULT and not) and Broadwell, the enable order (sink twice, exit message packed big-endian, AUX control fields, masks, IMR,
// VSC DIP, chicken bits, SRD_CTL with bit 29 kept), forced exit, deactivate with the idle wait and its timeout, activate, disable,
// the link-training workaround, the error interrupt, the VBT PSR block.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyAux.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "FakeIntelDisplayLegacyVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPsr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbtTables.hpp"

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

// A 1920x1080@60 eDP mode (148.5 MHz, 45 lines of blank).
static DisplayMode panel_mode() {
  DisplayMode m;
  m.clock_khz = 148500;
  m.hdisplay = 1920; m.hsync_start = 2008; m.hsync_end = 2052; m.htotal = 2200;
  m.vdisplay = 1080; m.vsync_start = 1084; m.vsync_end = 1089; m.vtotal = 1125;
  return m;
}

static PsrRequest request(uint8_t setup_code = 0) {
  PsrRequest r;
  r.mode = panel_mode();
  r.sink.version = 1;
  r.sink.caps = static_cast<uint8_t>(setup_code << 1);
  r.sink.sync_latency = 2;
  r.settings.idle_frames = 0;
  r.settings.tp1_us = 500;
  r.settings.tp2_tp3_us = 100;
  return r;
}

static void test_values() {
  // Setup time codes (DP standard): 330 us down to 0 in 55 us steps; 7 reserved.
  CHECK(psr_setup_time_us(0x00).value() == 330 && psr_setup_time_us(0x02).value() == 275 && psr_setup_time_us(0x0C).value() == 0);
  CHECK(!psr_setup_time_us(0x0E).has_value() && psr_setup_time_us(0x0F - 0x0E).value() == 330);
  CHECK(psr_tp_code(0) == 3 && psr_tp_code(1) == 1 && psr_tp_code(100) == 1 && psr_tp_code(101) == 0 && psr_tp_code(500) == 0 &&
        psr_tp_code(501) == 2 && psr_tp_code(2500) == 2);

  const Chip hsw = make_chip(Platform::Haswell, Pch::LynxPointLp, true, false);
  PsrCheck why = PsrCheck::Ok;
  {  // Haswell, not ULT: idle 6 (sync latency 2 + 1 is less), max sleep 0x1F, TP1 500 us (0), TP2 100 us (1), sprite mask, no LPSP.
    const Optional<PsrPlan> p = plan_psr(hsw, request(), &why);
    CHECK(p.has_value() && why == PsrCheck::Ok);
    if (p) {
      CHECK(p->srd_ctl == (0x80000000u | (0x1Fu << 20) | (0u << 4) | (1u << 8) | 6u));
      CHECK(p->debug == ((1u << 25) | (1u << 26) | (1u << 28) | (1u << 21)) && p->sink_config == 0 && p->idle_frames == 6);
      // 330 us at 148.5 MHz with 2200-pixel lines: 22.275 -> 23 lines.
      CHECK(p->setup_lines == 23);
    }
  }
  {  // Haswell ULT with link standby, a sink with TPS3 and a long sync latency, VBT idle 9: LPSP masked, idle 13, TP3 select.
    PsrRequest r = request(6);
    r.haswell_ult = true;
    r.settings.link_standby = true;
    r.settings.idle_frames = 9;
    r.sink.sync_latency = 12;
    r.sink.tps3 = true;
    const Optional<PsrPlan> p = plan_psr(hsw, r, &why);
    CHECK(p.has_value() && p->idle_frames == 13 && (p->srd_ctl & 0xFu) == 13);
    CHECK(p && (p->srd_ctl & (1u << 27)) && (p->srd_ctl & (1u << 11)) && (p->debug & (1u << 27)) && p->sink_config == 0x02);
    CHECK(p && p->setup_lines == 0);
    r.sink.sync_latency = 15;
    CHECK(plan_psr(hsw, r)->idle_frames == 15);   // at most 15
  }
  {  // Broadwell: CRC enable, CRC verification in the sink, LPSP masked, no sprite mask; workaround 0479 when both times are 0.
    const Chip bdw = make_chip(Platform::Broadwell, Pch::LynxPointLp, true, true);
    PsrRequest r = request(2);
    r.settings.tp1_us = 0;
    r.settings.tp2_tp3_us = 0;
    const Optional<PsrPlan> p = plan_psr(bdw, r, &why);
    CHECK(p.has_value());
    if (p) {
      CHECK(p->srd_ctl == (0x80000000u | (0x1Fu << 20) | (3u << 4) | (1u << 8) | (1u << 10) | 6u));
      CHECK(p->debug == ((1u << 25) | (1u << 26) | (1u << 28) | (1u << 27)) && p->sink_config == 0x04);
    }
    r.settings.tp2_tp3_us = 2500;   // only TP1 is 0: kept
    CHECK(plan_psr(bdw, r)->srd_ctl == (0x80000000u | (0x1Fu << 20) | (3u << 4) | (2u << 8) | (1u << 10) | 6u));
  }
  // Refusals.
  CHECK(!plan_psr(make_chip(Platform::IvyBridge, Pch::CougarPoint, true), request(), &why) && why == PsrCheck::WrongPlatform);
  PsrRequest r = request();
  r.ddi_port = 1;
  CHECK(!plan_psr(hsw, r, &why) && why == PsrCheck::NotPortA);
  r = request();
  r.sink.version = 0;
  CHECK(!plan_psr(hsw, r, &why) && why == PsrCheck::NoSinkSupport);
  CHECK(!plan_psr(hsw, request(7), &why) && why == PsrCheck::BadSetupTime);
  r = request();
  r.mode.interlace = true;
  CHECK(!plan_psr(hsw, r, &why) && why == PsrCheck::Interlaced);
  r = request();
  r.audio = true;
  CHECK(!plan_psr(hsw, r, &why) && why == PsrCheck::Audio);
  r = request();
  r.mode.vtotal = 1100;   // 20 lines of blank: 19 usable, 23 needed
  CHECK(!plan_psr(hsw, r, &why) && why == PsrCheck::SetupTooLong);
  r.mode.vtotal = 1104;   // 24 lines of blank: 23 usable
  CHECK(plan_psr(hsw, r).has_value());
  CHECK(psr_check_name(PsrCheck::Audio)[0] == 'a');
}

struct PsrRig {
  Rig rig;
  FakeAuxSink sink;
  IntelDisplayLegacyAux aux;
  IntelDisplayLegacyPsr psr;
  uint32_t base;
  explicit PsrRig(Platform platform)
      : rig(platform, platform == Platform::Haswell ? Pch::LynxPointLp : Pch::LynxPointLp, true, true),
        sink(rig.mmio, 0x64010),
        aux(rig.io, 0, 24000, 450000),
        psr(rig.io, aux),
        base(platform == Platform::Haswell ? 0x64800u : 0x6F800u) {
    sink.set_dpcd(0x070, {0x01, 0x04});
    sink.set_dpcd(0x2009, {0x03});
  }
};

static void test_enable() {
  for (const Platform platform : {Platform::Haswell, Platform::Broadwell}) {
    PsrRig t(platform);
    const uint32_t ctl = t.base;
    CHECK(t.psr.exists());
    Dpcd::Capabilities caps;
    caps.tps3 = true;
    PsrSink sink;
    CHECK(read_psr_sink(t.aux, caps, &sink) && sink.version == 1 && sink.caps == 0x04 && sink.sync_latency == 3 && sink.tps3);
    PsrRequest r = request();
    r.sink = sink;
    r.settings.link_standby = true;
    const Optional<PsrPlan> plan = plan_psr(t.rig.chip, r);
    CHECK(plan.has_value());
    if (!plan) continue;
    t.rig.mmio.poke(ctl, psr::kCtlRestoreActiveContext);   // the hardware-owned bit
    t.rig.mmio.poke(0x64834, 0xFFFFFFFFu);                 // EDP_PSR_IMR all masked
    t.rig.mmio.poke(0x6F200, 0x00001000u);                 // the eDP transcoder's DIP control (AVI on)
    t.sink.clear_requests();
    t.rig.mmio.clear_log();
    CHECK(t.psr.enable(*plan, true) == DisplayStatus::Ok && t.psr.enabled() && t.psr.active());
    CHECK(t.psr.enable(*plan, true) == DisplayStatus::WrongState);
    // The sink: DP_PSR_EN_CFG without, then with the enable bit.
    const uint8_t cfg = static_cast<uint8_t>(0x02 | (platform == Platform::Broadwell ? 0x04 : 0));
    CHECK(t.sink.requests().size() == 2 && t.sink.requests()[0].address == 0x170 && t.sink.requests()[0].data == std::vector<uint8_t>{cfg} &&
          t.sink.requests()[1].data == std::vector<uint8_t>{static_cast<uint8_t>(cfg | 1)});
    const uint32_t fields = reg::kDpAuxChCtlTimeOutMask.mask() | reg::kDpAuxChCtlMessageSizeMask.mask() |
                            reg::kDpAuxChCtlPrecharge2USMask.mask() | reg::kDpAuxChCtlBitClock2XMask.mask();
    const uint32_t aux_ctl = t.aux.control_value(5, t.aux.divider(0)) & fields;
    CHECK(((aux_ctl >> 20) & 0x1F) == 5 && (aux_ctl & 0x7FF) == t.aux.divider(0) && (aux_ctl & 0x80000000u) == 0);
    const uint32_t enabled_ctl = psr::kCtlRestoreActiveContext | plan->srd_ctl;
    CHECK(t.rig.mmio.wrote_in_order({{ctl + 0x14, 0x80060000u}, {ctl + 0x18, 0x01000000u}, {ctl + 0x10, aux_ctl}, {ctl + 0x60, plan->debug},
                                     {0x64834, 0xFFFFFFFBu}, {0x6F200, 0x00001000u}, {0x6F320, 0x08020700u}, {0x6F340, 0},
                                     {0x6F200, 0x00101000u}, {ctl, enabled_ctl}}));
    CHECK((t.rig.mmio.peek(0x42080) & reg::kHswMaskVblToPipeInSrd) != 0);
    const uint32_t unmask = platform == Platform::Haswell ? (1u << 15) : 1u;
    CHECK((t.rig.mmio.peek(0x420B0) & unmask) && (t.rig.mmio.peek(0x420B4) & unmask) && (t.rig.mmio.peek(0x420B8) & unmask));

    // A front-buffer change: CURSURFLIVE of the pipe.
    t.rig.mmio.clear_log();
    CHECK(t.psr.force_exit(1) == DisplayStatus::Ok && t.rig.mmio.writes_to(0x710AC) == std::vector<uint64_t>{0});
    CHECK(t.psr.force_exit(5) == DisplayStatus::InvalidArgument);

    // State and residency.
    t.rig.mmio.poke(ctl + 0x40, 2u << 29);
    t.rig.mmio.poke(ctl + 0x44, 1234);
    CHECK(t.psr.state() == PsrState::SrdEnt && t.psr.residency() == 1234);
    t.rig.mmio.poke(ctl + 0x40, 7u << 29);
    CHECK(t.psr.state() == PsrState::Unknown);

    // Deactivate: the enable bit off, then the idle wait (a state that never leaves times out after 2 s).
    t.rig.mmio.poke(ctl + 0x40, 4u << 29);
    const uint64_t before = t.rig.time.total_delay_us();
    CHECK(t.psr.deactivate() == DisplayStatus::Timeout && !t.psr.active());
    CHECK(t.rig.time.total_delay_us() - before >= psr::kIdleTimeoutUs && (t.rig.mmio.peek(ctl) & psr::kCtlEnable) == 0);
    CHECK(t.psr.deactivate() == DisplayStatus::Ok);   // not active: nothing to do
    t.rig.mmio.poke(ctl + 0x40, 0);
    CHECK(t.psr.activate() == DisplayStatus::Ok && t.psr.active() && t.rig.mmio.peek(ctl) == enabled_ctl);
    CHECK(t.psr.deactivate() == DisplayStatus::Ok && t.rig.mmio.peek(ctl) == (enabled_ctl & ~psr::kCtlEnable));
    CHECK(t.psr.activate() == DisplayStatus::Ok);

    // The eDP link-training workaround: maximum sleep 0 during training, back afterwards.
    t.psr.before_link_training();
    CHECK((t.rig.mmio.peek(ctl) & psr::kCtlMaxSleepMask) == 0);
    t.psr.before_link_training();   // a second call keeps the saved value
    t.psr.after_transcoder_enable();
    CHECK(t.rig.mmio.peek(ctl) == enabled_ctl);

    // The error interrupt: acknowledged, PSR deactivated.
    t.rig.mmio.define(0x64838).write_one_to_clear(0xFFFFFFFFu);
    t.rig.mmio.poke(0x64838, psr::kIrqError | psr::kIrqPostExit | (1u << 8));
    CHECK(t.psr.take_interrupts() == (psr::kIrqError | psr::kIrqPostExit) && !t.psr.active());
    CHECK((t.rig.mmio.peek(ctl) & psr::kCtlEnable) == 0 && t.rig.mmio.peek(0x64838) == (1u << 8));
    CHECK(t.psr.take_interrupts() == 0);

    // Disable: DP_PSR_EN_CFG 0, the error interrupt masked; activate is refused afterwards.
    CHECK(t.psr.activate() == DisplayStatus::Ok);
    t.sink.clear_requests();
    CHECK(t.psr.disable() == DisplayStatus::Ok && !t.psr.enabled() && t.sink.dpcd(0x170) == 0);
    CHECK((t.rig.mmio.peek(0x64834) & psr::kIrqError) != 0);
    CHECK(t.psr.activate() == DisplayStatus::WrongState && t.psr.force_exit(0) == DisplayStatus::WrongState);
    CHECK(t.psr.disable() == DisplayStatus::Ok);
  }
}

static void test_failures() {
  {  // The sink does not take DP_PSR_EN_CFG: LinkFailed, nothing enabled in the source.
    PsrRig t(Platform::Haswell);
    t.sink.queue(FakeAuxSink::Fault::NativeNack, 8);
    PsrRequest r = request();
    const Optional<PsrPlan> plan = plan_psr(t.rig.chip, r);
    CHECK(plan.has_value());
    if (plan) {
      CHECK(t.psr.enable(*plan, false) == DisplayStatus::LinkFailed && !t.psr.enabled() && t.rig.mmio.peek(0x64800) == 0);
    }
  }
  {  // The sink's PSR block unreadable; the sync latency unreadable (default 8).
    PsrRig t(Platform::Broadwell);
    Dpcd::Capabilities caps;
    PsrSink sink;
    t.sink.queue(FakeAuxSink::Fault::NativeNack, 8);
    CHECK(!read_psr_sink(t.aux, caps, &sink) && sink.version == 0);
    CHECK(!read_psr_sink(t.aux, caps, nullptr));
  }
  {  // No PSR outside Haswell/Broadwell, and no AUX A.
    Rig ivb(Platform::IvyBridge, Pch::CougarPoint, true);
    IntelDisplayLegacyAux aux(ivb.io, 0, 125000, 400000);
    IntelDisplayLegacyPsr psr(ivb.io, aux);
    CHECK(!psr.exists() && psr.enable(PsrPlan{}, false) == DisplayStatus::WrongPlatform && psr.deactivate() == DisplayStatus::WrongPlatform);
    CHECK(psr.disable() == DisplayStatus::WrongPlatform && psr.take_interrupts() == 0 && psr.state() == PsrState::Unknown);
  }
}

static void test_vbt() {
  // Block 9: 16 entries of 6 bytes; panel 2 has full link, idle 5, TP1 5 (500 us), TP2/TP3 1 (100 us).
  VbtBlock lfp_options{40, {}};
  lfp_options.put8(0, 2);   // panel type 2
  VbtBlock psr_block{9, {}};
  psr_block.grow(100);
  psr_block.put8(2 * 6 + 0, 0x01);
  psr_block.put8(2 * 6 + 1, 0x35);   // idle 5, lines to wait 3
  psr_block.put16(2 * 6 + 2, 5);
  psr_block.put16(2 * 6 + 4, 1);
  const std::vector<uint8_t> image = build_vbt(180, {lfp_options, psr_block});
  Vbt vbt;
  CHECK(Vbt::open(ConstByteView(image.data(), image.size()), &vbt) == VbtStatus::Ok);
  VbtInfo info;
  CHECK(vbt.parse(make_chip(Platform::Haswell, Pch::LynxPointLp, true, true), ConstByteView(), &info) == VbtStatus::Ok);
  CHECK(info.panel.type == 2 && info.psr.present && info.psr.full_link && info.psr.idle_frames == 5 && info.psr.lines_to_wait == 3);
  CHECK(info.psr.tp1_wakeup_us == 500 && info.psr.tp2_tp3_wakeup_us == 100 && !info.psr.require_aux_to_wakeup);
  const PsrSettings s = psr_settings_from_vbt(info.psr);
  CHECK(s.link_standby && s.idle_frames == 5 && s.tp1_us == 500 && s.tp2_tp3_us == 100);
  // Without block 9: not present.
  const std::vector<uint8_t> none = build_vbt(180, {lfp_options});
  CHECK(Vbt::open(ConstByteView(none.data(), none.size()), &vbt) == VbtStatus::Ok);
  CHECK(vbt.parse(make_chip(Platform::Haswell, Pch::LynxPointLp, true, true), ConstByteView(), &info) == VbtStatus::Ok && !info.psr.present);
  // Every truncation of block 9 parses without reading past it.
  for (size_t cut = 0; cut < 100; cut += 7) {
    VbtBlock shorter{9, std::vector<uint8_t>(psr_block.data.begin(), psr_block.data.begin() + static_cast<long>(cut))};
    const std::vector<uint8_t> img = build_vbt(180, {lfp_options, shorter});
    if (Vbt::open(ConstByteView(img.data(), img.size()), &vbt) != VbtStatus::Ok) continue;
    CHECK(vbt.parse(make_chip(Platform::Haswell, Pch::LynxPointLp, true, true), ConstByteView(), &info) == VbtStatus::Ok);
  }
}

int main() {
  test_values();
  test_enable();
  test_failures();
  test_vbt();
  if (g_failed) {
    printf("IntelDisplayLegacyPsrTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyPsrTest: all passed\n");
  return 0;
}
