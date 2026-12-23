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

// The OTG/OPTC (DisplayCore.md 6, 12.2, 14, Dcn60.md 12) against register models: the timing arithmetic of 12.2.1 for the DCN and
// DCN 6.0 forms, the registers program_timing writes, the update lock and its missing acknowledgement, enable/disable orders per
// generation with the BUSY timeouts, the clock handshakes, ODM memory masks of every rule set, DRR, the manual trigger, the
// synchronisation reset, interrupts and the position read-back.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOtg.hpp"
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
using V = AmdDisplayVersion;
using W = RegisterModel::Write;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }
AmdDisplayIdentity navi10() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Nv), 1, 0x731F); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayIdentity identity;
  AmdDisplayRegisterMap map;
  AmdDisplayOtg otg;
  explicit Rig(AmdDisplayIdentity id)
      : identity(id), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), otg(map, time, id.version) {}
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

AmdDisplayTiming hd1080() {
  AmdDisplayTiming t;
  t.h_total = 2200; t.h_active = 1920; t.h_front_porch = 88; t.h_sync_width = 44;
  t.v_total = 1125; t.v_active = 1080; t.v_front_porch = 4; t.v_sync_width = 5;
  t.signal = AmdDisplaySignal::Hdmi;
  return t;
}

void test_timing_values() {
  AmdDisplayTiming t = hd1080();
  AmdDisplayGlobalSync sync{30, 10, 2, 5};
  AmdDisplayOtgTimingValues v{};
  CHECK(amd_display_otg_timing_values(V::Dcn20, t, sync, &v) == S::Ok);
  CHECK(v.h_total_minus_1 == 2199 && v.h_blank_start == 2112 && v.h_blank_end == 192 && v.h_sync_end == 44);
  CHECK(v.v_total_minus_1 == 1124 && v.v_blank_start == 1121 && v.v_blank_end == 41 && v.v_sync_end == 5);
  CHECK(v.vtg_vcount_init == 1121 && v.vtg_fp2 == 0 && v.h_div_mode == 0 && v.data_format == 0);
  // VSTARTUP past the back porch: FP2 = VSTARTUP - v_blank_end - 1 (line_start negative).
  sync.vstartup_start = 50;
  CHECK(amd_display_otg_timing_values(V::Dcn32, t, sync, &v) == S::Ok && v.vtg_fp2 == 8 && v.vtg_vcount_init == 1121);
  // DCN 6.0 form (Dcn60.md 12).
  CHECK(amd_display_otg_timing_values(V::Dcn60, t, sync, &v) == S::Ok && v.vtg_fp2 == 9 && v.vtg_vcount_init == 1115);
  sync.vstartup_start = 30;
  CHECK(amd_display_otg_timing_values(V::Dcn60, t, sync, &v) == S::Ok && v.vtg_fp2 == 0 && v.vtg_vcount_init == 1124);
  // Interlaced: front porch at least 2, VCOUNT_INIT halved, FP2 halved when 2 * floor(VSTARTUP / 2) is past the back porch.
  AmdDisplayTiming i = t;
  i.interlaced = true; i.v_front_porch = 0; i.v_total = 1125;
  sync.vstartup_start = 61;
  CHECK(amd_display_otg_timing_values(V::Dcn20, i, sync, &v) == S::Ok);
  CHECK(v.v_front_porch == 2 && v.v_blank_start == 1123 && v.v_blank_end == 43 && v.vtg_vcount_init == 1123 / 2 && v.vtg_fp2 == (61 - 43 - 1) / 2);
  // Encodings and the divide.
  t.encoding = AmdDisplayPixelEncoding::YCbCr420; t.two_pixels_per_clock = true;
  CHECK(amd_display_otg_timing_values(V::Dcn20, t, sync, &v) == S::Ok && v.data_format == 2 && v.h_div_mode == 1);
  t.encoding = AmdDisplayPixelEncoding::YCbCr422;
  CHECK(amd_display_otg_timing_values(V::Dcn20, t, sync, &v) == S::Ok && v.data_format == 1);
  t.odm_segments = 4;
  CHECK(amd_display_otg_timing_values(V::Dcn20, t, sync, &v) == S::BadArgument);   // no divide by 4 before DCN 3
  CHECK(amd_display_otg_timing_values(V::Dcn30, t, sync, &v) == S::Ok && v.h_div_mode == 3);
  t.odm_segments = 3;
  CHECK(amd_display_otg_timing_values(V::Dcn32, t, sync, &v) == S::BadArgument);
  CHECK(amd_display_otg_timing_values(V::Dcn401, t, sync, &v) == S::Ok && v.h_div_mode == 3);
  t.odm_segments = 5;
  CHECK(amd_display_otg_timing_values(V::Dcn401, t, sync, &v) == S::BadArgument);
  // Bad timings.
  AmdDisplayTiming bad = hd1080();
  bad.h_front_porch = 300;   // front porch + active > total
  CHECK(amd_display_otg_timing_values(V::Dcn20, bad, sync, &v) == S::BadArgument);
  bad = hd1080(); bad.v_sync_width = 42;   // sync longer than the back porch
  CHECK(amd_display_otg_timing_values(V::Dcn20, bad, sync, &v) == S::BadArgument);
  bad = hd1080(); bad.h_total = 0;
  CHECK(amd_display_otg_timing_values(V::Dcn20, bad, sync, &v) == S::BadArgument);
  bad = hd1080(); bad.v_front_porch = 0xFFFFFFF0u;   // no wrap
  CHECK(amd_display_otg_timing_values(V::Dcn20, bad, sync, &v) == S::BadArgument);
  sync.vstartup_start = 0;
  CHECK(amd_display_otg_timing_values(V::Dcn20, hd1080(), sync, &v) == S::BadArgument);
  sync.vstartup_start = 30;
  CHECK(amd_display_otg_timing_values(V::Dce112, hd1080(), sync, &v) == S::NotSupported);
  // DCN 6.0 minimum blanks and syncs.
  bad = hd1080(); bad.h_total = 1920 + 31; bad.h_front_porch = 8; bad.h_sync_width = 8;
  CHECK(amd_display_otg_timing_values(V::Dcn60, bad, sync, &v) == S::BadArgument);
  CHECK(amd_display_otg_timing_values(V::Dcn32, bad, sync, &v) == S::Ok);
  bad = hd1080(); bad.h_sync_width = 3;
  CHECK(amd_display_otg_timing_values(V::Dcn60, bad, sync, &v) == S::BadArgument);
}

