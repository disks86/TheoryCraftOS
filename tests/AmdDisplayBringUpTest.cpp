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

// The bring-up of DisplayCore.md section 7: the DCE path of 7.1 (Carrizo, Polaris, Tahiti) and the whole DCN sequence of 7.2 (Navi 10,
// Renoir with and without the S0i3 marker, Navi 21, Rembrandt, Navi 31) against register models and a recording VBIOS: the VBIOS calls in
// order, what each step leaves in the registers, the hooks of the steps other units own, and the failures that stop the sequence.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "FakeAmdDisplayVbios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayBringUp.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;
using amd_display_test::FakeAmdDisplayVbios;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }
AmdDisplayIdentity navi10() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Nv), 1, 0x731F); }
AmdDisplayIdentity renoir() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Rv), 0x91, 0x1636); }
AmdDisplayIdentity carrizo() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Cz), 0, 0x9874); }

struct Rig {
  RegisterModel mmio{"dc", 0x1000000};
  FakeDriverTime time;
  AmdDisplayIdentity identity;
  AmdDisplayRegisterMap map;
  FakeAmdDisplayVbios vbios;
  std::map<uint64_t, std::vector<std::pair<Fd, Fd>>> mirrors;
  explicit Rig(AmdDisplayIdentity id) : identity(id), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)) {
    // The hardware's answers: locks acknowledged, blank states and clocks follow their controls, MPCCs idle, no HUBP request
    // outstanding, power domains report what was asked.
    for (uint32_t i = 0; i < 6; ++i) {
      mirror(Fd::OtgMasterUpdateLock_OtgMasterUpdateLock, Fd::OtgMasterUpdateLock_UpdateLockStatus, i);
      mirror(Fd::OtgBlankControl_OtgBlankDataEn, Fd::OtgBlankControl_OtgCurrentBlankState, i);
      mirror(Fd::CrtcBlankControl_CrtcBlankDataEn, Fd::CrtcBlankControl_CrtcCurrentBlankState, i);
      if (has(Fd::MpccStatus_MpccIdle, i)) set(Fd::MpccStatus_MpccIdle, 1, i);
      if (has(Fd::MpccStatus_MpccDisabled, i)) set(Fd::MpccStatus_MpccDisabled, 1, i);
      if (has(Fd::DchubpCntl_HubpNoOutstandingReq, i)) set(Fd::DchubpCntl_HubpNoOutstandingReq, 1, i);
    }
    const Fd gate = map.has_field(Fd::DomainPgConfig_DomainNPowerGate) ? Fd::DomainPgConfig_DomainNPowerGate : Fd::DomainPgConfig_DomainPowerGate;
    const Fd pg = map.has_field(Fd::DomainPgStatus_DomainNPgfsmPwrStatus) ? Fd::DomainPgStatus_DomainNPgfsmPwrStatus
                                                                         : Fd::DomainPgStatus_DomainPgfsmPwrStatus;
    for (uint32_t d = 0; d < 32 && map.has_field(gate); ++d) {
      uint64_t config = 0, status = 0;
      if (!map.offset(R::DomainPgConfig, d, &config) || !map.offset(R::DomainPgStatus, d, &status)) continue;
      const uint32_t bit = mask(gate), off = place(pg, 2);
      mmio.define(config).on_write([this, status, bit, off](uint64_t v) { mmio.poke(status, (v & bit) != 0 ? off : 0); });
    }
    for (auto& entry : mirrors) {
      const uint64_t offset = entry.first;
      mmio.define(offset).on_write([this, offset](uint64_t v) {
        for (const auto& [from, to] : mirrors[offset]) {
          mmio.poke_bits(offset, map.field(to).place(map.field(from).take(uint32_t(v))), map.field(to).mask());
        }
      });
    }
    // The DCHUB global timer runs (7.2 step 4 needs it).
    if (has(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerEnable)) set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerEnable, 1);
  }
  void mirror(Fd from, Fd to, uint32_t instance) {
    if (has(from, instance) && has(to, instance)) mirrors[at(from, instance)].push_back({from, to});
  }
  bool has(Fd f, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.has_field(f) && map.offset(kAmdDisplayFieldRegister[uint32_t(f)], instance, &offset);
  }
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  uint32_t mask(Fd f) const { return map.field(f).mask(); }
  uint32_t place(Fd f, uint32_t v) const { return map.field(f).place(v); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return map.field(f).take(uint32_t(mmio.peek(at(f, instance)))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) { mmio.poke_bits(at(f, instance), place(f, v), mask(f)); }
};

