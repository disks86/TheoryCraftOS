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

// DCHUBBUB (reference clock check, watermark sets, arbiter, DET and compressed buffer resizing, reserved space, self-refresh force:
// DisplayCore.md 7.2 step 4, 9.4, 11.6, 15.4) and the register part of the DCN bring-up (7.2 steps 2, 7, 8, 13) against register models.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubbub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayInit.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using W = AmdDisplayWatermarks;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayVersion version;
  AmdDisplayRegisterMap map;
  AmdDisplayHubbub hubbub;
  AmdDisplayInit init;
  explicit Rig(AmdDisplayIdentity id)
      : version(id.version), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), hubbub(map, time, id.version),
        init(map, time, id.version) {}
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  uint32_t mask(Fd f) const { return map.field(f).mask(); }
  uint32_t place(Fd f, uint32_t v) const { return map.field(f).place(v); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return map.field(f).take(uint32_t(mmio.peek(at(f, instance)))); }
  uint32_t reg(R r, uint32_t instance = 0) const { return uint32_t(mmio.peek(at(r, instance))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) { mmio.poke_bits(at(f, instance), place(f, v), mask(f)); }
  // A size register whose *_CURRENT follows what is written (the hardware's resize completing at once).
  void follow(Fd size, Fd current, uint32_t instance) {
    const uint64_t offset = at(size, instance);
    const driver::RegisterField from = map.field(size), to = map.field(current);
    mmio.define(offset).on_write([this, offset, from, to](uint64_t v) {
      mmio.poke_bits(offset, to.place(from.take(uint32_t(v))), to.mask());
    });
  }
};