void test_program_timing() {
  {
    Rig rig(navi10());
    AmdDisplayTiming t = hd1080();
    t.h_sync_negative = true; t.two_pixels_per_clock = true; t.encoding = AmdDisplayPixelEncoding::YCbCr420;
    CHECK(rig.otg.program_timing(1, t, {30, 10, 2, 5}) == S::Ok);
    CHECK(rig.get(Fd::OtgHTotal_OtgHTotal, 1) == 2199);
    CHECK(rig.get(Fd::OtgHBlankStartEnd_OtgHBlankStart, 1) == 2112 && rig.get(Fd::OtgHBlankStartEnd_OtgHBlankEnd, 1) == 192);
    CHECK(rig.get(Fd::OtgHSyncA_OtgHSyncAEnd, 1) == 44 && rig.get(Fd::OtgHSyncACntl_OtgHSyncAPol, 1) == 1);
    CHECK(rig.get(Fd::OtgVTotal_OtgVTotal, 1) == 1124 && rig.get(Fd::OtgVTotalMin_OtgVTotalMin, 1) == 1124 && rig.get(Fd::OtgVTotalMax_OtgVTotalMax, 1) == 1124);
    CHECK(rig.get(Fd::OtgVBlankStartEnd_OtgVBlankStart, 1) == 1121 && rig.get(Fd::OtgVBlankStartEnd_OtgVBlankEnd, 1) == 41);
    CHECK(rig.get(Fd::OtgVSyncACntl_OtgVSyncAPol, 1) == 0);
    CHECK(rig.get(Fd::OtgVstartupParam_VstartupStart, 1) == 30 && rig.get(Fd::OtgVupdateParam_VupdateOffset, 1) == 10);
    CHECK(rig.get(Fd::OtgVupdateParam_VupdateWidth, 1) == 2 && rig.get(Fd::OtgVreadyParam_VreadyOffset, 1) == 5);
    CHECK(rig.get(Fd::VtgControl_VtgNVcountInit, 1) == 1121 && rig.get(Fd::VtgControl_VtgNEnable, 1) == 0);
    CHECK(rig.get(Fd::OtgHTimingCntl_OtgHTimingDivBy2, 1) == 1 && rig.get(Fd::OptcDataFormatControl_OptcDataFormat, 1) == 2);
    CHECK(rig.get(Fd::OtgControl_OtgStartPointCntl, 1) == 0);   // HDMI
    // OTG 0 untouched.
    CHECK(rig.mmio.peek(rig.at(R::OtgHTotal, 0)) == 0);
    CHECK(rig.mmio.violations().empty());
  }
  {
    // DCN 3.2: the divide mode field; DisplayPort interlaced sets the start point and the field number control.
    Rig rig(ip(3, 2, 0));
    AmdDisplayTiming t = hd1080();
    t.signal = AmdDisplaySignal::DisplayPort; t.interlaced = true; t.odm_segments = 2;
    CHECK(rig.otg.program_timing(0, t, {30, 10, 2, 5}) == S::Ok);
    CHECK(rig.get(Fd::OtgHTimingCntl_OtgHTimingDivMode) == 1);
    CHECK(rig.get(Fd::OtgControl_OtgStartPointCntl) == 1 && rig.get(Fd::OtgControl_OtgFieldNumberCntl) == 1);
    CHECK(rig.get(Fd::OtgInterlaceControl_OtgInterlaceEnable) == 1);
  }
  {
    // A total too large for the field: refused before anything is written.
    Rig rig(navi10());
    AmdDisplayTiming t = hd1080();
    const uint32_t limit = rig.mask(Fd::OtgHTotal_OtgHTotal) >> rig.map.field(Fd::OtgHTotal_OtgHTotal).shift;
    t.h_total = limit + 2;
    t.h_active = t.h_total - 280;
    CHECK(rig.otg.program_timing(0, t, {30, 10, 2, 5}) == S::BadArgument);
    CHECK(rig.mmio.write_count() == 0);
    // An OTG the version does not have.
    CHECK(rig.otg.program_timing(9, hd1080(), {30, 10, 2, 5}) == S::MissingRegister);
    CHECK(rig.mmio.write_count() == 0);
  }
}

