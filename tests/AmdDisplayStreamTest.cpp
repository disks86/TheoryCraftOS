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

// Lighting one stream (DisplayCore.md 7.3) and putting it out (15.6) over the blocks of the unit, against the register model of a DCN
// 2.0 (Navi 10), 3.0 (Navi 21) and 3.2 (Navi 31) display engine with a recording VBIOS: the order of the fifteen steps (clocks, the
// pixel clock, the OTG timing, the OPP black, OTG enable, the link, the planes under the lock, unblank, clocks down), what each step left
// in the registers, ODM, DRR, 128b/132b, HDMI FRL on DCN 3.0 and 3.2 (with a modelled SCDC sink and FRL PHY: training, rate fallback, a
// sink without FRL, the PHY refusing), and the failures (a VBIOS table, link training, an argument out of range) stopping the sequence.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "FakeAmdDisplayVbios.hpp"
#include "FakeAmdDisplayFrlSink.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayStream.hpp"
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

AmdDisplayIdentity navi10() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Nv), 1, 0x731F); }
AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayIdentity identity;
  AmdDisplayRegisterMap map;
  FakeAmdDisplayVbios vbios;
  AmdDisplayStream stream;
  explicit Rig(AmdDisplayIdentity id)
      : identity(id), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), stream(map, time, id, vbios) {
    // The hardware's answers: the lock is acknowledged, clocks report on as they are enabled, FIFO resets complete, MPCCs are idle,
    // HUBPs have nothing outstanding.
    for (uint32_t i = 0; i < 6; ++i) {
      mirror(Fd::OtgMasterUpdateLock_OtgMasterUpdateLock, Fd::OtgMasterUpdateLock_UpdateLockStatus, i);
      mirror(Fd::OtgClockControl_OtgClockEn, Fd::OtgClockControl_OtgClockOn, i);
      mirror(Fd::OptcInputClockControl_OptcInputClkEn, Fd::OptcInputClockControl_OptcInputClkOn, i);
      mirror(Fd::OtgPixelRateCntl_DtbclkDto0Enable, Fd::OtgPixelRateCntl_Dtbclkdto0EnableStatus, i);
      mirror(Fd::DigFifoCtrl0_DigFifoReset, Fd::DigFifoCtrl0_DigFifoResetDone, i);
      mirror(Fd::DpSym32EncControl_DpSym32EncReset, Fd::DpSym32EncControl_DpSym32EncResetDone, i);
      mirror(Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoReset, Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoResetDone, i);
      mirror(Fd::DpStreamEncRampFifo_FifoReset, Fd::DpStreamEncRampFifo_FifoResetDone, i);
      mirror(Fd::HdmiTbEncControl_HdmiReset, Fd::HdmiTbEncControl_HdmiResetDone, i);
      mirror(Fd::HdmiStreamEncRampFifo0_FifoReset, Fd::HdmiStreamEncRampFifo0_FifoResetDone, i);
      if (has(Fd::MpccStatus_MpccIdle, i)) set(Fd::MpccStatus_MpccIdle, 1, i), set(Fd::MpccStatus_MpccDisabled, 1, i);
      // After 7.2 step 8.3 (MPC init): every selector and output mux at 0xF.
      for (Fd f : {Fd::MpccTopSel_MpccTopSel, Fd::MpccBotSel_MpccBotSel, Fd::MpccOppId_MpccOppId, Fd::MpcOutMux_MpcOutMux}) {
        if (has(f, i)) set(f, 0xF, i);
      }
      if (has(Fd::DchubpCntl_HubpNoOutstandingReq, i)) set(Fd::DchubpCntl_HubpNoOutstandingReq, 1, i);
    }
    // Power domains: the state machine reports 2 (off) while the gate is set.
    const Fd gate = map.has_field(Fd::DomainPgConfig_DomainNPowerGate) ? Fd::DomainPgConfig_DomainNPowerGate : Fd::DomainPgConfig_DomainPowerGate;
    const Fd pg = map.has_field(Fd::DomainPgStatus_DomainNPgfsmPwrStatus) ? Fd::DomainPgStatus_DomainNPgfsmPwrStatus
                                                                         : Fd::DomainPgStatus_DomainPgfsmPwrStatus;
    for (uint32_t d = 0; d < 32 && map.has_field(gate); ++d) {
      uint64_t config = 0, status = 0;
      if (!map.offset(R::DomainPgConfig, d, &config) || !map.offset(R::DomainPgStatus, d, &status)) continue;
      const uint32_t bit = mask(gate), off = place(pg, 2);
      mmio.define(config).on_write([this, status, bit, off](uint64_t v) { mmio.poke(status, (v & bit) != 0 ? off : 0); });
    }
    for (auto& [offset, pairs] : mirrors_) {
      const uint64_t at_offset = offset;
      mmio.define(offset).on_write([this, at_offset](uint64_t v) {
        for (const auto& [from, to] : mirrors_[at_offset]) {
          const uint32_t value = map.field(from).take(uint32_t(v));
          mmio.poke_bits(at_offset, map.field(to).place(value), map.field(to).mask());
        }
      });
    }
  }
  // A status field of the same register that follows a control field.
  void mirror(Fd from, Fd to, uint32_t instance) {
    if (!has(from, instance) || !has(to, instance)) return;
    mirrors_[at(from, instance)].push_back({from, to});
  }
  std::map<uint64_t, std::vector<std::pair<Fd, Fd>>> mirrors_;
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
  // The index in the write log of the first write to `reg` after `from`, or SIZE_MAX.
  size_t first_write(R reg, uint32_t instance, size_t from = 0) const {
    const auto all = mmio.writes();
    const uint64_t offset = at(reg, instance);
    for (size_t i = from; i < all.size(); ++i) {
      if (all[i].offset == offset) return i;
    }
    return SIZE_MAX;
  }
  size_t last_write(R reg, uint32_t instance) const {
    const auto all = mmio.writes();
    const uint64_t offset = at(reg, instance);
    for (size_t i = all.size(); i-- > 0;) {
      if (all[i].offset == offset) return i;
    }
    return SIZE_MAX;
  }
};