struct Hooks final : IAmdDisplayBringUpHooks {
  std::vector<std::string> steps;
  std::string fail;
  S step(const char* name) {
    steps.push_back(name);
    return fail == name ? S::Failed : S::Ok;
  }
  S read_clocks() override { return step("clocks"); }
  S init_audio() override { return step("audio"); }
  S send_watermark_ranges() override { return step("watermarks"); }
  S init_mall() override { return step("mall"); }
};

std::vector<std::string> gating_calls(uint32_t pipes) {
  std::vector<std::string> calls = {"gate 1 init"};
  for (uint32_t p = 0; p < pipes; ++p) calls.push_back("gate " + std::to_string(p + 1) + " disable");
  return calls;
}

void test_dce_carrizo() {
  Rig rig(carrizo());
  const uint32_t pipes = rig.map.instance_count(R::CrtcControl);
  CHECK(pipes >= 2);
  for (uint32_t p = 0; p < pipes; ++p) rig.set(Fd::CrtcMasterUpdateMode_MasterUpdateMode, 2, p);   // what the command table leaves
  rig.set(Fd::DVgaControl_DNVgaModeEnable, 1, 1);
  rig.set(Fd::DVgaControl_DNVgaTimingSelect, 1, 1);
  rig.set(Fd::CrtcControl_CrtcCurrentMasterEnState, 1, 0);   // CRTC 0 runs, the others do not
  AmdDisplayDceInit dce(rig.map, rig.time, rig.identity, rig.vbios);
  Hooks hooks;
  AmdDisplayDceInitOptions options;
  AmdDisplayDceInitReport report;
  CHECK(dce.init(options, hooks, &report) == S::BadArgument && rig.vbios.calls.empty());   // no firmware information table
  options.crystal_khz = 48'000;
  options.dispclk_khz = 600'000;
  AmdVbiosTransmitter phys[2];
  phys[1].transmitter = 1;
  phys[1].dig = 1;
  options.transmitters = ArrayView<const AmdVbiosTransmitter>(phys, 2);
  rig.vbios.dce_clock_answer_khz = 599'000;
  const S status = dce.init(options, hooks, &report);
  CHECK(status == S::Ok);
  if (status != S::Ok) printf("  dce init returned %u\n", unsigned(status));
  std::vector<std::string> wanted = gating_calls(pipes);
  wanted.push_back("phy 0 init");
  wanted.push_back("phy 1 init");
  wanted.push_back("dce dispclk 600000");
  CHECK(rig.vbios.calls == wanted);
  CHECK(report.pipes == pipes && report.blanked_crtcs == 1 && report.dispclk_khz == 599'000);
  CHECK(hooks.steps == std::vector<std::string>({"audio"}));
  for (uint32_t p = 0; p < pipes; ++p) CHECK(rig.get(Fd::CrtcMasterUpdateMode_MasterUpdateMode, p) == 0 && rig.get(Fd::CrtcBlankControl_CrtcBlankDataEn, p) == 1);
  CHECK(rig.get(Fd::CrtcDoubleBufferControl_CrtcBlankDataDoubleBufferEn, 1) == 1);
  CHECK(rig.get(Fd::DVgaControl_DNVgaModeEnable, 1) == 0 && rig.get(Fd::DVgaControl_DNVgaTimingSelect, 1) == 0);
  // DCE 11.0: the pre-fetch unit, SRAM shut-down off, the underlay clock on.
  if (rig.has(Fd::UnpDvmmPteControl_DvmmPteBufferMode0)) {
    CHECK(rig.get(Fd::UnpDvmmPteControl_DvmmUseSinglePte) == 0 && rig.get(Fd::UnpDvmmPteControl_DvmmPteBufferMode0) == 1 &&
          rig.get(Fd::UnpDvmmPteControl_DvmmPteBufferMode1) == 1);
    CHECK(rig.get(Fd::DvmmPteReq_MaxPtereqToIssue) == 255 && rig.get(Fd::DvmmPteReq_HflipPtereqPerChunkInt) == 4 &&
          rig.get(Fd::DvmmPteReq_HflipPtereqPerChunkMultiplier) == 4);
  } else {
    printf("note: no pre-fetch unit in the DCE 11.0 table\n");
  }
  if (rig.has(Fd::DcMemGlobalPwrReqCntl_DcMemGlobalPwrReqDis)) CHECK(rig.get(Fd::DcMemGlobalPwrReqCntl_DcMemGlobalPwrReqDis) == 1);
  if (rig.has(Fd::DcfevClockControl_DcfevClockEnable)) CHECK(rig.get(Fd::DcfevClockControl_DcfevClockEnable) == 1);

  // DVMM_PTE_REQ already at 4/4: left alone.
  if (rig.has(Fd::DvmmPteReq_MaxPtereqToIssue)) {
    Rig again(carrizo());
    again.set(Fd::DvmmPteReq_HflipPtereqPerChunkInt, 4);
    again.set(Fd::DvmmPteReq_HflipPtereqPerChunkMultiplier, 4);
    AmdDisplayDceInit d2(again.map, again.time, again.identity, again.vbios);
    CHECK(d2.init_pipe(0) == S::Ok && again.mmio.writes_to(again.at(R::DvmmPteReq)).empty());
  }
  // A failing table stops the sequence where it fails.
  Rig bad(carrizo());
  bad.vbios.fail_on = "gate 2";
  AmdDisplayDceInit d3(bad.map, bad.time, bad.identity, bad.vbios);
  CHECK(d3.init(options, hooks, &report) == S::Failed && bad.vbios.calls.back() == "gate 2 disable" &&
        bad.vbios.index_of("phy 0 init") == SIZE_MAX);
  // A running CRTC that never shows the blank: Timeout after 100000 polls of 1 us.
  Rig stuck(carrizo());
  stuck.set(Fd::CrtcControl_CrtcCurrentMasterEnState, 1, 1);
  stuck.mmio.define(stuck.at(R::CrtcBlankControl, 1)).on_write([](uint64_t) {}).read_only(stuck.mask(Fd::CrtcBlankControl_CrtcCurrentBlankState));
  AmdDisplayDceInit d4(stuck.map, stuck.time, stuck.identity, stuck.vbios);
  bool blanked = true;
  CHECK(d4.disable_vga_and_blank(1, &blanked) == S::Timeout && !blanked && stuck.time.total_delay_us() >= 100'000);
  // A DMCU-less hook failure (audio) stops before DISPCLK.
  Rig audio(carrizo());
  Hooks failing;
  failing.fail = "audio";
  AmdDisplayDceInit d5(audio.map, audio.time, audio.identity, audio.vbios);
  CHECK(d5.init(options, failing, &report) == S::Failed && audio.vbios.index_of("dce dispclk 600000") == SIZE_MAX);
  // DCN is the other path.
  Rig dcn(navi10());
  AmdDisplayDceInit d6(dcn.map, dcn.time, dcn.identity, dcn.vbios);
  CHECK(d6.init(options, hooks, &report) == S::NotSupported);
}

void test_dce_polaris_and_tahiti() {
  // Polaris (DCE 11.2): pre-fetch unit but no underlay clock step; Tahiti (DCE 6.0): neither.
  AmdDisplayDceInitOptions options;
  options.crystal_khz = 27'000;
  for (AmdDisplayVersion v : {AmdDisplayVersion::Dce112, AmdDisplayVersion::Dce60}) {
    AmdDisplayIdentity id = carrizo();
    id.version = v;
    Rig rig(id);
    AmdDisplayDceInit dce(rig.map, rig.time, rig.identity, rig.vbios);
    Hooks hooks;
    AmdDisplayDceInitReport report;
    const S status = dce.init(options, hooks, &report);
    CHECK(status == S::Ok);
    if (status != S::Ok) printf("  dce init %u returned %u\n", unsigned(v), unsigned(status));
    CHECK(rig.vbios.calls == gating_calls(report.pipes));
    if (rig.has(Fd::DcfevClockControl_DcfevClockEnable)) CHECK(rig.get(Fd::DcfevClockControl_DcfevClockEnable) == 0);
    if (v == AmdDisplayVersion::Dce60) CHECK(!rig.has(Fd::DvmmPteReq_MaxPtereqToIssue) || rig.mmio.writes_to(rig.at(R::DvmmPteReq)).empty());
  }
}

AmdDisplayBringUpOptions dcn_options(AmdVbiosTransmitter* phys, uint32_t count) {
  AmdDisplayBringUpOptions o;
  o.init.dccg_reference_khz = 100'000;
  o.transmitters = ArrayView<const AmdVbiosTransmitter>(phys, count);
  o.hpd_pins = 0x3;
  return o;
}

void test_dcn20() {
  Rig rig(navi10());
  rig.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerRefdiv, 2);
  rig.set(Fd::DVgaControl_DNVgaModeEnable, 1, 1);
  // DIG 0 lit by the firmware as DP SST from stream encoder 0; DIG 1 off.
  rig.set(Fd::DigBeEnCntl_DigEnable, 1, 0);
  rig.set(Fd::DigBeCntl_DigMode, 0, 0);
  rig.set(Fd::DigBeCntl_DigFeSourceSelect, 1, 0);
  rig.set(Fd::DpVidStreamCntl_DpVidStreamEnable, 1, 0);
  rig.mmio.poke(rig.at(R::DioMemPwrCtrl), 0x12);
  AmdVbiosTransmitter phys[2];
  phys[1].transmitter = 1;
  phys[1].dig = 1;
  AmdDisplayBringUpOptions o = dcn_options(phys, 2);
  AmdDisplayBringUp up(rig.map, rig.time, rig.identity, rig.vbios);
  Hooks hooks;
  AmdDisplayBringUpReport report;
  const S status = up.bring_up(o, hooks, &report);
  CHECK(status == S::Ok);
  if (status != S::Ok) printf("  dcn20 bring-up returned %u\n", unsigned(status));
  CHECK(hooks.steps == std::vector<std::string>({"clocks", "audio", "watermarks"}));
  const uint32_t pipes = rig.map.instance_count(R::OtgControl);
  std::vector<std::string> wanted = gating_calls(pipes);
  wanted.push_back("phy 0 init");
  wanted.push_back("phy 1 init");
  CHECK(rig.vbios.calls == wanted);
  CHECK(report.vga_released && report.golden_init && report.enabled_digs == 1 && report.blanked_streams == 1 && report.fec_digs == 0);
  CHECK(report.init.dchub_reference_khz == 50'000);
  CHECK(rig.get(Fd::DpVidStreamCntl_DpVidStreamEnable, 0) == 0 && rig.get(Fd::DVgaControl_DNVgaModeEnable, 1) == 0);
  // Step 1: the DCN 2.0 timer dividers (100 MHz reference); step 12 is DCN 3.0+ only; step 13 and 15.
  CHECK(rig.mmio.peek(rig.at(R::MicrosecondTimeBaseDiv)) != 0);
  CHECK(rig.mmio.peek(rig.at(R::DioMemPwrCtrl)) == 0x12);
  CHECK(rig.get(Fd::DcfclkCntl_DcfclkGateDis) == 0);
  // VGA was left alone in accelerated mode.
  Rig accel(navi10());
  accel.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerRefdiv, 2);
  accel.set(Fd::DVgaControl_DNVgaModeEnable, 1, 1);
  accel.vbios.accelerated = true;
  AmdDisplayBringUp up2(accel.map, accel.time, accel.identity, accel.vbios);
  CHECK(up2.bring_up(o, hooks, &report) == S::Ok && !report.vga_released && accel.get(Fd::DVgaControl_DNVgaModeEnable, 1) == 1);
  // Stutter disabled: the golden init's self-refresh is forced off again.
  Rig stutter(navi10());
  stutter.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerRefdiv, 2);
  AmdDisplayBringUp up3(stutter.map, stutter.time, stutter.identity, stutter.vbios);
  CHECK(up3.golden_init(true) == S::Ok && stutter.get(Fd::DchubbubArbDramStateCntl_DchubbubArbAllowSelfRefreshForceEnable) == 1);
  // Failures stop the sequence: the golden init table, the watermark hook (no interrupts after it).
  Rig bad(navi10());
  bad.vbios.fail_on = "gate 1 init";
  AmdDisplayBringUp up4(bad.map, bad.time, bad.identity, bad.vbios);
  Hooks h4;
  CHECK(up4.bring_up(o, h4, &report) == S::Failed && h4.steps == std::vector<std::string>({"clocks"}));
  Rig bad2(navi10());
  bad2.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerRefdiv, 2);
  AmdDisplayBringUp up5(bad2.map, bad2.time, bad2.identity, bad2.vbios);
  Hooks h5;
  h5.fail = "watermarks";
  const size_t before = bad2.mmio.writes().size();
  CHECK(up5.bring_up(o, h5, &report) == S::Failed && bad2.mmio.writes().size() > before);
  // Arguments: an HPD mask past the six pins; a DIG past the table.
  CHECK(up.enable_interrupts(1u << 6, false) == S::BadArgument);
  AmdVbiosTransmitter far;
  far.dig = 9;
  CHECK(up.init_link_encoders(ArrayView<const AmdVbiosTransmitter>(&far, 1), &report) == S::BadArgument);
  // DCE is the other path.
  Rig dce(carrizo());
  AmdDisplayBringUp up6(dce.map, dce.time, dce.identity, dce.vbios);
  CHECK(up6.bring_up(o, hooks, &report) == S::NotSupported);
}