void test_lock() {
  {
    Rig rig(navi10());
    const uint64_t reg = rig.at(R::OtgMasterUpdateLock, 2);
    const uint32_t lock_bit = rig.mask(Fd::OtgMasterUpdateLock_OtgMasterUpdateLock);
    const uint32_t status_bit = rig.mask(Fd::OtgMasterUpdateLock_UpdateLockStatus);
    rig.mmio.define(reg).on_read([=](uint64_t v) { return (v & lock_bit) ? (v | status_bit) : (v & ~uint64_t(status_bit)); });
    bool acknowledged = false;
    CHECK(rig.otg.lock(2, &acknowledged) == S::Ok && acknowledged);
    const Fd sel = rig.map.has_field(Fd::OtgGlobalControl0_OtgMasterUpdateLockSel) ? Fd::OtgGlobalControl0_OtgMasterUpdateLockSel
                                                                                    : Fd::OtgGlobalControl2_OtgMasterUpdateLockSel;
    CHECK(rig.get(sel, 2) == 2);
    CHECK(rig.otg.unlock(2) == S::Ok && rig.get(Fd::OtgMasterUpdateLock_OtgMasterUpdateLock, 2) == 0);
  }
  {
    // No acknowledgement: carry on after 10 tries of 1 us.
    Rig rig(navi10());
    bool acknowledged = true;
    CHECK(rig.otg.lock(0, &acknowledged) == S::Ok && !acknowledged);
    CHECK(rig.time.total_delay_us() >= 10 && rig.time.total_delay_us() <= 12);
    CHECK(rig.get(Fd::OtgMasterUpdateLock_OtgMasterUpdateLock) == 1);
  }
  {
    Rig rig(amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 0x50, 0x67DF));   // Polaris: DCE, no OTG
    CHECK(rig.otg.lock(0) == S::MissingRegister);
  }
}