struct Hooks final : IAmdDisplayStreamHooks {
  Rig* rig = nullptr;
  std::vector<std::string> steps;
  size_t trained_at = SIZE_MAX, raised_at = SIZE_MAX, lowered_at = SIZE_MAX;
  S train = S::Ok;
  S raise_clocks() override {
    steps.push_back("raise");
    raised_at = rig->mmio.writes().size();
    return S::Ok;
  }
  S train_link() override {
    steps.push_back("train");
    trained_at = rig->mmio.writes().size();
    return train;
  }
  S lower_clocks() override {
    steps.push_back("lower");
    lowered_at = rig->mmio.writes().size();
    return S::Ok;
  }
};

AmdDisplayTiming hd1080(AmdDisplaySignal signal) {
  AmdDisplayTiming t;
  t.h_total = 2200; t.h_active = 1920; t.h_front_porch = 88; t.h_sync_width = 44;
  t.v_total = 1125; t.v_active = 1080; t.v_front_porch = 4; t.v_sync_width = 5;
  t.signal = signal;
  return t;
}

AmdDisplayStreamPlane plane(uint8_t pipe) {
  AmdDisplayStreamPlane p;
  p.pipe = pipe;
  p.surface.format = AmdDisplaySurfaceFormat::Argb8888;
  p.surface.pitch = 1920;
  p.surface.viewport = {0, 0, 1920, 1080};
  p.address.luma = 0x0000008000200000ull;
  p.scaler.recout = {0, 0, 1920, 1080};
  p.scaler.mpc_width = 1920;
  p.scaler.mpc_height = 1080;
  return p;
}

AmdDisplayStreamConfig dp_config(AmdDisplayStreamPlane* planes, uint32_t count) {
  AmdDisplayStreamConfig c;
  c.otg = 1;
  c.opps[0] = 1;
  c.timing = hd1080(AmdDisplaySignal::DisplayPort);
  c.sync = {30, 10, 2, 5};
  c.clock_signal = AmdDisplayClockSignal::DisplayPort;
  c.pixel_clock_100hz = 1'485'000;
  c.dprefclk_khz = 600'000;
  c.link.dig = 2;
  c.link.stream_encoder = 2;
  c.link.transmitter = 2;
  c.link.hpd = 2;
  c.link.lanes = 4;
  c.link.link_rate_code = 0x14;
  c.planes = ArrayView<const AmdDisplayStreamPlane>(planes, count);
  return c;
}