void test_dcn21_s0i3() {
  // Renoir: the golden init runs only when the S0i3 marker is in MICROSECOND_TIME_BASE_DIV (section 16), and the marker survives.
  AmdVbiosTransmitter phys[1];
  AmdDisplayBringUpOptions o = dcn_options(phys, 1);
  o.init.dccg_reference_khz = 48'000;
  {
    Rig rig(renoir());
    rig.mmio.poke(rig.at(R::MicrosecondTimeBaseDiv), 0x00120464);
    AmdDisplayBringUp up(rig.map, rig.time, rig.identity, rig.vbios);
    Hooks hooks;
    AmdDisplayBringUpReport report;
    const S status = up.bring_up(o, hooks, &report);
    CHECK(status == S::Ok);
    if (status != S::Ok) printf("  dcn21 bring-up returned %u\n", unsigned(status));
    CHECK(report.golden_init && rig.vbios.index_of("gate 1 init") == 0 && rig.mmio.peek(rig.at(R::MicrosecondTimeBaseDiv)) == 0x00120464);
  }
  {
    Rig rig(renoir());
    AmdDisplayBringUp up(rig.map, rig.time, rig.identity, rig.vbios);
    Hooks hooks;
    AmdDisplayBringUpReport report;
    CHECK(up.bring_up(o, hooks, &report) == S::Ok && !report.golden_init && rig.vbios.index_of("gate 1 init") == SIZE_MAX);
    CHECK(rig.mmio.peek(rig.at(R::MicrosecondTimeBaseDiv)) == 0x00120230);
  }
}