void test_enable_disable() {
  {
    Rig rig(navi10());
    rig.mmio.clear_log();
    CHECK(rig.otg.enable(1, 3) == S::Ok);
    CHECK(rig.get(Fd::OptcDataSourceSelect_OptcSeg0SrcSel, 1) == 3);
    CHECK(rig.get(Fd::OtgControl_OtgDisablePointCntl, 1) == 3 && rig.get(Fd::OtgControl_OtgMasterEn, 1) == 1);
    // VTG before the OTG.
    const std::vector<W> w = rig.mmio.writes();
    CHECK(w.size() == 3 && w[1].offset == rig.at(R::VtgControl, 1) && w[2].offset == rig.at(R::OtgControl, 1));
    bool on = false;
    CHECK(rig.otg.running(1, &on) == S::Ok && on);
    CHECK(rig.otg.enable(1, 6) == S::BadArgument);
    // Disable on DCN 2: DPC 3 with MASTER_EN 0, VTG off, BUSY polled.
    CHECK(rig.otg.disable(1) == S::Ok);
    CHECK(rig.get(Fd::OtgControl_OtgMasterEn, 1) == 0 && rig.get(Fd::VtgControl_VtgNEnable, 1) == 0);
    CHECK(rig.otg.disable_immediately(1) == S::NotSupported);
    // BUSY stuck: 100 ms.
    rig.set(Fd::OtgClockControl_OtgBusy, 1, 1);
    const uint64_t before = rig.time.total_delay_us();
    CHECK(rig.otg.disable(1) == S::Timeout);
    CHECK(rig.time.total_delay_us() - before >= 100'000 && rig.time.total_delay_us() - before <= 100'010);
  }
  {
    // DCN 3.1.4: DPC 2; the disable drops the ODM routing first and then clears the underflow and the auto force vsync.
    Rig rig(ip(3, 1, 4));
    CHECK(rig.otg.enable(0, 0) == S::Ok && rig.get(Fd::OtgControl_OtgDisablePointCntl) == 2);
    const uint8_t pair[2] = {0, 1};
    CHECK(rig.otg.set_odm(0, ArrayView<const uint8_t>(pair, 2), 3840, 1920, 0) == S::Ok);
    rig.set(Fd::OtgVertSyncControl_OtgAutoForceVsyncMode, 1);
    rig.mmio.clear_log();
    CHECK(rig.otg.disable(0) == S::Ok);
    CHECK(rig.get(Fd::OptcDataSourceSelect_OptcSeg0SrcSel) == 0xF && rig.get(Fd::OptcDataSourceSelect_OptcSeg1SrcSel) == 0xF);
    CHECK(rig.get(Fd::OptcDataSourceSelect_OptcNumOfInputSegment) == 0 && rig.get(Fd::OptcMemoryConfig_OptcMemSel) == 0);
    CHECK(rig.get(Fd::OtgControl_OtgMasterEn) == 0 && rig.get(Fd::OtgVertSyncControl_OtgAutoForceVsyncMode) == 0);
    const std::vector<W> w = rig.mmio.writes();
    CHECK(!w.empty() && w[0].offset == rig.at(R::OptcDataSourceSelect));
    CHECK(rig.mmio.writes_to(rig.at(R::OptcInputGlobalControl)).size() == 1);
    // Immediate disable: DPC 0.
    CHECK(rig.otg.enable(0, 0xFF) == S::Ok);
    CHECK(rig.otg.disable_immediately(0) == S::Ok && rig.get(Fd::OtgControl_OtgDisablePointCntl) == 0);
  }
  {
    // DCN 3.2 waits 150 ms for BUSY.
    Rig rig(ip(3, 2, 0));
    rig.set(Fd::OtgClockControl_OtgBusy, 1);
    CHECK(rig.otg.disable(0) == S::Timeout);
    CHECK(rig.time.total_delay_us() >= 150'000 && rig.time.total_delay_us() <= 150'010);
  }
  {
    // DCN 1.0 selects the source with OPTC_SRC_SEL.
    Rig rig(ip(1, 0, 0));
    CHECK(rig.otg.enable(0, 2) == S::Ok && rig.get(Fd::OptcDataSourceSelect_OptcSrcSel) == 2);
  }
}