void test_watermark_value() {
  CHECK(amd_display_watermark_value(1000, 100'000, 21) == 100);
  CHECK(amd_display_watermark_value(123'456, 48'000, 21) == 5925);
  CHECK(amd_display_watermark_value(10'000'000, 100'000, 14) == 0x3FFF);   // clamped to the field
  CHECK(amd_display_watermark_value(~0u, 100'000, 21) == 0x1FFFFF);
  CHECK(amd_display_watermark_value(5, 100'000, 32) == 0);
}

void test_reference_clock() {
  Rig rig(ip(2, 0, 0));
  uint32_t khz = 0;
  CHECK(rig.hubbub.reference_clock(100'000, &khz) == S::Failed);   // the timer is off
  rig.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerEnable, 1);
  CHECK(rig.hubbub.reference_clock(100'000, &khz) == S::Failed);   // 100 MHz is above 50
  rig.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerRefdiv, 2);
  CHECK(rig.hubbub.reference_clock(100'000, &khz) == S::Ok && khz == 50'000);
  CHECK(rig.hubbub.reference_clock(48'000, &khz) == S::Ok && khz == 24'000);
  CHECK(rig.hubbub.reference_clock(38'000, &khz) == S::Failed);    // 19 MHz
  rig.set(Fd::RefclkCntl_RefclkClockEn, 1);
  CHECK(rig.hubbub.reference_clock(100'000, &khz) == S::Failed);   // another source was never validated
  Rig dce(amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 0, 0x67DF));
  CHECK(dce.hubbub.reference_clock(100'000, &khz) == S::NotSupported);
}

void test_watermarks() {
  {
    Rig rig(ip(1, 0, 0));
    W sets[2];
    sets[0].urgent_ns = 4000;
    sets[0].sr_enter_ns = 9000;
    sets[0].dram_clock_change_ns = 20000;
    sets[1].urgent_ns = 2000;
    sets[1].pte_meta_urgent_ns = 1000;
    CHECK(rig.hubbub.set_watermarks(ArrayView<const W>(sets, 2), 48'000) == S::Ok);
    CHECK(rig.get(Fd::DchubbubWmDataUrgency_DchubbubArbDataUrgencyWatermarkL, 0) == 192);
    CHECK(rig.get(Fd::DchubbubWmSrEnter_DchubbubArbAllowSrEnterWatermarkL, 0) == 432);
    CHECK(rig.get(Fd::DchubbubWmDramClkChange_DchubbubArbAllowDramClkChangeWatermarkL, 0) == 960);
    CHECK(rig.get(Fd::DchubbubWmDataUrgency_DchubbubArbDataUrgencyWatermarkL, 1) == 96);
    CHECK(rig.get(Fd::DchubbubWmPteMetaUrgency_DchubbubArbPteMetaUrgencyWatermarkL, 1) == 48);
    // Set B is its own register (DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_B).
    CHECK(rig.at(R::DchubbubWmDataUrgency, 1) != rig.at(R::DchubbubWmDataUrgency, 0));
    // DCN 1.x: the change request is edge-triggered, 0 then 1.
    const std::vector<uint64_t> requests = rig.mmio.writes_to(rig.at(R::DchubbubArbWatermarkChangeCntl));
    const driver::RegisterField request = rig.map.field(Fd::DchubbubArbWatermarkChangeCntl_DchubbubArbWatermarkChangeRequest);
    CHECK(requests.size() == 2 && request.take(uint32_t(requests[0])) == 0 && request.take(uint32_t(requests[1])) == 1);
    // A DCN 3.2 watermark on DCN 1.0, and five sets.
    W fclk;
    fclk.fclk_pstate_change_ns = 1;
    CHECK(rig.hubbub.set_watermarks(ArrayView<const W>(&fclk, 1), 48'000) == S::NotSupported);
    W five[5];
    CHECK(rig.hubbub.set_watermarks(ArrayView<const W>(five, 5), 48'000) == S::BadArgument);
    CHECK(rig.hubbub.set_watermarks(ArrayView<const W>(sets, 2), 0) == S::BadArgument);
  }
  {
    // DCN 2: the double-buffered change (DONE_INTERRUPT_DISABLE = 1), no request toggling.
    Rig rig(ip(2, 0, 0));
    W sets[4];
    sets[3].sr_exit_ns = 1'000'000'000;   // clamped to 21 bits
    CHECK(rig.hubbub.set_watermarks(ArrayView<const W>(sets, 4), 50'000) == S::Ok);
    CHECK(rig.get(Fd::DchubbubWmSrExit_DchubbubArbAllowSrExitWatermarkL, 3) == 0x1FFFFF);
    CHECK(rig.get(Fd::DchubbubArbWatermarkChangeCntl_DchubbubArbWatermarkChangeDoneInterruptDisable) == 1);
    CHECK(rig.get(Fd::DchubbubArbWatermarkChangeCntl_DchubbubArbWatermarkChangeRequest) == 0);
  }
  {
    // DCN 3.2: the memory clock switch is UCLK_PSTATE_CHANGE; FCLK and USR retraining exist.
    Rig rig(ip(3, 2, 0));
    W w;
    w.dram_clock_change_ns = 10'000;
    w.fclk_pstate_change_ns = 5'000;
    w.usr_retraining_ns = 2'000;
    w.urgent_ns = 1'000'000;
    CHECK(rig.hubbub.set_watermarks(ArrayView<const W>(&w, 1), 100'000) == S::Ok);
    CHECK(rig.get(Fd::DchubbubWmUclkPstateChange_DchubbubArbUclkPstateChangeWatermarkL) == 1000);
    CHECK(rig.get(Fd::DchubbubWmFclkPstateChange_DchubbubArbFclkPstateChangeWatermarkL) == 500);
    CHECK(rig.get(Fd::DchubbubWmUsrRetraining_DchubbubArbUsrRetrainingWatermarkL) == 200);
    CHECK(rig.get(Fd::DchubbubWmDataUrgency_DchubbubArbDataUrgencyWatermarkL) == 0x3FFF);   // 14-bit field
  }
  {
    // DCN 4.0.1: two sets.
    Rig rig(ip(4, 0, 1));
    W sets[3];
    CHECK(rig.hubbub.set_watermarks(ArrayView<const W>(sets, 2), 100'000) == S::Ok);
    CHECK(rig.hubbub.set_watermarks(ArrayView<const W>(sets, 3), 100'000) == S::BadArgument);
  }
}

void test_arbiter() {
  Rig r20(ip(2, 0, 0));
  CHECK(r20.hubbub.init_arbiter(50'000) == S::Ok);
  CHECK(r20.reg(R::DchubbubArbSatLevel) == 3000 && r20.get(Fd::DchubbubArbDfReqOutstand_DchubbubArbMinReqOutstand) == 180);
  Rig r201(ip(2, 0, 3));
  CHECK(r201.hubbub.init_arbiter(50'000) == S::Ok && r201.get(Fd::DchubbubArbDfReqOutstand_DchubbubArbMinReqOutstand) == 68);
  Rig r3(ip(3, 0, 0));
  CHECK(r3.hubbub.init_arbiter(48'000) == S::Ok && r3.reg(R::DchubbubArbSatLevel) == 2880);
  CHECK(r3.get(Fd::DchubbubArbDfReqOutstand_DchubbubArbMinReqOutstand) == 0x1FF);
  Rig r1(ip(1, 0, 0));
  CHECK(r1.hubbub.init_arbiter(48'000) == S::Ok && r1.mmio.writes_to(r1.at(R::DchubbubArbDfReqOutstand)).empty());
  CHECK(r1.hubbub.init_arbiter(0) == S::BadArgument);
}

void test_buffers() {
  Rig r2(ip(2, 0, 0));
  CHECK(r2.hubbub.set_det(0, 4) == S::NotSupported);
  const uint32_t none[1] = {0};
  CHECK(r2.hubbub.set_buffers(ArrayView<const uint32_t>(none, 1), 0) == S::NotSupported);

  Rig rig(ip(3, 1, 4));
  const uint32_t pipes = rig.map.instance_count(R::DchubbubDetCtrl);
  CHECK(pipes == 4);
  // Without the hardware following: Timeout.
  CHECK(rig.hubbub.set_det(0, 3) == S::Timeout);
  for (uint32_t p = 0; p < pipes; ++p) {
    rig.follow(Fd::DchubbubDetCtrl_Det0Size, Fd::DchubbubDetCtrl_Det0SizeCurrent, p);
    rig.set(Fd::DchubbubDetCtrl_Det0SizeCurrent, 4, p);
    rig.set(Fd::DchubbubDetCtrl_Det0Size, 4, p);
  }
  rig.follow(Fd::DchubbubCompbufCtrl_CompbufSize, Fd::DchubbubCompbufCtrl_CompbufSizeCurrent, 0);
  rig.set(Fd::DchubbubCompbufCtrl_CompbufSizeCurrent, 8);
  rig.mmio.clear_log();
  // Pipe 0 grows, pipe 1 shrinks, the compressed buffer grows: pipe 1 first, then pipe 0, then the compressed buffer.
  const uint32_t want[4] = {6, 2, 4, 4};
  CHECK(rig.hubbub.set_buffers(ArrayView<const uint32_t>(want, 4), 10) == S::Ok);
  CHECK(rig.get(Fd::DchubbubDetCtrl_Det0SizeCurrent, 0) == 6 && rig.get(Fd::DchubbubDetCtrl_Det0SizeCurrent, 1) == 2);
  CHECK(rig.get(Fd::DchubbubCompbufCtrl_CompbufSizeCurrent) == 10);
  std::vector<uint64_t> order;
  for (const RegisterModel::Write& w : rig.mmio.writes()) order.push_back(w.offset);
  CHECK(order.size() == 3 && order[0] == rig.at(R::DchubbubDetCtrl, 1) && order[1] == rig.at(R::DchubbubDetCtrl, 0) &&
        order[2] == rig.at(R::DchubbubCompbufCtrl));
  // Shrinking the compressed buffer goes first.
  rig.mmio.clear_log();
  const uint32_t back[4] = {4, 4, 4, 4};
  CHECK(rig.hubbub.set_buffers(ArrayView<const uint32_t>(back, 4), 8) == S::Ok);
  order.clear();
  for (const RegisterModel::Write& w : rig.mmio.writes()) order.push_back(w.offset);
  CHECK(order.size() == 3 && order[0] == rig.at(R::DchubbubCompbufCtrl) && order[1] == rig.at(R::DchubbubDetCtrl, 0) &&
        order[2] == rig.at(R::DchubbubDetCtrl, 1));
  // Out of range.
  const uint32_t huge[1] = {1000};
  CHECK(rig.hubbub.set_buffers(ArrayView<const uint32_t>(huge, 1), 8) == S::BadArgument);
  const uint32_t many[5] = {};
  CHECK(rig.hubbub.set_buffers(ArrayView<const uint32_t>(many, 5), 8) == S::BadArgument);
  CHECK(rig.hubbub.set_compbuf(1000) == S::BadArgument);

  // Reserved space: DCN 3.2+ only; DET_DEPTH on DCN 3.2.
  CHECK(rig.hubbub.set_compbuf_reserved(4096) == S::NotSupported);
  Rig r32(ip(3, 2, 0));
  CHECK(r32.hubbub.set_compbuf_reserved(4096) == S::Ok);
  CHECK(r32.get(Fd::DchubbubCompbufReservedSpace_CompbufReservedSpace64b) == 128 && r32.get(Fd::DchubbubCompbufReservedSpace_CompbufReservedSpaceZs) == 32);
  CHECK(r32.get(Fd::DchubbubDebugCtrl0_DetDepth) == 0x47F);
  CHECK(r32.hubbub.set_compbuf_reserved(1u << 20) == S::BadArgument);
  Rig r35(ip(3, 5, 0));
  CHECK(r35.hubbub.set_compbuf_reserved(4096) == S::Ok && r35.mmio.writes_to(r35.at(R::DchubbubDebugCtrl0)).empty());
}

void test_force() {
  Rig rig(ip(2, 1, 0));
  CHECK(rig.hubbub.force_self_refresh(true, false) == S::Ok);
  CHECK(rig.get(Fd::DchubbubArbDramStateCntl_DchubbubArbAllowSelfRefreshForceEnable) == 1);
  CHECK(rig.get(Fd::DchubbubArbDramStateCntl_DchubbubArbAllowSelfRefreshForceValue) == 0);
  CHECK(rig.hubbub.force_pstate(true, true) == S::Ok && rig.get(Fd::DchubbubArbDramStateCntl_DchubbubArbAllowPstateChangeForceValue) == 1);
  CHECK(rig.hubbub.force_self_refresh(false, false) == S::Ok);
  CHECK(rig.get(Fd::DchubbubArbDramStateCntl_DchubbubArbAllowSelfRefreshForceEnable) == 0);
}

void test_vga_and_gating() {
  Rig rig(ip(2, 0, 0));
  bool released = true;
  CHECK(rig.init.release_vga(&released) == S::Ok && !released && rig.mmio.writes().empty());
  // The instances are numbered as the names: D1VGA_CONTROL is instance 1.
  CHECK(!rig.map.has(R::DVgaControl, 0) && rig.map.has(R::DVgaControl, 4));
  rig.set(Fd::DVgaControl_DNVgaModeEnable, 1, 2);
  rig.set(Fd::DVgaControl_DNVgaTimingSelect, 1, 1);
  CHECK(rig.init.release_vga(&released) == S::Ok && released);
  for (uint32_t n = 1; n <= 4; ++n) CHECK(rig.reg(R::DVgaControl, n) == 0);
  CHECK(rig.mmio.writes_to(rig.at(R::DVgaControl, 5)).empty());
  CHECK(rig.get(Fd::VgaTestControl_VgaTestEnable) == 1 && rig.get(Fd::VgaTestControl_VgaTestRenderStart) == 1);
  // Enable before render start.
  CHECK(rig.mmio.writes().back().offset == rig.at(R::VgaTestControl));

  // Step 7 on DCN 2.0: FORCEON cleared on every domain, IP_REQUEST_EN 1 around it and back to 0.
  const Fd forceon = rig.map.has_field(Fd::DomainPgConfig_DomainNPowerForceon) ? Fd::DomainPgConfig_DomainNPowerForceon : Fd::DomainPgConfig_DomainPowerForceon;
  uint32_t domains = 0;
  for (uint32_t d = 0; d < 32; ++d) {
    if (!rig.map.has(R::DomainPgConfig, d)) continue;
    rig.set(forceon, 1, d);
    ++domains;
  }
  CHECK(domains >= 8);
  rig.mmio.clear_log();
  CHECK(rig.init.allow_power_gating() == S::Ok);
  for (uint32_t d = 0; d < 32; ++d) {
    if (rig.map.has(R::DomainPgConfig, d)) CHECK(rig.get(forceon, d) == 0);
  }
  const std::vector<uint64_t> request = rig.mmio.writes_to(rig.at(R::DcIpRequestCntl));
  CHECK(request.size() == 2 && rig.mmio.writes().front().offset == rig.at(R::DcIpRequestCntl) && rig.get(Fd::DcIpRequestCntl_IpRequestEn) == 0);
  CHECK(rig.mmio.writes().size() == domains + 2);
  // Already requested: left alone.
  rig.set(Fd::DcIpRequestCntl_IpRequestEn, 1);
  rig.mmio.clear_log();
  CHECK(rig.init.allow_power_gating() == S::Ok && rig.mmio.writes_to(rig.at(R::DcIpRequestCntl)).empty());

  // Step 13.
  rig.mmio.poke(rig.at(R::DccgGateDisableCntl), 0xFFFFFFFF);
  rig.mmio.poke(rig.at(R::DccgGateDisableCntl2), 0xFFFFFFFF);
  rig.set(Fd::DcfclkCntl_DcfclkGateDis, 1);
  CHECK(rig.init.enable_clock_gating() == S::Ok);
  CHECK(rig.reg(R::DccgGateDisableCntl) == 0 && rig.reg(R::DccgGateDisableCntl2) == 0 && rig.get(Fd::DcfclkCntl_DcfclkGateDis) == 0);
}

// Every power domain completes its gating at once, every MPCC is idle, no HUBP has requests outstanding.
void settle(Rig& rig) {
  for (uint32_t p = 0; p < rig.map.instance_count(R::DchubpCntl); ++p) rig.set(Fd::DchubpCntl_HubpNoOutstandingReq, 1, p);
  const Fd status = rig.map.has_field(Fd::DomainPgStatus_DomainNPgfsmPwrStatus) ? Fd::DomainPgStatus_DomainNPgfsmPwrStatus : Fd::DomainPgStatus_DomainPgfsmPwrStatus;
  for (uint32_t d = 0; d < 32; ++d) {
    if (rig.map.has(R::DomainPgStatus, d)) rig.set(status, 2, d);
  }
  for (uint32_t m = 0; m < rig.map.instance_count(R::MpccStatus); ++m) {
    rig.set(Fd::MpccStatus_MpccIdle, 1, m);
    if (rig.map.has_field(Fd::MpccStatus_MpccDisabled)) rig.set(Fd::MpccStatus_MpccDisabled, 1, m);
  }
}

void test_reset_pipes_dcn2() {
  Rig rig(ip(2, 0, 0));
  settle(rig);
  // OTG 1 runs from OPP 2, 1920 x 1080 (blank start - end), with DSC 0 feeding it and DSC 1 idle.
  rig.set(Fd::OtgControl_OtgMasterEn, 1, 1);
  rig.set(Fd::OptcDataSourceSelect_OptcSeg0SrcSel, 2, 1);
  rig.set(Fd::OtgHBlankStartEnd_OtgHBlankStart, 2000, 1);
  rig.set(Fd::OtgHBlankStartEnd_OtgHBlankEnd, 80, 1);
  rig.set(Fd::OtgVBlankStartEnd_OtgVBlankStart, 1100, 1);
  rig.set(Fd::OtgVBlankStartEnd_OtgVBlankEnd, 20, 1);
  rig.set(Fd::DscTopControl_DscClockEn, 1, 0);
  rig.set(Fd::DscrmDscForwardConfig_DscrmDscForwardEn, 1, 0);
  rig.set(Fd::DscrmDscForwardConfig_DscrmDscOppPipeSource, 2, 0);
  rig.set(Fd::DchubpCntl_HubpBlankEn, 0, 0);
  rig.set(Fd::HubpClkCntl_HubpClockEnable, 1, 0);
  rig.set(Fd::DppControl_DppClockEnable, 1, 0);
  rig.set(Fd::OppPipeControl_OppPipeClockEn, 1, 2);
  rig.set(Fd::DchubbubArbDramStateCntl_DchubbubArbAllowSelfRefreshForceEnable, 1);
  AmdDisplayInitOptions options;
  AmdDisplayInitReport report;
  CHECK(rig.init.reset_pipes(options, &report) == S::Ok);
  CHECK(report.running_otgs == 2 && report.running_opps == 4);
  // 8.1: OPP 2 shows black over the OTG's size, then the OTG was locked (and later unlocked).
  CHECK(rig.get(Fd::DpgControl_DpgEn, 2) == 1 && rig.get(Fd::DpgDimensions_DpgActiveWidth, 2) == 1920);
  CHECK(rig.get(Fd::DpgDimensions_DpgActiveHeight, 2) == 1080);
  CHECK(rig.mmio.writes_to(rig.at(R::OtgMasterUpdateLock, 1)).size() == 2 && rig.get(Fd::OtgMasterUpdateLock_OtgMasterUpdateLock, 1) == 0);
  // 8.3, 8.4: MPCCs reset, HUBPs blanked, clocks off.
  CHECK(rig.get(Fd::MpccTopSel_MpccTopSel, 0) == 0xF && rig.get(Fd::MpcOutMux_MpcOutMux, 2) == 0xF);
  CHECK(rig.get(Fd::DchubpCntl_HubpBlankEn, 0) == 1 && rig.get(Fd::HubpClkCntl_HubpClockEnable, 0) == 0);
  CHECK(rig.get(Fd::DppControl_DppClockEnable, 0) == 0 && rig.get(Fd::OppPipeControl_OppPipeClockEn, 2) == 0);
  // Power gates: each pipe's HUBP and DPP domains, and DSC 1 but not DSC 0.
  const Fd gate = rig.map.has_field(Fd::DomainPgConfig_DomainNPowerGate) ? Fd::DomainPgConfig_DomainNPowerGate : Fd::DomainPgConfig_DomainPowerGate;
  const int32_t hubp0 = amd_display_pg_domain(rig.version, PgBlock::Hubp, 0);
  const int32_t dsc0 = amd_display_pg_domain(rig.version, PgBlock::Dsc, 0), dsc1 = amd_display_pg_domain(rig.version, PgBlock::Dsc, 1);
  CHECK(hubp0 >= 0 && rig.get(gate, uint32_t(hubp0)) == 1);
  CHECK(dsc0 >= 0 && dsc1 >= 0 && rig.get(gate, uint32_t(dsc0)) == 0 && rig.get(gate, uint32_t(dsc1)) == 1);
  CHECK(report.gated_pipes == (1u << rig.map.instance_count(R::DchubpCntl)) - 1);
  // 8.5 on the running OTG only.
  CHECK(rig.get(Fd::OtgDoubleBufferControl_OtgBlankDataDoubleBufferEn, 1) == 1 && rig.get(Fd::OtgDoubleBufferControl_OtgRangeTimingDbufUpdateMode, 1) == 2);
  CHECK(rig.get(Fd::OptcInputGlobalControl_OptcUnderflowClear, 1) == 1 && rig.get(Fd::OptcInputGlobalControl_OptcUnderflowClear, 0) == 0);
  // 8.7: self-refresh allowed (the force cleared).
  CHECK(rig.get(Fd::DchubbubArbDramStateCntl_DchubbubArbAllowSelfRefreshForceEnable) == 0);
  // Stutter disabled: forced off.
  options.stutter_disabled = true;
  CHECK(rig.init.reset_pipes(options, &report) == S::Ok && rig.get(Fd::DchubbubArbDramStateCntl_DchubbubArbAllowSelfRefreshForceEnable) == 1);

  // An MPCC that never goes idle: Timeout.
  Rig stuck(ip(2, 0, 0));
  settle(stuck);
  stuck.set(Fd::MpccStatus_MpccIdle, 0, 3);
  AmdDisplayInitReport r2;
  CHECK(stuck.init.reset_pipes(AmdDisplayInitOptions{}, &r2) == S::Timeout);
  // A running OTG with no size: Failed.
  Rig sizeless(ip(2, 0, 0));
  settle(sizeless);
  sizeless.set(Fd::OtgControl_OtgMasterEn, 1, 0);
  CHECK(sizeless.init.reset_pipes(AmdDisplayInitOptions{}, &r2) == S::Failed);
}

void test_reset_pipes_dcn1_and_31() {
  {
    Rig rig(ip(1, 0, 0));
    settle(rig);
    rig.set(Fd::OtgControl_OtgMasterEn, 1, 0);
    AmdDisplayInitReport report;
    // The OTG never reports the blank: Timeout.
    CHECK(rig.init.reset_pipes(AmdDisplayInitOptions{}, &report) == S::Timeout);
    rig.set(Fd::OtgBlankControl_OtgCurrentBlankState, 1, 0);
    CHECK(rig.init.reset_pipes(AmdDisplayInitOptions{}, &report) == S::Ok);
    CHECK(rig.get(Fd::OtgBlankControl_OtgBlankDataEn, 0) == 1 && rig.get(Fd::DchubpCntl_HubpTtuDisable, 0) == 1);
    CHECK(rig.mmio.writes_to(rig.at(R::DpgControl, 0)).empty());
  }
  {
    // DCN 3.1: DET sizes go to 0 first; 8.5 uses the DRR double-buffer mode.
    Rig rig(ip(3, 1, 4));
    settle(rig);
    for (uint32_t p = 0; p < rig.map.instance_count(R::DchubbubDetCtrl); ++p) {
      rig.follow(Fd::DchubbubDetCtrl_Det0Size, Fd::DchubbubDetCtrl_Det0SizeCurrent, p);
      rig.set(Fd::DchubbubDetCtrl_Det0Size, 4, p);
    }
    rig.set(Fd::OtgControl_OtgMasterEn, 1, 0);
    rig.set(Fd::OtgHBlankStartEnd_OtgHBlankStart, 1000, 0);
    rig.set(Fd::OtgVBlankStartEnd_OtgVBlankStart, 700, 0);
    AmdDisplayInitReport report;
    CHECK(rig.init.reset_pipes(AmdDisplayInitOptions{}, &report) == S::Ok);
    CHECK(rig.get(Fd::DchubbubDetCtrl_Det0Size, 2) == 0);
    CHECK(rig.get(Fd::OtgDoubleBufferControl_OtgDrrTimingDbufUpdateMode, 0) == 2);
  }
}

void test_init_sequence() {
  Rig rig(ip(3, 0, 0));
  settle(rig);
  rig.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerEnable, 1);
  rig.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerRefdiv, 2);
  rig.set(Fd::DVgaControl_DNVgaModeEnable, 1, 1);
  AmdDisplayInitOptions options;
  options.dccg_reference_khz = 100'000;
  options.seamless_boot = true;
  AmdDisplayInitReport report;
  CHECK(rig.init.init(options, &report) == S::Ok && report.dchub_reference_khz == 50'000);
  CHECK(rig.reg(R::DVgaControl, 1) == 0);
  CHECK(rig.reg(R::DchubbubArbSatLevel) == 3000 && rig.get(Fd::DchubbubArbDfReqOutstand_DchubbubArbMinReqOutstand) == 0x1FF);
  // Seamless boot: the pipes are left alone.
  CHECK(rig.mmio.writes_to(rig.at(R::DchubpCntl, 0)).empty());
  // The VBIOS in accelerated mode: VGA untouched.
  rig.set(Fd::DVgaControl_DNVgaModeEnable, 1, 1);
  options.vbios_accelerated = true;
  CHECK(rig.init.init(options, &report) == S::Ok && rig.get(Fd::DVgaControl_DNVgaModeEnable, 1) == 1);
  // A bad reference stops the sequence before anything else.
  rig.set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerEnable, 0);
  rig.mmio.clear_log();
  CHECK(rig.init.init(options, &report) == S::Failed && rig.mmio.writes().empty());
  Rig dce(amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 0, 0x67DF));
  CHECK(dce.init.init(AmdDisplayInitOptions{}, &report) == S::NotSupported);
}

}  // namespace

int main() {
  test_watermark_value();
  test_reference_clock();
  test_watermarks();
  test_arbiter();
  test_buffers();
  test_force();
  test_vga_and_gating();
  test_reset_pipes_dcn2();
  test_reset_pipes_dcn1_and_31();
  test_init_sequence();
  if (g_failed != 0) {
    printf("AmdDisplayHubbubInitTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdDisplayHubbubInitTest: all passed\n");
  return 0;
}