void test_dcn30_31_32() {
  AmdVbiosTransmitter phys[1];
  AmdDisplayBringUpOptions o = dcn_options(phys, 1);
  o.dmub_optimized_init = true;
  {
    // Navi 21: DMUB did the optimised init (no golden init); the DIO memories are powered down; the arbiter is set up.
    Rig rig(ip(3, 0, 0));
    rig.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerRefdiv, 2);
    rig.mmio.poke(rig.at(R::DioMemPwrCtrl), 0xFFFF);
    AmdDisplayBringUp up(rig.map, rig.time, rig.identity, rig.vbios);
    Hooks hooks;
    AmdDisplayBringUpReport report;
    const S status = up.bring_up(o, hooks, &report);
    CHECK(status == S::Ok);
    if (status != S::Ok) printf("  dcn30 bring-up returned %u\n", unsigned(status));
    CHECK(!report.golden_init && rig.vbios.calls == std::vector<std::string>({"phy 0 init"}));
    CHECK(rig.mmio.peek(rig.at(R::DioMemPwrCtrl)) == 0);
    CHECK(hooks.steps == std::vector<std::string>({"clocks", "audio", "watermarks"}));
    // DCN 3.0 has no DMCUB outbox interrupt source (section 14): asking for it is refused, not faked.
    CHECK(up.enable_interrupts(0, true) == S::NotSupported);
  }
  o.dmub_outbox = true;
  {
    // Rembrandt: the DCCG init (SYMCLK32 to the reference, DPSTREAMCLK off).
    Rig rig(ip(3, 1, 2));
    rig.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerRefdiv, 2);
    AmdDisplayBringUp up(rig.map, rig.time, rig.identity, rig.vbios);
    bool marker = true;
    CHECK(up.init_dccg(&marker) == S::Ok && !marker);
    CHECK(rig.mmio.write_count() > 0);
    Hooks hooks;
    AmdDisplayBringUpReport report;
    const S status = up.bring_up(o, hooks, &report);
    CHECK(status == S::Ok);
    if (status != S::Ok) printf("  dcn31 bring-up returned %u\n", unsigned(status));
    CHECK(rig.get(Fd::DmcubInterruptEnable_DmcubOutbox1ReadyIntEn) == 1);
  }
  {
    // Navi 31: the MALL/SubVP/FAMS hook in step 13's slot, before the watermark ranges.
    Rig rig(ip(3, 2, 0));
    rig.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerRefdiv, 2);
    AmdDisplayBringUp up(rig.map, rig.time, rig.identity, rig.vbios);
    Hooks hooks;
    AmdDisplayBringUpReport report;
    const S status = up.bring_up(o, hooks, &report);
    CHECK(status == S::Ok);
    if (status != S::Ok) printf("  dcn32 bring-up returned %u\n", unsigned(status));
    CHECK(hooks.steps == std::vector<std::string>({"clocks", "audio", "mall", "watermarks"}));
  }
}

}  // namespace

int main() {
  test_dce_carrizo();
  test_dce_polaris_and_tahiti();
  test_dcn20();
  test_dcn21_s0i3();
  test_dcn30_31_32();
  if (g_failed == 0) printf("AmdDisplayBringUpTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