void test_clocks() {
  {
    Rig rig(navi10());
    const uint64_t input = rig.at(R::OptcInputClockControl, 0);
    const uint32_t en = rig.mask(Fd::OptcInputClockControl_OptcInputClkEn), on = rig.mask(Fd::OptcInputClockControl_OptcInputClkOn);
    rig.mmio.define(input).on_read([=](uint64_t v) { return (v & en) ? (v | on) : v; });
    const uint64_t clock = rig.at(R::OtgClockControl, 0);
    const uint32_t cen = rig.mask(Fd::OtgClockControl_OtgClockEn), con = rig.mask(Fd::OtgClockControl_OtgClockOn);
    rig.mmio.define(clock).on_read([=](uint64_t v) { return (v & cen) ? (v | con) : v; });
    CHECK(rig.otg.enable_clocks(0) == S::Ok);
    CHECK(rig.get(Fd::OptcInputClockControl_OptcInputClkGateDis) == 1 && rig.get(Fd::OtgClockControl_OtgClockGateDis) == 1);
    CHECK(rig.otg.disable_clocks(0) == S::Ok);
    CHECK(rig.get(Fd::OptcInputClockControl_OptcInputClkEn) == 0 && rig.get(Fd::OtgClockControl_OtgClockEn) == 0);
    CHECK(rig.get(Fd::OtgClockControl_OtgClockGateDis) == 0);
  }
  {
    // The input clock never reports on: 1 ms, and the OTG clock is not touched.
    Rig rig(navi10());
    CHECK(rig.otg.enable_clocks(0) == S::Timeout);
    CHECK(rig.time.total_delay_us() >= 1000 && rig.time.total_delay_us() <= 1002);
    CHECK(rig.mmio.writes_to(rig.at(R::OtgClockControl)).empty());
  }
}

uint32_t mask_of(V v, std::initializer_list<uint8_t> opps, uint32_t h_active) {
  const std::vector<uint8_t> list(opps);
  return amd_display_odm_memory_mask(v, ArrayView<const uint8_t>(list.data(), list.size()), h_active);
}