void test_frame_time() {
  CHECK(amd_display_frame_us(hd1080(AmdDisplaySignal::Hdmi), 1'485'000) == 16'667);
  CHECK(amd_display_frame_us(hd1080(AmdDisplaySignal::Hdmi), 0) == 0);
}

void test_light_dp_dcn30() {
  Rig rig(ip(3, 0, 0));
  Hooks hooks;
  hooks.rig = &rig;
  AmdDisplayStreamPlane planes[1] = {plane(1)};
  AmdDisplayStreamConfig c = dp_config(planes, 1);
  const S status = rig.stream.light(c, hooks);
  CHECK(status == S::Ok);
  if (status != S::Ok) printf("  light returned %u\n", unsigned(status));
  CHECK(hooks.steps == std::vector<std::string>({"raise", "train", "lower"}));
  // The DP DTO carries the pixel clock (DCN 3.0): no VBIOS SetPixelClock; transmitter ENABLE before training.
  CHECK(rig.vbios.index_of("pclk 1 1485000") == SIZE_MAX);
  CHECK(rig.vbios.calls == std::vector<std::string>({"phy 2 enable"}));
  CHECK(rig.vbios.transmitters.size() == 1 && rig.vbios.transmitters[0].symbol_clock_khz == 0x14 * 27'000u &&
        rig.vbios.transmitters[0].dig == 2 && rig.vbios.transmitters[0].lanes == 4);
  CHECK(rig.get(Fd::DpDtoPhase_DpDtoNPhase, 1) == 148'500'000u && rig.get(Fd::DpDtoModulo_DpDtoNModulo, 1) == 600'000'000u);
  // Timing, OTG enabled with OPP 1 as its source, one frame waited.
  CHECK(rig.get(Fd::OtgHTotal_OtgHTotal, 1) == 2199 && rig.get(Fd::OtgVTotal_OtgVTotal, 1) == 1124);
  CHECK(rig.get(Fd::OtgControl_OtgMasterEn, 1) == 1 && rig.get(Fd::OptcDataSourceSelect_OptcSeg0SrcSel, 1) == 1);
  CHECK(rig.time.total_delay_us() >= 16'667);
  // The order: the DTO before the timing, the timing before the OPP black, the black before OTG enable, enable before training,
  // training before the stream encoder and the planes, the lock around HUBP, the DPG back to video after the planes.
  const size_t dto = rig.first_write(R::DpDtoPhase, 1), timing = rig.first_write(R::OtgHTotal, 1);
  const size_t black = rig.first_write(R::DpgControl, 1), enable = rig.last_write(R::OtgControl, 1);
  const size_t lock = rig.first_write(R::OtgMasterUpdateLock, 1), surface = rig.first_write(R::DcsurfSurfaceConfig, 1);
  const size_t unlock = rig.last_write(R::OtgMasterUpdateLock, 1), video = rig.last_write(R::DpgControl, 1);
  const size_t digbe = rig.first_write(R::DigBeCntl, 2), unblank = rig.last_write(R::DpVidStreamCntl, 2);
  CHECK(dto < timing && timing < black && black < enable && enable < hooks.trained_at);
  CHECK(digbe < hooks.trained_at && hooks.trained_at <= rig.first_write(R::DpPixelFormat, 2));
  CHECK(hooks.trained_at <= lock && lock < surface && surface < unlock && unlock < video && video < unblank && unblank < hooks.lowered_at);
  CHECK(rig.get(Fd::OtgMasterUpdateLock_OtgMasterUpdateLock, 1) == 0);
  CHECK(rig.get(Fd::DpgControl_DpgEn, 1) == 0 && rig.get(Fd::DpVidStreamCntl_DpVidStreamEnable, 2) == 1);
  CHECK(rig.get(Fd::DigBeEnCntl_DigEnable, 2) == 1 && rig.get(Fd::DigBeCntl_DigFeSourceSelect, 2) == 4);
  // The plane: HUBP on OTG 1, the MPCC tree of OPP 1 with MPCC 1 at its top.
  CHECK(rig.get(Fd::DcsurfSurfaceConfig_SurfacePixelFormat, 1) == 8 && rig.get(Fd::MpcOutMux_MpcOutMux, 1) == 1);
  CHECK(rig.get(Fd::DcsurfPrimarySurfaceAddressHigh_PrimarySurfaceAddressHigh, 1) == 0x80);

  // Put out: blank, OTG off, PHY off, MPCC out, clocks off; the DP DTO off.
  const size_t from = rig.mmio.writes().size();
  CHECK(rig.stream.put_out(c) == S::Ok);
  CHECK(rig.vbios.calls.back() == "phy 2 disable");
  CHECK(rig.get(Fd::DpgControl_DpgEn, 1) == 1 && rig.get(Fd::DpVidStreamCntl_DpVidStreamEnable, 2) == 0);
  CHECK(rig.get(Fd::OtgControl_OtgMasterEn, 1) == 0 && rig.get(Fd::DigBeEnCntl_DigEnable, 2) == 0);
  CHECK(rig.get(Fd::MpcOutMux_MpcOutMux, 1) == 0xF && rig.get(Fd::OtgClockControl_OtgClockEn, 1) == 0);
  CHECK(rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 1) == 0);
  // HUBP 1 and DPP 1 gated (DCN 3.0 domains 2 and 3).
  CHECK(rig.mmio.peek(rig.at(R::DomainPgStatus, 2)) != 0 && rig.mmio.peek(rig.at(R::DomainPgStatus, 3)) != 0);
  CHECK(rig.first_write(R::DpgControl, 1, from) < rig.first_write(R::OtgControl, 1, from));
}

void test_light_hdmi_dcn20() {
  // DCN 2.0: the VBIOS programs the pixel clock (TMDS, deep colour adjusted), HDMI has no DP training or stream blank.
  Rig rig(navi10());
  Hooks hooks;
  hooks.rig = &rig;
  AmdDisplayStreamPlane planes[1] = {plane(0)};
  AmdDisplayStreamConfig c = dp_config(planes, 1);
  c.otg = 0;
  c.opps[0] = 0;
  c.timing = hd1080(AmdDisplaySignal::Hdmi);
  c.clock_signal = AmdDisplayClockSignal::HdmiTmds;
  c.bpc = 10;
  c.link.hdmi.bpc = 10;
  c.link.hdmi.tmds_character_khz = 185'625;
  CHECK(rig.stream.light(c, hooks) == S::Ok);
  CHECK(hooks.steps == std::vector<std::string>({"raise", "lower"}));
  CHECK(rig.vbios.calls == std::vector<std::string>({"pclk 0 1856250", "phy 2 enable"}));
  CHECK(rig.vbios.pixel_clocks.size() == 1 && rig.vbios.pixel_clocks[0].bpc == 10 && !rig.vbios.pixel_clocks[0].dvi_dual_link);
  CHECK(!rig.vbios.transmitters.empty() && rig.vbios.transmitters[0].symbol_clock_khz == 185'625);
  CHECK(rig.get(Fd::DigBeCntl_DigMode, 2) == 3 && rig.get(Fd::DpgControl_DpgEn, 0) == 0);
  // A failing transmitter table stops the sequence before the planes.
  Rig bad(navi10());
  Hooks h2;
  h2.rig = &bad;
  bad.vbios.fail_on = "phy";
  CHECK(bad.stream.light(c, h2) == S::Failed && h2.steps == std::vector<std::string>({"raise"}));
  CHECK(bad.first_write(R::DcsurfSurfaceConfig, 0) == SIZE_MAX);
  // A failing SetPixelClock stops it before the timing.
  Rig bad2(navi10());
  Hooks h3;
  h3.rig = &bad2;
  bad2.vbios.fail_on = "pclk";
  CHECK(bad2.stream.light(c, h3) == S::Failed && bad2.first_write(R::OtgHTotal, 0) == SIZE_MAX);
}

void test_light_edp_odm_drr_dcn32() {
  Rig rig(ip(3, 2, 0));
  Hooks hooks;
  hooks.rig = &rig;
  AmdDisplayStreamPlane planes[2] = {plane(0), plane(1)};
  planes[1].opp_index = 1;
  AmdDisplayStreamConfig c = dp_config(planes, 2);
  c.otg = 0;
  c.opps[0] = 0;
  c.opps[1] = 1;
  c.opp_count = 2;
  c.timing = hd1080(AmdDisplaySignal::Edp);
  c.timing.odm_segments = 2;
  c.drr = true;
  c.drr_range = {1125, 2250, 0, 0};
  c.pixel_rate_k1 = 1;
  c.pixel_rate_k2 = 2;
  const S status = rig.stream.light(c, hooks);
  CHECK(status == S::Ok);
  if (status != S::Ok) printf("  light returned %u\n", unsigned(status));
  // eDP: panel power before the transmitter.
  CHECK(rig.vbios.calls == std::vector<std::string>({"phy 2 panel-on", "phy 2 enable"}));
  CHECK(rig.get(Fd::OptcDataSourceSelect_OptcNumOfInputSegment, 0) == 1 && rig.get(Fd::OptcDataSourceSelect_OptcSeg1SrcSel, 0) == 1);
  CHECK(rig.get(Fd::OtgVTotalMax_OtgVTotalMax, 0) == 2249 && (rig.get(Fd::OtgStaticScreenControl_OtgStaticScreenEventMask, 0) & 0x80) != 0);
  CHECK(rig.get(Fd::MpcOutMux_MpcOutMux, 0) == 0 && rig.get(Fd::MpcOutMux_MpcOutMux, 1) == 1);
  CHECK(rig.get(Fd::OppPipeControl_OppPipeClockEn, 0) == 1 && rig.get(Fd::OppPipeControl_OppPipeClockEn, 1) == 1);
  CHECK(rig.mmio.writes_to(rig.at(R::OtgPixelRateDiv, 0)).size() >= 1);
  CHECK(rig.stream.put_out(c) == S::Ok);
  CHECK(rig.vbios.calls.size() == 4 && rig.vbios.calls[2] == "phy 2 disable" && rig.vbios.calls[3] == "phy 2 panel-off");
  CHECK(rig.get(Fd::OppPipeControl_OppPipeClockEn, 0) == 0 && rig.get(Fd::OppPipeControl_OppPipeClockEn, 1) == 0);
}

void test_refusals() {
  AmdDisplayStreamPlane planes[1] = {plane(0)};
  {
    Rig rig(ip(3, 0, 0));
    Hooks hooks;
    hooks.rig = &rig;
    AmdDisplayStreamConfig c = dp_config(planes, 1);
    c.pixel_clock_100hz = 0;
    CHECK(rig.stream.light(c, hooks) == S::BadArgument && hooks.steps.empty() && rig.mmio.writes().empty());
    c = dp_config(planes, 1);
    c.opp_count = 2;   // ODM count not matching the timing
    CHECK(rig.stream.light(c, hooks) == S::BadArgument);
    c = dp_config(planes, 1);
    c.clock_signal = AmdDisplayClockSignal::DisplayPort128b132b;   // no HPO before DCN 3.1
    CHECK(rig.stream.light(c, hooks) == S::NotSupported);
    AmdDisplayStreamPlane far[1] = {plane(0)};
    far[0].opp_index = 1;
    c = dp_config(far, 1);
    CHECK(rig.stream.light(c, hooks) == S::BadArgument);
    c = dp_config(planes, 1);
    c.clock_signal = AmdDisplayClockSignal::HdmiFrl;   // an FRL clock on a DP timing
    CHECK(rig.stream.light(c, hooks) == S::BadArgument && rig.stream.put_out(c) == S::BadArgument);
  }
  {
    // Training fails: nothing after it (no planes, no unblank, no clocks down).
    Rig rig(ip(3, 0, 0));
    Hooks hooks;
    hooks.rig = &rig;
    hooks.train = S::Failed;
    CHECK(rig.stream.light(dp_config(planes, 1), hooks) == S::Failed);
    CHECK(hooks.steps == std::vector<std::string>({"raise", "train"}) && rig.first_write(R::DcsurfSurfaceConfig, 0) == SIZE_MAX);
    CHECK(rig.mmio.writes_to(rig.at(R::DpVidStreamCntl, 2)).empty());
  }
  {
    // DCE is the other path (section 7.1 and the DCE blocks).
    Rig rig(amd_display_identify_by_family(uint16_t(AmdGpuFamily::Cz), 0, 0x9874));
    Hooks hooks;
    hooks.rig = &rig;
    CHECK(rig.stream.light(dp_config(planes, 1), hooks) == S::NotSupported);
  }
}

void test_light_128b132b_dcn31() {
  Rig rig(ip(3, 1, 4));
  Hooks hooks;
  hooks.rig = &rig;
  AmdDisplayStreamPlane planes[1] = {plane(0)};
  AmdDisplayStreamConfig c = dp_config(planes, 1);
  c.otg = 0;
  c.opps[0] = 0;
  c.clock_signal = AmdDisplayClockSignal::DisplayPort128b132b;
  c.link.dig = 0;
  c.link.stream_encoder = 0;
  c.link.transmitter = 1;
  c.link.dp.bpc = 8;
  c.dtbclk = {148'500, 600'000, 1, AmdPixelEncoding::Rgb, false, false};
  const S status = rig.stream.light(c, hooks);
  CHECK(status == S::Ok);
  if (status != S::Ok) printf("  light 128b/132b returned %u\n", unsigned(status));
  CHECK(rig.get(Fd::OtgControl_OtgOutMux, 0) == 2);
  CHECK(hooks.steps == std::vector<std::string>({"raise", "train", "lower"}));
  CHECK(rig.stream.put_out(c) == S::Ok);
  CHECK(rig.get(Fd::OtgControl_OtgOutMux, 0) == 0);
}

// --- HDMI FRL (12.13, Sequences 2.3 to 2.6) ---------------------------------------------------------------------------------------

struct FrlRig {
  Rig rig;
  Hooks hooks;
  amd_display_test::FakeFrlSink sink{rig.time};
  amd_display_test::FakeFrlPhy phy;
  AmdDisplayStreamFrl frl;
  AmdDisplayStreamPlane planes[1] = {plane(0)};
  AmdDisplayStreamConfig config;
  explicit FrlRig(AmdDisplayIdentity id) : rig(id) {
    hooks.rig = &rig;
    frl.phy = &phy;
    frl.ddc = &sink;
    frl.link.phy.transmitter = 2;
    frl.link.rate = 6;
    config = dp_config(planes, 1);
    config.timing.h_total = 4400; config.timing.h_active = 3840; config.timing.h_front_porch = 176; config.timing.h_sync_width = 88;
    config.timing.v_total = 2250; config.timing.v_active = 2160; config.timing.v_front_porch = 8; config.timing.v_sync_width = 10;
    config.timing.signal = AmdDisplaySignal::HdmiFrl;
    config.clock_signal = AmdDisplayClockSignal::HdmiFrl;
    config.pixel_clock_100hz = 5'940'000;
    config.dtbclk.pixel_khz = 594'000;
    config.dtbclk.dtbclk_khz = 600'000;
    config.frl = &frl;
  }
  size_t phy_calls(char kind) const {
    size_t n = 0;
    for (const auto& call : phy.calls) n += call.kind == kind;
    return n;
  }
};

void test_light_frl_dcn32() {
  FrlRig f(ip(3, 2, 0));
  Rig& rig = f.rig;
  f.sink.script(6, {{0x21, 0x54}, {0x00, 0x00}});
  const S status = rig.stream.light(f.config, f.hooks);
  CHECK(status == S::Ok);
  if (status != S::Ok) printf("  light FRL returned %u\n", unsigned(status));
  // No DP training hook: the link trained over SCDC.
  CHECK(f.hooks.steps == std::vector<std::string>({"raise", "lower"}));
  CHECK(rig.stream.frl_result().outcome == AmdDisplayFrlOutcome::Trained && rig.stream.frl_result().rate == 6);
  CHECK(f.phy.calls.size() >= 1 && f.phy.calls[0].kind == 'e' && f.phy.calls[0].link.lanes == 4 && f.phy.calls[0].link.transmitter == 2);
  CHECK(f.sink.get(0x31) == (6 | (3 << 4)));   // FRL_RATE 6 with the 12 Gb/s FFE maximum
  // The OTG on the HPO FRL encoders, the link encoder on with training off, the DTBCLK DTO at pixel / 4 after training, HDMISTREAMCLK.
  CHECK(rig.get(Fd::OtgControl_OtgOutMux, 1) == 1);
  CHECK(rig.get(Fd::HdmiLinkEncControl_HdmiLinkEncEnable) == 1 && rig.get(Fd::HdmiFrlEncConfig_HdmiLinkTrainingEnable) == 0);
  CHECK(rig.get(Fd::OtgPixelRateCntl_DtbclkDto0Enable, 1) == 1 && rig.mmio.peek(rig.at(R::DtbclkDtoPhase, 1)) == 148'500'000);
  CHECK(rig.get(Fd::HdmistreamclkCntl_Hdmistreamclk0En) == 1 && rig.get(Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel) == 1);
  // The stream encoder: enabled on OTG 1 with the stream's widths, unblanked (FIFO on) after the planes.
  CHECK(rig.get(Fd::HdmiTbEncControl_HdmiTbEncEn) == 1 && rig.get(Fd::HdmiStreamEncRampFifo0_FifoEnable) == 1);
  CHECK(rig.get(Fd::HdmiTbEncHActiveBlank_HdmiHActive) == 3840 && rig.get(Fd::HdmiTbEncHActiveBlank_HdmiHBlank) == 560);
  // Order: OTG enable, link output, stream encoder, planes, unblank; the DIO back end and the VBIOS transmitter are not used.
  const size_t output = rig.last_write(R::HdmiFrlEncConfig, 0), encoder = rig.first_write(R::HdmiTbEncControl, 0);
  const size_t surface = rig.first_write(R::DcsurfSurfaceConfig, 0), fifo = rig.last_write(R::HdmiStreamEncRampFifo0, 0);
  CHECK(rig.first_write(R::OtgControl, 1) < output && output < encoder && encoder < surface && surface < fifo && fifo != SIZE_MAX);
  CHECK(rig.vbios.transmitters.empty() && rig.vbios.pixel_clocks.empty());

  // put_out at the trained rate: blank, OTG off, HDMISTREAMCLK, link encoder and PHY off, the OTG back on the DIO, the DTO off.
  f.phy.calls.clear();
  CHECK(rig.stream.put_out(f.config) == S::Ok);
  CHECK(rig.get(Fd::HdmiTbEncControl_HdmiTbEncEn) == 0 && rig.get(Fd::HdmiStreamEncRampFifo0_FifoEnable) == 0);
  CHECK(rig.get(Fd::HdmistreamclkCntl_Hdmistreamclk0En) == 0 && rig.get(Fd::HdmiLinkEncControl_HdmiLinkEncEnable) == 0);
  CHECK(f.phy.calls.size() == 1 && f.phy.calls[0].kind == 'd' && f.phy.calls[0].link.lanes == 4);
  CHECK(rig.get(Fd::OtgControl_OtgOutMux, 1) == 0 && rig.get(Fd::OtgPixelRateCntl_DtbclkDto0Enable, 1) == 0);
  CHECK(rig.vbios.transmitters.empty());
}

void test_light_frl_fallbacks() {
  {
    // 12 Gb/s refused, 10 Gb/s trains: the stream comes up at rate 5.
    FrlRig f(ip(3, 2, 0));
    f.sink.script(6, {{0xFF, 0xFF}});
    f.sink.script(5, {{0x00, 0x00}});
    CHECK(f.rig.stream.light(f.config, f.hooks) == S::Ok);
    CHECK(f.rig.stream.frl_result().rate == 5 && f.rig.stream.frl_result().attempts == 2 && f.phy_calls('e') == 2);
  }
  {
    // A sink without FRL: NotSupported, the link off, the OTG back on the DIO, nothing after the link.
    FrlRig f(ip(3, 2, 0));
    f.sink.set(0x01, 0);
    CHECK(f.rig.stream.light(f.config, f.hooks) == S::NotSupported);
    CHECK(f.rig.stream.frl_result().outcome == AmdDisplayFrlOutcome::NoFrl && f.phy_calls('d') == 1);
    CHECK(f.rig.get(Fd::OtgControl_OtgOutMux, 1) == 0 && f.hooks.steps == std::vector<std::string>({"raise"}));
    CHECK(f.rig.first_write(R::HdmiTbEncControl, 0) == SIZE_MAX && f.rig.first_write(R::DcsurfSurfaceConfig, 0) == SIZE_MAX);
  }
  {
    // The PHY refuses: Failed.
    FrlRig f(ip(3, 2, 0));
    f.phy.fail_enable = true;
    CHECK(f.rig.stream.light(f.config, f.hooks) == S::Failed && f.rig.first_write(R::HdmiTbEncControl, 0) == SIZE_MAX);
  }
  {
    // DCN 3.0: the DP DTO is the FRL source (no HDMISTREAMCLK); put_out turns it off.
    FrlRig f(ip(3, 0, 0));
    f.sink.script(6, {{0x00, 0x00}});
    CHECK(f.rig.stream.light(f.config, f.hooks) == S::Ok);
    CHECK(f.rig.get(Fd::OtgControl_OtgOutMux, 1) == 1 && f.rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 1) == 1);
    CHECK(f.rig.stream.put_out(f.config) == S::Ok && f.rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 1) == 0);
  }
  {
    // Refusals before anything is written.
    FrlRig f(ip(3, 2, 0));
    AmdDisplayStreamConfig c = f.config;
    c.frl = nullptr;
    CHECK(f.rig.stream.light(c, f.hooks) == S::BadArgument);
    c = f.config;
    c.timing.signal = AmdDisplaySignal::Hdmi;   // a TMDS timing with the FRL clock
    CHECK(f.rig.stream.light(c, f.hooks) == S::BadArgument);
    c = f.config;
    c.clock_signal = AmdDisplayClockSignal::HdmiTmds;
    c.timing.signal = AmdDisplaySignal::Hdmi;   // FRL settings on a TMDS stream
    CHECK(f.rig.stream.light(c, f.hooks) == S::BadArgument);
    AmdDisplayStreamFrl no_ddc = f.frl;
    no_ddc.ddc = nullptr;
    c = f.config;
    c.frl = &no_ddc;
    CHECK(f.rig.stream.light(c, f.hooks) == S::BadArgument);
    AmdDisplayStreamFrl dsc_mode = f.frl;
    dsc_mode.attributes.dsc = AmdDisplayFrlDsc::Rgb444;   // a DSC mode without DSC on the stream
    c = f.config;
    c.frl = &dsc_mode;
    CHECK(f.rig.stream.light(c, f.hooks) == S::BadArgument);
    AmdDisplayStreamDsc dsc;
    c = f.config;
    c.dsc = &dsc;   // DSC without its PPS
    dsc_mode.pps = ConstByteView();
    c.frl = &dsc_mode;
    CHECK(f.rig.stream.light(c, f.hooks) == S::BadArgument);
    CHECK(f.hooks.steps.empty() && f.rig.mmio.writes().empty() && f.phy.calls.empty());
  }
  {
    // No HPO FRL engine on DCN 3.0.1 or before DCN 3.0.
    for (AmdDisplayIdentity id : {ip(3, 0, 1), navi10()}) {
      FrlRig f(id);
      CHECK(f.rig.stream.light(f.config, f.hooks) == S::NotSupported && f.rig.mmio.writes().empty());
    }
  }
}

}  // namespace

int main() {
  test_frame_time();
  test_light_dp_dcn30();
  test_light_hdmi_dcn20();
  test_light_edp_odm_drr_dcn32();
  test_refusals();
  test_light_128b132b_dcn31();
  test_light_frl_dcn32();
  test_light_frl_fallbacks();
  if (g_failed == 0) printf("AmdDisplayStreamTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