void test_odm_masks() {
  CHECK(mask_of(V::Dcn20, {0, 1}, 3840) == 0xF);
  CHECK(mask_of(V::Dcn20, {2, 3}, 3840) == 0xF0);
  CHECK(mask_of(V::Dcn20, {0, 1, 2, 3}, 3840) == 0);
  CHECK(mask_of(V::Dcn30, {0, 1, 2, 3}, 7680) == 0x55);
  CHECK(mask_of(V::Dcn30, {1, 3}, 3840) == 0xCC);
  CHECK(mask_of(V::Dcn32, {0, 1}, 3840) == 0x5);
  CHECK(mask_of(V::Dcn32, {0, 1}, 7680) == 0xF);
  CHECK(mask_of(V::Dcn32, {0, 1}, 10000) == 0x77);
  CHECK(mask_of(V::Dcn32, {0, 1, 2, 3}, 3840) == 0x3);
  CHECK(mask_of(V::Dcn32, {0, 1, 2, 3}, 7680) == 0xF);
  CHECK(mask_of(V::Dcn32, {0, 1, 2, 3}, 10000) == 0x3F);
  CHECK(mask_of(V::Dcn401, {0, 1}, 3840) == 0x5);
  CHECK(mask_of(V::Dcn401, {0, 1}, 7680) == 0xF);
  CHECK(mask_of(V::Dcn401, {0, 1}, 12000) == 0xAF);
  CHECK(mask_of(V::Dcn401, {2, 3}, 12000) == 0xFA);
  CHECK(mask_of(V::Dcn401, {0, 1, 2}, 7680) == 0x17);
  CHECK(mask_of(V::Dcn401, {0, 4}, 3840) == 0);   // DCN 4.0.1 rules know four OPPs
  CHECK(mask_of(V::Dcn401, {0, 1}, 0) == 0);
  CHECK(mask_of(V::Dcn10, {0, 1}, 3840) == 0);
  CHECK(mask_of(V::Dcn20, {0, 9}, 3840) == 0);

  Rig rig(navi10());
  const uint8_t pair[2] = {0, 1};
  CHECK(rig.otg.set_odm(0, ArrayView<const uint8_t>(pair, 2), 3840, 1920, 0) == S::Ok);
  CHECK(rig.get(Fd::OptcMemoryConfig_OptcMemSel) == 0xF && rig.get(Fd::OptcDataSourceSelect_OptcNumOfInputSegment) == 1);
  CHECK(rig.get(Fd::OptcDataSourceSelect_OptcSeg0SrcSel) == 0 && rig.get(Fd::OptcDataSourceSelect_OptcSeg1SrcSel) == 1);
  CHECK(rig.get(Fd::OptcWidthControl_OptcSegmentWidth) == 1920 && rig.get(Fd::OtgHTimingCntl_OtgHTimingDivBy2) == 1);
  const uint8_t same[2] = {1, 1};
  rig.mmio.clear_log();
  CHECK(rig.otg.set_odm(0, ArrayView<const uint8_t>(same, 2), 3840, 1920, 0) == S::BadArgument);
  const uint8_t four[4] = {0, 1, 2, 3};
  CHECK(rig.otg.set_odm(0, ArrayView<const uint8_t>(four, 4), 3840, 960, 0) == S::BadArgument);
  CHECK(rig.otg.set_odm(0, ArrayView<const uint8_t>(pair, 2), 3840, 0, 0) == S::BadArgument);
  CHECK(rig.mmio.write_count() == 0);

  Rig r401(ip(4, 1, 0));
  const uint8_t three[3] = {0, 1, 2};
  CHECK(r401.otg.set_odm(0, ArrayView<const uint8_t>(three, 3), 7680, 2560, 2560) == S::Ok);
  CHECK(r401.get(Fd::OptcDataSourceSelect_OptcNumOfInputSegment) == 2 && r401.get(Fd::OptcDataSourceSelect_OptcSeg2SrcSel) == 2);
  CHECK(r401.get(Fd::OptcWidthControl2_OptcSegmentWidthLast) == 2560 && r401.get(Fd::OtgHTimingCntl_OtgHTimingDivMode) == 3);
  CHECK(r401.otg.set_odm(0, ArrayView<const uint8_t>(three, 3), 7680, 2560, 0) == S::BadArgument);
}

void test_drr_and_trigger() {
  Rig rig(navi10());
  CHECK(rig.otg.set_drr(0, {1125, 2250, 0, 0}) == S::Ok);
  CHECK(rig.get(Fd::OtgVTotalMin_OtgVTotalMin) == 1124 && rig.get(Fd::OtgVTotalMax_OtgVTotalMax) == 2249);
  CHECK(rig.get(Fd::OtgVTotalControl_OtgVTotalMinSel) == 1 && rig.get(Fd::OtgVTotalControl_OtgVTotalMaxSel) == 1);
  CHECK(rig.otg.set_drr(0, {2250, 1125, 0, 0}) == S::BadArgument);
  CHECK(rig.otg.set_drr(0, {0, 1125, 0, 0}) == S::BadArgument);
  CHECK(rig.otg.clear_drr(0, 1125) == S::Ok);
  CHECK(rig.get(Fd::OtgVTotalControl_OtgVTotalMinSel) == 0 && rig.get(Fd::OtgVTotalMax_OtgVTotalMax) == 1124);
  CHECK(rig.otg.clear_drr(0, 0) == S::BadArgument);

  // DCN 2 manual trigger: V_TOTAL_MAX 0 takes the current V_TOTAL.
  rig.set(Fd::OtgVTotalMax_OtgVTotalMax, 0);
  rig.set(Fd::OtgVTotal_OtgVTotal, 1124);
  CHECK(rig.otg.setup_manual_trigger(0) == S::Ok);
  CHECK(rig.get(Fd::OtgVTotalMax_OtgVTotalMax) == 1124 && rig.get(Fd::OtgVTotalMin_OtgVTotalMin) == 1124);
  CHECK(rig.get(Fd::OtgVTotalControl_OtgSetVTotalMinMask) == 2 && rig.get(Fd::OtgTrigaCntl_OtgTrigaSourceSelect) == 21);
  CHECK(rig.get(Fd::OtgTrigaCntl_OtgTrigaRisingEdgeDetectCntl) == 1);
  rig.mmio.clear_log();
  CHECK(rig.otg.manual_trigger(0) == S::Ok);
  CHECK(rig.mmio.writes_to(rig.at(R::OtgTrigaManualTrig)).size() == 1);

  // DCN 1: trigger source 22 and the manual flow control pulse.
  Rig r1(ip(1, 0, 0));
  CHECK(r1.otg.setup_manual_trigger(1) == S::Ok);
  CHECK(r1.get(Fd::OtgTrigaCntl_OtgTrigaSourceSelect, 1) == 22 && r1.get(Fd::OtgTrigaCntl_OtgTrigaSourcePipeSelect, 1) == 1);
  CHECK(r1.get(Fd::OtgGlobalControl2_ManualFlowControlSel, 1) == 1);
  r1.mmio.clear_log();
  CHECK(r1.otg.manual_trigger(1) == S::Ok);
  const uint64_t flow = r1.at(R::OtgManualFlowControl, 1);
  const uint32_t bit = r1.mask(Fd::OtgManualFlowControl_ManualFlowControl);
  CHECK(r1.mmio.wrote_exactly({{flow, bit}, {flow, 0}}));

  // Static screen.
  CHECK(rig.otg.set_static_screen(0, 0x82, 2) == S::Ok && rig.get(Fd::OtgStaticScreenControl_OtgStaticScreenFrameCount) == 2);
  CHECK(rig.otg.set_static_screen(0, 0x100, 2) == S::BadArgument);
  CHECK(rig.otg.set_static_screen(0, 0x82, 256) == S::BadArgument);
}

void test_synchronize() {
  {
    Rig rig(navi10());
    rig.time.at(500, [&] { rig.set(Fd::OtgForceCountNowCntl_OtgForceCountNowOccurred, 1, 1); });
    CHECK(rig.otg.synchronize(1, 0, true, 100'000) == S::Ok);
    CHECK(rig.get(Fd::OtgTrigaCntl_OtgTrigaSourceSelect, 1) == 20 && rig.get(Fd::OtgTrigaCntl_OtgTrigaSourcePipeSelect, 1) == 0);
    CHECK(rig.get(Fd::OtgTrigaCntl_OtgTrigaFallingEdgeDetectCntl, 1) == 1 && rig.get(Fd::OtgTrigaCntl_OtgTrigaRisingEdgeDetectCntl, 1) == 0);
    CHECK(rig.get(Fd::OtgForceCountNowCntl_OtgForceCountNowMode, 1) == 0);
    CHECK(rig.time.total_delay_us() >= 500 && rig.time.total_delay_us() < 600);
  }
  {
    // Never reset: Timeout, and the mode is cleared anyway (the last write).
    Rig rig(navi10());
    CHECK(rig.otg.synchronize(1, 0, false, 2000) == S::Timeout);
    CHECK(rig.get(Fd::OtgForceCountNowCntl_OtgForceCountNowMode, 1) == 0);
    const std::vector<W> w = rig.mmio.writes();
    CHECK(!w.empty() && w.back().offset == rig.at(R::OtgForceCountNowCntl, 1));
    CHECK(rig.otg.synchronize(1, 1, false, 2000) == S::BadArgument);
  }
}

void test_interrupts_and_status() {
  Rig rig(navi10());
  CHECK(rig.otg.set_interrupt(2, AmdDisplayOtgInterrupt::VStartup, true) == S::Ok && rig.get(Fd::OtgGlobalSyncStatus_VstartupIntEn, 2) == 1);
  CHECK(rig.otg.set_interrupt(2, AmdDisplayOtgInterrupt::VUpdateNoLock, true) == S::Ok);
  CHECK(rig.otg.set_interrupt(2, AmdDisplayOtgInterrupt::VerticalLine0, true) == S::Ok);
  CHECK(rig.get(Fd::OtgVerticalInterrupt0Control_OtgVerticalInterrupt0IntEnable, 2) == 1);
  CHECK(rig.otg.acknowledge_interrupt(2, AmdDisplayOtgInterrupt::VStartup) == S::Ok && rig.get(Fd::OtgGlobalSyncStatus_VstartupEventClear, 2) == 1);
  CHECK(rig.otg.set_vertical_line0(2, 100, 101) == S::Ok);
  CHECK(rig.get(Fd::OtgVerticalInterrupt0Position_OtgVerticalInterrupt0LineStart, 2) == 100);
  CHECK(rig.otg.set_vertical_line0(2, 101, 100) == S::BadArgument);

  // Position read-back and the hang check.
  const uint64_t pos = rig.at(R::OtgStatusPosition, 0);
  const uint32_t h = rig.place(Fd::OtgStatusPosition_OtgHorzCount, 10), v = rig.place(Fd::OtgStatusPosition_OtgVertCount, 20);
  rig.mmio.define(pos).script({h | v, h | rig.place(Fd::OtgStatusPosition_OtgVertCount, 21)});
  uint32_t hh = 0, vv = 0;
  bool moves = false;
  CHECK(rig.otg.moving(0, 16'667, &moves) == S::Ok && moves);
  rig.mmio.poke(pos, h | v);
  CHECK(rig.otg.position(0, &hh, &vv) == S::Ok && hh == 10 && vv == 20);
  CHECK(rig.otg.moving(0, 16'667, &moves) == S::Ok && !moves);

  // Underflow and blanking.
  rig.set(Fd::OptcInputGlobalControl_OptcUnderflowOccurredStatus, 1);
  bool underflow = false;
  CHECK(rig.otg.underflow(0, &underflow) == S::Ok && underflow);
  CHECK(rig.otg.set_blank(0, true) == S::Ok && rig.get(Fd::OtgBlankControl_OtgBlankDataEn) == 1);
  CHECK(rig.get(Fd::OtgDoubleBufferControl_OtgBlankDataDoubleBufferEn) == 0);
  rig.mmio.clear_log();
  CHECK(rig.otg.set_blank(0, false) == S::Ok && rig.get(Fd::OtgBlankControl_OtgBlankDataEn) == 0);
  CHECK(rig.mmio.writes_to(rig.at(R::OptcInputGlobalControl)).size() == 1);   // unblank clears the underflow
  CHECK(rig.otg.set_black_color(0, 0x40, 0x40, 0x40) == S::Ok);
  CHECK(rig.otg.set_black_color(0, 0x400, 0, 0) == S::BadArgument);

  // A dead device answers all-ones: the reads succeed but say so; a DCE identity has nothing.
  Rig dce(amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 0x50, 0x67DF));
  CHECK(dce.otg.enable(0, 0) == S::NotSupported);
  CHECK(dce.otg.set_interrupt(0, AmdDisplayOtgInterrupt::VStartup, true) == S::MissingRegister);
  uint32_t frames = 0;
  CHECK(dce.otg.frame_count(0, &frames) == S::MissingRegister);
}

void test_dsc() {
  Rig rig(navi10());
  CHECK(rig.otg.set_dsc(0, 1, 1u << 20, 960) == S::Ok);
  CHECK(rig.get(Fd::OptcDataFormatControl_OptcDscMode) == 1 && rig.get(Fd::OptcBytesPerPixel_OptcDscBytesPerPixel) == (1u << 20));
  CHECK(rig.get(Fd::OptcWidthControl_OptcDscSliceWidth) == 960);
  Rig r1(ip(1, 0, 0));
  CHECK(r1.otg.set_dsc(0, 1, 1u << 20, 960) == S::MissingRegister);   // DSC is DCN 2.0+
  CHECK(rig.otg.set_dsc(0, 3, 0, 960) == S::BadArgument);
}

}  // namespace

int main() {
  test_timing_values();
  test_program_timing();
  test_lock();
  test_enable_disable();
  test_clocks();
  test_odm_masks();
  test_drr_and_trigger();
  test_synchronize();
  test_interrupts_and_status();
  test_dsc();
  if (g_failed != 0) {
    printf("AmdDisplayOtgTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayOtgTest: all passed\n");
  return 0;
}
